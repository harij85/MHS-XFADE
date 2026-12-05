#include "render_report.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "xfade/dsp/true_peak_meter.hpp"

namespace xfade::render {

namespace {

constexpr double kReductionThreshold = 0.98855; // -0.1 dB

std::string hex(std::uint64_t value) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(value));
    return text;
}

} // namespace

RenderReport measure(const tools::StereoAudio& audio, const Timeline& timeline,
                     const std::vector<double>* limiter_gain) {
    RenderReport report;
    report.has_limiter = limiter_gain != nullptr;

    dsp::TruePeakMeter meters[4];
    for (auto& meter : meters) meter.prepare();
    double min_gain[4] = {1.0, 1.0, 1.0, 1.0};

    for (std::size_t i = 0; i < audio.frames(); ++i) {
        const Region region = timeline.region(i);
        for (const int r : {static_cast<int>(region), static_cast<int>(kWhole)}) {
            report.stats[r].add(audio.left(i));
            report.stats[r].add(audio.right(i));
            meters[r].add(audio.left(i), audio.right(i));
            if (limiter_gain) {
                const double g = (*limiter_gain)[i];
                min_gain[r] = std::min(min_gain[r], g);
                if (g < kReductionThreshold) ++report.frames_reduced[r];
            }
        }
    }
    for (int r = 0; r < 4; ++r) {
        meters[r].flush();
        report.true_peak_dbtp[r] = meters[r].peak_dbtp();
        report.max_gain_reduction_db[r] = -20.0 * std::log10(min_gain[r]);
    }
    return report;
}

void write_report_json(std::ostream& out, const std::string& name, const RenderReport& report) {
    const auto& whole = report.stats[kWhole];
    out << "  \"" << name << "\": {\n"
        << "    \"peak_dbfs\": " << whole.peak_dbfs() << ",\n"
        << "    \"true_peak_dbtp\": " << report.true_peak_dbtp[kWhole] << ",\n"
        << "    \"non_finite_samples\": " << whole.non_finite() << ",\n"
        << "    \"clipped_samples\": " << whole.clipped() << ",\n";
    if (report.has_limiter)
        out << "    \"max_gain_reduction_db\": " << report.max_gain_reduction_db[kWhole] << ",\n"
            << "    \"frames_reduced_over_0_1_db\": " << report.frames_reduced[kWhole] << ",\n";
    for (int r = 0; r < 3; ++r) {
        out << "    \"" << kRegionNames[r] << "\": {\"peak_dbfs\": " << report.stats[r].peak_dbfs()
            << ", \"true_peak_dbtp\": " << report.true_peak_dbtp[r]
            << ", \"clipped_samples\": " << report.stats[r].clipped();
        if (report.has_limiter)
            out << ", \"max_gain_reduction_db\": " << report.max_gain_reduction_db[r]
                << ", \"frames_reduced_over_0_1_db\": " << report.frames_reduced[r];
        out << "},\n";
    }
    out << "    \"output_hash\": \"" << hex(whole.hash()) << "\"\n"
        << "  }";
}

} // namespace xfade::render
