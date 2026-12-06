#pragma once

// SliceResequencer — Bridge generator G1: a new rhythm cut from both tracks.
//
// Pools: the last kBeats beats of each deck (from its CaptureRing), cut at that deck's own beat grid
// into half-beat slices. Grid: steps of half a beat of the *outgoing* deck, anchored to its beats, so
// the new pattern locks to the groove the audience is already hearing.
//
// At each step a slice is chosen: from the incoming deck with probability `morph`, otherwise from the
// outgoing one; which beat, from the pool. The slice's own half (first or second half of its beat)
// matches the step's half, so downbeat material lands on downbeats. Slices are not time-stretched:
// a slice shorter than the step leaves a short gap, a longer one is cut — both with 2 ms fades.
//
// Euclidean pattern (rhythmic bridge Phase 4, T04 only): with set_pattern(E(k, N)), step s sounds only
// if bit s mod N is set; silent steps write nothing. Steps count from the grid origin set by set_grid,
// so the pattern's cycle is anchored there. Slice choice is unchanged. No pattern = the code path above,
// bit-identical.
//
// Euclidean grains (the user's "simple ADR", pattern steps only):
//   Attack   1–50 ms ramp up from the grain start;
//   Decay    0–2000 ms from full down to the body level (0 = off: the grain holds at full);
//   Body     0–1, the level the decay settles at;
//   Release  0–0.9 of the grain's played length, a ramp down to its end (0 = only the 2 ms edge fade).
// The ADR multiplies the 2 ms edge fade (the attack takes the slower of the two ramps), so the defaults
// (1 ms, off, 0.5, 0) leave every sample exactly as plain Phase 4. Grains never overlap (one per step,
// ended by the release / edge fade), so nothing clicks. The shape is latched at each grain's start:
// moving a control mid-grain changes the next grain, never the sounding one.
//
// Neural amount (0–1): how much of each grain comes from what XFADE generates rather than the pooled
// real audio. The engine hands the source deck's generated block (the Sprint 6N continuation, while it
// is generating) to render(); the grain crossfades towards it by the amount (latched per grain, slewed
// over kNeuralSlewMs so availability changes never click). No generated material → the real audio,
// bit-identical; amount 0 → bit-identical. Nothing waits on the worker: only what is already rendered.
//
// Determinism: every choice is a hash of (seed, step index), not a running random state, and the grain
// state advances per sample, so a render is bit-identical whatever the host block size.
//
// Real time: render() reads the rings and allocates nothing; the setters are plain stores.

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "xfade/bridge/capture_ring.hpp"
#include "xfade/rhythm/euclid.hpp"

namespace xfade::bridge {

// The Euclidean grain's shape. Out-of-range values are clamped by set_grain_shape.
struct GrainShape {
    static constexpr float kMinAttackMs = 1.0f, kMaxAttackMs = 50.0f;
    static constexpr float kMaxDecayMs = 2000.0f;
    static constexpr float kMaxRelease = 0.9f;
    float attack_ms = 1.0f;
    float decay_ms = 0.0f;   // 0 = no decay
    float release = 0.0f;    // fraction of the played grain
    float body = 0.5f;       // the decay's target level
};

// The decks' generated audio for this block (null = none), indexed by deck; same frames as render().
struct GeneratedBlock {
    const float* left[2] = {nullptr, nullptr};
    const float* right[2] = {nullptr, nullptr};
};

class SliceResequencer {
public:
    static constexpr int kBeats = 8;
    static constexpr double kFadeMs = 2.0;
    static constexpr double kNeuralSlewMs = 5.0;

    void prepare(double sample_rate) noexcept;

    // Pools: `last_beat` is a beat position of that deck (sample clock), `period` its beat length in
    // samples. Returns false (and keeps that source unavailable) if the slices are not all held.
    bool set_pool(int source, const CaptureRing& ring, std::uint64_t last_beat, double period) noexcept;
    void clear_pool(int source) noexcept { pools_[static_cast<std::size_t>(source)].valid = false; }

    // Grid: a beat position of the outgoing deck and its beat length.
    void set_grid(std::uint64_t beat_position, double period, std::uint64_t seed) noexcept;
    bool ready() const noexcept { return grid_valid_ && (pools_[0].valid || pools_[1].valid); }
    std::uint64_t grid_origin() const noexcept { return grid_origin_; }
    double step_length() const noexcept { return step_; }

    // Euclidean pattern on the grid (an empty pattern clears it).
    void set_pattern(const rhythm::EuclidPattern& pattern) noexcept;
    void clear_pattern() noexcept;
    bool has_pattern() const noexcept { return has_pattern_; }
    const rhythm::EuclidPattern& pattern() const noexcept { return pattern_; }

    // Euclidean grain controls (apply from the next grain). Clamped to GrainShape's ranges; NaN → default.
    void set_grain_shape(const GrainShape& shape) noexcept;
    const GrainShape& grain_shape() const noexcept { return shape_; }
    void set_grain_neural(float amount) noexcept;
    float grain_neural() const noexcept { return neural_; }

    // Mixes the pattern into out for positions [now, now + frames). outgoing = 0 (A) or 1 (B).
    void render(const CaptureRing& a, const CaptureRing& b, std::uint64_t now, float* out_left, float* out_right,
                std::size_t frames, float morph, float gain, int outgoing, const GeneratedBlock& generated = {}) noexcept;

    // The choice for a step, exposed for tests: source (0/1) and beat (0..kBeats-1).
    struct Choice {
        int source;
        int beat;
    };
    Choice choose(std::int64_t step, float morph, int outgoing) const noexcept;

private:
    struct Pool {
        bool valid = false;
        std::uint64_t first_beat = 0; // position of the oldest pooled beat
        double period = 0.0;
    };
    void reset_grain() noexcept;

    double sample_rate_ = 48000.0;
    std::array<Pool, 2> pools_{};
    bool grid_valid_ = false;
    std::uint64_t grid_origin_ = 0;
    double step_ = 0.0; // half the outgoing beat
    std::uint64_t seed_ = 0;
    double fade_ = 96.0;

    rhythm::EuclidPattern pattern_{};
    bool has_pattern_ = false;
    GrainShape shape_{};
    float neural_ = 0.0f;
    // The sounding grain: its step, its latched shape (in samples) and neural amount, and the slewed mix.
    std::int64_t grain_step_ = std::numeric_limits<std::int64_t>::min();
    double grain_attack_ = 48.0, grain_decay_ = 0.0, grain_release_ = 0.0;
    float grain_body_ = 0.5f, grain_neural_ = 0.0f, neural_mix_ = 0.0f;
};

} // namespace xfade::bridge
