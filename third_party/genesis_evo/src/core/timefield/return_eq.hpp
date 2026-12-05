#pragma once

// ADR-0048 (option A, owner 2026-11-18): the return EQ. One 2-pole parametric section (bell, low shelf, high shelf) as a
// linear trapezoidal state-variable filter (Simper / Zavalishin TPT): the same transfer function as the RBJ cookbook
// sections (the bilinear transform of the same prewarped analog prototype), but with no coefficient sensitivity at low
// frequencies and stable under per-sample parameter changes, so a modulated EQ does not glitch.
//
//   g = tan(pi f0 / fs) (low shelf: / sqrt A, high shelf: x sqrt A), k = 1 / Q (bell: 1 / (Q A)), A = 10^(dB / 40).
//   v3 = x - s2; v1 = a1 s1 + a2 v3; v2 = s2 + a2 s1 + a3 v3; s1 = 2 v1 - s1; s2 = 2 v2 - s2;
//   a1 = 1 / (1 + g (g + k)), a2 = g a1, a3 = g a2.
//   bell:       y = x + k (A^2 - 1) v1
//   low shelf:  y = x + k (A - 1) v1 + (A^2 - 1) v2
//   high shelf: y = A^2 x + k (1 - A) A v1 + (1 - A^2) v2
//
// Phase ("aligned at the poles", owner): every type has phase 0 at DC (low material never moves); the bell also has phase
// 0 at its centre and at Nyquist. Gain 0 dB is an exact bypass (no arithmetic). Linear: no saturation anywhere.
// Real time: noexcept, no allocation; state in double.

#include <algorithm>
#include <cmath>
#include <numbers>

namespace genesis::timefield {

class ReturnEq {
public:
  enum class Type { Bell = 0, LowShelf = 1, HighShelf = 2 };

  void prepare(double sampleRate) noexcept {
    fs_ = sampleRate;
    reset();
    update();
  }
  void reset() noexcept { s1_ = s2_ = 0.0; }
  // Per sample or per control tick; the filter stays continuous through any change (TPT state).
  void set(Type type, double hz, double db, double q) noexcept {
    type_ = type;
    hz_ = std::clamp(hz, 20.0, std::min(20000.0, 0.49 * fs_));
    db_ = std::clamp(db, -18.0, 18.0);
    q_ = std::clamp(q, 0.3, 10.0);
    update();
  }
  bool bypassed() const noexcept { return db_ == 0.0; }

  double process(double x) noexcept {
    if (db_ == 0.0) {
      // Bypassed: keep the state as a running copy so switching in later starts from a settled filter.
      track(x);
      return x;
    }
    const double v3 = x - s2_;
    const double v1 = a1_ * s1_ + a2_ * v3;
    const double v2 = s2_ + a2_ * s1_ + a3_ * v3;
    s1_ = 2.0 * v1 - s1_;
    s2_ = 2.0 * v2 - s2_;
    return m0_ * x + m1_ * v1 + m2_ * v2;
  }

private:
  void track(double x) noexcept {
    const double v3 = x - s2_;
    const double v1 = a1_ * s1_ + a2_ * v3;
    const double v2 = s2_ + a2_ * s1_ + a3_ * v3;
    s1_ = 2.0 * v1 - s1_;
    s2_ = 2.0 * v2 - s2_;
  }
  void update() noexcept {
    const double a = std::pow(10.0, db_ / 40.0);
    double g = std::tan(std::numbers::pi * hz_ / fs_);
    double k = 1.0 / q_;
    switch (type_) {
      case Type::Bell:
        k = 1.0 / (q_ * a);
        m0_ = 1.0, m1_ = k * (a * a - 1.0), m2_ = 0.0;
        break;
      case Type::LowShelf:
        g /= std::sqrt(a);
        m0_ = 1.0, m1_ = k * (a - 1.0), m2_ = a * a - 1.0;
        break;
      case Type::HighShelf:
        g *= std::sqrt(a);
        m0_ = a * a, m1_ = k * (1.0 - a) * a, m2_ = 1.0 - a * a;
        break;
    }
    a1_ = 1.0 / (1.0 + g * (g + k));
    a2_ = g * a1_;
    a3_ = g * a2_;
  }

  double fs_ = 48000.0, hz_ = 1000.0, db_ = 0.0, q_ = 0.707;
  Type type_ = Type::Bell;
  double a1_ = 0.0, a2_ = 0.0, a3_ = 0.0, m0_ = 1.0, m1_ = 0.0, m2_ = 0.0;
  double s1_ = 0.0, s2_ = 0.0;
};

// A return EQ whose type can change while sound plays (ADR-0048): on a type change the old section (same state, old type)
// and the new one run side by side for 10 ms and the output crossfades linearly; frequency, gain and Q stay continuous.
// bypassed(): settled at 0 dB, so the caller skips it (no arithmetic, bit-identical).
class ReturnEqFader {
public:
  void prepare(double sampleRate) noexcept {
    for (auto& e : eq_) e.prepare(sampleRate);
    step_ = 1.0 / (0.010 * sampleRate);
    fade_ = 1.0;
  }
  void reset() noexcept {
    for (auto& e : eq_) e.reset();
    fade_ = 1.0;
  }
  void set(ReturnEq::Type type, double hz, double db, double q) noexcept {
    if (fade_ < 1.0) { // fading: both sections follow the controls; a type change waits for the fade to end
      eq_[1 - cur_].set(old_, hz, db, q);
      eq_[cur_].set(type_, hz, db, q);
      return;
    }
    if (type != type_ && !eq_[cur_].bypassed()) { // audible: crossfade from the old type, both from the current state
      eq_[1 - cur_] = eq_[cur_];
      cur_ = 1 - cur_;
      old_ = type_;
      fade_ = 0.0;
      eq_[1 - cur_].set(old_, hz, db, q);
    }
    type_ = type;
    eq_[cur_].set(type, hz, db, q);
  }
  bool bypassed() const noexcept { return fade_ >= 1.0 && eq_[cur_].bypassed(); }
  double process(double x) noexcept {
    if (fade_ >= 1.0) return eq_[cur_].process(x);
    const double a = eq_[1 - cur_].process(x), b = eq_[cur_].process(x);
    fade_ = std::min(1.0, fade_ + step_);
    return a + fade_ * (b - a);
  }

private:
  ReturnEq eq_[2];
  int cur_ = 0;
  double fade_ = 1.0, step_ = 1.0 / 480.0;
  ReturnEq::Type type_ = ReturnEq::Type::Bell, old_ = ReturnEq::Type::Bell;
};

} // namespace genesis::timefield
