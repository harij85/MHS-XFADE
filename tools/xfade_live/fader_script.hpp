#pragma once

// FaderScript — the deterministic "performer" for the G2 stress test (docs/ARCHITECTURE.md, Testing).
//
// A pure function of time: the same frame always gives the same fader state, so every stress run
// moves the mixer identically. It repeats a 60-second cycle that covers everything a performer does:
//
//    0 – 20 s   transition A -> B over 8 s (starting at 2 s), then hold B
//   20 – 40 s   transition B -> A over 8 s (starting at 22 s), then hold A
//   40 – 50 s   slow move to the centre and hold there (layering)
//   50 – 52 s   rapid reversals: end to end every 50 ms, fast-cut curve
//   52 – 54 s   cuts: toggle every 250 ms, fast-cut curve
//   54 – 60 s   back to A, conventional crossfade (Bypass mode) for the last 3 s

#include <cmath>
#include <cstdint>

#include "xfade/dsp/fader_curves.hpp"
#include "xfade/mixer/mixer_core.hpp"

namespace xfade::live {

struct FaderState {
    float position;
    dsp::FaderCurve curve;
    mixer::MixerMode mode;
};

inline FaderState fader_script(std::uint64_t frame, double sample_rate) noexcept {
    using dsp::FaderCurve;
    using mixer::MixerMode;
    const double t = std::fmod(static_cast<double>(frame) / sample_rate, 60.0);
    const auto ramp = [](double now, double start, double length, double from, double to) {
        const double p = std::fmin(std::fmax((now - start) / length, 0.0), 1.0);
        return static_cast<float>(from + (to - from) * p);
    };

    if (t < 20.0) return {ramp(t, 2.0, 8.0, 0.0, 1.0), FaderCurve::EqualPower, MixerMode::Manual};
    if (t < 40.0) return {ramp(t, 22.0, 8.0, 1.0, 0.0), FaderCurve::EqualPower, MixerMode::Manual};
    if (t < 50.0) return {ramp(t, 40.0, 4.0, 0.0, 0.5), FaderCurve::Dipped, MixerMode::Manual};
    if (t < 52.0) {
        const bool at_b = static_cast<int>((t - 50.0) / 0.05) % 2 == 1;
        return {at_b ? 1.0f : 0.0f, FaderCurve::FastCut, MixerMode::Manual};
    }
    if (t < 54.0) {
        const bool at_b = static_cast<int>((t - 52.0) / 0.25) % 2 == 1;
        return {at_b ? 1.0f : 0.0f, FaderCurve::FastCut, MixerMode::Manual};
    }
    return {0.0f, FaderCurve::EqualPower, t < 57.0 ? MixerMode::Manual : MixerMode::Bypass};
}

} // namespace xfade::live
