#pragma once

// XfadeEngine — the whole instrument for one audio callback: what a host (xfade_live, xfade_render,
// later the xfade~ Max external) drives.
//
//   A, B in ─┬─► ingest (to the listeners)            ─► analysis (worker, or inline offline)
//            └─► capture rings (Bridge material)                     │ snapshots
//   transition controller (fader + music) ─► band trims, Bridge amount, generator choice
//   generators (slice re-sequencer / groove–timbre) ─► Bridge buffer
//   MixerCore: trim ─► spectral trims ─► fader ─► + Bridge ─► true-peak limiter ─► out
//
// Layering (core principle): with strategy None the engine is exactly MixerCore (bit-identical);
// abort drops to the conventional crossfade immediately; every generated element is bounded and
// killable; the fader is always the performer's.
//
// Threading: prepare() on the control thread. process() and the set_*() controls on the audio
// thread. In Live mode the analysis runs on its own worker thread (start_analysis()); in Offline mode
// process() runs the analysis inline after pushing each block, so renders are deterministic.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "xfade/analysis/analyzer.hpp"
#include "xfade/bridge/capture_ring.hpp"
#include "xfade/bridge/groove_timbre.hpp"
#include "xfade/bridge/slice_resequencer.hpp"
#include "xfade/ingest/ingest_port.hpp"
#include "xfade/mixer/mixer_core.hpp"
#include "xfade/transition/transition_controller.hpp"

namespace xfade::engine {

enum class AnalysisMode { Offline, Live };

struct EngineDiagnostics {
    transition::State state = transition::State::Idle;
    transition::Strategy strategy = transition::Strategy::None;
    transition::Generator generator = transition::Generator::None;
    float bridge_amount = 0.0f;
    bool bass_swapped = false;
    std::uint64_t ingest_drops = 0;
};

class XfadeEngine {
public:
    static constexpr std::size_t kMaxBlock = 4096;

    // seed: makes generated material reproducible (recorded with every benchmark render).
    void prepare(double sample_rate, AnalysisMode mode, std::uint64_t seed = 1);
    void start_analysis();  // Live mode only
    void stop_analysis();

    // --- performer controls (audio thread) ---
    void set_fader_position(float u) noexcept { fader_ = u; mixer_.set_fader_position(u); }
    void set_curve(dsp::FaderCurve curve) noexcept { mixer_.set_curve(curve); }
    void set_strategy(transition::Strategy s) noexcept { controller_.set_strategy(s); strategy_ = s; }
    void set_adaptive(bool on) noexcept { mixer_.set_adaptive(on); }
    void kill_bridge() noexcept { mixer_.kill_bridge(); }
    void abort() noexcept;
    void set_input_trim_db(float db) noexcept { mixer_.set_input_trim_db(db); }
    void set_output_ceiling_db(double db) noexcept { mixer_.set_output_ceiling_db(db); }

    // Any host block size (internally split into kMaxBlock chunks). Outputs may alias inputs.
    void process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                 float* out_left, float* out_right, std::size_t frames) noexcept;

    const mixer::MixerCore& mixer() const noexcept { return mixer_; }
    mixer::MixerCore& mixer() noexcept { return mixer_; }
    const EngineDiagnostics& diagnostics() const noexcept { return diag_; }
    const analysis::Analyzer& analyzer() const noexcept { return *analyzer_; }
    const ingest::IngestPort& ingest() const noexcept { return *port_; }
    double analysis_busy_fraction() const noexcept { return worker_ ? worker_->busy_fraction() : 0.0; }
    // The Bridge signal of the last processed chunk, before its amount VCA (for metrics).
    const float* last_bridge_left() const noexcept { return bridge_l_.data(); }
    const float* last_bridge_right() const noexcept { return bridge_r_.data(); }

private:
    void process_chunk(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                       float* out_left, float* out_right, std::size_t frames) noexcept;
    void on_state_change(transition::State previous, transition::State now) noexcept;

    double sample_rate_ = 48000.0;
    AnalysisMode mode_ = AnalysisMode::Offline;
    std::uint64_t seed_ = 1;
    float fader_ = 0.0f;
    transition::Strategy strategy_ = transition::Strategy::Auto;

    mixer::MixerCore mixer_;
    std::unique_ptr<ingest::IngestPort> port_;
    std::unique_ptr<analysis::PolicyQueue> policy_queue_;
    std::unique_ptr<analysis::Analyzer> analyzer_;
    std::unique_ptr<analysis::AnalysisWorker> worker_;
    analysis::PolicySnapshot latest_{};
    bool has_latest_ = false;

    std::unique_ptr<bridge::CaptureRing> ring_[2];
    bridge::GrooveTimbre groove_;
    bridge::SliceResequencer slices_;
    transition::TransitionController controller_;
    transition::State last_state_ = transition::State::Idle;

    std::array<float, kMaxBlock> bridge_l_{}, bridge_r_{};
    std::uint64_t now_ = 0;
    EngineDiagnostics diag_;
};

} // namespace xfade::engine
