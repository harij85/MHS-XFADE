#pragma once

// VirtualVca — a click-free, stereo-linked gain stage (DJ mixer brief §4).
//
// Every gain in XFADE (input trim, channel faders, band gains, FX sends) goes through one of these,
// so a gain can never jump. Behaviour:
//   - set_target() starts a straight-line ramp from the *current* gain (never from the previous
//     target), so reversing a fader mid-ramp is seamless. Re-sending the same target is a no-op,
//     so a ramp always completes even when a host repeats the value every block.
//   - When the ramp finishes the gain equals the target exactly (endpoints are exact).
//   - Targets are clamped to [0, kMaxGain]; a non-finite target is ignored and the last valid one kept.
//   - Both channels always get the same gain, so the stereo image never shifts.
//
// prepare() is control-thread; everything else is real-time safe (no allocation, no locks).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace xfade::dsp {

class VirtualVca {
public:
    // POC is attenuation-only (brief §5/§6): a VCA can cut or pass, never boost.
    static constexpr float kMaxGain = 1.0f;

    void prepare(double sample_rate) noexcept { sample_rate_ = sample_rate > 0.0 ? sample_rate : 48000.0; }

    // Jump straight to a gain (initialisation only; never while audio is playing).
    void snap(float gain) noexcept {
        if (!std::isfinite(gain)) return;
        gain_ = target_ = std::clamp(gain, 0.0f, kMaxGain);
        step_ = 0.0f;
        remaining_ = 0;
    }

    // Ramp from the current gain to `gain` over `ramp_ms` milliseconds (0 ms = one sample).
    void set_target(float gain, float ramp_ms) noexcept {
        if (!std::isfinite(gain) || !std::isfinite(ramp_ms)) return; // keep the last valid target
        const float clamped = std::clamp(gain, 0.0f, kMaxGain);
        // Hosts re-send unchanged values every block. Restarting the ramp each time would stop it
        // ever finishing (and an endpoint would never land exactly), so keep the ramp in progress.
        if (clamped == target_) return;
        target_ = clamped;
        remaining_ = std::max<std::uint32_t>(
            1, static_cast<std::uint32_t>(std::lround(std::max(0.0f, ramp_ms) * 1e-3 * sample_rate_)));
        step_ = (target_ - gain_) / static_cast<float>(remaining_);
    }

    // Convenience: target in dB (e.g. an input trim of -1 dB).
    void set_target_db(float db, float ramp_ms) noexcept { set_target(std::pow(10.0f, db / 20.0f), ramp_ms); }
    void snap_db(float db) noexcept { snap(std::pow(10.0f, db / 20.0f)); }

    // Advance one sample and return the gain to apply to it.
    float next() noexcept {
        if (remaining_ > 0) {
            --remaining_;
            gain_ = remaining_ == 0 ? target_ : gain_ + step_; // land exactly on the target
        }
        return gain_;
    }

    // Apply the (ramping) gain to a stereo block in place.
    void process(float* left, float* right, std::size_t frames) noexcept {
        for (std::size_t i = 0; i < frames; ++i) {
            const float g = next();
            left[i] *= g;
            right[i] *= g;
        }
    }

    float gain() const noexcept { return gain_; }
    float target() const noexcept { return target_; }
    bool settled() const noexcept { return remaining_ == 0; }

private:
    double sample_rate_ = 48000.0;
    float gain_ = 1.0f;
    float target_ = 1.0f;
    float step_ = 0.0f;
    std::uint32_t remaining_ = 0;
};

} // namespace xfade::dsp
