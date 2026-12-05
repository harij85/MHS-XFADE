#pragma once

// Measurements of the generated Bridge material over a render's fade region.
//
//   contribution  Bridge energy / output energy during the fade (how much of what is heard is new).
//   novelty       how far the Bridge's timbre (mean MFCC 1–8) is from the *nearer* of A and B, relative
//                 to how far A and B are from each other: 0 = a copy of one of them, ~1 = as different
//                 from both as they are from each other. Measured with XFADE's own FeatureExtractor.
// Neither is a quality score; listening decides quality.

#include <vector>

#include "audio_file.hpp"
#include "timeline.hpp"

namespace xfade::render {

struct BridgeMetrics {
    double contribution = 0.0;
    double novelty = 0.0;
    double distance_bridge_a = 0.0, distance_bridge_b = 0.0, distance_a_b = 0.0;
};

// bridge: the Bridge signal as heard (after its amount VCA), aligned with output.
BridgeMetrics measure_bridge(const tools::StereoAudio& a, const tools::StereoAudio& b, const tools::StereoAudio& bridge,
                             const tools::StereoAudio& output, const Timeline& timeline);

} // namespace xfade::render
