#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::dsp {

struct CrossfadeGains {
    float a;
    float b;
};

// Equal-power law: a² + b² = 1 for position in [0, 1]; 0 = all A, 1 = all B.
// Note: equal power does not guarantee headroom for correlated signals (peak can rise ~3 dB).
// A non-finite position is treated as 0 so a corrupt control value can never produce NaN gains.
inline CrossfadeGains equal_power_gains(float position) noexcept {
    const float p = std::isfinite(position) ? std::clamp(position, 0.0f, 1.0f) : 0.0f;
    const float theta = p * std::numbers::pi_v<float> * 0.5f;
    if (p <= 0.0f) return {1.0f, 0.0f};
    if (p >= 1.0f) return {0.0f, 1.0f};
    return {std::cos(theta), std::sin(theta)};
}

} // namespace xfade::dsp
