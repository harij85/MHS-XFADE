#include "xfade/analysis/analyzer.hpp"

#include <chrono>

namespace xfade::analysis {

void Analyzer::prepare(double sample_rate, ingest::IngestPort& port, PolicyQueue& policy_out,
                       ListenerCallback on_frame) {
    port_ = &port;
    policy_ = &policy_out;
    on_frame_ = std::move(on_frame);
    a_ = std::make_unique<features::Listener>();
    b_ = std::make_unique<features::Listener>();
    a_->prepare(sample_rate, 0);
    b_->prepare(sample_rate, 1);
    for (auto& e : edge_) e.prepare(sample_rate);
    music_[0] = music_[1] = {};
    correlation_.prepare(sample_rate);
    have_a_ = have_b_ = false;
    misaligned_ = policy_dropped_ = 0;
}

std::size_t Analyzer::step() {
    std::size_t consumed = 0;
    for (;;) {
        if (!have_a_ && port_->pop(ingest::Source::A, block_a_)) {
            have_a_ = true;
            ++consumed;
            a_->feed(block_a_, [&](const features::ListenerOutput& o) { on_listener_output(o); });
        }
        if (!have_b_ && port_->pop(ingest::Source::B, block_b_)) {
            have_b_ = true;
            ++consumed;
            b_->feed(block_b_, [&](const features::ListenerOutput& o) { on_listener_output(o); });
        }
        if (!(have_a_ && have_b_)) return consumed; // wait for the other side

        if (block_a_.position == block_b_.position && block_a_.frames == block_b_.frames) {
            analyse_pair();
            have_a_ = have_b_ = false;
        } else {
            // One side dropped a block: discard the older one so the pair realigns.
            ++misaligned_;
            if (block_a_.position < block_b_.position) have_a_ = false;
            else have_b_ = false;
        }
    }
}

void Analyzer::on_listener_output(const features::ListenerOutput& o) {
    const int deck = o.features.source == 0 ? 0 : 1;
    const auto& edge = edge_[deck].update(o.features);
    DeckMusic& m = music_[deck];
    m.tempo_valid = o.tempo.valid;
    m.bpm = static_cast<float>(o.tempo.bpm);
    m.period = o.tempo.period_samples;
    m.last_beat = o.tempo.last_beat;
    m.section = static_cast<std::uint8_t>(edge.section);
    m.signal_present = o.features.signal_present;
    if (on_frame_) on_frame_(o);
}

void Analyzer::analyse_pair() {
    correlation_.add(block_a_.left, block_a_.right, block_b_.left, block_b_.right, block_a_.frames);
    PolicySnapshot snapshot = make_policy(correlation_.state(), block_a_.position + block_a_.frames);
    snapshot.deck[0] = music_[0];
    snapshot.deck[1] = music_[1];
    if (!policy_->try_push(snapshot)) ++policy_dropped_; // audio thread isn't draining: it keeps the last one
}

namespace {
std::uint64_t now_ns() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

void AnalysisWorker::start() {
    if (running_.exchange(true)) return;
    started_ns_.store(now_ns(), std::memory_order_relaxed);
    busy_ns_.store(0, std::memory_order_relaxed);
    thread_ = std::thread([this] {
        while (running_.load(std::memory_order_relaxed)) {
            if (!stalled_.load(std::memory_order_relaxed)) {
                const std::uint64_t t0 = now_ns();
                analyzer_.step();
                busy_ns_.fetch_add(now_ns() - t0, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(poll_ms_));
        }
    });
}

double AnalysisWorker::busy_fraction() const noexcept {
    const std::uint64_t elapsed = now_ns() - started_ns_.load(std::memory_order_relaxed);
    return elapsed ? static_cast<double>(busy_ns_.load(std::memory_order_relaxed)) / static_cast<double>(elapsed) : 0.0;
}

void AnalysisWorker::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
}

} // namespace xfade::analysis
