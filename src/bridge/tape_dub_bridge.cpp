#include "xfade/bridge/tape_dub_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::bridge {

void TapeDubBridge::prepare(double sample_rate) {
    echo_.prepare(sample_rate);
    space_.prepare(sample_rate);
    for (auto* vca : {&send_, &echo_return_, &space_return_, &echo_to_space_}) vca->prepare(sample_rate);
    reset();
}

void TapeDubBridge::reset() noexcept {
    echo_.reset();
    space_.reset();
    send_.snap(0.0f);
    send_open_ = false;
    apply_dial();
    for (auto* vca : {&echo_return_, &space_return_, &echo_to_space_}) vca->snap(vca->target());
    energy_ = {};
}

void TapeDubBridge::set_tempo_path(double from_period, double to_period) noexcept {
    echo_.set_tempo_path(from_period, to_period);
    space_.set_beat(echo_.beat_samples());
}

void TapeDubBridge::set_send(bool open) noexcept {
    if (open == send_open_) return;
    send_open_ = open;
    send_.set_target(open ? 1.0f : 0.0f, kSendRampMs);
    space_.set_freeze(!open); // the throw: what the space caught hangs on
}

void TapeDubBridge::set_space(float s) noexcept {
    if (!std::isfinite(s)) return;
    dial_ = std::clamp(s, 0.0f, 1.0f);
    apply_dial();
}

void TapeDubBridge::apply_dial() noexcept {
    const double angle = 0.5 * std::numbers::pi * static_cast<double>(dial_);
    echo_return_.set_target(static_cast<float>(std::cos(angle)), kDialRampMs);
    space_return_.set_target(static_cast<float>(kSpaceTrim * std::sin(angle)), kDialRampMs);
    echo_to_space_.set_target(static_cast<float>(kEchoToSpaceMin + (1.0 - kEchoToSpaceMin) * dial_), kDialRampMs);
}

void TapeDubBridge::process(const float* in_left, const float* in_right, float* out_left, float* out_right,
                            std::size_t frames) noexcept {
    for (std::size_t i = 0; i < frames; ++i) {
        const double g = send_.next();
        const double sl = g * static_cast<double>(in_left[i]), sr = g * static_cast<double>(in_right[i]);
        double el, er;
        echo_.process(sl, sr, el, er);
        const double ge = echo_return_.next(), gs = space_return_.next(), gx = echo_to_space_.next();
        // The space ducks under what is heard in front of it: the dry send and the repeats as returned.
        double spl, spr;
        space_.process(kDrySpaceSend * sl + gx * el, kDrySpaceSend * sr + gx * er, sl + ge * el, sr + ge * er, spl, spr);
        const double el_out = ge * el, er_out = ge * er, sl_out = gs * spl, sr_out = gs * spr;
        energy_.echo += el_out * el_out + er_out * er_out;
        energy_.space += sl_out * sl_out + sr_out * sr_out;
        out_left[i] = static_cast<float>(el_out + sl_out);
        out_right[i] = static_cast<float>(er_out + sr_out);
    }
}

} // namespace xfade::bridge
