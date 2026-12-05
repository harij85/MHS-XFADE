#pragma once

// StressSession — everything the G2 stress test does inside the audio callback.
//
// It loops a frozen fixture's A and B audio (loaded fully into memory before audio starts), moves the
// fader with the deterministic FaderScript, runs the real MixerCore, and times every callback with
// CallbackTimer. Callbacks during the warm-up period are processed but not timed.
//
// process() is the audio-thread entry point: no allocation, no locks, no I/O.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "benchmark_spec.hpp"
#include "xfade/diagnostics/callback_timer.hpp"
#include "xfade/mixer/mixer_core.hpp"

namespace xfade::live {

struct StressConfig {
    double sample_rate = 48000.0;
    std::size_t max_block = 128;   // largest block the host may deliver
    double warmup_s = 30.0;        // processed but not timed
    bool audible = false;          // false: full processing, but silence is sent to the device
};

class StressSession {
public:
    // Control thread, before audio starts. Throws std::runtime_error if the fixture's audio cannot
    // be loaded or its sample rate differs from config.sample_rate (no resampling in the test).
    void load(const tools::BenchmarkSpec& spec, const StressConfig& config);

    // Audio thread: render `frames` frames of output (de-interleaved stereo).
    void process(float* out_left, float* out_right, std::size_t frames) noexcept;

    // Audio thread: count the host's xrun flags for this callback. Flags raised during warm-up go to
    // a separate counter so start-up noise is reported but does not decide the verdict.
    void note_host_flags(bool input_overflow, bool input_underflow, bool output_overflow,
                         bool output_underflow) noexcept;

    // Any thread (readers).
    const diagnostics::CallbackTimer& timer() const noexcept { return *timer_; }
    std::uint64_t frames_processed() const noexcept { return frames_.load(std::memory_order_relaxed); }
    std::uint64_t input_overflows() const noexcept { return in_over_.load(std::memory_order_relaxed); }
    std::uint64_t input_underflows() const noexcept { return in_under_.load(std::memory_order_relaxed); }
    std::uint64_t output_overflows() const noexcept { return out_over_.load(std::memory_order_relaxed); }
    std::uint64_t output_underflows() const noexcept { return out_under_.load(std::memory_order_relaxed); }
    std::uint64_t warmup_flags() const noexcept { return warmup_flags_.load(std::memory_order_relaxed); }
    std::uint64_t min_callback_frames() const noexcept { return min_frames_.load(std::memory_order_relaxed); }
    std::uint64_t max_callback_frames() const noexcept { return max_frames_.load(std::memory_order_relaxed); }
    std::uint64_t output_samples_over_ceiling() const noexcept { return over_ceiling_.load(std::memory_order_relaxed); }
    std::uint64_t non_finite_output_samples() const noexcept { return non_finite_.load(std::memory_order_relaxed); }

private:
    void render_chunk(float* out_left, float* out_right, std::size_t frames) noexcept;
    static void bump(std::atomic<std::uint64_t>& counter) noexcept {
        counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }

    StressConfig config_;
    std::uint64_t warmup_frames_ = 0;
    float ceiling_linear_ = 1.0f;

    // Fixture audio, de-interleaved, looped.
    std::vector<float> a_left_, a_right_, b_left_, b_right_;
    std::size_t loop_length_ = 0;
    std::size_t loop_position_ = 0;

    // Per-block scratch, allocated in load().
    std::vector<float> block_a_l_, block_a_r_, block_b_l_, block_b_r_;

    mixer::MixerCore mixer_;
    std::unique_ptr<diagnostics::CallbackTimer> timer_ = std::make_unique<diagnostics::CallbackTimer>();
    dsp::FaderCurve applied_curve_ = dsp::FaderCurve::EqualPower;
    mixer::MixerMode applied_mode_ = mixer::MixerMode::Manual;

    // Single writer (audio thread), relaxed: readers may see values a callback stale.
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> in_over_{0}, in_under_{0}, out_over_{0}, out_under_{0}, warmup_flags_{0};
    std::atomic<std::uint64_t> min_frames_{UINT64_MAX}, max_frames_{0};
    std::atomic<std::uint64_t> over_ceiling_{0}, non_finite_{0};
};

} // namespace xfade::live
