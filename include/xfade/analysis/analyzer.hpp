#pragma once

// Analyzer — the analysis side of XFADE: drains the IngestPort, runs Listener A and Listener B,
// measures A/B correlation on aligned audio, and publishes PolicySnapshots for the audio thread.
//
// step() does all available work and returns; it is deterministic, so offline tools and tests call
// it directly. AnalysisWorker runs step() on its own thread for live use.
//
// Alignment: A and B blocks are matched by sample position. With both sources on one device they
// always match; if one side dropped a block, the older unmatched block is discarded and counted.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>

#include "xfade/analysis/correlation.hpp"
#include "xfade/analysis/policy.hpp"
#include "xfade/features/edge_tracker.hpp"
#include "xfade/features/listener.hpp"
#include "xfade/ingest/ingest_port.hpp"
#include "xfade/rt/spsc_ring.hpp"

namespace xfade::analysis {

using PolicyQueue = rt::SpscRing<PolicySnapshot, 64>;

class Analyzer {
public:
    using ListenerCallback = std::function<void(const features::ListenerOutput&)>;

    // Control thread. `on_frame` (optional) sees every listener output, for tools and diagnostics.
    void prepare(double sample_rate, ingest::IngestPort& port, PolicyQueue& policy_out,
                 ListenerCallback on_frame = {});

    // Drain and analyse everything currently queued. Returns the number of blocks consumed.
    std::size_t step();

    std::uint64_t misaligned_blocks() const noexcept { return misaligned_; }
    std::uint64_t policy_dropped() const noexcept { return policy_dropped_; }
    const CorrelationState& correlation() const noexcept { return correlation_.state(); }
    const features::Listener& listener(ingest::Source s) const noexcept { return s == ingest::Source::A ? *a_ : *b_; }
    const DeckMusic& music(int deck) const noexcept { return music_[deck]; }

private:
    void analyse_pair();
    void on_listener_output(const features::ListenerOutput& o);

    ingest::IngestPort* port_ = nullptr;
    PolicyQueue* policy_ = nullptr;
    ListenerCallback on_frame_;
    std::unique_ptr<features::Listener> a_, b_;
    features::EdgeTracker edge_[2];
    analysis::DeckMusic music_[2]{};
    CorrelationMeter correlation_;
    ingest::AudioBlock block_a_{}, block_b_{};
    bool have_a_ = false, have_b_ = false;
    std::uint64_t misaligned_ = 0, policy_dropped_ = 0;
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
