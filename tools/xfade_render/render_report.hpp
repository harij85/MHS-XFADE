#pragma once

// Technical measurements of a render, per timeline region, for metrics.json and the benchmark gate.

#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "audio_file.hpp"
#include "timeline.hpp"
#include "xfade/diagnostics/signal_stats.hpp"

namespace xfade::render {

struct RenderReport {
    // Index by Region: kPreRoll, kFade, kPostRoll, kWhole.
    diagnostics::SignalStats stats[4];      // sample peak, clipping, non-finite, content hash
    double true_peak_dbtp[4] = {};
    // Limiter activity (only when a gain trace was supplied).
    bool has_limiter = false;
    double max_gain_reduction_db[4] = {};
    std::uint64_t frames_reduced[4] = {};   // frames with more than 0.1 dB of gain reduction
};

// Measures `audio`; pass the limiter's per-frame gain to include gain-reduction figures.
RenderReport measure(const tools::StereoAudio& audio, const Timeline& timeline,
                     const std::vector<double>* limiter_gain = nullptr);

// Writes one report as a JSON object member: "name": { ... } (no trailing comma).
void write_report_json(std::ostream& out, const std::string& name, const RenderReport& report);

} // namespace xfade::render
