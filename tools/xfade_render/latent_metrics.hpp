#pragma once

// How closely a render follows the latent target path, measured offline the same way for every variant
// (including V0, the engine without the latent layer), so variants compare fairly.
//
// For each analysis hop in the fade: A, B (inputs) and the rendered output are measured with XFADE's own
// FeatureExtractor and projected into the pair's PcaModel; the target is the trajectory at the fader
// position of that hop; the error is |z_target - z_output|. Tracking error is evidence of steering, not
// of musical quality — listening decides that.

#include <array>

#include "audio_file.hpp"
#include "timeline.hpp"
#include "xfade/latent/latent_controller.hpp"
#include "xfade/latent/pca_model.hpp"

namespace xfade::render {

struct TrackingMetrics {
    double mean_error = 0.0;
    double max_error = 0.0;
    int frames = 0;
    // Mean signed error per component (target - output): positive means the output sits *below* the
    // target there, which only a boost could fix (unreachable by design: the latent layer only cuts).
    std::array<double, latent::kMaxComponents> mean_signed{};
    double reachable_share = 0.0; // share of squared error in directions a cut can reduce (output above target)
};

TrackingMetrics measure_tracking(const tools::StereoAudio& a, const tools::StereoAudio& b, const tools::StereoAudio& output,
                                 const Timeline& timeline, const latent::PcaModel& model, latent::Trajectory trajectory);

} // namespace xfade::render
