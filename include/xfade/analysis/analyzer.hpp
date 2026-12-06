#pragma once

// Analyzer — the analysis side of XFADE: drains the IngestPort, runs Listener A and Listener B,
// measures A/B correlation on aligned audio, and publishes PolicySnapshots for the audio thread.
// With a latent model attached it also listens to the mixer *output* and runs the LatentController
// (~30 Hz), publishing bounded LatentOffsets (Sprint 3L, closed loop).
//
// step() does all available work and returns; it is deterministic, so offline tools and tests call
// it directly. AnalysisWorker runs step() on its own thread for live use.
//
// Tempo hint (TempoTrackerV2's prior, features/listener.hpp): either an explicit value per deck
// (renders, tools) or the host's tempo. Launching a scene in Live sets Live's tempo and starts that
// scene's audio together, so the host tempo is latched per deck while its track starts (kHintLatchS
// after the deck's signal appears) and then held: a later scene launch on the other deck does not
// relabel this one. Host tempo 0 = no hint. Both setters are atomic stores, safe from any thread.
//
// Alignment: A and B blocks are matched by sample position. With both sources on one device they
// always match; if one side dropped a block, the older unmatched block is discarded and counted.

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>

#include "xfade/analysis/correlation.hpp"
#include "xfade/analysis/policy.hpp"
#include "xfade/features/edge_tracker.hpp"
#include "xfade/generate/continuation_model.hpp"
#include "xfade/features/listener.hpp"
#include "xfade/ingest/ingest_port.hpp"
#include "xfade/latent/latent_controller.hpp"
#include "xfade/rhythm/relationship.hpp"
#include "xfade/rt/spsc_ring.hpp"

namespace xfade::analysis {

using PolicyQueue = rt::SpscRing<PolicySnapshot, 64>;
using LatentQueue = rt::SpscRing<latent::LatentOffsets, 64>;

// Settings the audio/control side changes while the worker runs (atomics: no locks).
struct LatentSettings {
    std::atomic<bool> enabled{false};
    std::atomic<int> trajectory{static_cast<int>(latent::Trajectory::Linear)};
    std::atomic<int> mapping{static_cast<int>(latent::Mapping::Calibrated)};
    std::atomic<float> fader{0.0f}; // the performer's position, mirrored by the engine
    std::atomic<int> outgoing{0};   // the deck the current transition leaves (from the controller)
    std::atomic<float> excursion{0.0f}; // POC excursion amount, 0 = off (latent/trajectory.hpp)
};

class LatentMonitor;

class Analyzer {
public:
    using ListenerCallback = std::function<void(const features::ListenerOutput&)>;

    // Control thread. `on_frame` (optional) sees every listener output, for tools and diagnostics.
    void prepare(double sample_rate, ingest::IngestPort& port, PolicyQueue& policy_out,
                 ListenerCallback on_frame = {}, features::TempoVersion tempo = features::kDefaultTempoVersion);

    static constexpr double kHintLatchS = 2.0;
    // Any thread. Explicit tempo hint for one deck (BPM; 0 = none): overrides the host tempo.
    void set_tempo_prior(int deck, double bpm) noexcept { explicit_prior_[deck & 1].store(bpm, std::memory_order_relaxed); }
    // Any thread. The host's tempo (Live's transport) to latch per deck as tracks start; 0 = no hint.
    void set_host_tempo(double bpm) noexcept { host_tempo_.store(bpm, std::memory_order_relaxed); }
    double tempo_prior(int deck) const noexcept { return applied_prior_[deck & 1]; }

    // Drain and analyse everything currently queued. Returns the number of blocks consumed.
    std::size_t step();

    std::uint64_t misaligned_blocks() const noexcept { return misaligned_; }
    std::uint64_t policy_dropped() const noexcept { return policy_dropped_; }
    const CorrelationState& correlation() const noexcept { return correlation_.state(); }
    const features::Listener& listener(ingest::Source s) const noexcept { return s == ingest::Source::A ? *a_ : *b_; }
    const DeckMusic& music(int deck) const noexcept { return music_[deck]; }
    // A-oriented tempo relationship of the decks (p = A beats, q = B beats) as published in snapshots;
    // not found unless both tempos are valid (rhythmic bridge experiment, Phase 2).
    const rhythm::Relationship& relationship() const noexcept { return relationship_; }

    // Control thread, before analysis starts: attach a model (and its sensitivity matrix, if calibrated).
    // Sprint 6N: the continuation model learns and answers on this thread (step() runs it first).
    void attach_continuation(generate::ContinuationModel& model) noexcept { continuation_ = &model; }
    void attach_latent(const latent::PcaModel& model, const latent::Sensitivity* sensitivity,
                       const LatentSettings& settings, LatentQueue& out) noexcept;
    const latent::LatentController& latent_controller() const noexcept { return latent_; }
    // Control thread, before analysis starts: the latent visualiser's monitor sees every listener frame
    // (read-only; it never feeds anything back). Null detaches.
    void attach_monitor(LatentMonitor* monitor) noexcept { monitor_ = monitor; }
    std::uint64_t latent_updates() const noexcept { return latent_updates_; }

private:
    void analyse_pair();
    void on_listener_output(const features::ListenerOutput& o);
    void run_latent(std::uint64_t position);
    void update_tempo_prior(int deck, const features::FeatureFrame& f, bool was_present) noexcept;
    void update_relationship() noexcept;

    ingest::IngestPort* port_ = nullptr;
    PolicyQueue* policy_ = nullptr;
    ListenerCallback on_frame_;
    std::unique_ptr<features::Listener> a_, b_, out_;
    ingest::AudioBlock block_out_{};
    std::array<latent::FeatureVector, 3> latest_features_{};
    std::array<bool, 3> has_features_{};
    latent::LatentController latent_;
    const LatentSettings* latent_settings_ = nullptr;
    generate::ContinuationModel* continuation_ = nullptr;
    LatentQueue* latent_out_ = nullptr;
    LatentMonitor* monitor_ = nullptr;
    std::uint64_t latent_updates_ = 0, output_frames_ = 0;
    features::EdgeTracker edge_[2];
    analysis::DeckMusic music_[2]{};
    double sample_rate_ = 48000.0;
    // Recomputed only when a deck's tempo validity or period changes (a few times per second at most).
    rhythm::Relationship relationship_{};
    double relationship_period_[2] = {0.0, 0.0};
    bool relationship_tempo_[2] = {false, false};
    CorrelationMeter correlation_;
    ingest::AudioBlock block_a_{}, block_b_{};
    bool have_a_ = false, have_b_ = false;
    std::uint64_t misaligned_ = 0, policy_dropped_ = 0;
    static_assert(std::atomic<double>::is_always_lock_free, "tempo hints are set from the audio thread");
    std::array<std::atomic<double>, 2> explicit_prior_{};
    std::atomic<double> host_tempo_{0.0};
    std::array<double, 2> latched_prior_{}, applied_prior_{};
    std::array<std::uint64_t, 2> latch_until_{};
};

// Runs an Analyzer on a background thread, polling every `poll_ms` (the analysis rate is set by the
// hop size, not by polling). stop() joins the thread.
class AnalysisWorker {
public:
    explicit AnalysisWorker(Analyzer& analyzer, int poll_ms = 2) : analyzer_(analyzer), poll_ms_(poll_ms) {}
    ~AnalysisWorker() { stop(); }
    void start();
    void stop();
    // For resilience tests: pause analysis (simulates a stalled worker).
    void set_stalled(bool stalled) noexcept { stalled_.store(stalled, std::memory_order_relaxed); }
    // Share of wall-clock time the worker spent analysing since start() (one core = 1.0).
    double busy_fraction() const noexcept;

private:
    Analyzer& analyzer_;
    int poll_ms_;
    std::atomic<bool> running_{false}, stalled_{false};
    std::atomic<std::uint64_t> busy_ns_{0}, started_ns_{0};
    std::thread thread_;
};

} // namespace xfade::analysis
