#pragma once

// PolicySnapshot — the bounded instructions the analysis side sends to the audio thread.
//
// Snapshots are immutable values passed through an SpscRing (DJ mixer brief §5). The audio thread
// validates every one (finite, in range, fresh) before use; anything else is ignored and the mixer
// falls back to the performer's manual settings. Later sprints add band targets, Bridge and latent
// offsets here; each new field must be bounded and validated the same way.
//
// make_policy() is the first adaptive rule: blend the fade law between linear and equal power by how
// correlated A and B are. Correlated material (rho -> 1) adds in amplitude, so a linear law keeps the
// centre level steady; unrelated material (rho -> 0) adds in power, so equal power does.
//   alpha = clamp(1 - max(rho, 0), 0, 1);   gains = lerp(linear, equal_power, alpha)

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "xfade/analysis/correlation.hpp"

namespace xfade::analysis {

struct PolicySnapshot {
    std::uint64_t position = 0;   // sample position of the newest audio the analysis used
    bool valid = false;
    float confidence = 0.0f;      // 0..1
    float curve_blend = 1.0f;     // alpha: 0 = linear law, 1 = equal-power law
    float rho = 0.0f;             // diagnostics
};

inline bool snapshot_in_bounds(const PolicySnapshot& s) noexcept {
    return std::isfinite(s.confidence) && std::isfinite(s.curve_blend) && std::isfinite(s.rho) &&
           s.confidence >= 0.0f && s.confidence <= 1.0f && s.curve_blend >= 0.0f && s.curve_blend <= 1.0f;
}

inline PolicySnapshot make_policy(const CorrelationState& corr, std::uint64_t position) noexcept {
    PolicySnapshot p;
    p.position = position;
    p.valid = corr.valid;
    p.rho = static_cast<float>(corr.rho);
    p.curve_blend = static_cast<float>(std::clamp(1.0 - std::max(corr.rho, 0.0), 0.0, 1.0));
    p.confidence = corr.valid ? 1.0f : 0.0f;
    return p;
}

} // namespace xfade::analysis
