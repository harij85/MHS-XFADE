#pragma once

// XfadeEngine — the whole instrument for one audio callback: what a host (xfade_live, xfade_render,
// later the xfade~ Max external) drives.
//
//   A, B in ─┬─► ingest (to the listeners)            ─► analysis (worker, or inline offline)
//            └─► capture rings (Bridge material)                     │ snapshots
//   transition controller (fader + music) ─► band trims, Bridge amount, generator choice
//   generators (slice re-sequencer / groove–timbre / dub network) ─► Bridge buffer
//
// Tails: the last generator keeps rendering for as long as the Bridge is audible, even after the
// strategy stops asking for it (the fader came to rest, or was pulled back). The dub network's send is
// closed and its space released, so tails decay on their own; after kTailSilentS below -60 dBFS (or at
// most kTailMaxS) the Bridge fades out and the generators are cleared. Nothing is ever cut mid-sound.
//   MixerCore: trim ─► spectral trims ─► fader ─► + Bridge ─► true-peak limiter ─► out
//
// Latent layer (Sprint 3L, optional): with a PcaModel loaded and the layer enabled, the analysis worker
// also hears the output and returns bounded cuts per actuator (4 bands + width per deck). They are
// applied on top of the strategy's settings as theta = theta_DJ x 10^(d w(u) offset / 20), with depth d
// and w(u) = 4u(1-u), so they vanish at both ends of the fader and at depth 0. Stale (> 250 ms) or
// invalid offsets are ignored and the layer fades out. Disabled = bit-identical to the engine without it.
//
// Continuation (Sprint 6N, off unless enabled): once a deck's track has finished and the fader is not
// fully on the other deck, that deck's input is replaced by endless generated audio (generate::
// Continuation, chosen by the worker's ContinuationModel), so it follows the fader like the track did.
// It stops at the far end of the fader or when real audio returns; its RAM is then cleared. Off, or
// no track ending: bit-identical to the engine without it.
//
// Dub versions (T03's generator): v1 = DubBridge (the default, bit-identical to before v2 existed),
// v2 = TapeDubBridge (tape echo first, controlled space, with the Space <-> Time dial). The version is
// latched when a dub transition starts (Prepare), so switching mid-transition never swaps the network
// under a sounding tail; the dial is live at any time (ramped inside the generator).
//
// Latent monitor (visualiser, optional): enable_monitor() attaches a read-only LatentMonitor to the
// analysis worker, which publishes the 2-D picture (A, B, output, target, path, continuation ring) for
// the xfade.latent display. It also turns on the output listener tap when no model is loaded (a copy of
// the output into the ingest queue, as the latent layer already does). No sample changes (tested).
//
// Layering (core principle): with strategy None the engine is exactly MixerCore (bit-identical);
// abort drops to the conventional crossfade immediately; every generated element is bounded and
// killable; the fader is always the performer's.
//
// Threading: prepare() on the control thread. process() and the set_*() controls on the audio
// thread. In Live mode the analysis runs on its own worker thread (start_analysis()); in Offline mode
// process() runs the analysis inline after pushing each block, so renders are deterministic.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "xfade/analysis/analyzer.hpp"
#include "xfade/analysis/latent_monitor.hpp"
#include "xfade/bridge/capture_ring.hpp"
#include "xfade/bridge/dub_bridge.hpp"
#include "xfade/bridge/groove_timbre.hpp"
#include "xfade/bridge/slice_resequencer.hpp"
#include "xfade/bridge/tape_dub_bridge.hpp"
#include "xfade/generate/continuation.hpp"
#include "xfade/generate/continuation_model.hpp"
#include "xfade/ingest/ingest_port.hpp"
#include "xfade/latent/latent_controller.hpp"
#include "xfade/latent/pca_model.hpp"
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
    bool latent_active = false;
    std::array<generate::Continuation::State, 2> continuation{};
    std::array<std::uint64_t, 2> continuation_slices{}, continuation_fallbacks{};
    float latent_weight = 0.0f;        // d * w(u) actually applied
    float latent_tracking_error = 0.0f;
    std::uint64_t ingest_drops = 0;
};

class XfadeEngine {
public:
    static constexpr std::size_t kMaxBlock = 4096;
    static constexpr double kTailMaxS = 8.0;
    static constexpr double kTailSilentS = 0.5;
    static constexpr float kTailFloor = 0.001f; // -60 dBFS

    // seed: makes generated material reproducible (recorded with every benchmark render).
    void prepare(double sample_rate, AnalysisMode mode, std::uint64_t seed = 1);
    // Before prepare(): which tempo tracker the listeners use (features/listener.hpp).
    void set_tempo_version(features::TempoVersion v) noexcept { tempo_version_ = v; }
    features::TempoVersion tempo_version() const noexcept { return tempo_version_; }
    // Tempo hint for TempoTrackerV2. Explicit per deck (renders; 0 = none), or from the host transport
    // when set_tempo_hint(true): Live's tempo, latched per deck as its track starts (analysis/analyzer.hpp).
    void set_tempo_prior(int deck, double bpm) noexcept { if (analyzer_) analyzer_->set_tempo_prior(deck, bpm); }
    void set_tempo_hint(bool on) noexcept {
        tempo_hint_ = on;
        if (analyzer_) analyzer_->set_host_tempo(on ? transport_bpm_ : 0.0);
    }
    void start_analysis();  // Live mode only
    void stop_analysis();

    // --- performer controls (audio thread) ---
    void set_fader_position(float u) noexcept {
        fader_ = u;
        mixer_.set_fader_position(u);
        latent_settings_.fader.store(u, std::memory_order_relaxed);
    }
    void set_curve(dsp::FaderCurve curve) noexcept { mixer_.set_curve(curve); }
    void set_strategy(transition::Strategy s) noexcept { controller_.set_strategy(s); strategy_ = s; }
    // Experimental (rhythmic bridge): let Auto choose T04. Default off: Auto is unchanged.
    void set_t04_in_auto(bool on) noexcept { controller_.set_t04_in_auto(on); t04_in_auto_ = on; }
    void set_adaptive(bool on) noexcept { mixer_.set_adaptive(on); }
    // T04's Euclidean grains (rhythmic bridge Phase 4): ADR shape and how much generated ("neural")
    // material they carry. Apply from the next grain; defaults leave plain Phase 4 grains bit-identical.
    void set_grain_adr(float attack_ms, float decay_ms, float release, float body = bridge::GrainShape{}.body) noexcept {
        grain_shape_ = {attack_ms, decay_ms, release, body};
        slices_.set_grain_shape(grain_shape_);
        grain_shape_ = slices_.grain_shape(); // as clamped
    }
    void set_grain_neural(float amount) noexcept {
        slices_.set_grain_neural(amount);
        grain_neural_ = slices_.grain_neural();
    }
    const bridge::SliceResequencer& slices() const noexcept { return slices_; }
    // The tempo relationship as the controller sees it (outgoing deck's view; frozen during a transition).
    const rhythm::Relationship& relationship() const noexcept { return controller_.relationship(); }
    // The newest accepted analysis snapshot (diagnostics and listening renders).
    const analysis::PolicySnapshot& latest_policy() const noexcept { return latest_; }
    // Silences the Bridge (2 ms) for the rest of this transition: the strategy cannot bring it back until
    // the fader next rests at an end.
    void kill_bridge() noexcept {
        bridge_killed_ = true;
        mixer_.kill_bridge();
    }
    bool bridge_killed() const noexcept { return bridge_killed_; }
    void abort() noexcept;
    void set_input_trim_db(float db) noexcept { mixer_.set_input_trim_db(db); }
    void set_continuation(bool on) noexcept { continuation_on_ = on; }
    // Dub version 1 or 2 (anything else = 1); applies from the next dub transition.
    void set_dub_version(int version) noexcept { dub_version_ = version == 2 ? 2 : 1; }
    int dub_version() const noexcept { return dub_version_; }
    int active_dub_version() const noexcept { return dub_active_; }
    // Dub v2's Space <-> Time dial: 0 = all tape echo, 1 = all reverb. Ramped; safe at any time.
    void set_dub_space(float s) noexcept { dub_v2_.set_space(s); }
    float dub_space() const noexcept { return dub_v2_.space(); }
    bridge::DubBridge& dub_v1() noexcept { return dub_; }
    bridge::TapeDubBridge& dub_v2() noexcept { return dub_v2_; }
    // Optional beat grid from the host's transport (Live's tempo and beat), for continuation slicing.
    // Off by default: the artist plays tracks at their own tempo, so XFADE's own tempo tracker leads.
    // `beats` is the transport position in beats at the start of the next process() call.
    void set_external_grid(bool on) noexcept { external_grid_ = on; }
    void set_transport(double bpm, double beats) noexcept {
        if (std::isfinite(bpm) && bpm >= 20.0 && bpm <= 400.0 && std::isfinite(beats)) {
            transport_bpm_ = bpm;
            transport_beats_ = beats;
            transport_at_ = now_;
            if (tempo_hint_ && analyzer_) analyzer_->set_host_tempo(bpm);
        }
    }
    void set_continuation_variation(float v) noexcept { if (continuation_model_) continuation_model_->set_variation(v); }
    void set_continuation_memory(generate::Continuation::Memory m) noexcept {
        for (auto& c : continuation_) if (c) c->set_memory(m);
    }
    void set_continuation_mode(generate::Continuation::Mode m) noexcept {
        for (auto& c : continuation_) if (c) c->set_mode(m);
    }
    bool continuation_enabled() const noexcept { return continuation_on_; }
    const generate::Continuation& continuation(int deck) const noexcept { return *continuation_[deck & 1]; }
    const generate::ContinuationModel& continuation_model() const noexcept { return *continuation_model_; }
    void set_output_ceiling_db(double db) noexcept { mixer_.set_output_ceiling_db(db); }

    // --- latent layer ---
    // Control thread, after prepare() and before start_analysis(). sensitivity may be null (deterministic
    // mapping only). The engine keeps its own copies.
    void load_latent(const latent::PcaModel& model, const latent::Sensitivity* sensitivity);
    void set_latent_enabled(bool on) noexcept { latent_settings_.enabled.store(on, std::memory_order_relaxed); latent_on_ = on; }
    void set_latent_depth(float depth) noexcept { latent_depth_ = std::isfinite(depth) ? std::clamp(depth, 0.0f, 1.0f) : 0.0f; }
    void set_latent_trajectory(latent::Trajectory t) noexcept { latent_settings_.trajectory.store(static_cast<int>(t)); }
    void set_latent_mapping(latent::Mapping m) noexcept { latent_settings_.mapping.store(static_cast<int>(m)); }
    // POC excursion amount in [0, 1] (0 = off, bit-identical): a bass/brightness dip in the target,
    // measured from the outgoing deck. Moves only the target, so only the bounded cuts change.
    void set_latent_excursion(float amount) noexcept {
        latent_settings_.excursion.store(std::isfinite(amount) ? std::clamp(amount, 0.0f, 1.0f) : 0.0f,
                                         std::memory_order_relaxed);
    }
    // Calibration only: apply these offsets directly (full weight, no envelope); null returns to normal.
    void set_manual_offsets(const latent::Offsets* offsets) noexcept;
    const latent::LatentOffsets& latest_latent() const noexcept { return latent_latest_; }

    // --- latent visualiser ---
    // Control thread, after prepare() (and load_latent(), if any) and before start_analysis().
    void enable_monitor();
    bool monitor_enabled() const noexcept { return monitor_ != nullptr; }
    // Exactly one reader thread (the host's main thread): the newest telemetry since the last read.
    bool read_telemetry(analysis::LatentTelemetry& out) noexcept { return monitor_ && monitor_->read(out); }
    const analysis::LatentMonitor* monitor() const noexcept { return monitor_.get(); }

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
    // The latent offsets to apply this block (dB) and their weight d * w(u); weight 0 = none.
    float latent_weight(latent::Offsets& offsets) noexcept;

    double sample_rate_ = 48000.0;
    AnalysisMode mode_ = AnalysisMode::Offline;
    std::uint64_t seed_ = 1;
    float fader_ = 0.0f;
    transition::Strategy strategy_ = transition::Strategy::Auto;
    bool t04_in_auto_ = false;
    bridge::GrainShape grain_shape_{};
    float grain_neural_ = 0.0f;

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
    bridge::DubBridge dub_;
    bridge::TapeDubBridge dub_v2_;
    int dub_version_ = 1, dub_active_ = 1;
    transition::Generator tail_generator_ = transition::Generator::None;
    bool bridge_killed_ = false;
    std::uint64_t tail_frames_ = 0, tail_quiet_frames_ = 0;
    transition::TransitionController controller_;
    transition::State last_state_ = transition::State::Idle;

    std::unique_ptr<latent::PcaModel> latent_model_;
    latent::Sensitivity latent_j_{};
    bool latent_has_j_ = false;
    analysis::LatentSettings latent_settings_;
    std::unique_ptr<analysis::LatentQueue> latent_queue_;
    latent::LatentOffsets latent_latest_{};
    bool latent_on_ = false;
    float latent_depth_ = 0.5f;
    bool manual_offsets_on_ = false;
    latent::Offsets manual_offsets_{};
    std::unique_ptr<analysis::LatentMonitor> monitor_;

    std::array<float, kMaxBlock> bridge_l_{}, bridge_r_{};

    std::unique_ptr<generate::ContinuationLink> continuation_link_;
    std::unique_ptr<generate::ContinuationModel> continuation_model_;
    std::array<std::unique_ptr<generate::Continuation>, 2> continuation_;
    std::array<std::array<std::vector<float>, 2>, 2> generated_;   // [deck][channel], kMaxBlock each
    bool continuation_on_ = false;
    std::array<bool, 2> generated_live_{};   // this block: the deck's continuation is generating
    bool external_grid_ = false;
    bool tempo_hint_ = false;
    features::TempoVersion tempo_version_ = features::kDefaultTempoVersion;
    double transport_bpm_ = 0.0, transport_beats_ = 0.0;
    std::uint64_t transport_at_ = 0;
    std::uint64_t now_ = 0;
    EngineDiagnostics diag_;
};

} // namespace xfade::engine
