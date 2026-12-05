#pragma once

// Continuation render (Sprint 6N): what an artist would hear when track A finishes mid-set.
//
// A plays the 30 s before its benchmark exit point and then stops (the track "ends"); B plays
// throughout. The performer's fader (times after A's end): 0 for 30 s (the continuation alone),
// up to 0.5 over 10 s (blending into B), back to 0.15 over 5 s (pulling back: it continues), then
// to 1 over 10 s (fully on B: generation stops and its memory clears), held 5 s. Deterministic.

#include <cstdint>
#include <string>

#include "audio_file.hpp"
#include "benchmark_spec.hpp"
#include "xfade/generate/continuation.hpp"
#include "xfade/generate/continuation_model.hpp"

namespace xfade::render {

struct ContinuationRender {
    tools::StereoAudio audio;
    double track_end_s = 30.0;
    double started_s = -1.0;          // when generation began (seconds into the render)
    double stopped_s = -1.0;          // when it stopped (fader fully on B)
    bool cleared = false;             // back to Listening with the memory wiped by the end
    double source_rms_db = 0.0;       // A's last 9 s before it ended
    double continuation_rms_db = 0.0; // 5..25 s after the end (fader at 0: the continuation alone)
    double late_rms_db = 0.0;         // 20..28 s after the end
    std::uint64_t slices = 0, fallbacks = 0;
    double continued = 0.0;           // share of model choices that ran on from the previous slice
    generate::ContinuationModel::Scores scores;
    generate::Predictor predictor = generate::Predictor::EchoState;
};

ContinuationRender render_continuation(const tools::BenchmarkSpec& spec, generate::Continuation::Mode mode,
                                       generate::Continuation::Memory memory, std::uint64_t seed);

} // namespace xfade::render
