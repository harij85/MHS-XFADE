#pragma once

// StressSession — everything the G2 stress test does inside the audio callback.
//
// It loops a frozen fixture's A and B audio (loaded fully into memory before audio starts), moves the
// fader with the deterministic FaderScript, runs the real MixerCore, and times every callback with
// CallbackTimer. Callbacks during the warm-up period are processed but not timed.
// With analysis on (the default from Sprint 2), each callback also pushes A and B into the IngestPort,
// an AnalysisWorker runs both listeners and the correlation policy on its own thread, and the callback
// drains the policy queue into the mixer's adaptive mode — the full live data path under load.
//
// process() is the audio-thread entry point: no allocation, no locks, no I/O.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "benchmark_spec.hpp"
#include "xfade/analysis/analyzer.hpp"
#include "xfade/diagnostics/callback_timer.hpp"
#include "xfade/ingest/ingest_port.hpp"
#include "xfade/mixer/mixer_core.hpp"

namespace xfade::live {

struct StressConfig {
    double sample_rate = 48000.0;
    std::size_t max_block = 128;   // largest block the host may deliver
    double warmup_s = 30.0;        // processed but not timed
    bool audible = false;          // false: full processing, but silence is sent to the device
    bool analysis = true;          // run ingest + listeners + adaptive policy alongside the mixer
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

    // Control thread: start/stop the analysis worker around the audio stream.
    void start_analysis();
    void stop_analysis();
    bool analysis_enabled() const noexcept { return config_.analysis; }
    const ingest::IngestPort& ingest() const noexcept { return *port_; }
    const analysis::Analyzer& analyzer() const noexcept { return *analyzer_; }
    double analysis_busy_fraction() const noexcept { return worker_ ? worker_->busy_fraction() : 0.0; }
    // Timed callbacks spent in each adaptive state (Manual / Adaptive / Fallback).
    std::uint64_t adaptive_callbacks(int state) const noexcept { return adaptive_counts_[state].load(std::memory_order_relaxed); }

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
    std::unique_ptr<ingest::IngestPort> port_ = std::make_unique<ingest::IngestPort>();
    std::unique_ptr<analysis::PolicyQueue> policy_ = std::make_unique<analysis::PolicyQueue>();
    std::unique_ptr<analysis::Analyzer> analyzer_ = std::make_unique<analysis::Analyzer>();
    std::unique_ptr<analysis::AnalysisWorker> worker_;
    std::array<std::atomic<std::uint64_t>, 3> adaptive_counts_{};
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
