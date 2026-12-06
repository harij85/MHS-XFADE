#include "xfade/fx/tape_echo.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::fx {

namespace gt = genesis::timefield;

namespace {
constexpr double kTwoPi = 2.0 * std::numbers::pi;
} // namespace

void TapeEcho::prepare(double sample_rate) {
    sample_rate_ = sample_rate;
    // Room for the longest repeat plus the wow swing and the interpolator's margin.
    time_.setCapacity(static_cast<std::size_t>(kMaxDelayS * sample_rate) + 64);
    time_.setQuality(0); // first-order ADAA at the base rate: the drive is gentle

    feedback_ = std::min(kFeedback, kMaxFeedback);
    in_scale_ = 1.0 - feedback_; // steady-state gain ~unity on sustained material (as Dub v1)
    shape_.set(kDriveDb, 0.0);    // the soft curve
    frame_ = {};
    frame_.feedback = feedback_;
    frame_.damping = 1.0 - std::exp(-kTwoPi * kLoopLowPassHz / sample_rate);
    frame_.engage = 1.0; // the loop stage is the tape: saturation and the per-pass high pass
    frame_.latency = gt::OversampledLoopShaperState::latencyFor(0);
    frame_.dcR = std::exp(-kTwoPi * kLoopHighPassHz / sample_rate);
    frame_.shape = &shape_;
    frame_.epoch = 1;
    head_lp_ = gt::butterworth(gt::Section::LowPass, kHeadLowPassHz, sample_rate);

    wow_inc_ = kWowHz / sample_rate;
    flutter_inc_ = kFlutterHz / sample_rate;
    // Peak rate of change of a sine of amplitude A at f is 2 pi f A samples per second: a pitch
    // deviation p needs A = p fs / (2 pi f).
    wow_depth_ = kWowPitch * sample_rate / (kTwoPi * kWowHz);
    flutter_depth_ = kFlutterPitch * sample_rate / (kTwoPi * kFlutterHz);
    max_beat_ = (kMaxDelayS * sample_rate - wow_depth_ - flutter_depth_ - 8.0) / std::max(kLeftBeats, kRightBeats);
    reset();
}

void TapeEcho::reset() noexcept {
    time_.clear();
    time_.resetLoop();
    for (auto& h : head_) h.reset();
    beat_ = from_ = to_ = kFallbackBeatS * sample_rate_;
    glide_pos_ = 0.0;
    glide_len_ = kGlideSeconds * sample_rate_;
    wow_phase_ = flutter_phase_ = 0.0;
    update_delays();
}

void TapeEcho::update_delays() noexcept {
    const double beats[2] = {kLeftBeats, kRightBeats};
    for (std::size_t ch = 0; ch < 2; ++ch) {
        const double quarter = 0.25 * static_cast<double>(ch); // right runs a quarter cycle behind
        delay_[ch] = beat_ * beats[ch] + wow_depth_ * std::sin(kTwoPi * (wow_phase_ + quarter)) +
                     flutter_depth_ * std::sin(kTwoPi * (flutter_phase_ + quarter));
    }
}

void TapeEcho::set_tempo_path(double from_beat, double to_beat) noexcept {
    const auto valid = [&](double p) { return std::isfinite(p) && p > 0.05 * sample_rate_; };
    // Very slow tempi echo every half beat so the repeat fits the tape.
    const auto fit = [&](double p) {
        while (p > max_beat_) p *= 0.5;
        return p;
    };
    from_ = valid(from_beat) ? fit(from_beat) : kFallbackBeatS * sample_rate_;
    to_ = valid(to_beat) ? fit(to_beat) : from_;
    beat_ = from_;
    glide_pos_ = 0.0;
    update_delays();
}

void TapeEcho::process(double in_left, double in_right, double& out_left, double& out_right) noexcept {
    // Tape-style glide: a smoothstep from the outgoing beat to the incoming one.
    if (glide_pos_ < glide_len_) {
        glide_pos_ += 1.0;
        const double x = std::min(glide_pos_ / glide_len_, 1.0);
        beat_ = from_ + (to_ - from_) * x * x * (3.0 - 2.0 * x);
    }
    wow_phase_ += wow_inc_;
    wow_phase_ -= std::floor(wow_phase_);
    flutter_phase_ += flutter_inc_;
    flutter_phase_ -= std::floor(flutter_phase_);

    update_delays();
    const double in[2] = {in_scale_ * in_left, in_scale_ * in_right};
    double out[2];
    for (std::size_t ch = 0; ch < 2; ++ch) {
        frame_.delay = delay_[ch];
        out[ch] = time_.process(ch, head_[ch].process(in[ch], head_lp_), frame_);
    }
    out_left = out[0];
    out_right = out[1];
}

} // namespace xfade::fx
