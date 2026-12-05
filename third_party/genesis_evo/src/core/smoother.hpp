#pragma once

#include "core/math.hpp"

#include <cmath>

namespace genesis {

// One-pole parameter smoother (dsp-spec section 5). Output is the current value, then it
// advances toward the target. Snaps to the target once within kSnapEpsilon (no denormal tails).
class OnePoleSmoother {
public:
  static constexpr double kSnapEpsilon = 1e-9;

  void prepare(double tauS, double sampleRate) noexcept {
    coefficient_ = tauS > 0.0 ? onePoleCoefficient(tauS, sampleRate) : 1.0;
  }

  void setTarget(double target) noexcept { target_ = target; }

  // Jump straight to a value (initial state, reset).
  void snapTo(double value) noexcept {
    target_ = value;
    value_ = value;
  }

  double next() noexcept {
    const double out = value_;
    if (value_ != target_) {
      value_ += (target_ - value_) * coefficient_;
      if (std::abs(target_ - value_) < kSnapEpsilon) value_ = target_;
    }
    return out;
  }

  bool settled() const noexcept { return value_ == target_; }
  double value() const noexcept { return value_; }
  double target() const noexcept { return target_; }

private:
  double coefficient_ = 1.0;
  double target_ = 0.0;
  double value_ = 0.0;
};

} // namespace genesis
