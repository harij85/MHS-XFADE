#include "xfade/mixer/mixer_core.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::mixer {

namespace {

float finite_or_silence(float sample) noexcept { return std::isfinite(sample) ? sample : 0.0f; }

} // namespace

void MixerCore::prepare(double sample_rate) noexcept {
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
    const auto gains = dsp::evaluate_curve(position_, curve, cut_width_);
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

void MixerCore::process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                        float* out_left, float* out_right, std::size_t frames) noexcept {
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
}

MixerMeters MixerCore::take_meters() noexcept {
    const MixerMeters m = meters_;
    meters_ = {};
    return m;
}

} // namespace xfade::mixer
