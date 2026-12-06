#pragma once

// Euclidean rhythms — E(k, n): k pulses spread as evenly as possible over n steps (Bjorklund).
//
// Why: T04 (rhythmic bridge) plays one Euclidean pattern on the outgoing deck's eighth grid whose
// long-term rate is the incoming deck's. Euclidean patterns are the most even way to put k hits on
// n steps, so the bridge sounds like a groove of its own rather than a jittery resample of either track.
//
// Convention (ported from Rhythmic Bridge's rb-rhythm, which matches Tidal / Strudel `euclid`):
// - the recursion repeatedly pairs the shorter list of groups with the longer one;
// - a pattern with k > 0 starts with a pulse: E(3,8) = x..x..x., E(5,8) = x.xx.xx.,
//   E(7,16) = x..x.x.x..x.x.x., E(12,16) = x.xxx.xxx.xxx.xx;
// - rotation r moves the pattern to the RIGHT: out[(i + r) mod n] = base[i] (Strudel's euclidRot).
//   Any int rotation is accepted and reduced mod n.
//
// Storage: step s is bit s of `bits` (step 0 = least significant bit), so n <= 64 fits one word.
//
// Contract: invalid input (n < 1, n > kMaxSteps, k < 0, k > n) returns the empty pattern (n == 0,
// no pulses). Never throws, never allocates.
//
// Real time: every function here is pure, fixed-size and allocation-free.

#include <cstdint>

namespace xfade::rhythm {

inline constexpr int kMaxSteps = 64;

struct EuclidPattern {
    std::uint64_t bits = 0;  // step s sounds when bit s is set
    int k = 0;               // pulses
    int n = 0;               // steps; 0 = empty (no pattern)

    bool empty() const noexcept { return n == 0; }

    // Whether step `step` sounds, the pattern repeating every n steps (negative steps wrap too).
    // Always false for the empty pattern.
    bool pulse_at(long long step) const noexcept {
        if (n <= 0) return false;
        long long s = step % n;
        if (s < 0) s += n;
        return ((bits >> s) & 1u) != 0;
    }
};

// E(k, n) rotated right by `rotation` steps. Empty pattern on invalid input.
EuclidPattern bjorklund(int k, int n, int rotation = 0) noexcept;

} // namespace xfade::rhythm
