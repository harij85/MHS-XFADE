#include "xfade/analysis/analyzer.hpp"

#include <chrono>

#include "xfade/analysis/latent_monitor.hpp"

namespace xfade::analysis {

void Analyzer::prepare(double sample_rate, ingest::IngestPort& port, PolicyQueue& policy_out,
                       ListenerCallback on_frame, features::TempoVersion tempo) {
    port_ = &port;
    sample_rate_ = sample_rate;
    policy_ = &policy_out;
    on_frame_ = std::move(on_frame);
    a_ = std::make_unique<features::Listener>();
    b_ = std::make_unique<features::Listener>();
    a_->prepare(sample_rate, 0, tempo);
    b_->prepare(sample_rate, 1, tempo);
    out_ = std::make_unique<features::Listener>();
    out_->prepare(sample_rate, 2, tempo);
    latched_prior_ = applied_prior_ = {};
    latch_until_ = {};
    has_features_ = {};
    latent_settings_ = nullptr;
    latent_out_ = nullptr;
    latent_updates_ = output_frames_ = 0;
    for (auto& e : edge_) e.prepare(sample_rate);
    music_[0] = music_[1] = {};
    relationship_ = {};
    relationship_period_[0] = relationship_period_[1] = 0.0;
    relationship_tempo_[0] = relationship_tempo_[1] = false;
    correlation_.prepare(sample_rate);
    have_a_ = have_b_ = false;
    misaligned_ = policy_dropped_ = 0;
}

void Analyzer::attach_latent(const latent::PcaModel& model, const latent::Sensitivity* sensitivity,
                             const LatentSettings& settings, LatentQueue& out) noexcept {
    latent_.configure(model, sensitivity);
    latent_settings_ = &settings;
    latent_out_ = &out;
}

void Analyzer::run_latent(std::uint64_t position) {
    if (!latent_settings_ || !latent_out_) return;
    latent::LatentOffsets result;
    result.position = position;
    const float u = latent_settings_->fader.load(std::memory_order_relaxed);
    const bool enabled = latent_settings_->enabled.load(std::memory_order_relaxed);
    const bool heard = has_features_[0] && has_features_[1] && has_features_[2];
    if (!enabled || !heard || u <= 0.0f || u >= 1.0f) {
        latent_.reset(); // at an end, or off: no offsets, and start the next transition from zero
    } else {
        latent_.set_trajectory(static_cast<latent::Trajectory>(latent_settings_->trajectory.load(std::memory_order_relaxed)));
        latent_.set_mapping(static_cast<latent::Mapping>(latent_settings_->mapping.load(std::memory_order_relaxed)));
        latent_.set_excursion(latent_settings_->excursion.load(std::memory_order_relaxed));
        result.db = latent_.update(latest_features_[0], latest_features_[1], latest_features_[2], u,
                                   latent_settings_->outgoing.load(std::memory_order_relaxed));
        result.tracking_error = static_cast<float>(latent_.tracking_error());
        result.valid = latent_.ready();
        ++latent_updates_;
    }
    latent_out_->try_push(result); // the engine keeps the newest; a full queue just drops this one
}

std::size_t Analyzer::step() {
    std::size_t consumed = 0;
    if (continuation_) continuation_->step(); // slices to learn from, choices to make
    // The output tap is independent of the A/B pairing: analyse whatever has arrived.
    while (port_->pop(ingest::Source::Output, block_out_)) {
        ++consumed;
        out_->feed(block_out_, [&](const features::ListenerOutput& o) { on_listener_output(o); });
    }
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
    const std::size_t src = std::min<std::size_t>(o.features.source, 2);
    if (o.features.signal_present) {
        std::copy(o.features.values.begin(), o.features.values.end(), latest_features_[src].begin());
        has_features_[src] = true;
    }
    if (monitor_) monitor_->on_frame(o.features); // display only: reads, never feeds back
    if (src == 2) {
        // ~30 Hz control rate: every third output frame (93.75 frames/s at 48 kHz).
        if (++output_frames_ % 3 == 0) run_latent(o.features.position);
        return;
    }
    const int deck = src == 0 ? 0 : 1;
    update_tempo_prior(deck, o.features, music_[deck].signal_present);
    const auto& edge = edge_[deck].update(o.features);
    DeckMusic& m = music_[deck];
    m.tempo_valid = o.tempo.valid;
    m.bpm = static_cast<float>(o.tempo.bpm);
    m.period = o.tempo.period_samples;
    m.last_beat = o.tempo.last_beat;
    m.section = static_cast<std::uint8_t>(edge.section);
    m.signal_present = o.features.signal_present;
    update_relationship();
    if (on_frame_) on_frame_(o);
}

void Analyzer::update_tempo_prior(int deck, const features::FeatureFrame& f, bool was_present) noexcept {
    if (f.signal_present && !was_present)
        latch_until_[deck] = f.position + static_cast<std::uint64_t>(kHintLatchS * sample_rate_);
    double bpm = explicit_prior_[deck].load(std::memory_order_relaxed);
    if (!(bpm > 0.0)) {
        const double host = host_tempo_.load(std::memory_order_relaxed);
        if (f.signal_present && f.position < latch_until_[deck]) latched_prior_[deck] = host;
        bpm = host > 0.0 ? latched_prior_[deck] : 0.0; // hint switched off: drop it at once
    }
    if (bpm != applied_prior_[deck]) {
        (deck == 0 ? *a_ : *b_).set_tempo_prior_bpm(bpm);
        applied_prior_[deck] = bpm;
    }
}

// The shared cycle of the two beat grids, always with A first: the controller re-orients it for the
// outgoing deck, so both directions use the same pair. Only when both tempos are valid.
void Analyzer::update_relationship() noexcept {
    const bool both = music_[0].tempo_valid && music_[1].tempo_valid;
    if (relationship_tempo_[0] == music_[0].tempo_valid && relationship_tempo_[1] == music_[1].tempo_valid &&
        relationship_period_[0] == music_[0].period && relationship_period_[1] == music_[1].period)
        return;
    for (int d = 0; d < 2; ++d) {
        relationship_tempo_[d] = music_[d].tempo_valid;
        relationship_period_[d] = music_[d].period;
    }
    // With hysteresis: a pair once found is kept through the estimates' small wobble (see hold_factor).
    relationship_ = both ? rhythm::track_relationship(relationship_, music_[0].period, music_[1].period, sample_rate_)
                         : rhythm::Relationship{};
}

void Analyzer::analyse_pair() {
    correlation_.add(block_a_.left, block_a_.right, block_b_.left, block_b_.right, block_a_.frames);
    PolicySnapshot snapshot = make_policy(correlation_.state(), block_a_.position + block_a_.frames);
    snapshot.deck[0] = music_[0];
    snapshot.deck[1] = music_[1];
    snapshot.relationship = relationship_;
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
