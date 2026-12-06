#include "xfade/fx/controlled_space.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::fx {

namespace gt = genesis::timefield;

namespace {
constexpr std::size_t kDecayTick = 64; // control rate of the decay glide
} // namespace

void ControlledSpace::prepare(double sample_rate) {
    sample_rate_ = sample_rate;
    space_.reserve(sample_rate);
    hp_ = gt::butterworth(gt::Section::HighPass, kSendHighPassHz, sample_rate);
    lp_ = gt::butterworth(gt::Section::LowPass, kSendLowPassHz, sample_rate);
    attack_ = 1.0 - std::exp(-1.0 / (kDuckAttackMs * 1e-3 * sample_rate));
    release_coef_ = 1.0 - std::exp(-1.0 / (kDuckReleaseMs * 1e-3 * sample_rate));
    duck_ramp_ms_ = static_cast<float>(1e3 * static_cast<double>(kDuckTick) / sample_rate);
    duck_.prepare(sample_rate);
    release_step_ = std::log(kT60 / kReleaseT60) * static_cast<double>(kDecayTick) / (kReleaseGlideS * sample_rate);
    reset();
}

void ControlledSpace::configure(double t60, bool glide) noexcept {
    gt::FeedbackDelayNetwork::Settings s;
    s.lines = 8;
    s.size = kSize;
    s.t60Seconds = t60;
    s.damping = kDamping;
    s.crossoverHz = kCrossoverHz;
    space_.configure(s, glide);
    t60_ = t60;
}

void ControlledSpace::reset() noexcept {
    space_.reset();
    space_.setFreeze(false);
    configure(kT60, false);
    space_.setDiffusion(kDiffusion);
    space_.setMotion(kMotionDepth, kMotionHz);
    for (auto& ch : send_filters_)
        for (auto& f : ch) f.reset();
    held_ = false;
    releasing_ = false;
    tick_ = 0;
    env_ = 0.0;
    duck_.snap(1.0f);
    predelay_ = kMinPredelayMs * 1e-3 * sample_rate_;
}

void ControlledSpace::set_beat(double beat_samples) noexcept {
    const double lo = kMinPredelayMs * 1e-3 * sample_rate_, hi = kMaxPredelayMs * 1e-3 * sample_rate_;
    // Whole samples: SpaceField reads its pre-delay exactly then, and it never moves during a transition.
    predelay_ = std::round(std::clamp(std::isfinite(beat_samples) ? 0.25 * beat_samples : lo, lo, hi));
}

void ControlledSpace::set_freeze(bool on) noexcept {
    space_.setFreeze(on);
    held_ = on;
    if (!on) releasing_ = false; // the send is open again: the decay returns to kT60
}

void ControlledSpace::release() noexcept {
    if (held_) space_.setFreeze(false);
    held_ = false;
    releasing_ = true;
}

void ControlledSpace::process(double in_left, double in_right, double key_left, double key_right, double& out_left,
                              double& out_right) noexcept {
    // The decay glides (log domain, control rate) toward its target: short after release, long otherwise.
    if (++tick_ == kDecayTick) {
        tick_ = 0;
        const double target = releasing_ ? kReleaseT60 : kT60;
        if (t60_ != target) {
            const double ln = std::log(t60_), goal = std::log(target);
            const double next = ln < goal ? std::min(goal, ln + release_step_) : std::max(goal, ln - release_step_);
            configure(next == goal ? target : std::exp(next), true);
        }
    }
    if (tick_ % kDuckTick == 0) {
        const double env_db = 20.0 * std::log10(env_ + 1e-9);
        const double cut_db = std::clamp(kDuckRatio * (env_db - kDuckThresholdDb), 0.0, kDuckMaxDb);
        duck_.set_target(static_cast<float>(std::pow(10.0, -cut_db / 20.0)), duck_ramp_ms_);
    }
    const double key = std::max(std::abs(key_left), std::abs(key_right));
    env_ += (key > env_ ? attack_ : release_coef_) * (key - env_);

    double send[2] = {in_left, in_right};
    for (std::size_t ch = 0; ch < 2; ++ch) {
        auto& f = send_filters_[ch];
        send[ch] = f[2].process(f[1].process(f[0].process(send[ch], hp_), hp_), lp_);
    }
    const auto sp = space_.process(send[0], send[1], predelay_);
    const double l = sp.lateL + kEarlyGain * sp.earlyL, r = sp.lateR + kEarlyGain * sp.earlyR;
    const double mid = 0.5 * (l + r) * kMidGain, side = 0.5 * (l - r);
    const double g = duck_.next();
    out_left = g * (mid + side);
    out_right = g * (mid - side);
}

} // namespace xfade::fx
