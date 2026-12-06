#include "xfade/latent/trajectory.hpp"

#include <algorithm>
#include <numbers>

namespace xfade::latent {

namespace {

float smoothstep(float x, float lo, float hi) noexcept {
    const float t = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

float TrajectoryShape::progress(std::size_t component, float p, Trajectory trajectory) const noexcept {
    if (trajectory == Trajectory::Linear || component >= kMaxComponents) return p;
    switch (role_[component]) {
    case Role::BassBody: return smoothstep(p, 0.35f, 0.75f);   // bass and body change over late
    case Role::Brightness: return smoothstep(p, 0.0f, 0.6f);   // brightness leads
    default: return p;
    }
}

void TrajectoryShape::target(const LatentVector& za, const LatentVector& zb, float u, int outgoing,
                             Trajectory trajectory, float excursion, LatentVector& out) const noexcept {
    // Progress p away from the outgoing deck: u for A -> B, 1 - u for B -> A.
    const bool from_b = outgoing == 1;
    const float p = from_b ? 1.0f - u : u;
    const float amount = std::isfinite(excursion) ? std::clamp(excursion, 0.0f, 1.0f) : 0.0f;
    // sin(pi p) is 0 at both ends and symmetric in p <-> 1 - p: the bump never moves the endpoints.
    const float bump = amount > 0.0f ? amount * std::sin(std::numbers::pi_v<float> * std::clamp(p, 0.0f, 1.0f)) : 0.0f;
    for (std::size_t c = 0; c < k_; ++c) {
        const float phi = progress(c, p, trajectory);
        const float z_out = from_b ? zb[c] : za[c], z_in = from_b ? za[c] : zb[c];
        out[c] = (1.0f - phi) * z_out + phi * z_in;
        if (amount > 0.0f) out[c] += bump * direction_[c]; // off: not added at all (bit-identical)
    }
}

} // namespace xfade::latent
