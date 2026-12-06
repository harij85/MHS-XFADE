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
    analyzer_->prepare(sample_rate, *port_, *policy_queue_, {}, tempo_version_);
    analyzer_->set_host_tempo(tempo_hint_ ? transport_bpm_ : 0.0);
    for (auto& ring : ring_) {
        ring = std::make_unique<bridge::CaptureRing>();
        ring->prepare(sample_rate);
    }
    continuation_link_ = std::make_unique<generate::ContinuationLink>();
    continuation_model_ = std::make_unique<generate::ContinuationModel>(seed);
    continuation_model_->attach(*continuation_link_);
    analyzer_->attach_continuation(*continuation_model_);
    for (int deck = 0; deck < 2; ++deck) {
        continuation_[deck] = std::make_unique<generate::Continuation>();
        continuation_[deck]->prepare(sample_rate, deck, *continuation_link_);
        for (auto& channel : generated_[deck]) channel.assign(kMaxBlock, 0.0f);
    }
    groove_.prepare(sample_rate);
    slices_.prepare(sample_rate);
    slices_.set_grain_shape(grain_shape_);   // the performer's grain settings survive a re-prepare
    slices_.set_grain_neural(grain_neural_);
    dub_.prepare(sample_rate);
    dub_v2_.prepare(sample_rate);
    dub_active_ = dub_version_;
    tail_generator_ = Generator::None;
    tail_frames_ = tail_quiet_frames_ = 0;
    bridge_killed_ = false;
    controller_.prepare(sample_rate);
    controller_.set_strategy(strategy_);
    controller_.set_t04_in_auto(t04_in_auto_);
    last_state_ = State::Idle;
    has_latest_ = false;
    diag_ = {};
    latent_queue_ = std::make_unique<analysis::LatentQueue>();
    latent_latest_ = {};
    manual_offsets_on_ = false;
    monitor_.reset(); // a new analyzer: enable_monitor() again if wanted
}

void XfadeEngine::enable_monitor() {
    if (!monitor_) monitor_ = std::make_unique<analysis::LatentMonitor>();
    monitor_->configure(sample_rate_, latent_model_.get(), latent_settings_, continuation_model_.get());
    analyzer_->attach_monitor(monitor_.get());
}

void XfadeEngine::load_latent(const latent::PcaModel& model, const latent::Sensitivity* sensitivity) {
    latent_model_ = std::make_unique<latent::PcaModel>(model);
    latent_has_j_ = sensitivity != nullptr;
    if (sensitivity) latent_j_ = *sensitivity;
    // Without a measured sensitivity matrix the calibrated mapping cannot run, and the layer would
    // silently stay off (found by the direction-symmetry test): fall back to the deterministic map.
    // A later set_latent_mapping() still overrides this.
    set_latent_mapping(sensitivity ? latent::Mapping::Calibrated : latent::Mapping::Deterministic);
    analyzer_->attach_latent(*latent_model_, latent_has_j_ ? &latent_j_ : nullptr, latent_settings_, *latent_queue_);
    if (monitor_) enable_monitor(); // the visualiser now draws the model's space
}

void XfadeEngine::set_manual_offsets(const latent::Offsets* offsets) noexcept {
    manual_offsets_on_ = offsets != nullptr;
    if (offsets) manual_offsets_ = *offsets;
}

float XfadeEngine::latent_weight(latent::Offsets& offsets) noexcept {
    if (manual_offsets_on_) {
        offsets = manual_offsets_;
        return 1.0f;
    }
    latent::LatentOffsets incoming;
    while (latent_queue_->try_pop(incoming))
        if (latent::offsets_in_bounds(incoming)) latent_latest_ = incoming; // out-of-bounds: ignored
    const auto stale = static_cast<std::uint64_t>(mixer::MixerCore::kStaleMs * 1e-3 * sample_rate_);
    const bool fresh = latent_latest_.valid && now_ <= latent_latest_.position + stale;
    if (!latent_on_ || !fresh || !latent_model_) return 0.0f;
    const float u = std::clamp(fader_, 0.0f, 1.0f);
    offsets = latent_latest_.db;
    return latent_depth_ * 4.0f * u * (1.0f - u); // vanishes at both ends of the fader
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
    // Generator state is cleared when its tail has finished (process_chunk), never mid-sound.
    if (previous == State::Abort && now == State::Idle) mixer_.set_mode(mixer::MixerMode::Manual);
    if (now == State::Idle) bridge_killed_ = false; // a kill lasts for the transition it was pressed in
}

void XfadeEngine::process_chunk(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                                float* out_left, float* out_right, std::size_t frames) noexcept {
    // 0. Continuation: a finished deck's input may be replaced by its endless generated continuation.
    //    Everything downstream (listeners, Bridge, EQ, fader) then treats it as that deck's music.
    {
        generate::ChoiceReply reply;
        while (continuation_link_->replies.try_pop(reply)) continuation_[reply.deck & 1]->offer(reply);
        const float* in[2][2] = {{a_left, a_right}, {b_left, b_right}};
        generated_live_[0] = generated_live_[1] = false;
        for (int deck = 0; deck < 2; ++deck) {
            const auto& m = latest_.deck[deck];
            generate::BeatGrid grid{has_latest_ && m.tempo_valid && m.signal_present, m.period, m.last_beat};
            if (external_grid_ && transport_bpm_ > 0.0) {
                // Live's transport: the beat that most recently passed, in this engine's sample clock.
                const double period = 60.0 * sample_rate_ / transport_bpm_;
                const double beats = transport_beats_ + static_cast<double>(now_ - transport_at_) / period;
                const auto back = static_cast<std::uint64_t>((beats - std::floor(beats)) * period);
                grid = {true, period, now_ >= back ? now_ - back : 0};
            }
            const bool far_end = deck == 0 ? fader_ >= 1.0f : fader_ <= 0.0f;
            auto& gen = generated_[deck];
            if (continuation_[deck]->process(in[deck][0], in[deck][1], gen[0].data(), gen[1].data(), frames, now_,
                                             far_end, grid, continuation_on_)) {
                in[deck][0] = gen[0].data();
                in[deck][1] = gen[1].data();
                generated_live_[deck] = true;
            }
        }
        a_left = in[0][0];
        a_right = in[0][1];
        b_left = in[1][0];
        b_right = in[1][1];
    }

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
    music.relationship = has_latest_ ? latest_.relationship : rhythm::Relationship{};
    const transition::ControlFrame& frame = controller_.update(fader_, now_, music);
    latent_settings_.outgoing.store(frame.outgoing, std::memory_order_relaxed);
    const State state = controller_.state();
    if (state != last_state_) {
        on_state_change(last_state_, state);
        if (state == State::Prepare && frame.generator == Generator::SliceResequencer) {
            const auto& m = latest_.deck[frame.outgoing];
            slices_.set_grid(m.last_beat, m.period, seed_ + controller_.state_changes());
            // T04 plays one Euclidean pattern on that grid, from the relationship frozen for this transition.
            if (controller_.active_strategy() == Strategy::T04)
                slices_.set_pattern(rhythm::bridge_pattern(controller_.relationship()));
            else
                slices_.clear_pattern();
        }
        if (state == State::Prepare && frame.generator == Generator::Dub) {
            // Echoes walk from the outgoing tempo to the incoming one (fixed time if either is unreliable).
            const int o = frame.outgoing, i = 1 - frame.outgoing;
            dub_active_ = dub_version_;
            if (dub_active_ == 2) {
                dub_v2_.reset();
                dub_v2_.set_tempo_path(music.tempo_valid[o] ? music.period[o] : 0.0, music.tempo_valid[i] ? music.period[i] : 0.0);
            } else {
                dub_.reset();
                dub_.set_tempo_path(music.tempo_valid[o] ? music.period[o] : 0.0, music.tempo_valid[i] ? music.period[i] : 0.0);
            }
        }
        last_state_ = state;
    }

    // 4. Apply: band trims per deck (strategy, then latent cuts on top), width, Bridge amount.
    //    The mixer ramps everything. With no latent weight the values are exactly the strategy's.
    latent::Offsets offsets{};
    const float weight = frame.abort_active ? 0.0f : latent_weight(offsets);
    const bool strategy_on = strategy_ != Strategy::None && !frame.abort_active;
    for (int deck = 0; deck < 2; ++deck) {
        for (int band = 0; band < 4; ++band) {
            float gain = strategy_on ? frame.band[deck][static_cast<std::size_t>(band)] : 1.0f;
            if (weight > 0.0f) gain *= std::pow(10.0f, weight * offsets[latent::actuator_band(deck, band)] / 20.0f);
            const float ramp = band == 0 ? 15.0f : fx::SpectralProcessor::kRampMs; // a bass swap is quick
            mixer_.set_band_gain(deck, band, gain, ramp);
        }
        mixer_.set_width(deck, weight > 0.0f ? std::pow(10.0f, weight * offsets[latent::actuator_width(deck)] / 20.0f) : 1.0f);
    }
    if (strategy_on && frame.generator != Generator::None && !bridge_killed_) mixer_.set_bridge_amount(frame.bridge_amount);

    // 5. Generate the Bridge material for this chunk. The strategy's generator, or — once it stops asking
    //    (rest, pull-back, abort) — the last one, still sounding, until its tail is done.
    std::fill_n(bridge_l_.begin(), frames, 0.0f);
    std::fill_n(bridge_r_.begin(), frames, 0.0f);
    const bool requested = strategy_ != Strategy::None && !frame.abort_active && frame.generator != Generator::None;
    if (requested) {
        tail_generator_ = frame.generator;
        tail_frames_ = tail_quiet_frames_ = 0;
    }
    const Generator generator = requested ? frame.generator : (mixer_.bridge_silent() ? Generator::None : tail_generator_);
    bool bridge_active = false;
    {
        const int o = frame.outgoing, i = 1 - frame.outgoing;
        const float* src_l[2] = {a_left, b_left};
        const float* src_r[2] = {a_right, b_right};
        const float morph = requested ? frame.morph : 1.0f;
        if (generator == Generator::GrooveTimbre) {
            groove_.process(src_l[o], src_r[o], src_l[i], src_r[i], bridge_l_.data(), bridge_r_.data(), frames, morph);
            bridge_active = true;
        } else if (generator == Generator::SliceResequencer && slices_.ready()) {
            bridge::GeneratedBlock generated;
            for (int deck = 0; deck < 2; ++deck)
                if (generated_live_[deck]) {
                    generated.left[deck] = generated_[deck][0].data();
                    generated.right[deck] = generated_[deck][1].data();
                }
            slices_.render(*ring_[0], *ring_[1], now_, bridge_l_.data(), bridge_r_.data(), frames, morph, 1.0f, o,
                           generated);
            bridge_active = true;
        } else if (generator == Generator::Dub) {
            if (dub_active_ == 2) {
                dub_v2_.set_send(requested && frame.dub_send_open);
                if (!requested || frame.dub_release_space) dub_v2_.release_space();
                dub_v2_.process(src_l[o], src_r[o], bridge_l_.data(), bridge_r_.data(), frames);
            } else {
                dub_.set_send(requested && frame.dub_send_open);
                if (!requested || frame.dub_release_space) dub_.release_space();
                dub_.process(src_l[o], src_r[o], bridge_l_.data(), bridge_r_.data(), frames);
            }
            bridge_active = true;
        }
    }
    if (!requested && generator != Generator::None) {
        // Tail: let it decay; once quiet (or too long), fade the Bridge out, then clear generator state.
        float peak = 0.0f;
        for (std::size_t k = 0; k < frames; ++k) peak = std::max({peak, std::abs(bridge_l_[k]), std::abs(bridge_r_[k])});
        tail_frames_ += frames;
        tail_quiet_frames_ = peak < kTailFloor ? tail_quiet_frames_ + frames : 0;
        if (tail_quiet_frames_ >= static_cast<std::uint64_t>(kTailSilentS * sample_rate_) ||
            tail_frames_ >= static_cast<std::uint64_t>(kTailMaxS * sample_rate_))
            mixer_.set_bridge_amount(0.0f);
    }
    if (!requested && mixer_.bridge_silent() && tail_generator_ != Generator::None) {
        tail_generator_ = Generator::None;
        groove_.reset();
        slices_.clear_pool(0);
        slices_.clear_pool(1);
        slices_.clear_pattern();
        dub_.reset();
        dub_v2_.reset();
    }

    // 6. Mix and protect; the output goes back to the listeners (the latent layer's closed loop).
    mixer_.process(a_left, a_right, b_left, b_right, bridge_active ? bridge_l_.data() : nullptr,
                   bridge_active ? bridge_r_.data() : nullptr, out_left, out_right, frames);
    if (latent_model_ || monitor_) port_->push(ingest::Source::Output, out_left, out_right, frames, host_time, false);
    now_ += frames;

    diag_.state = state;
    diag_.strategy = controller_.active_strategy();
    diag_.generator = frame.generator;
    diag_.bridge_amount = mixer_.bridge_gain();
    diag_.bass_swapped = frame.bass_swapped;
    diag_.latent_active = weight > 0.0f;
    diag_.latent_weight = weight;
    diag_.latent_tracking_error = latent_latest_.tracking_error;
    for (int deck = 0; deck < 2; ++deck) {
        diag_.continuation[deck] = continuation_[deck]->state();
        diag_.continuation_slices[deck] = continuation_[deck]->slices_generated();
        diag_.continuation_fallbacks[deck] = continuation_[deck]->fallbacks();
    }
    diag_.ingest_drops = port_->health(ingest::Source::A).blocks_dropped + port_->health(ingest::Source::B).blocks_dropped;
}

} // namespace xfade::engine
