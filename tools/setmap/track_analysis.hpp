#pragma once

// TrackAnalysis — what XFADE's own listener hears over one whole file (set map, Sprint 7S).
//
// The audio goes through the real IngestPort and Listener in host-sized blocks, exactly as
// xfade_features does, so every frame is a FeatureSchema v1 vector identical to what the live
// listener would produce. Alongside the features, each frame keeps the EdgeTracker's section and the
// tempo estimate at that moment; the set map summarises these per track.
//
// Host-side and offline only (libsndfile via tools/common). The audio stays on this machine; only
// the derived frames leave this module. Throws std::runtime_error if the file cannot be read.

#include <cstddef>
#include <filesystem>
#include <vector>

#include "xfade/features/edge_tracker.hpp"
#include "xfade/latent/pca_model.hpp"

namespace xfade::setmap {

struct FrameRecord {
    double time_s = 0.0;                    // window centre
    latent::FeatureVector values{};         // FeatureSchema v1
    features::Section section = features::Section::Silent;
    bool tempo_valid = false;
    double bpm = 0.0;
};

struct TrackAnalysis {
    std::filesystem::path file;
    double sample_rate = 0.0;
    double duration_s = 0.0;
    std::vector<FrameRecord> frames;        // one per 512-sample hop
};

TrackAnalysis analyse_track(const std::filesystem::path& file, std::size_t block = 128);

} // namespace xfade::setmap
