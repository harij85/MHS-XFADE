#pragma once

// SpaceField (ADR-0045 stages 1-3): the space the synth generates, built from the verified FDN.
//
//   in -> predelay line -+-> early taps (sparse, fixed)               -> early   (stage 3)
//                        +-> allpass diffusion (4 Schroeder sections) -> FDN -> late (stages 1-2)
//
// Direct, early and late stay separate signals (CR-005: independently measurable; CR-016 may route them). The engine
// mixes wet = earlyGain * early + late.
//   Early: 8 taps per channel at fixed times (5-57 ms at size 1, scaled by size, different on L and R: reflections,
//   not a delayed copy of the dry), gains 0.85^k with fixed signs, normalised so sum g^2 = 1 per channel (unity power
//   for broadband input).
//   Diffusion: per channel 4 Schroeder allpasses v[n] = x[n] + g v[n-M], y[n] = -g v[n] + v[n-M] (prime M of
//   1.1-4.7 ms), g = 0.7 * diffusion. Unity magnitude for a fixed g; g moves only by its smoothed parameter.
//   Diffusion 0 bypasses the sections exactly.
//
// Real time: process(), prepare() and configure() are allocation-free; reserve() allocates (non-real-time).

#include "core/timefield/fdn.hpp"
#include "core/timefield/primitives.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace genesis::timefield {

class SpaceField {
public:
  static constexpr std::size_t kTaps = 8;
  static constexpr std::size_t kDiffusers = 4;
  static constexpr double kMaxPredelayMs = 250.0;
  static constexpr std::array<std::array<double, kTaps>, 2> kTapMs{{{4.3, 7.9, 11.6, 17.3, 23.9, 31.1, 41.7, 53.3},
                                                                     {5.1, 8.8, 13.7, 19.1, 26.3, 34.7, 44.9, 57.1}}};
  static constexpr std::array<double, kTaps> kTapSign{1.0, -1.0, 1.0, 1.0, -1.0, 1.0, -1.0, -1.0};
  static constexpr std::array<std::array<double, kDiffusers>, 2> kDiffuserMs{{{1.1, 1.9, 3.1, 4.3}, {1.3, 2.3, 3.7, 4.7}}};
  static constexpr double kMaxDiffusion = 0.7;

  struct Outputs {
    double earlyL, earlyR, lateL, lateR;
  };

  // Non-real-time: the FDN lines, the predelay line (predelay + the longest tap at the largest size) and the diffusers.
  bool reserve(double sampleRate) noexcept {
    if (!fdn_.reserve(sampleRate)) return false;
    const auto capacity = static_cast<std::size_t>(
                              std::ceil((kMaxPredelayMs + kTapMs[1].back() * FeedbackDelayNetwork::kMaxSize) * 1e-3 * sampleRate)) + 8;
    try {
      if (pre_[0].capacity() < capacity)
        for (auto& line : pre_) line = DelayLine(capacity);
      for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t k = 0; k < kDiffusers; ++k) {
          const std::size_t m = diffuserLength(ch, k, sampleRate);
          if (diffuser_[ch][k].size() < m + 1) diffuser_[ch][k].assign(m + 1, 0.0f);
        }
    } catch (...) {
      return false;
    }
    prepare(sampleRate);
    return true;
  }

  void prepare(double sampleRate) noexcept {
    fs_ = sampleRate;
    fdn_.prepare(sampleRate);
    ready_ = fdn_.ready() && pre_[0].capacity() >= static_cast<std::size_t>(
                                                       std::ceil((kMaxPredelayMs + kTapMs[1].back() * FeedbackDelayNetwork::kMaxSize) * 1e-3 * fs_));
    for (std::size_t ch = 0; ch < 2 && ready_; ++ch)
      for (std::size_t k = 0; k < kDiffusers; ++k) {
        diffLength_[ch][k] = diffuserLength(ch, k, fs_);
        ready_ = ready_ && diffuser_[ch][k].size() > diffLength_[ch][k];
      }
    tapTarget_ = size_;
    configureTaps(size_);
    reset();
  }

  // The FDN's settings (lines, size, decay, damping, crossover). Size also scales the taps. glide (stage 5): the lines and
  // the early taps glide to the new size while the space sounds (FeedbackDelayNetwork::kGlideS); otherwise they snap.
  void configure(const FeedbackDelayNetwork::Settings& s, bool glide = false) noexcept {
    fdn_.configure(s, glide);
    const double size = std::clamp(s.size, FeedbackDelayNetwork::kMinSize, FeedbackDelayNetwork::kMaxSize);
    if (glide && size != tapTarget_) {
      tapTarget_ = size; // process() glides size_ to it
    } else if (!glide) {
      tapTarget_ = size;
      configureTaps(size);
    }
  }
  // Stage 5 motion (depth 0..1, rate 0.01..2 Hz) and stage 6 freeze, on the late field (the FDN).
  void setMotion(double depth, double rateHz) noexcept { fdn_.setMotion(depth, rateHz); }
  void setFreeze(bool on) noexcept { fdn_.setFreeze(on); }
  void setDiffusion(double amount) noexcept { g_ = kMaxDiffusion * std::clamp(amount, 0.0, 1.0); }

  void reset() noexcept {
    fdn_.reset();
    if (size_ != tapTarget_) configureTaps(tapTarget_); // stage 5: a reset lands the taps at their target
    tapTick_ = 0;
    for (auto& line : pre_) line.reset();
    for (auto& ch : diffuser_)
      for (auto& d : ch) std::fill(d.begin(), d.end(), 0.0f);
    diffPos_ = {};
  }

  // ADR-0063: lateLeft / lateRight enter the late field only (the diffusers' input): no predelay, no early taps.
  Outputs process(double left, double right, double predelaySamples, double lateLeft = 0.0, double lateRight = 0.0) noexcept {
    if (!ready_) return {0.0, 0.0, 0.0, 0.0};
    pre_[0].push(left);
    pre_[1].push(right);
    const double d = std::clamp(predelaySamples, 0.0, kMaxPredelayMs * 1e-3 * fs_);
    if (size_ != tapTarget_ && tapTick_++ % FeedbackDelayNetwork::kTick == 0) glideTaps(); // stage 5
    std::array<double, 2> early{}, in{};
    const std::array<double, 2> late{lateLeft, lateRight};
    for (std::size_t ch = 0; ch < 2; ++ch) {
      for (std::size_t k = 0; k < kTaps; ++k) early[ch] += tapGain_[ch][k] * pre_[ch].read(d + tapDelay_[ch][k]);
      in[ch] = diffuse(ch, late[ch] == 0.0 ? pre_[ch].read(d) : pre_[ch].read(d) + late[ch]);
    }
    const auto [lateL, lateR] = fdn_.process(in[0], in[1]);
    return {early[0], early[1], lateL, lateR};
  }

  bool ready() const noexcept { return ready_; }
  const FeedbackDelayNetwork& network() const noexcept { return fdn_; }
  double tapDelay(std::size_t ch, std::size_t k) const noexcept { return tapDelay_[ch][k]; }
  double tapGain(std::size_t ch, std::size_t k) const noexcept { return tapGain_[ch][k]; }
  double diffuseForTest(std::size_t ch, double x) noexcept { return diffuse(ch, x); }

private:
  static std::size_t diffuserLength(std::size_t ch, std::size_t k, double fs) noexcept {
    std::size_t m = std::max<std::size_t>(2, static_cast<std::size_t>(std::lround(kDiffuserMs[ch][k] * 1e-3 * fs)));
    const auto prime = [](std::size_t n) {
      for (std::size_t q = 2; q * q <= n; ++q)
        if (n % q == 0) return false;
      return true;
    };
    while (!prime(m)) ++m;
    return m;
  }

  // Stage 5: the taps follow the size glide (fractional reads while moving), then land on whole samples again.
  void glideTaps() noexcept {
    const double k = 1.0 - std::exp(-static_cast<double>(FeedbackDelayNetwork::kTick) / (FeedbackDelayNetwork::kGlideS * fs_));
    double size = size_ + (tapTarget_ - size_) * k;
    if (std::abs(tapTarget_ - size) < 1e-5) {
      configureTaps(tapTarget_);
      return;
    }
    size_ = size;
    for (std::size_t ch = 0; ch < 2; ++ch)
      for (std::size_t t = 0; t < kTaps; ++t) tapDelay_[ch][t] = kTapMs[ch][t] * size * 1e-3 * fs_;
  }

  void configureTaps(double size) noexcept {
    size_ = size;
    for (std::size_t ch = 0; ch < 2; ++ch) {
      double power = 0.0;
      for (std::size_t k = 0; k < kTaps; ++k) {
        tapDelay_[ch][k] = std::round(kTapMs[ch][k] * size * 1e-3 * fs_); // whole samples: exact reads
        const double g = kTapSign[k] * std::pow(0.85, static_cast<double>(k));
        tapGain_[ch][k] = g;
        power += g * g;
      }
      const double norm = 1.0 / std::sqrt(power);
      for (double& g : tapGain_[ch]) g *= norm;
    }
  }

  double diffuse(std::size_t ch, double x) noexcept {
    if (g_ == 0.0) return x; // exact bypass
    for (std::size_t k = 0; k < kDiffusers; ++k) {
      auto& buf = diffuser_[ch][k];
      const std::size_t m = diffLength_[ch][k];
      std::size_t& pos = diffPos_[ch][k];
      const std::size_t read = pos >= m ? pos - m : pos + buf.size() - m;
      const double delayed = buf[read];
      const double v = x + g_ * delayed;
      buf[pos] = static_cast<float>(v);
      pos = pos + 1 == buf.size() ? 0 : pos + 1;
      x = -g_ * v + delayed;
    }
    return x;
  }

  double fs_ = 48000.0, size_ = 1.0, tapTarget_ = 1.0, g_ = 0.0;
  std::size_t tapTick_ = 0;
  bool ready_ = false;
  FeedbackDelayNetwork fdn_;
  std::array<DelayLine, 2> pre_;
  std::array<std::array<std::vector<float>, kDiffusers>, 2> diffuser_{};
  std::array<std::array<std::size_t, kDiffusers>, 2> diffLength_{}, diffPos_{};
  std::array<std::array<double, kTaps>, 2> tapDelay_{}, tapGain_{};
};

} // namespace genesis::timefield
