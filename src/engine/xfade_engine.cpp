#include "xfade/engine/xfade_engine.hpp"

#include <algorithm>

namespace xfade::engine {

using transition::Generator;
using transition::State;
using transition::Strategy;

void XfadeEngine::prepare(double sample_rate, AnalysisMode mode, std::uint64_t seed) {
    sample_rate_ = sample_rate;
    mode_ = mode;
    seed_ = seed;
    now_ = 0;
    fader_ = 0.0f;

    mixer_.prepare(sample_rate);
    port_ = std::make_unique<ingest::IngestPort>();
    policy_queue_ = std::make_unique<analysis::PolicyQueue>();
    analyzer_ = std::make_unique<analysis::Analyzer>();
    analyzer_->prepare(sample_rate, *port_, *policy_queue_);
    for (auto& ring : ring_) {
        ring = std::make_unique<bridge::CaptureRing>();
        ring->prepare(sample_rate);
    }
    groove_.prepare(sample_rate);
    slices_.prepare(sample_rate);
    controller_.prepare(sample_rate);
    controller_.set_strategy(strategy_);
    last_state_ = State::Idle;
    has_latest_ = false;
    diag_ = {};
}

void XfadeEngine::start_analysis() {
    if (mode_ != AnalysisMode::Live || worker_) return;
    worker_ = std::make_unique<analysis::AnalysisWorker>(*analyzer_);
    worker_->start();
}

void XfadeEngine::stop_analysis() {
    if (worker_) worker_->stop();
}

void XfadeEngine::abort() noexcept {
    controller_.abort();
    mixer_.kill_bridge();
    mixer_.set_mode(mixer::MixerMode::Bypass); // the conventional crossfade, at the current position
}

void XfadeEngine::process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                          float* out_left, float* out_right, std::size_t frames) noexcept {
    for (std::size_t offset = 0; offset < frames; offset += kMaxBlock) {
        const std::size_t n = std::min(kMaxBlock, frames - offset);
        process_chunk(a_left + offset, a_right + offset, b_left + offset, b_right + offset, out_left + offset,
                      out_right + offset, n);
    }
}

void XfadeEngine::on_state_change(State previous, State now) noexcept {
    // Bridge material is gathered as a transition starts and refreshed at the handover, when the
    // incoming deck has been playing long enough to have a beat history.
    if (now == State::Prepare || now == State::Handover) {
        for (int deck = 0; deck < 2; ++deck) {
            const auto& m = latest_.deck[deck];
            if (has_latest_ && m.tempo_valid && m.signal_present)
                slices_.set_pool(deck, *ring_[deck], m.last_beat, m.period);
            else if (now == State::Prepare)
                slices_.clear_pool(deck);
        }
    }
    if (now == State::Idle || now == State::Abort) {
        groove_.reset();
        slices_.clear_pool(0);
        slices_.clear_pool(1);
    }
    if (previous == State::Abort && now == State::Idle) mixer_.set_mode(mixer::MixerMode::Manual);
}

void XfadeEngine::process_chunk(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                                float* out_left, float* out_right, std::size_t frames) noexcept {
    // 1. Pre-fader taps: listeners (via ingest) and Bridge material (capture rings).
    const double host_time = static_cast<double>(now_) / sample_rate_;
    port_->push(ingest::Source::A, a_left, a_right, frames, host_time, false);
    port_->push(ingest::Source::B, b_left, b_right, frames, host_time, false);
    ring_[0]->write(a_left, a_right, frames);
    ring_[1]->write(b_left, b_right, frames);
    if (mode_ == AnalysisMode::Offline) analyzer_->step(); // deterministic renders

    // 2. Newest valid analysis: to the mixer (adaptive law) and kept for the strategies.
    analysis::PolicySnapshot snapshot;
    while (policy_queue_->try_pop(snapshot)) {
        if (mixer_.submit_policy(snapshot)) {
            latest_ = snapshot;
            has_latest_ = true;
        }
    }

    // 3. Where is the transition, and what should the effects do?
    transition::MusicalContext music;
    for (int deck = 0; deck < 2; ++deck) {
        const auto& m = latest_.deck[deck];
        music.tempo_valid[deck] = has_latest_ && m.tempo_valid;
        music.bpm[deck] = m.bpm;
        music.period[deck] = m.period;
        music.last_beat[deck] = m.last_beat;
    }
    const transition::ControlFrame& frame = controller_.update(fader_, now_, music);
    const State state = controller_.state();
    if (state != last_state_) {
        on_state_change(last_state_, state);
        if (state == State::Prepare && frame.generator == Generator::SliceResequencer) {
            const auto& m = latest_.deck[frame.outgoing];
            slices_.set_grid(m.last_beat, m.period, seed_ + controller_.state_changes());
        }
        last_state_ = state;
    }

    // 4. Apply: band trims per deck, Bridge amount (the mixer ramps everything).
    if (strategy_ != Strategy::None && !frame.abort_active) {
        for (int deck = 0; deck < 2; ++deck)
            for (int band = 0; band < 4; ++band) {
                const float ramp = band == 0 ? 15.0f : fx::SpectralProcessor::kRampMs; // a bass swap is quick
                mixer_.set_band_gain(deck, band, frame.band[deck][static_cast<std::size_t>(band)], ramp);
            }
        if (frame.generator != Generator::None) mixer_.set_bridge_amount(frame.bridge_amount);
    } else {
        for (int deck = 0; deck < 2; ++deck)
            for (int band = 0; band < 4; ++band) mixer_.set_band_gain(deck, band, 1.0f);
    }

    // 5. Generate the Bridge material for this chunk.
    std::fill_n(bridge_l_.begin(), frames, 0.0f);
    std::fill_n(bridge_r_.begin(), frames, 0.0f);
    bool bridge_active = false;
    if (strategy_ != Strategy::None && !frame.abort_active) {
        const int o = frame.outgoing, i = 1 - frame.outgoing;
        const float* src_l[2] = {a_left, b_left};
        const float* src_r[2] = {a_right, b_right};
        if (frame.generator == Generator::GrooveTimbre) {
            groove_.process(src_l[o], src_r[o], src_l[i], src_r[i], bridge_l_.data(), bridge_r_.data(), frames, frame.morph);
            bridge_active = true;
        } else if (frame.generator == Generator::SliceResequencer && slices_.ready()) {
            slices_.render(*ring_[0], *ring_[1], now_, bridge_l_.data(), bridge_r_.data(), frames, frame.morph, 1.0f, o);
            bridge_active = true;
        }
    }

    // 6. Mix and protect.
    mixer_.process(a_left, a_right, b_left, b_right, bridge_active ? bridge_l_.data() : nullptr,
                   bridge_active ? bridge_r_.data() : nullptr, out_left, out_right, frames);
    now_ += frames;

    diag_.state = state;
    diag_.strategy = controller_.active_strategy();
    diag_.generator = frame.generator;
    diag_.bridge_amount = mixer_.bridge_gain();
    diag_.bass_swapped = frame.bass_swapped;
    diag_.ingest_drops = port_->health(ingest::Source::A).blocks_dropped + port_->health(ingest::Source::B).blocks_dropped;
}

} // namespace xfade::engine
