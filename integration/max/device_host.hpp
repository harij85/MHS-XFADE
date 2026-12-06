#pragma once

// DeviceHost — everything the Max for Live device needs from XFADE, with no Max dependency.
//
// The xfade~ external is a thin shell around this class, so the host logic (parameter mapping,
// engine lifetime, status reporting) is unit-tested here without Max or Live.
//
// Contract:
//   - Controls (set_*, kill_bridge, abort) may be called from any thread (Max main thread, scheduler
//     or Overdrive). They only write atomics; the audio thread applies changes at its next block.
//   - Engines are built on the main thread (prepare, load_latent) and handed to the audio thread
//     through an atomic pointer. The audio thread crossfades from the old engine to the new one over
//     kSwapMs, so loading a model mid-performance never clicks. Retired engines go back to the main
//     thread through an SPSC ring and are freed in collect_garbage() — never on the audio thread.
//   - Status (state, strategy, Bridge level, limiter gain reduction, latent weight) is published by
//     the audio thread ~30 times a second through a lock-free triple buffer; poll_status() reads the
//     newest on the main thread. The latest value always wins, however long the main thread stalls.
//   - Latent telemetry (what xfade.latent draws) is published by each engine's analysis worker (~31 Hz,
//     analysis::LatentMonitor); poll_telemetry() reads the newest engine the main thread built. The
//     main thread is also the only one that frees engines, so that engine is always alive. Every
//     engine the host builds has the monitor on; it only reads, so the audio is unchanged.
//
// Real-time safe: process() and every set_* call. Main thread only: prepare, load_latent,
// unload_latent, collect_garbage, poll_status, poll_telemetry.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "xfade/engine/xfade_engine.hpp"
#include "xfade/latent/pca_model.hpp"
#include "xfade/rt/spsc_ring.hpp"
#include "xfade/rt/triple_buffer.hpp"

namespace xfade::host {

// UI order of the device's mode tabs. Off = the plain DJ mixer (Layer 1 only).
// Euclid is appended (not inserted) so Live sets saved with the older menu keep their meaning.
enum class ModeIndex : int { Auto = 0, Rhythm = 1, Spectral = 2, Dub = 3, Off = 4, Euclid = 5 };
transition::Strategy strategy_for_index(int index) noexcept;
dsp::FaderCurve curve_for_index(int index) noexcept;

struct Status {
    transition::State state = transition::State::Idle;
    transition::Strategy strategy = transition::Strategy::None;
    transition::Generator generator = transition::Generator::None;
    float bridge_gain = 0.0f;       // amount as mixed (0..1)
    float limiter_gr_db = 0.0f;     // worst gain reduction since the last status, dB (>= 0)
    float output_peak_db = -120.0f;
    float input_a_db = -120.0f;     // what arrives on the A and B inputs (setup check: is B routed?)
    float input_b_db = -120.0f;
    float latent_weight = 0.0f;
    bool latent_loaded = false;
    bool bridge_killed = false;
    std::array<generate::Continuation::State, 2> continuation{};
    generate::Predictor predictor = generate::Predictor::EchoState;
    std::uint64_t swaps = 0;        // engine swaps completed (model loads, rate changes)
};

const char* generator_name(transition::Generator g) noexcept;

// The status triple buffer now lives in xfade/rt (shared with the latent telemetry).
using rt::TripleBuffer;

class DeviceHost {
public:
    static constexpr std::size_t kMaxVector = 4096;
    static constexpr double kSwapMs = 20.0;
    static constexpr double kStatusHz = 30.0;

    DeviceHost();
    ~DeviceHost();
    DeviceHost(const DeviceHost&) = delete;
    DeviceHost& operator=(const DeviceHost&) = delete;

    // --- Main thread ---------------------------------------------------------------------------
    // Builds an engine for this rate (only if the rate changed or none exists). `live_analysis`
    // starts the analysis worker (the device); tests use offline analysis for determinism.
    void prepare(double sample_rate, bool live_analysis = true);
    // Loads model.txt (+ sensitivity.txt if present) from `dir` and swaps in an engine that uses it.
    bool load_latent(const std::filesystem::path& dir, std::string& error);
    void unload_latent();
    // Tempo tracker for the listeners: 1 = TempoTracker, 2 = TempoTrackerV2 (the device default: with
    // the tempo hint it reads tracks at their scene tempo). A change rebuilds the engine (click-free swap).
    void set_tempo_version(int version);
    int tempo_version() const noexcept { return tempo_version_ == features::TempoVersion::V2 ? 2 : 1; }
    void collect_garbage();
    bool poll_status(Status& out);
    bool poll_telemetry(analysis::LatentTelemetry& out);
    bool prepared() const noexcept { return sample_rate_ > 0.0; }
    bool swap_pending() const noexcept { return pending_.load(std::memory_order_acquire) != nullptr || fading_from_ != nullptr; }

    // --- Any thread ----------------------------------------------------------------------------
    void set_position(float u) noexcept;
    void set_curve(int index) noexcept { curve_.store(index, std::memory_order_relaxed); }
    void set_mode(int index) noexcept { mode_.store(index, std::memory_order_relaxed); }
    void set_adaptive(bool on) noexcept { adaptive_.store(on, std::memory_order_relaxed); }
    void set_latent(bool on) noexcept { latent_on_.store(on, std::memory_order_relaxed); }
    void set_latent_depth(float d) noexcept;
    void set_latent_trajectory(int index) noexcept { trajectory_.store(index == 1 ? 1 : 0, std::memory_order_relaxed); } // 0 Linear, 1 DJ-informed
    void set_latent_excursion(float e) noexcept;   // 0..1, 0 = off
    void set_continuation(bool on) noexcept { continuation_.store(on, std::memory_order_relaxed); }
    void set_continuation_mode(int index) noexcept { continuation_mode_.store(index, std::memory_order_relaxed); }
    void set_live_grid(bool on) noexcept { live_grid_.store(on, std::memory_order_relaxed); }
    void set_variation(float v) noexcept { variation_.store(std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.5f, std::memory_order_relaxed); }
    void set_memory(int index) noexcept { memory_.store(index, std::memory_order_relaxed); }   // 0 Keep, 1 Recycle
    // Live's tempo as each track's tempo hint, latched as the track starts (off by default: only useful
    // when the set's scenes carry tempos).
    void set_tempo_hint(bool on) noexcept { tempo_hint_.store(on, std::memory_order_relaxed); }
    // Auto may choose Euclid (T04) for large tempo gaps with a shared cycle (off by default).
    void set_euclid_in_auto(bool on) noexcept { euclid_auto_.store(on, std::memory_order_relaxed); }
    // Dub (T03) version: 1 = v1 (default), 2 = v2 tape echo + controlled space; anything else = 1.
    // Applies from the next dub transition.
    void set_dub_version(int v) noexcept { dub_version_.store(v == 2 ? 2 : 1, std::memory_order_relaxed); }
    // Dub v2's Space <-> Time dial, 0 (all tape echo) .. 1 (all reverb), clamped; non-finite is ignored.
    void set_dub_space(float s) noexcept {
        if (std::isfinite(s)) dub_space_.store(std::clamp(s, 0.0f, 1.0f), std::memory_order_relaxed);
    }
    // T04's Euclidean grains (rhythmic bridge): attack 1–50 ms, decay 0–2000 ms (0 = off), release 0–0.9 of
    // the grain, body 0–1; neural 0–1. Clamped by the engine; NaN falls back to the default.
    void set_grain_adr(float attack_ms, float decay_ms, float release, float body = bridge::GrainShape{}.body) noexcept;
    void set_grain_neural(float amount) noexcept {
        grain_neural_.store(std::isfinite(amount) ? std::clamp(amount, 0.0f, 1.0f) : 0.0f, std::memory_order_relaxed);
    }
    // From Live's transport ([transport]: resolution, tempo, raw ticks), any thread.
    void set_transport(double ppq, double bpm, double ticks) noexcept;
    void kill_bridge() noexcept { kills_.fetch_add(1, std::memory_order_relaxed); }
    void abort() noexcept { aborts_.fetch_add(1, std::memory_order_relaxed); }

    // --- Audio thread --------------------------------------------------------------------------
    // ins: A left, A right, B left, B right. outs: left, right. Any frame count (chunked internally).
    void process(const double* const* ins, double* const* outs, std::size_t frames) noexcept;

private:
    // The controls as last applied to one engine, so a block only calls setters that changed.
    struct Applied {
        float position = -1.0f;
        int curve = -1, mode = -1;
        int adaptive = -1, latent = -1;
        float latent_depth = -1.0f;
        std::uint32_t kills = 0, aborts = 0;
        int continuation = -1, continuation_mode = -1, live_grid = -1, memory = -1;
        float variation = -1.0f;
        std::uint32_t transport = 0;
        int trajectory = -1;
        float excursion = -1.0f;
        int tempo_hint = -1, euclid_auto = -1;
        int dub_version = -1;
        float dub_space = -1.0f;
        std::uint32_t grain_adr = 0;
        float grain_neural = -1.0f;
    };

    engine::XfadeEngine* build_engine();
    void install(engine::XfadeEngine* e); // hand to the audio thread; frees a superseded pending one
    static void destroy(engine::XfadeEngine* e);
    void apply_controls(engine::XfadeEngine& e, Applied& applied, bool force) noexcept;
    void publish_status(std::size_t frames) noexcept;

    double sample_rate_ = 0.0;
    bool live_analysis_ = true;
    std::uint64_t seed_ = 1;
    features::TempoVersion tempo_version_ = features::TempoVersion::V2;

    // Latent model kept on the host so every rebuilt engine gets it.
    std::unique_ptr<latent::PcaModel> latent_model_;
    std::unique_ptr<latent::Sensitivity> latent_j_;

    // Engine ownership: main thread creates, audio thread uses, main thread frees.
    std::atomic<engine::XfadeEngine*> pending_{nullptr};
    engine::XfadeEngine* newest_ = nullptr;      // main thread: the last engine built (telemetry source)
    engine::XfadeEngine* current_ = nullptr;     // audio thread
    engine::XfadeEngine* fading_from_ = nullptr; // audio thread, during a swap
    std::size_t fade_pos_ = 0, fade_len_ = 0;
    Applied applied_current_, applied_fading_;
    rt::SpscRing<engine::XfadeEngine*, 8> retired_;

    // Controls.
    std::atomic<float> position_{0.0f};
    std::atomic<int> curve_{1}, mode_{0};
    std::atomic<bool> adaptive_{false}, latent_on_{false};
    std::atomic<float> latent_depth_{0.5f};
    std::atomic<int> trajectory_{0};
    std::atomic<float> excursion_{0.0f};
    std::atomic<bool> continuation_{true}, live_grid_{false};
    std::atomic<bool> tempo_hint_{false}, euclid_auto_{false};   // the device continues finished tracks
    std::atomic<int> continuation_mode_{0}, memory_{0};
    std::atomic<float> variation_{0.5f};
    std::atomic<int> dub_version_{1};
    std::atomic<float> dub_space_{bridge::TapeDubBridge::kDefaultSpace};
    // Grain shape: four floats published together (sequence bumped after the stores).
    std::atomic<float> grain_attack_{bridge::GrainShape{}.attack_ms}, grain_decay_{bridge::GrainShape{}.decay_ms},
        grain_release_{bridge::GrainShape{}.release}, grain_body_{bridge::GrainShape{}.body};
    std::atomic<std::uint32_t> grain_seq_{0};
    std::atomic<float> grain_neural_{0.0f};
    std::atomic<double> transport_bpm_{0.0}, transport_beats_{0.0};
    std::atomic<std::uint32_t> transport_seq_{0};
    std::atomic<std::uint32_t> kills_{0}, aborts_{0};

    // Status.
    TripleBuffer<Status> status_;
    std::size_t status_countdown_ = 0;
    double min_limiter_gain_ = 1.0;
    float output_peak_ = 0.0f;
    float input_peak_a_ = 0.0f, input_peak_b_ = 0.0f;
    std::atomic<std::uint64_t> swaps_{0};
    std::atomic<bool> latent_loaded_{false};

    // Float work buffers (Max delivers doubles).
    std::vector<float> in_[4], out_[2], fade_out_[2];
};

} // namespace xfade::host
