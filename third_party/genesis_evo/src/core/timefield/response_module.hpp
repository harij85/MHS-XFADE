#pragma once

// ADR-0061 (Phase 2 completion C6): a band's Response unit, the R of the band's rack - one level-dependent gain whose
// response runs from instantaneous (shaping) to slow (dynamics). Stereo-linked: one gain for both channels.
//   detector   Peak max(|L|, |R|) through a one-pole follower, attack Speed, release 4 x Speed; or RMS: (L^2 + R^2) / 2
//              averaged symmetrically over Speed (a true mean square)
//   gain       static dB law from threshold T, knee W and the bipolar ratio p (p > 0: r:1 above T; p < 0: 1:r below T,
//              a gate at |p| = 1, floored at -100 dB; r = 1 / (1 - |p|)); p = 0 is 0 dB exactly
//   transient  +-12 dB from a fast and a slow follower (how far an onset stands above the recent level)
//   mix        y = x + mix (g x - x): g = 1 or mix 0 is x exactly
// Threshold, ratio, knee and transient glide per control tick (20 ms); mix per sample (20 ms). Real time: noexcept,
// bounded, allocation-free.

#include "core/smoother.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace genesis::timefield {

class ResponseModule {
public:
  enum Control : int { SpeedMs, ThresholdDb, Ratio, KneeDb, Transient, DriveFollow, Mix, Detector, kControls };
  static constexpr std::array<double, kControls> kDefaults{10.0, -20.0, 0.0, 6.0, 0.0, 0.0, 1.0, 0.0};
  static constexpr double kReleaseRatio = 4.0;   // release = 4 x attack (ADR-0061 §2.2)
  static constexpr double kFloorDb = -100.0;     // the gate's floor
  static constexpr double kMaxTransientDb = 12.0;
  static constexpr double kDbPerOctave = 6.020599913279624; // 20 log10 2: dB from log2 (cheaper than log10 and pow per sample)

  void prepare(double sampleRate, std::uint32_t tickSamples) noexcept {
    fs_ = sampleRate;
    mix_.prepare(0.020, sampleRate);
    tickKeep_ = std::exp(-static_cast<double>(tickSamples) / (0.020 * sampleRate));
    const auto coefficient = [&](double tauS) { return 1.0 - std::exp(-1.0 / (tauS * sampleRate)); };
    fastAttack_ = coefficient(0.001);
    fastRelease_ = coefficient(0.020);
    slowAttack_ = coefficient(0.030);
    slowRelease_ = coefficient(0.120);
    retime();
    snap();
    clear();
  }

  void set(int control, double value, bool snapNow) noexcept {
    if (control < 0 || control >= kControls || !std::isfinite(value)) return;
    target_[static_cast<std::size_t>(control)] = value;
    if (control == SpeedMs) retime();
    if (control == Mix) mix_.setTarget(std::clamp(value, 0.0, 1.0));
    if (snapNow) snap();
  }
  double value(int control) const noexcept { return target_[static_cast<std::size_t>(control)]; }

  // Followers at rest (entering a band's rack, or the network's tail snap).
  void clear() noexcept {
    level_ = fast_ = slow_ = 0.0;
    levelDb_ = kFloorDb;
  }

  // Control tick: threshold, ratio, knee and transient glide (20 ms).
  void tick() noexcept {
    for (int c : {ThresholdDb, Ratio, KneeDb, Transient}) {
      const auto i = static_cast<std::size_t>(c);
      const double t = target_[i];
      double& v = glide_[i];
      v = t + (v - t) * tickKeep_;
      if (std::abs(v - t) < 1e-9) v = t;
    }
  }

  // The static gain law (dB) for a level (dB), threshold, knee and ratio p - ADR-0061 §2.3.
  static double gainDb(double levelDb, double thresholdDb, double kneeDb, double p) noexcept {
    if (p == 0.0) return 0.0;
    const double a = std::min(std::abs(p), 1.0);
    const double x = levelDb - thresholdDb, w = std::max(kneeDb, 0.0);
    if (p > 0.0) { // r:1 above the threshold: slope a = 1 - 1 / r
      if (2.0 * x < -w) return 0.0;
      if (2.0 * x <= w) return w > 0.0 ? -a * (x + 0.5 * w) * (x + 0.5 * w) / (2.0 * w) : 0.0; // knee 0: x = 0 is the corner
      return -a * x;
    }
    const double slope = a >= 1.0 ? 99.0 : std::min(a / (1.0 - a), 99.0); // r - 1, capped (r = inf: a gate)
    double g = 0.0;
    if (2.0 * x > w) g = 0.0;
    else if (2.0 * x >= -w) g = w > 0.0 ? -slope * (x - 0.5 * w) * (x - 0.5 * w) / (2.0 * w) : 0.0;
    else g = slope * x;
    return std::max(g, kFloorDb);
  }

  // One stereo frame, in place.
  void process(double& left, double& right) noexcept {
    const bool rms = target_[Detector] >= 0.5;
    const double peak = std::max(std::abs(left), std::abs(right));
    const double d = rms ? 0.5 * (left * left + right * right) : peak;
    level_ += (rms || d > level_ ? attack_ : release_) * (d - level_); // RMS: a symmetric mean-square window (a true RMS)
    if (level_ < 1e-30) level_ = 0.0; // denormal policy: a follower at rest is exactly 0
    levelDb_ = rms ? kDbPerOctave * 0.5 * std::log2(std::max(level_, 1e-16)) : kDbPerOctave * std::log2(std::max(level_, 1e-8));
    double g = gainDb(levelDb_, glide_[ThresholdDb], glide_[KneeDb], glide_[Ratio]);
    const double transient = glide_[Transient];
    if (transient != 0.0) {
      fast_ += (peak > fast_ ? fastAttack_ : fastRelease_) * (peak - fast_);
      slow_ += (peak > slow_ ? slowAttack_ : slowRelease_) * (peak - slow_);
      if (fast_ < 1e-30) fast_ = 0.0;
      if (slow_ < 1e-30) slow_ = 0.0;
      const double delta = std::clamp(kDbPerOctave * std::log2(std::max(fast_, 1e-8) / std::max(slow_, 1e-8)), 0.0, 2.0 * kMaxTransientDb);
      g += transient * 0.5 * delta;
    }
    const double mix = mix_.next();
    if (g == 0.0 || mix == 0.0) return; // y = x exactly
    const double gain = std::exp2(g / kDbPerOctave);
    left += mix * (gain * left - left);
    right += mix * (gain * right - right);
  }

  // The follower level (dB) at the last frame: drive-follow and the editor read it.
  double levelDb() const noexcept { return levelDb_; }
  // Drive-follow (ADR-0061 §2.6): the drive offset (dB) for the band's loop stage, from the over-threshold amount.
  double driveOffsetDb() const noexcept {
    const double follow = target_[DriveFollow];
    if (follow == 0.0) return 0.0;
    const double e = std::clamp((levelDb_ - glide_[ThresholdDb]) / 24.0, 0.0, 1.0);
    return follow * 12.0 * e;
  }
  // The most this unit can raise its band (linear): a positive transient, through the mix (ADR-0061 §6).
  double maxGain() const noexcept {
    const double t = std::max({target_[Transient], glide_[Transient], 0.0});
    const double mix = std::max(mix_.target(), mix_.value());
    return 1.0 + mix * (std::pow(10.0, kMaxTransientDb * std::min(t, 1.0) / 20.0) - 1.0);
  }

private:
  void retime() noexcept {
    const double tau = std::clamp(target_[SpeedMs], 0.1, 1000.0) * 0.001;
    attack_ = 1.0 - std::exp(-1.0 / (tau * fs_));
    release_ = 1.0 - std::exp(-1.0 / (kReleaseRatio * tau * fs_));
  }
  void snap() noexcept {
    glide_ = target_;
    mix_.snapTo(std::clamp(target_[Mix], 0.0, 1.0));
  }

  double fs_ = 48000.0;
  std::array<double, kControls> target_ = kDefaults, glide_ = kDefaults;
  OnePoleSmoother mix_;
  double tickKeep_ = 0.0, attack_ = 0.0, release_ = 0.0;
  double fastAttack_ = 0.0, fastRelease_ = 0.0, slowAttack_ = 0.0, slowRelease_ = 0.0;
  double level_ = 0.0, fast_ = 0.0, slow_ = 0.0, levelDb_ = kFloorDb;
};

} // namespace genesis::timefield
