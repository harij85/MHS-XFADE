#include "xfade/bridge/dub_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::bridge {

using genesis::timefield::FeedbackDelayNetwork;

void DubBridge::prepare(double sample_rate) {
    sample_rate_ = sample_rate;
    echo_.setCapacity(static_cast<std::size_t>(kMaxDelayS * sample_rate) + 8);
    space_.reserve(sample_rate);
    FeedbackDelayNetwork::Settings s;
    s.lines = 8;
    s.size = 1.2;
    s.t60Seconds = kSpaceT60S;
    s.damping = 0.5;
    s.crossoverHz = 3000.0;
    space_.configure(s);
    space_.setDiffusion(0.7);
    send_.prepare(sample_rate);
    send_.snap(0.0f);

    frame_ = {};
    frame_.feedback = std::min(kFeedback, kMaxFeedback); // XFADE's bound, inside Genesis's 0.95
    frame_.damping = 1.0 - std::exp(-2.0 * std::numbers::pi * kDampingHz / sample_rate);
    frame_.engage = 0.0; // the ADR-0019 loop stage stays off: a clean, linear echo
    reset();
}

void DubBridge::reset() noexcept {
    echo_.clear();
    space_.reset();
    space_.setFreeze(false);
    send_.snap(0.0f);
    send_open_ = false;
    space_held_ = false;
    energy_ = {};
    delay_ = delay_target_ = kFallbackDelayS * sample_rate_;
    glide_step_ = 0.0;
}

void DubBridge::set_tempo_path(double from_period, double to_period) noexcept {
    const double fallback = kFallbackDelayS * sample_rate_;
    const double max_delay = (kMaxDelayS - 0.01) * sample_rate_;
    const auto valid = [&](double p) { return std::isfinite(p) && p > 0.01 * sample_rate_; };
    // Echo one beat apart; very slow tempi echo every half beat so the delay fits.
    const auto fit = [&](double p) { while (p > max_delay) p *= 0.5; return p; };
    delay_ = valid(from_period) ? fit(from_period) : fallback;
    delay_target_ = valid(to_period) ? fit(to_period) : delay_;
    // Rate-limited glide: never a jump in delay time (DJ mixer brief §7).
    glide_step_ = (delay_target_ - delay_) / (kGlideSeconds * sample_rate_);
}

void DubBridge::set_send(bool open) noexcept {
    if (open == send_open_) return;
    send_open_ = open;
    send_.set_target(open ? 1.0f : 0.0f, kSendRampMs);
    // Open: the space fills (not frozen). Closed: freeze what was captured so it hangs in the air.
    space_.setFreeze(!open);
    space_held_ = !open;
}

void DubBridge::process(const float* in_left, const float* in_right, float* out_left, float* out_right,
                        std::size_t frames) noexcept {
    for (std::size_t i = 0; i < frames; ++i) {
        // Glide toward the target period, one tiny step per sample.
        if (glide_step_ != 0.0) {
            delay_ += glide_step_;
            if ((glide_step_ > 0.0 && delay_ >= delay_target_) || (glide_step_ < 0.0 && delay_ <= delay_target_)) {
                delay_ = delay_target_;
                glide_step_ = 0.0;
            }
        }
        frame_.delay = delay_;
        const float g = send_.next();
        const double sl = g * static_cast<double>(in_left[i]), sr = g * static_cast<double>(in_right[i]);
        // Input scaled by (1 - feedback): the echo's steady-state gain on sustained material is ~unity
        // instead of 1 / (1 - feedback) (+7 dB at 0.55), so the network never piles level on.
        const double in_scale = 1.0 - frame_.feedback;
        const double el = echo_.process(0, in_scale * sl, frame_);
        const double er = echo_.process(1, in_scale * sr, frame_);
        // Space is fed by the send and by the echoes, so the repeats themselves bloom.
        const auto sp = space_.process(sl + 0.5 * el, sr + 0.5 * er, 0.0);
        out_left[i] = static_cast<float>(el + kSpaceMix * (sp.lateL + 0.5 * sp.earlyL));
        out_right[i] = static_cast<float>(er + kSpaceMix * (sp.lateR + 0.5 * sp.earlyR));
        // Metering only (render metrics); the output lines above are untouched.
        const double space_l = kSpaceMix * (sp.lateL + 0.5 * sp.earlyL), space_r = kSpaceMix * (sp.lateR + 0.5 * sp.earlyR);
        energy_.echo += el * el + er * er;
        energy_.space += space_l * space_l + space_r * space_r;
    }
}

} // namespace xfade::bridge
