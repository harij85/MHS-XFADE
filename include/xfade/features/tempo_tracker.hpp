#pragma once

// TempoTracker — tempo, beat phase and confidence from the onset-strength envelope (one value per hop).
//
// Every update (about 6 per second) it looks at the last ~6 s of onset strength:
//   1. Autocorrelation over 70–180 BPM gives the coarse beat period. Among near-equal peaks the shortest
//      period (fastest tempo) wins, so 174 BPM is not reported as 87.
//   2. A comb search refines period and phase together to a fraction of a hop: it scores candidate
//      beat grids by the onset strength they land on (linear interpolation between hops).
//   3. Confidence = normalised autocorrelation at the period (about 0.9 for a click track, near 0 for
//      noise). Below kMinConfidence the estimate is reported as unreliable.
// Tempo is never forced: low confidence tells the transition logic not to beatmatch.
//
// Analysis worker only. Fixed-size buffers, no allocation.

#include <array>
#include <cstddef>
#include <cstdint>

namespace xfade::features {

struct TempoEstimate {
    bool valid = false;            // confidence >= kMinConfidence
    double bpm = 0.0;
    double confidence = 0.0;       // 0..1
    std::uint64_t last_beat = 0;   // sample position of the most recent beat
    double period_samples = 0.0;
};

class TempoTracker {
public:
    static constexpr double kMinBpm = 70.0;
    static constexpr double kMaxBpm = 180.0;
    static constexpr double kHistoryS = 6.0;
    static constexpr double kMinConfidence = 0.3;
    static constexpr std::size_t kUpdateEveryHops = 16;
    static constexpr std::size_t kMaxHistory = 1024; // hops; 6 s at 48 kHz / 512 = 563

    // hop_samples: spacing of onset values. latency_samples: how far the onset envelope lags the
    // audio (the extractor stamps onsets at its window centre).
    void prepare(double sample_rate, std::size_t hop_samples);
    void reset() noexcept;

    // Add the onset strength for the hop whose window ends at `position`. Returns true when the
    // estimate was updated on this call.
    bool add(float onset_strength, std::uint64_t position, std::uint64_t centre_offset) noexcept;
    const TempoEstimate& estimate() const noexcept { return estimate_; }

private:
    void update(std::uint64_t newest_position) noexcept;
    double envelope_at(double hops_back) const noexcept; // 0 = newest, fractional allowed

    double sample_rate_ = 48000.0;
    double hop_ = 512.0;
    double hops_per_second_ = 93.75;
    std::size_t history_len_ = 563;
    std::array<float, kMaxHistory> env_{};
    std::size_t head_ = 0;   // next write index
    std::size_t count_ = 0;
    std::size_t since_update_ = 0;
    std::uint64_t centre_offset_ = 0;
    TempoEstimate estimate_;
};

} // namespace xfade::features
