// xfade_render: offline, deterministic benchmark renderer.
//
// Sprint 0: renders the conventional equal-power crossfade baseline for a frozen benchmark spec,
// processing in fixed host-sized blocks, and writes <out>/baseline.wav and <out>/metrics.json.
//
// Usage: xfade_render <spec.ini> <out_dir> [--root <repo_root>]

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../common/benchmark_spec.hpp"
#include "xfade/diagnostics/signal_stats.hpp"
#include "xfade/dsp/crossfade.hpp"

namespace fs = std::filesystem;
using xfade::tools::BenchmarkSpec;

namespace {

struct StereoClip {
    std::vector<float> samples; // interleaved L/R
    int sample_rate = 0;
};

// Reads [start_s, start_s + length_s) of a file as interleaved stereo. Regions before the start of
// the file (negative start_s) or past EOF are silence.
StereoClip read_clip(const fs::path& path, double start_s, double length_s) {
    SF_INFO info{};
    SNDFILE* f = sf_open(path.c_str(), SFM_READ, &info);
    if (!f) throw std::runtime_error("cannot open " + path.string() + ": " + sf_strerror(nullptr));
    if (info.channels != 1 && info.channels != 2) {
        sf_close(f);
        throw std::runtime_error(path.string() + ": expected mono or stereo");
    }

    const auto start = static_cast<sf_count_t>(std::llround(start_s * info.samplerate));
    const auto frames = static_cast<sf_count_t>(std::llround(length_s * info.samplerate));
    StereoClip clip;
    clip.sample_rate = info.samplerate;
    clip.samples.assign(static_cast<size_t>(frames) * 2, 0.0f);

    const sf_count_t lead = start < 0 ? std::min(-start, frames) : 0; // silent frames before the file
    const sf_count_t to_read = frames - lead;
    if (to_read > 0 && sf_seek(f, std::max<sf_count_t>(start, 0), SEEK_SET) >= 0) {
        std::vector<float> buf(static_cast<size_t>(to_read) * info.channels);
        const sf_count_t got = sf_readf_float(f, buf.data(), to_read);
        for (sf_count_t i = 0; i < got; ++i) {
            const float l = buf[static_cast<size_t>(i * info.channels)];
            const float r = info.channels == 2 ? buf[static_cast<size_t>(i * 2 + 1)] : l;
            clip.samples[static_cast<size_t>((lead + i) * 2)] = l;
            clip.samples[static_cast<size_t>((lead + i) * 2 + 1)] = r;
        }
    }
    sf_close(f);
    return clip;
}

void write_wav(const fs::path& path, const std::vector<float>& interleaved, int sample_rate) {
    SF_INFO info{};
    info.samplerate = sample_rate;
    info.channels = 2;
    info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
    SNDFILE* f = sf_open(path.c_str(), SFM_WRITE, &info);
    if (!f) throw std::runtime_error("cannot write " + path.string());
    sf_writef_float(f, interleaved.data(), static_cast<sf_count_t>(interleaved.size() / 2));
    sf_close(f);
}

int run(const fs::path& spec_path, const fs::path& out_dir, const fs::path& root) {
    const BenchmarkSpec spec = xfade::tools::load_benchmark_spec(spec_path, root);

    const double total_s = spec.pre_roll_s + spec.fade_s + spec.post_roll_s;
    const StereoClip a = read_clip(spec.a_file, spec.a_out_s - spec.pre_roll_s, total_s);
    const StereoClip b = read_clip(spec.b_file, spec.b_in_s - spec.pre_roll_s, total_s);
    if (a.sample_rate != b.sample_rate)
        throw std::runtime_error("sample rates differ (" + std::to_string(a.sample_rate) + " vs " +
                                 std::to_string(b.sample_rate) + "); convert benchmark audio first");

    const int sr = a.sample_rate;
    const size_t frames = a.samples.size() / 2;
    const auto fade_start = static_cast<size_t>(std::llround(spec.pre_roll_s * sr));
    const auto fade_len = static_cast<size_t>(std::llround(spec.fade_s * sr));

    std::vector<float> out(frames * 2, 0.0f);
    xfade::diagnostics::SignalStats stats;
    // Per-region stats separate clipping already present in the sources (pre/post roll) from
    // clipping the transition itself introduces (fade).
    xfade::diagnostics::SignalStats region[3]; // 0 pre-roll (A only), 1 fade, 2 post-roll (B only)
    const size_t fade_end = fade_start + fade_len;

    // Process in host-sized blocks so later sprints can drop the real engine in unchanged.
    const auto block = static_cast<size_t>(spec.block_size);
    for (size_t block_start = 0; block_start < frames; block_start += block) {
        const size_t block_end = std::min(frames, block_start + block);
        for (size_t i = block_start; i < block_end; ++i) {
            double pos = 0.0;
            if (i >= fade_start) pos = static_cast<double>(i - fade_start) / static_cast<double>(fade_len);
            // B is silent before the fade starts, as it would be on an un-faded-up channel.
            const auto g = xfade::dsp::equal_power_gains(static_cast<float>(pos));
            for (size_t ch = 0; ch < 2; ++ch) {
                const float s = g.a * a.samples[i * 2 + ch] + g.b * b.samples[i * 2 + ch];
                out[i * 2 + ch] = s;
                stats.add(s);
                region[i < fade_start ? 0 : i < fade_end ? 1 : 2].add(s);
            }
        }
    }

    fs::create_directories(out_dir);
    write_wav(out_dir / "baseline.wav", out, sr);

    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(stats.hash()));
    std::ofstream m(out_dir / "metrics.json");
    m << "{\n"
      << "  \"benchmark\": \"" << spec.name << "\",\n"
      << "  \"render\": \"baseline_equal_power\",\n"
      << "  \"sample_rate\": " << sr << ",\n"
      << "  \"block_size\": " << spec.block_size << ",\n"
      << "  \"frames\": " << frames << ",\n"
      << "  \"peak_dbfs\": " << stats.peak_dbfs() << ",\n"
      << "  \"non_finite_samples\": " << stats.non_finite() << ",\n"
      << "  \"clipped_samples\": " << stats.clipped() << ",\n";
    const char* region_names[3] = {"pre_roll", "fade", "post_roll"};
    for (int r = 0; r < 3; ++r)
        m << "  \"" << region_names[r] << "\": {\"peak_dbfs\": " << region[r].peak_dbfs()
          << ", \"clipped_samples\": " << region[r].clipped() << "},\n";
    m << "  \"output_hash\": \"" << hash << "\"\n"
      << "}\n";

    std::cout << spec.name << ": " << frames << " frames @ " << sr << " Hz, peak "
              << stats.peak_dbfs() << " dBFS, non-finite " << stats.non_finite() << ", clipped "
              << stats.clipped() << ", hash " << hash << "\n";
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
