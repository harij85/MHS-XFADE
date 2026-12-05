#pragma once

// Stereo-linked look-ahead true-peak limiter: the XFADE output protector.
//
// The gain computer is the true-peak limiter path of Genesis-Evo's OutputStage::limit()
// (github.com/harij85/Genesis-Evo @ cec62aa): per-sample required gain from the true-peak detector,
// sliding minimum over the look-ahead window, A-tap box average, 50 ms release, and a final clamp to
// the sample's own requirement, so no output true peak exceeds the ceiling. Only the limiter is ported:
// Genesis's clip modes, mode-switch fades and latency padding are not part of XFADE.
//
// Differences from Genesis: standalone (no parameter registry), always runs both channels (no
// linked-mono fast path), and non-finite input samples are replaced by 0 before detection.
//
// Latency is lookahead = max(ceil(1.5 ms * fs), 16) samples. prepare() is control-thread and
// allocation-free (fixed arrays sized for 384 kHz); process()/processBlock() are real-time safe.

#include <array>
#include <cstddef>
#include <cstdint>

#include "xfade/dsp/true_peak.hpp"

namespace xfade::dsp {

class TruePeakLimiter {
public:
    static constexpr int kTaps = TruePeakDetector::kTaps;
    static constexpr int kDetectorDelay = TruePeakDetector::kDelay;
    static constexpr double kLookaheadS = 0.0015;
    static constexpr double kReleaseS = 0.050;
    static constexpr double kCeilingSmoothingS = 0.020;
    static constexpr double kDefaultCeilingDb = -1.0; // dBTP
    static constexpr double kMaxSampleRate = 384000.0;
    static constexpr std::size_t kMaxLookahead = 576; // ceil(0.0015 * 384000)
    static constexpr std::size_t kChannels = 2;

    void prepare(double sample_rate) noexcept;
    void reset() noexcept;

    // snap = jump immediately (initialisation); otherwise the ceiling glides with a 20 ms one-pole.
    void set_ceiling_db(double db, bool snap) noexcept;
    double ceiling_db() const noexcept;

    void process(float in_left, float in_right, float& out_left, float& out_right) noexcept;
    // In-place safe (out may alias in).
    void process_block(const float* in_left, const float* in_right, float* out_left, float* out_right,
                       std::size_t frames) noexcept;

    std::uint32_t latency_samples() const noexcept { return lookahead_; }
    static std::uint32_t latency_for(double sample_rate) noexcept;
    double current_gain() const noexcept { return gain_; }
    // Lowest gain applied since the last call (gain reduction metering); resets to 1.
    double take_min_gain() noexcept;

    // Exposed for tests: detector value for [m, m+1) given x[m-15 .. m+16].
    double detect_interval(const double* window32) const noexcept { return detector_.detectInterval(window32); }
    double peak_bound() const noexcept { return detector_.peakBound(); }

private:
    static constexpr std::size_t kRing = kMaxLookahead + 1;

    double next_ceiling() noexcept;

    TruePeakDetector detector_;
    std::array<std::array<double, kTaps>, kChannels> history_{}; // detector input ring
    std::array<std::array<double, kRing>, kChannels> delay_{};   // audio delay ring
    std::array<double, kRing> required_{};                        // g_req history ring
    std::array<double, kRing> box_ring_{};                        // min-hold values
    std::array<double, kRing> min_values_{};                      // monotonic deque
    std::array<std::uint64_t, kRing> min_times_{};

    double sample_rate_ = 48000.0;
    double release_coefficient_ = 0.0;
    double ceiling_coefficient_ = 1.0;
    double ceiling_ = 0.0;        // linear, current
    double ceiling_target_ = 0.0; // linear
    double box_sum_ = 0.0;
    double gain_ = 1.0;
    double min_gain_ = 1.0;
    std::uint64_t time_ = 0;
    std::size_t min_head_ = 0;
    std::size_t min_count_ = 0;
    std::uint32_t lookahead_ = 0; // L
    std::uint32_t window_ = 1;    // A = L - d + 1
};

} // namespace xfade::dsp
