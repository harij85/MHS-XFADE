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
// Determinism: every choice is a hash of (seed, step index), not a running random state, so a render
// is bit-identical whatever the host block size, and a frozen benchmark records just the seed.
//
// Real time: render() reads the rings and allocates nothing.

#include <array>
#include <cstddef>
#include <cstdint>

#include "xfade/bridge/capture_ring.hpp"

namespace xfade::bridge {

class SliceResequencer {
public:
    static constexpr int kBeats = 8;
    static constexpr double kFadeMs = 2.0;

    void prepare(double sample_rate) noexcept;

    // Pools: `last_beat` is a beat position of that deck (sample clock), `period` its beat length in
    // samples. Returns false (and keeps that source unavailable) if the slices are not all held.
    bool set_pool(int source, const CaptureRing& ring, std::uint64_t last_beat, double period) noexcept;
    void clear_pool(int source) noexcept { pools_[static_cast<std::size_t>(source)].valid = false; }

    // Grid: a beat position of the outgoing deck and its beat length.
    void set_grid(std::uint64_t beat_position, double period, std::uint64_t seed) noexcept;
    bool ready() const noexcept { return grid_valid_ && (pools_[0].valid || pools_[1].valid); }

    // Mixes the pattern into out for positions [now, now + frames). outgoing = 0 (A) or 1 (B).
    void render(const CaptureRing& a, const CaptureRing& b, std::uint64_t now, float* out_left, float* out_right,
                std::size_t frames, float morph, float gain, int outgoing) noexcept;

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

    double sample_rate_ = 48000.0;
    std::array<Pool, 2> pools_{};
    bool grid_valid_ = false;
    std::uint64_t grid_origin_ = 0;
    double step_ = 0.0; // half the outgoing beat
    std::uint64_t seed_ = 0;
    double fade_ = 96.0;
};

} // namespace xfade::bridge
