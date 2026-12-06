#pragma once

// PolicySnapshot — the bounded instructions the analysis side sends to the audio thread.
//
// Snapshots are immutable values passed through an SpscRing (DJ mixer brief §5). The audio thread
// validates every one (finite, in range, fresh) before use; anything else is ignored and the mixer
// falls back to the performer's manual settings. Later sprints add band targets, Bridge and latent
// offsets here; each new field must be bounded and validated the same way.
//
// Rhythmic bridge experiment (Phase 2): `relationship` is the tempo relationship of the two decks, always
// A-oriented (p = A beats, q = B beats per shared cycle), computed by the worker from the same deck
// periods the snapshot carries. "Not found" (valid = false) is a normal, in-bounds value; a corrupt one
// (non-finite, out of range) makes the whole snapshot invalid. Consumers re-orient it for the outgoing
// deck with rhythm::orient_relationship, so it stays direction-free. Nothing audible uses it yet.
//
// make_policy() is the first adaptive rule: blend the fade law between linear and equal power by how
// correlated A and B are. Correlated material (rho -> 1) adds in amplitude, so a linear law keeps the
// centre level steady; unrelated material (rho -> 0) adds in power, so equal power does.
//   alpha = clamp(1 - max(rho, 0), 0, 1);   gains = lerp(linear, equal_power, alpha)

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "xfade/analysis/correlation.hpp"
#include "xfade/rhythm/relationship.hpp"

namespace xfade::analysis {

// What each deck's listener currently knows about its rhythm and section (Sprint 3).
struct DeckMusic {
    bool tempo_valid = false;
    float bpm = 0.0f;
    double period = 0.0;          // beat length in samples
    std::uint64_t last_beat = 0;  // sample position of the latest beat
    std::uint8_t section = 0;     // features::Section
    bool signal_present = false;
};

struct PolicySnapshot {
    std::uint64_t position = 0;   // sample position of the newest audio the analysis used
    bool valid = false;
    float confidence = 0.0f;      // 0..1
    float curve_blend = 1.0f;     // alpha: 0 = linear law, 1 = equal-power law
    float rho = 0.0f;             // diagnostics
    DeckMusic deck[2]{};          // A, B
    rhythm::Relationship relationship{}; // A-oriented: p = A beats, q = B beats (see above)
};

inline bool snapshot_in_bounds(const PolicySnapshot& s) noexcept {
    if (!(std::isfinite(s.confidence) && std::isfinite(s.curve_blend) && std::isfinite(s.rho) &&
          s.confidence >= 0.0f && s.confidence <= 1.0f && s.curve_blend >= 0.0f && s.curve_blend <= 1.0f))
        return false;
    for (const auto& d : s.deck)
        if (!std::isfinite(d.bpm) || !std::isfinite(d.period) || d.period < 0.0 || d.bpm < 0.0f || d.section > 6)
            return false;
    return rhythm::relationship_in_bounds(s.relationship);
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
