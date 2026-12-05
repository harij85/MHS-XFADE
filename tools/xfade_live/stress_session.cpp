#include "stress_session.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "audio_file.hpp"
#include "fader_script.hpp"
#include "xfade/latent/sensitivity_io.hpp"

namespace xfade::live {

void StressSession::load(const tools::BenchmarkSpec& spec, const StressConfig& config) {
    config_ = config;
    warmup_frames_ = static_cast<std::uint64_t>(config.warmup_s * config.sample_rate);

    // Loop the fixture's whole benchmark timeline: A's pre-roll/fade/post-roll and B's.
    const double length_s = spec.pre_roll_s + spec.fade_s + spec.post_roll_s;
    const auto a = tools::read_stereo_clip(spec.a_file, spec.a_out_s - spec.pre_roll_s, length_s);
    const auto b = tools::read_stereo_clip(spec.b_file, spec.b_in_s - spec.pre_roll_s, length_s);
    for (const auto* clip : {&a, &b})
        if (clip->sample_rate != static_cast<int>(config.sample_rate))
            throw std::runtime_error("fixture audio is " + std::to_string(clip->sample_rate) +
                                     " Hz but the device runs at " + std::to_string(config.sample_rate) +
                                     " Hz; choose a matching --rate");

    loop_length_ = a.frames();
    a_left_.resize(loop_length_);
    a_right_.resize(loop_length_);
    b_left_.resize(loop_length_);
    b_right_.resize(loop_length_);
    for (std::size_t i = 0; i < loop_length_; ++i) {
        a_left_[i] = a.left(i);
        a_right_[i] = a.right(i);
        b_left_[i] = b.left(i);
        b_right_[i] = b.right(i);
    }
    for (auto* scratch : {&block_a_l_, &block_a_r_, &block_b_l_, &block_b_r_}) scratch->assign(config.max_block, 0.0f);

    engine_->set_strategy(config.analysis ? transition::Strategy::Auto : transition::Strategy::None);
    engine_->prepare(config.sample_rate, engine::AnalysisMode::Live, 1);
    continuation_ = config.continuation;
    engine_->set_continuation(config.continuation);
    engine_->set_input_trim_db(static_cast<float>(spec.input_trim_db));
    engine_->set_output_ceiling_db(spec.ceiling_dbtp);
    ceiling_linear_ = static_cast<float>(std::pow(10.0, spec.ceiling_dbtp / 20.0)) * (1.0f + 1e-6f);
    timer_->prepare(config.sample_rate, config.max_block);

    engine_->set_adaptive(config.analysis);

    // Latent layer under load (Sprint 3L): the fixture's fitted model and calibrated J, if present.
    if (config.analysis && !config.latent_dir.empty() && std::filesystem::exists(config.latent_dir / "model.txt")) {
        const auto model = latent::PcaModel::load(config.latent_dir / "model.txt");
        const bool has_j = std::filesystem::exists(config.latent_dir / "sensitivity.txt");
        latent::SensitivityFile sens;
        if (has_j) sens = latent::load_sensitivity(config.latent_dir / "sensitivity.txt");
        engine_->load_latent(model, has_j ? &sens.j : nullptr);
        engine_->set_latent_enabled(true);
        engine_->set_latent_depth(0.75f);
        engine_->set_latent_trajectory(latent::Trajectory::DJInformed);
        engine_->set_latent_mapping(has_j ? latent::Mapping::Calibrated : latent::Mapping::Deterministic);
        latent_loaded_ = true;
    }
}

void StressSession::start_analysis() {
    if (config_.analysis) engine_->start_analysis();
}

void StressSession::stop_analysis() {
    engine_->stop_analysis();
}

void StressSession::note_host_flags(bool input_overflow, bool input_underflow, bool output_overflow,
                                    bool output_underflow) noexcept {
    if (frames_.load(std::memory_order_relaxed) < warmup_frames_) {
        if (input_overflow || input_underflow || output_overflow || output_underflow) bump(warmup_flags_);
        return;
    }
    if (input_overflow) bump(in_over_);
    if (input_underflow) bump(in_under_);
    if (output_overflow) bump(out_over_);
    if (output_underflow) bump(out_under_);
}

void StressSession::process(float* out_left, float* out_right, std::size_t frames) noexcept {
    const std::uint64_t done = frames_.load(std::memory_order_relaxed);
    const bool timed = done >= warmup_frames_;
    if (timed) timer_->begin();

    // Hosts may deliver more than max_block frames; mix in chunks the scratch buffers can hold.
    for (std::size_t offset = 0; offset < frames; offset += config_.max_block) {
        const std::size_t n = std::min(config_.max_block, frames - offset);
        render_chunk(out_left + offset, out_right + offset, n);
    }

    if (timed) {
        timer_->end();
        auto& count = adaptive_counts_[static_cast<int>(engine_->mixer().adaptive_state())];
        count.store(count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (engine_->mixer().bridge_gain() > 0.0f) bump(bridge_callbacks_);
        if (engine_->diagnostics().latent_active) bump(latent_callbacks_);
        if (engine_->diagnostics().continuation[0] == generate::Continuation::State::Generating) bump(continuation_callbacks_);
    }
    frames_.store(done + frames, std::memory_order_relaxed);
    if (frames < min_frames_.load(std::memory_order_relaxed)) min_frames_.store(frames, std::memory_order_relaxed);
    if (frames > max_frames_.load(std::memory_order_relaxed)) max_frames_.store(frames, std::memory_order_relaxed);
}

void StressSession::render_chunk(float* out_left, float* out_right, std::size_t frames) noexcept {
    // The scripted performer: one fader state per chunk, as a host delivers parameter changes.
    const auto state = fader_script(frames_.load(std::memory_order_relaxed), config_.sample_rate);
    if (state.curve != applied_curve_) engine_->set_curve(applied_curve_ = state.curve);
    if (state.mode != applied_mode_) engine_->mixer().set_mode(applied_mode_ = state.mode);
    engine_->set_fader_position(state.position);

    for (std::size_t k = 0; k < frames; ++k) {
        const bool a_playing = !continuation_ || loop_position_ < loop_length_ / 2;
        block_a_l_[k] = a_playing ? a_left_[loop_position_] : 0.0f;
        block_a_r_[k] = a_playing ? a_right_[loop_position_] : 0.0f;
        block_b_l_[k] = b_left_[loop_position_];
        block_b_r_[k] = b_right_[loop_position_];
        if (++loop_position_ == loop_length_) loop_position_ = 0;
    }
    // The whole instrument: ingest, Bridge capture, transition controller, generators, mixer.
    engine_->process(block_a_l_.data(), block_a_r_.data(), block_b_l_.data(), block_b_r_.data(), out_left, out_right,
                     frames);
    engine_->mixer().take_meters();

    // Safety checks on what actually reaches the device (gate G3, live).
    for (std::size_t k = 0; k < frames; ++k) {
        for (float s : {out_left[k], out_right[k]}) {
            if (!std::isfinite(s)) bump(non_finite_);
            else if (std::abs(s) > ceiling_linear_) bump(over_ceiling_);
        }
        if (!config_.audible) out_left[k] = out_right[k] = 0.0f; // processed in full, sent as silence
    }
}

} // namespace xfade::live
