#pragma once

// The benchmark timeline, in frames: pre-roll (A alone) | fade | post-roll (B alone).

#include <cmath>
#include <cstddef>

#include "benchmark_spec.hpp"

namespace xfade::render {

enum Region { kPreRoll = 0, kFade = 1, kPostRoll = 2, kWhole = 3 };
inline constexpr const char* kRegionNames[3] = {"pre_roll", "fade", "post_roll"};

struct Timeline {
    int sample_rate = 0;
    std::size_t frames = 0;
    std::size_t fade_start = 0;
    std::size_t fade_length = 1;

    static Timeline from_spec(const tools::BenchmarkSpec& spec, int sample_rate, std::size_t frames) {
        Timeline t;
        t.sample_rate = sample_rate;
        t.frames = frames;
        t.fade_start = static_cast<std::size_t>(std::llround(spec.pre_roll_s * sample_rate));
        t.fade_length = static_cast<std::size_t>(std::llround(spec.fade_s * sample_rate));
        return t;
    }

    // Crossfader position at a frame: 0 before the fade, ramping linearly to 1 at its end.
    double fader_position(std::size_t frame) const {
        if (frame < fade_start) return 0.0;
        return static_cast<double>(frame - fade_start) / static_cast<double>(fade_length);
    }

    Region region(std::size_t frame) const {
        if (frame < fade_start) return kPreRoll;
        return frame < fade_start + fade_length ? kFade : kPostRoll;
    }
};

} // namespace xfade::render
