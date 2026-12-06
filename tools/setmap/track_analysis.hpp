#pragma once

// TrackAnalysis — what XFADE's own listener hears over one whole file (set map, Sprint 7S).
//
// The audio goes through the real IngestPort and Listener in host-sized blocks, exactly as
// xfade_features does, so every frame is a FeatureSchema v1 vector identical to what the live
// listener would produce. Alongside the features, each frame keeps the EdgeTracker's section and the
// tempo estimate at that moment; the set map summarises these per track.
//
// A song made of stems is analysed as the artist chose it: the selected stems are summed in memory
// (mix_stems; each at its offset, never written to disk) and the sum goes through the listener.
//
// Host-side and offline only (libsndfile via tools/common). The audio stays on this machine; only
// the derived frames leave this module. Throws std::runtime_error if a file cannot be read.

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "audio_file.hpp"
#include "set_songs.hpp"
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
TrackAnalysis analyse_audio(const tools::StereoAudio& audio, const std::filesystem::path& label, std::size_t block = 128);

// Sums stems in memory, each starting at its offset. The first readable stem sets the sample rate;
// a stem at another rate, or one that cannot be read, is left out with a warning (no resampling).
// Throws std::runtime_error if no stem could be used.
tools::StereoAudio mix_stems(const std::vector<StemSpec>& stems, std::vector<std::string>& warnings);

} // namespace xfade::setmap
