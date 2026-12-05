#include "xfade/mixer/mixer_core.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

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
    spectral_a_.prepare(sample_rate);
    spectral_b_.prepare(sample_rate);
    bridge_.prepare(sample_rate);
    bridge_.snap(0.0f); // no generated material until a strategy asks for it
    dry_power_ = bridge_power_ = 0.0;
    match_gain_ = 1.0f;
    for (auto* w : {&width_a_, &width_b_}) {
        w->prepare(sample_rate);
        w->snap(1.0f);
    }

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

void MixerCore::set_band_gain(int deck, int band, float gain, float ramp_ms) noexcept {
    (deck == 0 ? spectral_a_ : spectral_b_).set_band_gain(band, gain, ramp_ms);
}

float MixerCore::band_gain(int deck, int band) const noexcept {
    return (deck == 0 ? spectral_a_ : spectral_b_).band_gain(band);
}

void MixerCore::set_bridge_amount(float amount, float ramp_ms) noexcept { bridge_.set_target(amount, ramp_ms); }

void MixerCore::process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                        const float* bridge_left, const float* bridge_right, float* out_left, float* out_right,
                        std::size_t frames) noexcept {
    update_adaptive(frames);
    // Fixed internal chunks: the spectral processors work in place on preallocated scratch buffers, so any
    // host block size is handled without allocation.
    for (std::size_t offset = 0; offset < frames; offset += kChunk) {
        const std::size_t n = std::min(kChunk, frames - offset);
        process_chunk(a_left + offset, a_right + offset, b_left + offset, b_right + offset,
                      bridge_left ? bridge_left + offset : nullptr, bridge_right ? bridge_right + offset : nullptr,
                      out_left + offset, out_right + offset, n);
    }
    meters_.min_limiter_gain = std::min(meters_.min_limiter_gain, limiter_.take_min_gain());
    frames_processed_ += frames;
}

void MixerCore::process_chunk(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                              const float* bridge_left, const float* bridge_right, float* out_left, float* out_right,
                              std::size_t frames) noexcept {
    // 1. Sanitise, meter and trim each deck (gain staging first).
    for (std::size_t i = 0; i < frames; ++i) {
        const float al = finite_or_silence(a_left[i]), ar = finite_or_silence(a_right[i]);
        const float bl = finite_or_silence(b_left[i]), br = finite_or_silence(b_right[i]);
        meters_.input_peak_a = std::max({meters_.input_peak_a, std::abs(al), std::abs(ar)});
        meters_.input_peak_b = std::max({meters_.input_peak_b, std::abs(bl), std::abs(br)});
        const float ta = trim_a_.next(), tb = trim_b_.next();
        a_l_[i] = ta * al;
        a_r_[i] = ta * ar;
        b_l_[i] = tb * bl;
        b_r_[i] = tb * br;
    }
    // 2. Spectral trims per deck (attenuation-only; an allpass sum at unity).
    spectral_a_.process(a_l_.data(), a_r_.data(), frames);
    spectral_b_.process(b_l_.data(), b_r_.data(), frames);
    // 2b. Width (side-signal trim), skipped while exactly at unity so it is bit-transparent.
    for (auto [width, l, r] : {std::tuple{&width_a_, a_l_.data(), a_r_.data()}, std::tuple{&width_b_, b_l_.data(), b_r_.data()}}) {
        if (width->gain() == 1.0f && width->settled()) continue;
        for (std::size_t i = 0; i < frames; ++i) {
            const float w = width->next();
            const float mid = 0.5f * (l[i] + r[i]), side = 0.5f * (l[i] - r[i]) * w;
            l[i] = mid + side;
            r[i] = mid - side;
        }
    }

    // 2c. Bridge level match (attenuation only), once per chunk from the previous chunk's levels.
    if (bridge_left && bridge_right) {
        const double allowed = dry_power_ * std::pow(10.0, -kBridgeHeadroomDb / 10.0);
        const float want = bridge_power_ > allowed && bridge_power_ > 1e-12
                               ? static_cast<float>(std::sqrt(allowed / bridge_power_)) : 1.0f;
        const double secs = static_cast<double>(frames) / sample_rate_;
        const double k = 1.0 - std::exp(-secs / (want < match_gain_ ? kMatchAttackS : kMatchReleaseS));
        match_gain_ = static_cast<float>(match_gain_ + (std::min(1.0f, want) - match_gain_) * k);
    } else {
        match_gain_ = 1.0f;
    }
    meters_.bridge_match_gain = std::min(meters_.bridge_match_gain, match_gain_);
    double dry_energy = 0.0, bridge_energy = 0.0;

    // 3. Faders, Bridge, limiter. Inputs were fully read in step 1, so outputs may alias them.
    for (std::size_t i = 0; i < frames; ++i) {
        const float ga = fader_a_.next(), gb = fader_b_.next(), gbr = bridge_.next();
        // The dry decks make room for the Bridge (exactly 1 when the Bridge is silent).
        const float room = gbr > 0.0f ? std::sqrt(std::max(0.0f, 1.0f - gbr * gbr)) : 1.0f;
        float mix_l = room * (ga * a_l_[i] + gb * b_l_[i]);
        float mix_r = room * (ga * a_r_[i] + gb * b_r_[i]);
        dry_energy += 0.5 * (double(mix_l) * mix_l + double(mix_r) * mix_r);
        if (bridge_left && bridge_right) {
            const float staged = gbr * trim_a_.gain(); // same gain staging as the decks it came from
            const float raw_l = staged * finite_or_silence(bridge_left[i]);
            const float raw_r = staged * finite_or_silence(bridge_right[i]);
            bridge_energy += 0.5 * (double(raw_l) * raw_l + double(raw_r) * raw_r);
            const float brl = match_gain_ * raw_l;
            const float brr = match_gain_ * raw_r;
            meters_.bridge_peak = std::max({meters_.bridge_peak, std::abs(brl), std::abs(brr)});
            mix_l += brl;
            mix_r += brr;
        }
        const float mix_abs = std::max(std::abs(mix_l), std::abs(mix_r));
        meters_.mix_peak = std::max(meters_.mix_peak, mix_abs);
        if (mix_abs > 1.0f) ++meters_.mix_samples_over_full_scale;

        limiter_.process(mix_l, mix_r, out_left[i], out_right[i]);
        meters_.output_peak = std::max({meters_.output_peak, std::abs(out_left[i]), std::abs(out_right[i])});
    }
    // Levels for the next chunk's match (a ~100 ms smoothing of mean squares).
    const double k = 1.0 - std::exp(-static_cast<double>(frames) / (0.1 * sample_rate_));
    dry_power_ += (dry_energy / static_cast<double>(frames) - dry_power_) * k;
    bridge_power_ += (bridge_energy / static_cast<double>(frames) - bridge_power_) * k;
}

MixerMeters MixerCore::take_meters() noexcept {
    const MixerMeters m = meters_;
    meters_ = {};
    return m;
}

} // namespace xfade::mixer
