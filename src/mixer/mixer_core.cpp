#include "xfade/mixer/mixer_core.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::mixer {

namespace {

float finite_or_silence(float sample) noexcept { return std::isfinite(sample) ? sample : 0.0f; }

} // namespace

void MixerCore::prepare(double sample_rate) noexcept {
    sample_rate_ = sample_rate;
    frames_processed_ = 0;
    has_policy_ = false;
    adaptive_state_ = AdaptiveState::Manual;
    adaptive_weight_ = 0.0f;
    curve_blend_ = 1.0f;
    for (auto* vca : {&trim_a_, &trim_b_, &fader_a_, &fader_b_}) vca->prepare(sample_rate);
    trim_a_.snap_db(kDefaultInputTrimDb);
    trim_b_.snap_db(kDefaultInputTrimDb);

    limiter_.set_ceiling_db(kDefaultCeilingDb, true);
    limiter_.prepare(sample_rate);

    position_ = 0.0f;
    curve_ = dsp::FaderCurve::EqualPower;
    mode_ = MixerMode::Manual;
    const auto start = dsp::evaluate_curve(position_, curve_);
    fader_a_.snap(start.a);
    fader_b_.snap(start.b);
    meters_ = {};
}

dsp::FaderCurve MixerCore::active_curve() const noexcept {
    // Bypass is the conventional crossfade, whatever curve the performer selected.
    return mode_ == MixerMode::Bypass ? dsp::FaderCurve::EqualPower : curve_;
}

void MixerCore::retarget_faders() noexcept {
    const dsp::FaderCurve curve = active_curve();
    auto gains = dsp::evaluate_curve(position_, curve, cut_width_);
    if (adaptive_weight_ > 0.0f) {
        // The adapted law: lerp(linear, equal power, alpha), then faded in by the adaptive weight.
        const auto lin = dsp::evaluate_curve(position_, dsp::FaderCurve::Linear);
        const auto eq = dsp::evaluate_curve(position_, dsp::FaderCurve::EqualPower);
        const float adapted_a = lin.a + (eq.a - lin.a) * curve_blend_;
        const float adapted_b = lin.b + (eq.b - lin.b) * curve_blend_;
        gains.a += (adapted_a - gains.a) * adaptive_weight_;
        gains.b += (adapted_b - gains.b) * adaptive_weight_;
    }
    const float ramp_ms = curve == dsp::FaderCurve::FastCut ? kCutRampMs : kNormalRampMs;
    fader_a_.set_target(gains.a, ramp_ms);
    fader_b_.set_target(gains.b, ramp_ms);
}

bool MixerCore::set_fader_position(float position) noexcept {
    if (!std::isfinite(position)) return false; // keep the last valid position
    position_ = std::clamp(position, 0.0f, 1.0f);
    retarget_faders();
    return true;
}

void MixerCore::set_curve(dsp::FaderCurve curve, float cut_width) noexcept {
    curve_ = curve;
    if (std::isfinite(cut_width)) cut_width_ = cut_width;
    retarget_faders();
}

void MixerCore::set_mode(MixerMode mode) noexcept {
    mode_ = mode;
    retarget_faders();
}

void MixerCore::set_input_trim_db(float db) noexcept {
    trim_a_.set_target_db(db, kTrimRampMs);
    trim_b_.set_target_db(db, kTrimRampMs);
}

void MixerCore::set_output_ceiling_db(double db) noexcept { limiter_.set_ceiling_db(db, false); }

bool MixerCore::submit_policy(const analysis::PolicySnapshot& snapshot) noexcept {
    if (!analysis::snapshot_in_bounds(snapshot)) return false;
    policy_ = snapshot;
    has_policy_ = true;
    return true;
}

void MixerCore::update_adaptive(std::size_t frames) noexcept {
    if (!adaptive_enabled_ && adaptive_weight_ == 0.0f) {
        adaptive_state_ = AdaptiveState::Manual; // fully off: no gain recomputation at all
        return;
    }
    const auto stale_frames = static_cast<std::uint64_t>(kStaleMs * 1e-3 * sample_rate_);
    const bool fresh = has_policy_ && frames_processed_ <= policy_.position + stale_frames;
    const bool usable = adaptive_enabled_ && fresh && policy_.valid && policy_.confidence >= kMinPolicyConfidence &&
                        active_curve() != dsp::FaderCurve::FastCut;
    adaptive_state_ = !adaptive_enabled_ ? AdaptiveState::Manual : usable ? AdaptiveState::Adaptive : AdaptiveState::Fallback;

    // One-pole smoothing per block toward the targets, snapping when close so the weight can reach
    // exactly 0 (and then the manual path is used untouched).
    const float k = 1.0f - static_cast<float>(std::exp(-static_cast<double>(frames) / (kAdaptiveRampMs * 1e-3 * sample_rate_)));
    const float weight_target = usable ? 1.0f : 0.0f;
    const float previous_weight = adaptive_weight_, previous_blend = curve_blend_;
    adaptive_weight_ += (weight_target - adaptive_weight_) * k;
    if (std::abs(weight_target - adaptive_weight_) < 1e-4f) adaptive_weight_ = weight_target;
    if (usable) {
        curve_blend_ += (policy_.curve_blend - curve_blend_) * k;
        if (std::abs(policy_.curve_blend - curve_blend_) < 1e-4f) curve_blend_ = policy_.curve_blend;
    }
    if (adaptive_weight_ != previous_weight || curve_blend_ != previous_blend) retarget_faders();
}

void MixerCore::process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                        float* out_left, float* out_right, std::size_t frames) noexcept {
    update_adaptive(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        // Read every input for this frame before writing: the outputs may alias the inputs.
        const float al = finite_or_silence(a_left[i]);
        const float ar = finite_or_silence(a_right[i]);
        const float bl = finite_or_silence(b_left[i]);
        const float br = finite_or_silence(b_right[i]);

        // Trim first (gain staging), then the fader; both ramp per sample.
        const float gain_a = trim_a_.next() * fader_a_.next();
        const float gain_b = trim_b_.next() * fader_b_.next();
        const float mix_l = gain_a * al + gain_b * bl;
        const float mix_r = gain_a * ar + gain_b * br;

        meters_.input_peak_a = std::max({meters_.input_peak_a, std::abs(al), std::abs(ar)});
        meters_.input_peak_b = std::max({meters_.input_peak_b, std::abs(bl), std::abs(br)});
        const float mix_abs = std::max(std::abs(mix_l), std::abs(mix_r));
        meters_.mix_peak = std::max(meters_.mix_peak, mix_abs);
        if (mix_abs > 1.0f) ++meters_.mix_samples_over_full_scale;

        limiter_.process(mix_l, mix_r, out_left[i], out_right[i]);
        meters_.output_peak = std::max({meters_.output_peak, std::abs(out_left[i]), std::abs(out_right[i])});
    }
    meters_.min_limiter_gain = std::min(meters_.min_limiter_gain, limiter_.take_min_gain());
    frames_processed_ += frames;
}

MixerMeters MixerCore::take_meters() noexcept {
    const MixerMeters m = meters_;
    meters_ = {};
    return m;
}

} // namespace xfade::mixer
