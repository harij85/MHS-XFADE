#pragma once

// The signal chains xfade_render can run over a benchmark. Each processes the audio in host-sized
// blocks, exactly as a real-time callback would, so the same DSP objects run here and live.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "audio_file.hpp"
#include "benchmark_spec.hpp"
#include "timeline.hpp"

namespace xfade::render {

// Reference: the conventional equal-power crossfade, no trim, no protection.
// Its output hash is part of the frozen benchmark and must not change.
tools::StereoAudio render_baseline(const Timeline& timeline, const tools::StereoAudio& a,
                                   const tools::StereoAudio& b, std::size_t block_size);

struct ProtectedRender {
    tools::StereoAudio audio;
    std::vector<double> limiter_gain; // per frame, aligned with `audio`
    std::uint32_t limiter_latency = 0;  // removed from `audio` so it lines up with the timeline
};

// Gain-staged and protected (DJ mixer brief §4): input trim on A and B -> equal-power crossfade ->
// true-peak limiter at the spec's ceiling. The limiter's look-ahead latency is compensated.
ProtectedRender render_protected(const Timeline& timeline, const tools::StereoAudio& a,
                                 const tools::StereoAudio& b, const tools::BenchmarkSpec& spec);

} // namespace xfade::render
