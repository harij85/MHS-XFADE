#pragma once

#include "core/sine_poly_bank_coefficients.hpp"
#include "core/sine_poly_coefficients.hpp"

#include <cmath>
#include <cstddef>
#include <numbers>

namespace genesis {

inline constexpr double kTwoPi = 2.0 * std::numbers::pi_v<double>;
inline constexpr double kReferenceHz = 440.0; // A4
inline constexpr int kReferenceKey = 69;      // MIDI A4
inline constexpr double kMinStageTimeS = 0.001; // T_min (dsp-spec section 2)
inline constexpr double kLn1000 = 6.907755278982137; // ln(1000): -60 dB at nominal time

// sin(2 pi phase) for phase in [0, 1) (dsp-spec section 1, ADR-0004). The range reduction is exact:
// phase - 1 for phase >= 1/2, and 1/2 - |x| for |x| > 1/4, are differences of doubles within a
// factor of two (Sterbenz). Then x * P(x^2) on |x| <= 1/4: max |error| vs sin is 4.1e-14.
// Plain + and *, so the result is identical wherever IEEE double is (no libm dependence).
inline double sinTwoPi(double phase) noexcept {
  using sinepoly::kCoefficients;
  double x = phase >= 0.5 ? phase - 1.0 : phase; // [-1/2, 1/2)
  x = x > 0.25 ? 0.5 - x : x;                     // sin(pi - t) = sin(t)
  x = x < -0.25 ? -0.5 - x : x;
  const double x2 = x * x;
  double p = kCoefficients[6];
  for (int k = 5; k >= 0; --k) p = p * x2 + kCoefficients[static_cast<std::size_t>(k)];
  return x * p;
}

// ADR-0024: the partial bank's sine (spectral lanes and their display only). Same reduction as
// sinTwoPi, with the shorter near-minimax P of sine_poly_bank_coefficients.hpp. Ground Zero, the
// LFOs, motion and the sub keep sinTwoPi, so the Phase 0 path is untouched.
inline double sinTwoPiBank(double phase) noexcept {
  using sinepolybank::kCoefficients;
  constexpr int kLast = static_cast<int>(kCoefficients.size()) - 1;
  double x = phase >= 0.5 ? phase - 1.0 : phase;
  x = x > 0.25 ? 0.5 - x : x;
  x = x < -0.25 ? -0.5 - x : x;
  const double x2 = x * x;
  double p = kCoefficients[kLast];
  for (int k = kLast - 1; k >= 0; --k) p = p * x2 + kCoefficients[static_cast<std::size_t>(k)];
  return x * p;
}

// dsp-spec section 1: f = 440 * 2^((key - 69 + offsetSt) / 12)
// ADR-0022: referenceHz (A4) is 440 by default, the Phase 0 expression exactly.
inline double keyToHz(int key, double offsetSt, double referenceHz = kReferenceHz) noexcept {
  return referenceHz * std::exp2((static_cast<double>(key - kReferenceKey) + offsetSt) / 12.0);
}

inline double dbToGain(double db) noexcept { return std::pow(10.0, db / 20.0); }

// k(tau) = 1 - exp(-1 / (tau * fs)), via expm1 for precision at long time constants.
inline double onePoleCoefficient(double tauS, double sampleRate) noexcept {
  return -std::expm1(-1.0 / (tauS * sampleRate));
}

// dsp-spec section 3: g_vel = (1 - s) + s * (v / 127)^2, v in 1..127.
inline double velocityGain(int velocity, double sensitivity) noexcept {
  const double v = static_cast<double>(velocity < 1 ? 1 : (velocity > 127 ? 127 : velocity)) / 127.0;
  return (1.0 - sensitivity) + sensitivity * v * v;
}

} // namespace genesis
