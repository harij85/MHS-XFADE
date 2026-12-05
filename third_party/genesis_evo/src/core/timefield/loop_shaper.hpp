#pragma once

#include <array>
#include <cstddef>

// ADR-0019 (Timefield Stage 3n): the nonlinear stage on a band's delayed signal, inside its feedback
// loop. Four curves with threshold 1, each with slope 1 at 0 and |f(u)| <= |u| (so the stage never adds
// loop gain, ADR-0019 section 4), blended continuously by Shape: 0 soft, 1/3 hard, 2/3 asymmetric, 1 fold.
// Level compensated N(x) = f(G x) / G, anti-aliased with first-order ADAA (DAFx-16) at the base rate,
// followed by a DC blocker whose magnitude never exceeds 1. Real time: everything here is noexcept,
// allocation-free and bounded.

#include <algorithm>
#include <cmath>
#include <numbers>

namespace genesis::timefield {

namespace loopcurve {

inline double logCosh(double z) noexcept { // ln cosh z without overflow (as the shared shaper)
  const double a = std::abs(z);
  return a - std::numbers::ln2_v<double> + std::log1p(std::exp(-2.0 * a));
}

// One side of a soft law, a >= 0: linear to k, then k + w tanh((a - k) / w); and its integral from 0.
inline double side(double a, double k, double w) noexcept { return a <= k ? a : k + w * std::tanh((a - k) / w); }
inline double sideIntegral(double a, double k, double w) noexcept {
  if (a <= k) return a * a / 2.0;
  const double u = a - k;
  return k * k / 2.0 + k * u + w * w * logCosh(u / w);
}

// Soft: the shared shaper's curve with c = 1 and the 6.02 dB knee (k = w = 1/2), ADR-0016.
inline double soft(double u) noexcept { return std::copysign(side(std::abs(u), 0.5, 0.5), u); }
inline double softF(double u) noexcept { return sideIntegral(std::abs(u), 0.5, 0.5); }

inline double hard(double u) noexcept { return std::clamp(u, -1.0, 1.0); }
inline double hardF(double u) noexcept {
  const double a = std::abs(u);
  return a <= 1.0 ? u * u / 2.0 : a - 0.5;
}

// Asymmetric: the soft law with k = w = 1/2 above zero and k = w = 1/4 below (even harmonics, DC).
inline double asym(double u) noexcept { return u >= 0.0 ? side(u, 0.5, 0.5) : -side(-u, 0.25, 0.25); }
inline double asymF(double u) noexcept { return u >= 0.0 ? sideIntegral(u, 0.5, 0.5) : sideIntegral(-u, 0.25, 0.25); }

// Fold: the triangle wave of period 4 equal to u on [-1, 1] (reflection at +-1). Its integral is
// periodic (zero mean over a period).
inline double fold(double u) noexcept {
  const double p = u + 1.0 - 4.0 * std::floor((u + 1.0) / 4.0); // [0, 4)
  return p < 2.0 ? p - 1.0 : 3.0 - p;
}
inline double foldF(double u) noexcept {
  const double x = u + 1.0 - 4.0 * std::floor((u + 1.0) / 4.0) - 1.0; // [-1, 3)
  return x < 1.0 ? x * x / 2.0 : 0.5 + 2.0 * (x - 1.0) - (x * x - 1.0) / 2.0;
}

inline double node(int i, double u) noexcept {
  switch (i) {
  case 0: return soft(u);
  case 1: return hard(u);
  case 2: return asym(u);
  default: return fold(u);
  }
}
inline double nodeF(int i, double u) noexcept {
  switch (i) {
  case 0: return softF(u);
  case 1: return hardF(u);
  case 2: return asymF(u);
  default: return foldF(u);
  }
}

} // namespace loopcurve

// The stage's function for one control tick: g(x) = f(G x) / G and its antiderivative
// Gamma(x) = F(G x) / G^2, f the Shape blend of two neighbouring curves.
struct LoopShape {
  double gain = 1.0, invGain = 1.0, invGain2 = 1.0;
  int first = 0;          // curve index (0..3)
  double wFirst = 1.0;    // weight of curve `first`
  double wSecond = 0.0;   // weight of curve first + 1 (0 at a node)

  // driveDb in [0, 36], shape in [0, 1].
  void set(double driveDb, double shape) noexcept {
    gain = std::pow(10.0, driveDb / 20.0);
    invGain = 1.0 / gain;
    invGain2 = invGain * invGain;
    const double s = std::clamp(shape, 0.0, 1.0) * 3.0;
    first = std::min(static_cast<int>(s), 2);
    wSecond = s - first;
    wFirst = 1.0 - wSecond;
    if (wSecond == 1.0) { // exactly the next node: evaluate it alone
      ++first;
      wFirst = 1.0;
      wSecond = 0.0;
    }
  }

  double g(double x) const noexcept {
    const double u = gain * x;
    double f = wFirst * loopcurve::node(first, u);
    if (wSecond != 0.0) f += wSecond * loopcurve::node(first + 1, u);
    return f * invGain;
  }
  double antiderivative(double x) const noexcept {
    const double u = gain * x;
    double F = wFirst * loopcurve::nodeF(first, u);
    if (wSecond != 0.0) F += wSecond * loopcurve::nodeF(first + 1, u);
    return F * invGain2;
  }
};

// Per band and channel: ADAA history and the DC blocker.
class LoopShaperState {
public:
  void reset() noexcept { x1_ = gamma1_ = dcX1_ = dcY1_ = 0.0; }

  // One sample through ADAA then the DC blocker H(z) = a (1 - z^-1) / (1 - R z^-1), a = (1 + R) / 2.
  // retick: the shape changed since the previous call (Gamma(x[n-1]) is re-evaluated with it).
  double process(double x, const LoopShape& shape, bool retick, double dcR) noexcept {
    if (retick) gamma1_ = shape.antiderivative(x1_);
    const double gamma = shape.antiderivative(x);
    const double d = x - x1_;
    const double y = std::abs(d) > 1e-9 ? (gamma - gamma1_) / d : shape.g(0.5 * (x + x1_));
    x1_ = x;
    gamma1_ = gamma;
    const double out = 0.5 * (1.0 + dcR) * (y - dcX1_) + dcR * dcY1_;
    dcX1_ = y;
    dcY1_ = out;
    return out;
  }

private:
  double x1_ = 0.0, gamma1_ = 0.0, dcX1_ = 0.0, dcY1_ = 0.0;
};

// ADR-0051: a polyphase IIR halfband, two allpass branches of first-order sections in z^-2:
// H(z) = (A0(z^2) + z^-1 A1(z^2)) / 2, A(z) = prod (a + z^-1) / (1 + a z^-1); even-indexed coefficients form A0.
// Elliptic coefficients (Valenzuela and Constantinides, IEE Proc. G 1983): N coefficients for transition width
// `tbw` (cycles per high-rate sample either side of 1/4), from k = tan^2((1 - 2 tbw) pi / 4) and the nome q;
// test_timefield_loop.cpp re-derives them from that formula. Far shorter delay than a linear-phase FIR; the
// phase is not linear (group delay rises towards the band edge).
template <std::size_t N>
class IirHalfband {
public:
  explicit constexpr IirHalfband(const std::array<double, N>& a) noexcept : a_(a) {}
  // Up: one low-rate sample in, two high-rate samples out in time order. Down: two in (time order), one out.
  void up(double x, double& y0, double& y1) noexcept {
    y0 = branch(0, x);
    y1 = branch(1, x);
  }
  double down(double x0, double x1) noexcept { return 0.5 * (branch(0, x1) + branch(1, x0)); }
  void reset() noexcept {
    x1_.fill(0.0);
    y1_.fill(0.0);
  }
  // DC group delay of H in high-rate samples: the branches' mean, each section (1 - a) / (1 + a) low-rate samples.
  static constexpr double groupDelayHighRate(const std::array<double, N>& a) noexcept {
    double d0 = 0.0, d1 = 1.0;
    for (std::size_t i = 0; i < N; ++i) (i % 2 == 0 ? d0 : d1) += 2.0 * (1.0 - a[i]) / (1.0 + a[i]);
    return 0.5 * (d0 + d1);
  }

private:
  double branch(std::size_t b, double x) noexcept { // sections b, b + 2, ...: y = a (x - y1) + x1
    for (std::size_t i = b; i < N; i += 2) {
      const double y = a_[i] * (x - y1_[i]) + x1_[i];
      x1_[i] = x;
      y1_[i] = y;
      x = y;
    }
    return x;
  }
  std::array<double, N> a_;
  std::array<double, N> x1_{}, y1_{};
};

// 2x stage: 8 coefficients, tbw 0.04 (pass to 0.21 of the high rate, 20.2 kHz at 48 kHz; stop band -99 dB).
inline constexpr std::array<double, 8> kLoopHalfband2x{0.04063346092419326, 0.1505051290226746, 0.30075705599187408,
                                                       0.46077450496145034, 0.60952431489618808, 0.73850384111885781,
                                                       0.84922381039206596, 0.94974278370500276};
// 4x stage: content is already below 1/8 of its high rate, so tbw 0.125 (stop band from 3/8, -77.6 dB).
inline constexpr std::array<double, 4> kLoopHalfband4x{0.068833225194721293, 0.25221956029506948, 0.50599695798948208,
                                                       0.81339466660703441};

// ADR-0050 (Codex audit F11), ADR-0051 (IIR halfbands): optional stored quality for every band's delayed nonlinear
// signal: first-order ADAA (LoopShaperState) at 1x, 2x or 4x. Changing quality only resets fixed history; the legacy
// quality executes the original expression.
class OversampledLoopShaperState {
public:
  void setQuality(int quality) noexcept {
    const int stages = std::clamp(quality, 0, 2);
    if (stages == stages_) return;
    stages_ = stages;
    reset();
  }
  void reset() noexcept {
    state_.reset();
    up2_.reset();
    down2_.reset();
    up4_.reset();
    down4_.reset();
  }
  // Wet DC group delay in base-rate samples: per stage, up + down filters less the decimator's later-sample phase
  // (one high-rate sample), plus ADAA's half top-rate sample.
  static constexpr double latencyFor(int quality) noexcept {
    if (quality <= 0) return 0.5;
    const double g2 = IirHalfband<8>::groupDelayHighRate(kLoopHalfband2x); // 2x-rate samples
    if (quality == 1) return (2.0 * g2 - 1.0 + 0.5) / 2.0;
    const double g4 = IirHalfband<4>::groupDelayHighRate(kLoopHalfband4x); // 4x-rate samples
    return (2.0 * g2 - 1.0) / 2.0 + (2.0 * g4 - 1.0 + 0.5) / 4.0;
  }
  double process(double x, const LoopShape& shape, bool retick, double dcR) noexcept {
    if (stages_ == 0) return state_.process(x, shape, retick, dcR);
    double a, b;
    up2_.up(x, a, b);
    if (stages_ == 1) {
      const double topDcR = 1.0 - (1.0 - dcR) / 2.0;
      const double ya = state_.process(a, shape, retick, topDcR);
      const double yb = state_.process(b, shape, false, topDcR);
      return down2_.down(ya, yb);
    }
    std::array<double, 4> v{};
    up4_.up(a, v[0], v[1]);
    up4_.up(b, v[2], v[3]);
    const double topDcR = 1.0 - (1.0 - dcR) / 4.0;
    for (std::size_t i = 0; i < 4; ++i) v[i] = state_.process(v[i], shape, retick && i == 0, topDcR);
    return down2_.down(down4_.down(v[0], v[1]), down4_.down(v[2], v[3]));
  }

private:
  LoopShaperState state_;
  IirHalfband<8> up2_{kLoopHalfband2x}, down2_{kLoopHalfband2x};
  IirHalfband<4> up4_{kLoopHalfband4x}, down4_{kLoopHalfband4x};
  int stages_ = 0;
};

} // namespace genesis::timefield
