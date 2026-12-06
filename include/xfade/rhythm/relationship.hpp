#pragma once

// Tempo relationship — the shared cycle of two beat grids, and what T04 (rhythmic bridge) builds on it.
//
// Why: two tracks with very different tempos still line up exactly every so often. 120 and 170 BPM
// meet every 6 s (12 beats of one = 17 beats of the other). Within that cycle a Euclidean pattern on
// the outgoing grid can carry the incoming track's density, so the bridge belongs to both grooves.
// Ported from Rhythmic Bridge (docs/MATHS.md §2 phrase durations, docs/SINGLE_BRIDGE.md); the
// XFADE-specific choices (outgoing eighth grid, divider, limits) follow the experiment plan §4.
//
// Direction: everything is measured from the OUTGOING deck (To) towards the incoming one (Ti), as the
// rest of XFADE. Swapping the arguments gives the mirrored relationship (p and q swap).
//
// Units: beat periods To, Ti are in samples (as DeckMusic::period); `sample_rate` turns the cycle and
// drift into seconds. next_coincidence and related_echo_period work in any consistent unit.
//
// Contract: all functions are pure, never throw and never allocate. Invalid input (zero, negative,
// NaN or infinite periods or rate, nonsensical limits) gives an invalid Relationship, the empty
// pattern, the T01 fallback or 0 — never a crash and never a pattern longer than kMaxSteps.
//
// Real time: every function here is real-time safe (bounded loops, no allocation). They are meant
// for the analysis worker, though.

#include "xfade/rhythm/euclid.hpp"

namespace xfade::rhythm {

inline constexpr double kDefaultDriftFraction = 0.001;
inline constexpr double kDefaultHoldFactor = 3.0;

struct RelationshipLimits {
    int max_p = 24;                // outgoing beats per cycle
    int max_q = 24;                // incoming beats per cycle
    double max_cycle_s = 8.0;      // longest shared cycle worth waiting for
    // Drift |p·To − q·Ti| allowed per cycle: max(max_drift_s, max_drift_fraction · cycle).
    // Why proportional: the tempo tracker quantises its period (0.02 hop ≈ 0.2 ms a beat at 48 kHz),
    // and that error accumulates beat by beat, so a long cycle of correctly related tempos measures more
    // drift than a short one. 0.1 % of a 6 s cycle is 6 ms. (User-approved, rhythmic bridge Phase 3.)
    double max_drift_s = 0.005;
    double max_drift_fraction = kDefaultDriftFraction;
    // track_relationship keeps a pair it already has while its drift stays within hold_factor x the
    // allowance: live tempo estimates wobble by one to three period steps (0.1–0.3 BPM), which moves a
    // 6 s cycle's drift by up to ~16 ms (measured 15.6 ms = 2.6x the allowance on the T03 fixture), so
    // without hysteresis the pair flickers in and out (valid 41 % of the time, 85 changes in 52 s with
    // tempo v2) and T04's availability at the moment a transition starts was a coin toss. A real tempo
    // change beyond 3x (0.3 % of a 6 s cycle) releases the pair.
    double hold_factor = kDefaultHoldFactor;
    int outgoing_subdivision = 2;  // s_o: the pattern's grid, eighths of the outgoing beat
    int incoming_subdivision = 2;  // s_i: the density carried, eighths of the incoming beat
    int grid_offset = 0;           // N = n0 + grid_offset (0 keeps every step on the outgoing grid)
};

struct Relationship {
    bool valid = false;
    int p = 0;           // outgoing beats per cycle
    int q = 0;           // incoming beats per cycle
    double cycle = 0.0;  // seconds, p·To
    double drift = 0.0;  // seconds, |p·To − q·Ti|
};

// The smallest p (1..max_p), with q the nearest whole number of incoming beats (1..max_q), such that
// cycle = p·To <= max_cycle_s and drift <= max(max_drift_s, max_drift_fraction · cycle). Smallest p also
// means p:q is in lowest terms.
// None found → invalid (T04 unavailable; the caller falls back to T03).
Relationship find_relationship(double To, double Ti, double sample_rate,
                               const RelationshipLimits& limits = {}) noexcept;

// Whether a Relationship may cross a thread boundary (PolicySnapshot). "Not found" (valid = false,
// all zero) is in bounds; anything non-finite, negative or out of range is corrupt, as is a valid
// relationship with p or q < 1, a non-positive cycle, a cycle over kMaxRelationshipCycleS or drift > cycle.
// Bounds are generous on purpose (not the search limits): the worker may later search wider.
inline constexpr int kMaxRelationshipBeats = 64;
inline constexpr double kMaxRelationshipCycleS = 60.0;
bool relationship_in_bounds(const Relationship& rel) noexcept;

// Direction-free use: the analysis worker computes ONE relationship with A as the first deck
// (p = A beats, q = B beats). This re-expresses it from the outgoing deck's side, so A → B and B → A
// use the same pair, mirrored. outgoing = 0: p:q as is; outgoing = 1: q:p. The cycle is recomputed
// from the outgoing deck's period (p'·To); the drift |p'·To − q'·Ti| is the same either way.
// Not found, out of bounds, outgoing not 0/1, or a non-positive / non-finite period or rate → not found.
Relationship orient_relationship(const Relationship& a_to_b, int outgoing, double period_a, double period_b,
                                 double sample_rate) noexcept;

// The relationship over time, with hysteresis (for the analysis worker, once per tempo update):
// if `previous` is valid and its p:q still fits the current periods within hold_factor x the drift
// allowance (cycle within max_cycle_s), that pair is kept, re-measured (cycle, drift); otherwise a
// fresh find_relationship. Invalid periods or limits → not found (the hold is released).
// Deterministic: the same sequence of inputs gives the same sequence of results.
Relationship track_relationship(const Relationship& previous, double To, double Ti, double sample_rate,
                                const RelationshipLimits& limits = {}) noexcept;

// The bridge pattern E(k, N), rotation 0, on the outgoing grid:
//   n0 = p·s_o steps per cycle (one step = To / s_o, the slice re-sequencer's half-beat slice);
//   k  = q·s_i / d, with d the smallest of {1, 2, 4} giving a whole k <= n0, so the pulses are a subset
//        of the outgoing grid and the average rate is the incoming subdivision ÷ d;
//   N  = n0 + grid_offset.
// Empty pattern when the relationship is invalid, no divider fits, N < max(k, 1) or N > kMaxSteps.
EuclidPattern bridge_pattern(const Relationship& rel, const RelationshipLimits& limits = {}) noexcept;

// The divider d that bridge_pattern used (1, 2 or 4), 0 when it gives the empty pattern.
int bridge_divider(const Relationship& rel, const RelationshipLimits& limits = {}) noexcept;

struct Coincidence {
    double position = 0.0;  // where to act (an outgoing beat, or `now` if To is invalid)
    bool found = false;     // true: an incoming beat lies within tolerance; false: the T01 fallback
};

// The first outgoing beat at or after `now` that has an incoming beat within `tolerance`, searching up
// to `now + horizon` (the plan: two cycles ahead, i.e. horizon = 2·cycle in the same unit). Musical
// reason: swapping the bass where both grids hit together keeps the low end on both tracks' time.
// None found → the first outgoing beat at or after `now` (T01's rule) with found = false.
// Invalid Ti / tolerance / horizon → that fallback; invalid To → {now, false}.
// The search visits at most kMaxCoincidenceBeats outgoing beats.
inline constexpr int kMaxCoincidenceBeats = 512;
Coincidence next_coincidence(double o_last_beat, double To, double i_last_beat, double Ti, double now,
                             double tolerance, double horizon) noexcept;

// T03 refinement: the echo period the dub glide aims for. Of Ti × {1/4, 1/3, 1/2, 2/3, 3/4, 1, 3/2, 2},
// the one closest to To (absolute difference; ties keep the earlier, shorter ratio). The glide is then
// small and the echoes stay near both grids: 120 → 170 glides 500 ms → 529 ms (3/2 × 353 ms).
// Returns 0 on invalid input (the caller keeps its existing path).
double related_echo_period(double To, double Ti) noexcept;

} // namespace xfade::rhythm
