#pragma once

// Fader curves — how a crossfader position becomes a gain for each track (DJ mixer brief §4).
//
// For position x in [0, 1] (0 = all A, 1 = all B) each curve returns per-track gains (a, b):
//
//   Curve        gA                  gB              Centre gain per input   Use
//   Linear       1 - x               x               -6.02 dB                gentle, dips in the middle
//   EqualPower   cos(pi x / 2)       sin(pi x / 2)   -3.01 dB                smooth blends of unrelated music
//   Dipped       (1 - x)^p           x^p             -5.00 dB                between the two
//   FastCut      min(1, (1-x)/w)     min(1, x/w)     0 dB (w <= 0.5)         scratch / cut style
//
// These are XFADE designs inspired by club mixers, not replicas of any manufacturer's curve.
//
// Guarantees (tested as gate G1): every gain is finite, in [0, 1] and monotonic in x;
// endpoints are exactly (1, 0) at x = 0 and (0, 1) at x = 1; equal power holds to 1e-6.
// Coherent peaks: identical in-phase inputs at the centre sum to +3.01 dB (EqualPower) or
// +6.02 dB (FastCut) — gain staging must leave room for that.
//
// Pure functions: real-time safe.

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::dsp {

enum class FaderCurve { Linear, EqualPower, Dipped, FastCut };

struct GainPair {
    float a;
    float b;
};

// Dipped exponent: (1/2)^p = -5 dB, so p = 5 / (20 log10 2).
inline constexpr float kDippedExponent = 0.830482023721841f;
// Fast-cut width: the fraction of travel over which a channel goes from silent to full.
inline constexpr float kDefaultCutWidth = 0.05f;

// A non-finite position is treated as 0 (all A) so a corrupt value can never produce NaN gains.
// Callers that must keep the *last valid* position (the mixer) should reject non-finite input first.
inline GainPair evaluate_curve(float position, FaderCurve curve, float cut_width = kDefaultCutWidth) noexcept {
    const float x = std::isfinite(position) ? std::clamp(position, 0.0f, 1.0f) : 0.0f;
    // Exact endpoints for every curve, independent of floating-point rounding in the formulas.
    if (x <= 0.0f) return {1.0f, 0.0f};
    if (x >= 1.0f) return {0.0f, 1.0f};

    switch (curve) {
    case FaderCurve::Linear:
        return {1.0f - x, x};
    case FaderCurve::EqualPower: {
        const float theta = x * std::numbers::pi_v<float> * 0.5f;
        return {std::cos(theta), std::sin(theta)};
    }
    case FaderCurve::Dipped:
        return {std::pow(1.0f - x, kDippedExponent), std::pow(x, kDippedExponent)};
    case FaderCurve::FastCut: {
        const float w = std::isfinite(cut_width) ? std::clamp(cut_width, 0.001f, 0.5f) : kDefaultCutWidth;
        return {std::min(1.0f, (1.0f - x) / w), std::min(1.0f, x / w)};
    }
    }
    return {1.0f, 0.0f};
}

} // namespace xfade::dsp
