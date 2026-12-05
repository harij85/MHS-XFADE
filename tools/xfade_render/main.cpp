// xfade_render — offline, deterministic benchmark renderer.
//
// Renders a frozen benchmark spec (benchmarks/<id>/spec.ini) in host-sized blocks and writes:
//   <out>/baseline.wav   conventional equal-power crossfade (reference; its hash is frozen)
//   <out>/protected.wav  input trim -> equal-power crossfade -> true-peak limiter
//   <out>/xfade.wav      the complete XfadeEngine (strategy from the spec, seed 1) — the instrument itself
//   <out>/bridge.wav     the generated Bridge material alone, as heard
//   <out>/metrics.json   peak, true peak, clipping and limiter activity, per timeline region
//
// Usage: xfade_render <spec.ini> <out_dir> [--root <repo_root>]

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "audio_file.hpp"
#include "bridge_metrics.hpp"
#include "benchmark_spec.hpp"
#include "render_report.hpp"
#include "renders.hpp"
#include "timeline.hpp"

namespace fs = std::filesystem;
using namespace xfade;

namespace {

int run(const fs::path& spec_path, const fs::path& out_dir, const fs::path& root) {
    const tools::BenchmarkSpec spec = tools::load_benchmark_spec(spec_path, root);

    // Load exactly the stretch of each track the benchmark timeline covers.
    const double length_s = spec.pre_roll_s + spec.fade_s + spec.post_roll_s;
    const auto a = tools::read_stereo_clip(spec.a_file, spec.a_out_s - spec.pre_roll_s, length_s);
    const auto b = tools::read_stereo_clip(spec.b_file, spec.b_in_s - spec.pre_roll_s, length_s);
    if (a.sample_rate != b.sample_rate)
        throw std::runtime_error("sample rates differ (" + std::to_string(a.sample_rate) + " vs " +
                                 std::to_string(b.sample_rate) + "); convert benchmark audio first");
    const auto timeline = render::Timeline::from_spec(spec, a.sample_rate, a.frames());

    // Render both chains and measure them.
    const auto baseline = render::render_baseline(timeline, a, b, static_cast<std::size_t>(spec.block_size));
    const auto protect = render::render_protected(timeline, a, b, spec);
    const auto baseline_report = render::measure(baseline, timeline);
    const auto protected_report = render::measure(protect.audio, timeline, &protect.limiter_gain);
    const std::uint64_t seed = 1;
    const auto xfade_render = render::render_engine(timeline, a, b, spec, seed);
    const auto xfade_report = render::measure(xfade_render.audio, timeline, &xfade_render.limiter_gain);
    const auto bridge = render::measure_bridge(a, b, xfade_render.bridge, xfade_render.audio, timeline);

    fs::create_directories(out_dir);
    tools::write_stereo_wav(out_dir / "baseline.wav", baseline);
    tools::write_stereo_wav(out_dir / "protected.wav", protect.audio);
    tools::write_stereo_wav(out_dir / "xfade.wav", xfade_render.audio);
    tools::write_stereo_wav(out_dir / "bridge.wav", xfade_render.bridge);

    std::ofstream json(out_dir / "metrics.json");
    json << "{\n"
         << "  \"benchmark\": \"" << spec.name << "\",\n"
         << "  \"sample_rate\": " << timeline.sample_rate << ",\n"
         << "  \"block_size\": " << spec.block_size << ",\n"
         << "  \"frames\": " << timeline.frames << ",\n"
         << "  \"input_trim_db\": " << spec.input_trim_db << ",\n"
         << "  \"ceiling_dbtp\": " << spec.ceiling_dbtp << ",\n"
         << "  \"limiter_latency_samples\": " << protect.limiter_latency << ",\n";
    render::write_report_json(json, "baseline_equal_power", baseline_report);
    json << ",\n";
    render::write_report_json(json, "protected_true_peak", protected_report);
    json << ",\n";
    render::write_report_json(json, "xfade_engine", xfade_report);
    json << ",\n  \"xfade_strategy\": \"" << xfade_render.strategy << "\",\n"
         << "  \"xfade_seed\": " << xfade_render.seed << ",\n"
         << "  \"bridge\": {\"contribution\": " << bridge.contribution << ", \"novelty\": " << bridge.novelty
         << ", \"mfcc_distance_bridge_a\": " << bridge.distance_bridge_a << ", \"mfcc_distance_bridge_b\": "
         << bridge.distance_bridge_b << ", \"mfcc_distance_a_b\": " << bridge.distance_a_b << "}\n}\n";

    std::cout << spec.name << ": baseline " << baseline_report.true_peak_dbtp[render::kWhole] << " dBTP ("
              << baseline_report.stats[render::kWhole].clipped() << " clipped) -> protected "
              << protected_report.true_peak_dbtp[render::kWhole] << " dBTP ("
              << protected_report.stats[render::kWhole].clipped() << " clipped), max gain reduction "
              << protected_report.max_gain_reduction_db[render::kWhole] << " dB\n"
              << "  xfade (" << xfade_render.strategy << "): " << xfade_report.true_peak_dbtp[render::kWhole] << " dBTP ("
              << xfade_report.stats[render::kWhole].clipped() << " clipped), fade GR "
              << xfade_report.max_gain_reduction_db[render::kFade] << " dB; Bridge contribution "
              << 100.0 * bridge.contribution << "%, novelty " << bridge.novelty << "\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: xfade_render <spec.ini> <out_dir> [--root <repo_root>]\n";
        return 2;
    }
    fs::path root = fs::current_path();
    for (int i = 3; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--root") root = argv[i + 1];
    try {
        return run(argv[1], argv[2], root);
    } catch (const std::exception& e) {
        std::cerr << "xfade_render: " << e.what() << "\n";
        return 1;
    }
}
