#pragma once

// ADR-0043 (FR-030): a resonant bank of 12, 24 or 48 band-pass filters spread evenly in log frequency over 8 octaves
// from a Start frequency, in stereo. Each band is a 2-pole band-pass in the topology-preserving state-variable form
// (Zavalishin, "The Art of VA Filter Design"): g = tan(pi fc / fs), R = 1 / (2Q), unity gain at its centre, stable while
// its frequency and Q move. Resonance sets Q from 0.7 x the spacing Q (neighbours meet at -3 dB; 0.7 keeps the tone ripple
// near 0.5 dB) up to 200. The bank's gain law is measured, not assumed: prepare() integrates the analytic response of the
// summed bank for each band count over a resonance grid, and the sum is scaled so that tones pass at 0 dB (mean over the
// span) at the lowest resonance and broadband power stays at that level as the bands narrow. Bands at or above
// 0.45 fs are silent. Band levels ramp linearly over each 16-sample control tick. Real time: noexcept, no allocation.

#include "core/math.hpp"
#include "core/control_tick.hpp" // XFADE: was core/partial_bank.hpp (see PROVENANCE.md)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <utility>

namespace genesis {

class FilterBank {
public:
  static constexpr std::size_t kMaxBands = 48;
  static constexpr double kSpanOctaves = 8.0;
  static constexpr double kMaxQ = 60.0; // Amendment 1 (owner listening: Q 200 howled); was 200
  static constexpr double kLowestQScale = 0.7; // the lowest Q, on the spacing Q (measured: tone ripple about 0.5 dB)
  static constexpr std::size_t kLawPoints = 33;  // resonance grid of the gain law

  // Control thread: the gain-law tables (a numeric integral, about 1e7 operations, once per process), then the coefficients.
  void prepare(double sampleRate) noexcept {
    fs_ = sampleRate;
    reset();
    guardKeep_ = std::exp(-1.0 / (0.010 * fs_)); // about 50 ms to -40 dB
    // The law depends on the band layout and resonance, not on the rate (its bands sit far below Nyquist at the reference
    // Start), so it is computed once per process at 48 kHz (a function-local static: initialised once, thread-safe).
    static const std::pair<Law, Law> law = [] {
      FilterBank reference;
      reference.fs_ = 48000.0;
      reference.buildLaw();
      return std::pair{reference.law_, reference.peak_};
    }();
    law_ = law.first;
    peak_ = law.second;
    configure(bands_, start_, resonance_);
  }

  void reset() noexcept {
    lastY_ = 0.0;
    guard_ = 1.0;
    tripped_ = false;
    s1l_.fill(0.0);
    s2l_.fill(0.0);
    s1r_.fill(0.0);
    s2r_.fill(0.0);
  }

  // The spacing of n bands in octaves, and the Q at which neighbours meet at -3 dB (a 2-pole band-pass's -3 dB
  // bandwidth in octaves B satisfies Q = sqrt(2^B) / (2^B - 1)).
  static double spacing(int bands) noexcept { return kSpanOctaves / static_cast<double>(bands); }
  static double qMin(int bands) noexcept {
    const double r = std::exp2(spacing(bands));
    return std::sqrt(r) / (r - 1.0);
  }
  static int validBands(int bands) noexcept { return bands <= 12 ? 12 : bands <= 24 ? 24 : 48; }

  // Control rate (or prepare): band count, Start (Hz) and resonance 0..1 -> centres, Q and the coefficients.
  void configure(int bands, double startHz, double resonance) noexcept {
    bands_ = validBands(bands);
    start_ = startHz;
    resonance_ = std::clamp(resonance, 0.0, 1.0);
    const double qlow = kLowestQScale * qMin(bands_);
    q_ = qlow * std::pow(kMaxQ / qlow, resonance_);
    compensation_ = lawGain(bandIndex(bands_), resonance_);
    const double twoR = 1.0 / q_;
    for (std::size_t i = 0; i < kMaxBands; ++i) {
      centre_[i] = start_ * std::exp2((static_cast<double>(i) + 0.5) * spacing(bands_));
      const bool on = i < static_cast<std::size_t>(bands_) && centre_[i] < 0.45 * fs_;
      const double g = on ? std::tan(std::numbers::pi * centre_[i] / fs_) : 0.0;
      g_[i] = g;
      twoR_[i] = twoR;
      h_[i] = 1.0 / (1.0 + twoR * g + g * g);
      active_[i] = on;
    }
  }

  // Control tick: each band's level (linear), ramped over the next 16 samples.
  // ADR-0047: the shape layer's shapes at t (cycles x + phase), in [-1, 1]: 0 sine, 1 triangle, 2 saw up, 3 saw down, 4 square.
  static double shapeValue(int shape, double t) noexcept {
    const double frac = t - std::floor(t);
    switch (shape) {
      case 0: return std::sin(2.0 * 3.14159265358979323846 * t);
      case 1: return 1.0 - 4.0 * std::abs(frac - 0.5);
      case 2: return 2.0 * frac - 1.0;
      case 3: return 1.0 - 2.0 * frac;
      default: return frac < 0.5 ? 1.0 : -1.0;
    }
  }
  // ADR-0047 §2: the level offset (dB) of band i of n: the shape cuts 0 .. -depth; tilt leans the bank (+-tilt / 2).
  static double shapeOffsetDb(int shape, int cycles, double phase, double depth, double tilt, int i, int n) noexcept {
    const double x = (i + 0.5) / n;
    return -depth * (1.0 - shapeValue(shape, cycles * x + phase)) * 0.5 + tilt * (x - 0.5);
  }

  void setLevels(const std::array<double, kMaxBands>& linear) noexcept {
    levelFrom_ = levelNow_;
    levelTo_ = linear;
    maxLevel_ = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(bands_); ++i) maxLevel_ = std::max(maxLevel_, linear[i]);
    step_ = 0;
  }

  void process(double& left, double& right) noexcept {
    if (step_ < kControlTickSamples) {
      ++step_;
      const double t = static_cast<double>(step_) / static_cast<double>(kControlTickSamples);
      for (std::size_t i = 0; i < kMaxBands; ++i) levelNow_[i] = levelFrom_[i] + (levelTo_[i] - levelFrom_[i]) * t;
    }
    double yl = 0.0, yr = 0.0;
    const double xl = left, xr = right;
    for (std::size_t i = 0; i < static_cast<std::size_t>(bands_); ++i) {
      if (!active_[i]) continue;
      const double g = g_[i], twoR = twoR_[i], h = h_[i];
      // left
      double hp = (xl - (twoR + g) * s1l_[i] - s2l_[i]) * h;
      double bp = g * hp + s1l_[i];
      s1l_[i] = g * hp + bp;
      double lp = g * bp + s2l_[i];
      s2l_[i] = g * bp + lp;
      yl += levelNow_[i] * twoR * bp; // 2R bp: unity at the centre
      // right
      hp = (xr - (twoR + g) * s1r_[i] - s2r_[i]) * h;
      bp = g * hp + s1r_[i];
      s1r_[i] = g * hp + bp;
      lp = g * bp + s2r_[i];
      s2r_[i] = g * bp + lp;
      yr += levelNow_[i] * twoR * bp;
    }
    left = yl * compensation_;
    right = yr * compensation_;
  }

  // Step 3, feedback: the bank's output one sample late (causal) added to its input x feedback. The loop gain is bounded by
  // design: feedback is capped at 0.99 / (largest band level x the bank's peak of sum |H_i| at this band count and
  // resonance), so |loop gain| <= 0.99 at every frequency (small-gain theorem). Call after configure and setLevels.
  void setFeedback(double amount) noexcept {
    const double bound = maxLevel_ > 0.0 ? 0.99 / (maxLevel_ * peakGain(bandIndex(bands_), resonance_)) : 0.0;
    fbCap_ = bound;
    fbFrom_ = fbNow_;
    fbTo_ = unbounded_ ? amount : std::min(std::clamp(amount, 0.0, 0.99), bound);
    levelFrom_ = levelNow_; // restart the tick's ramp (levels ramp to their unchanged targets)
    step_ = 0;
    if (amount <= 0.0) tripped_ = false; // the guard re-arms when feedback is turned off
  }
  double feedbackCap() const noexcept { return fbCap_; }
  double appliedFeedback() const noexcept { return fbTo_; }
  // The runaway guard (a safety net, never the mechanism): if the output passes 8 (+18 dBFS), feedback is cut at once (an
  // emergency: a click is preferable to a runaway) and stays out until it is turned off. Test hook: lift the bound to
  // prove the guard.
  bool guardTripped() const noexcept { return tripped_; }
  void setUnboundedForTest(bool on) noexcept { unbounded_ = on; }

  // One channel (the left states): the bank on a mono bus, half the cost of process().
  double processMono(double x) noexcept {
    if (step_ < kControlTickSamples) {
      ++step_;
      const double t = static_cast<double>(step_) / static_cast<double>(kControlTickSamples);
      for (std::size_t i = 0; i < kMaxBands; ++i) levelNow_[i] = levelFrom_[i] + (levelTo_[i] - levelFrom_[i]) * t;
      fbNow_ = fbFrom_ + (fbTo_ - fbFrom_) * t;
    }
    if (tripped_) guard_ = 0.0;
    x += fbNow_ * guard_ * lastY_;
    double y = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(bands_); ++i) {
      if (!active_[i]) continue;
      const double g = g_[i], twoR = twoR_[i];
      const double hp = (x - (twoR + g) * s1l_[i] - s2l_[i]) * h_[i];
      const double bp = g * hp + s1l_[i];
      s1l_[i] = warmth_ > 0.0 ? satLevel_ * soft((g * hp + bp) * twoR * satInverse_) / twoR : g * hp + bp; // Amendment 1
      const double lp = g * bp + s2l_[i];
      s2l_[i] = g * bp + lp;
      y += levelNow_[i] * twoR * bp;
    }
    y *= compensation_;
    if (!tripped_ && std::abs(y) > 8.0) tripped_ = true;
    lastY_ = y;
    return y;
  }

  // Amendment 1, the warm circuit: each band's first state saturates softly, measured in the band's output units (2R x the
  // state, unity at its centre), at a level L = 0.5 / warmth (warmth 0 = the linear filter, exactly). Normal levels pass
  // almost untouched; loud ringing compresses and rounds off, and feedback self-oscillation settles at a bounded, rounded
  // level instead of a pure whistle.
  void setWarmth(double warmth) noexcept {
    warmth_ = std::clamp(warmth, 0.0, 1.0);
    satLevel_ = warmth_ > 0.0 ? 0.5 / warmth_ : 0.0;
    satInverse_ = warmth_ > 0.0 ? 1.0 / satLevel_ : 0.0;
  }
  double warmth() const noexcept { return warmth_; }
  // A smooth saturator: tanh by its [3/2] Pade form, exact slope 1 at 0, reaching +-1 at +-3 and held there.
  static double soft(double v) noexcept {
    if (v >= 3.0) return 1.0;
    if (v <= -3.0) return -1.0;
    const double v2 = v * v;
    return v * (27.0 + v2) / (27.0 + 9.0 * v2);
  }

  int bands() const noexcept { return bands_; }
  double lawDb(int bands, double resonance) const noexcept { return 20.0 * std::log10(lawGain(bandIndex(bands), resonance)); }
  double q() const noexcept { return q_; }
  double centre(std::size_t i) const noexcept { return centre_[i]; }
  double compensation() const noexcept { return compensation_; }

private:
  static std::size_t bandIndex(int bands) noexcept { return bands <= 12 ? 0 : bands <= 24 ? 1 : 2; }
  // Sum over bands of |H_i(f)| (no phase): the bound on the bank's gain for any band levels up to 1 (feedback, step 3).
  double summedAbs(int bands, double q, double f) const noexcept {
    double s = 0.0;
    const double twoR = 1.0 / q, wf = std::tan(std::numbers::pi * f / fs_);
    for (int i = 0; i < bands; ++i) {
      const double fc = 27.5 * std::exp2((static_cast<double>(i) + 0.5) * spacing(bands));
      if (fc >= 0.45 * fs_) continue;
      const double w = wf / std::tan(std::numbers::pi * fc / fs_);
      const double dr = 1.0 - w * w, di = twoR * w;
      s += std::abs(di) / std::sqrt(dr * dr + di * di);
    }
    return s;
  }
  // |sum of unit-peak TPT band-passes| at f (analytic: the bilinear map of 2R s / (s^2 + 2R s + 1)), Start 27.5 Hz.
  double summed(int bands, double q, double f) const noexcept {
    double re = 0.0, im = 0.0;
    const double twoR = 1.0 / q, wf = std::tan(std::numbers::pi * f / fs_);
    for (int i = 0; i < bands; ++i) {
      const double fc = 27.5 * std::exp2((static_cast<double>(i) + 0.5) * spacing(bands));
      if (fc >= 0.45 * fs_) continue;
      const double w = wf / std::tan(std::numbers::pi * fc / fs_);
      const double dr = 1.0 - w * w, di = twoR * w, den = dr * dr + di * di;
      re += di * di / den;
      im += di * dr / den;
    }
    return std::sqrt(re * re + im * im);
  }
  // For each band count: the tone mean (dB) over the span's middle at the lowest resonance, and the broadband power (dB)
  // on the resonance grid; the gain at resonance r keeps that power at its lowest-resonance level, tones at 0 dB there.
  void buildLaw() noexcept {
    for (std::size_t b = 0; b < 3; ++b) {
      const int n = b == 0 ? 12 : b == 1 ? 24 : 48;
      const double qlow = kLowestQScale * qMin(n);
      double mean = 0.0;
      int m = 0;
      for (double f = 27.5 * std::exp2(1.5); f <= 27.5 * std::exp2(6.5); f *= std::exp2(1.0 / 48.0), ++m) mean += 20.0 * std::log10(summed(n, qlow, f));
      mean /= static_cast<double>(m);
      double low = 0.0;
      for (std::size_t j = 0; j < kLawPoints; ++j) {
        const double r = static_cast<double>(j) / static_cast<double>(kLawPoints - 1);
        const double q = qlow * std::pow(kMaxQ / qlow, r);
        double power = 0.0, prev = 0.0;
        for (double f = 10.0; f < 0.5 * fs_; f *= std::exp2(1.0 / 384.0)) { // fine enough for Q 200 in log frequency
          const double a = summed(n, q, f), df = f * (1.0 - std::exp2(-1.0 / 384.0));
          power += a * a * df;
          prev = a;
        }
        (void)prev;
        if (j == 0) low = power;
        law_[b][j] = std::sqrt(low / power) * std::pow(10.0, -mean / 20.0);
        double peak = 0.0; // the loop-gain bound for unit levels: max over f of sum |H_i| times the law gain
        for (double f = 10.0; f < 0.5 * fs_; f *= std::exp2(1.0 / 384.0)) peak = std::max(peak, summedAbs(n, q, f));
        peak_[b][j] = peak * law_[b][j];
      }
    }
  }
  double peakGain(std::size_t b, double resonance) const noexcept {
    const double x = std::clamp(resonance, 0.0, 1.0) * static_cast<double>(kLawPoints - 1);
    const auto j = std::min(static_cast<std::size_t>(x), kLawPoints - 2);
    const double t = x - static_cast<double>(j);
    return std::exp((1.0 - t) * std::log(peak_[b][j]) + t * std::log(peak_[b][j + 1]));
  }
  double lawGain(std::size_t b, double resonance) const noexcept {
    const double x = std::clamp(resonance, 0.0, 1.0) * static_cast<double>(kLawPoints - 1);
    const auto j = std::min(static_cast<std::size_t>(x), kLawPoints - 2);
    const double t = x - static_cast<double>(j);
    return std::exp((1.0 - t) * std::log(law_[b][j]) + t * std::log(law_[b][j + 1])); // interpolated in dB
  }
  using Law = std::array<std::array<double, kLawPoints>, 3>;
  Law law_{}, peak_{};
  double warmth_ = 0.0, satLevel_ = 0.0, satInverse_ = 0.0; // Amendment 1
  double fs_ = 48000.0, start_ = 27.5, resonance_ = 0.3, q_ = 1.0, compensation_ = 1.0;
  int bands_ = 48;
  double maxLevel_ = 1.0, fbCap_ = 0.0, fbFrom_ = 0.0, fbTo_ = 0.0, fbNow_ = 0.0, lastY_ = 0.0, guard_ = 1.0, guardKeep_ = 1.0;
  bool tripped_ = false, unbounded_ = false;
  std::array<double, kMaxBands> g_{}, twoR_{}, h_{}, centre_{};
  std::array<bool, kMaxBands> active_{};
  std::array<double, kMaxBands> s1l_{}, s2l_{}, s1r_{}, s2r_{};
  std::array<double, kMaxBands> levelFrom_ = ones(), levelTo_ = ones(), levelNow_ = ones();
  std::uint32_t step_ = kControlTickSamples;
  static constexpr std::array<double, kMaxBands> ones() noexcept {
    std::array<double, kMaxBands> a{};
    for (double& v : a) v = 1.0;
    return a;
  }
};

} // namespace genesis
