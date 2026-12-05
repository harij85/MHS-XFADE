// xfade_render: offline, deterministic benchmark renderer.
//
// Renders a frozen benchmark spec in fixed host-sized blocks and writes:
//   <out>/baseline.wav   plain equal-power crossfade (the reference; its hash is frozen)
//   <out>/protected.wav  the same through the true-peak limiter (ceiling_dbtp, latency-compensated)
//   <out>/metrics.json   sample peak, true peak, clipping and limiter gain reduction, per region
//
// Usage: xfade_render <spec.ini> <out_dir> [--root <repo_root>]

#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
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
#include "xfade/dsp/true_peak_limiter.hpp"
#include "xfade/dsp/true_peak_meter.hpp"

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

// Index 0..2 = pre-roll (A only), fade, post-roll (B only); 3 = whole render. Per-region figures
// separate what the sources already contain from what the transition introduces.
struct RenderReport {
    xfade::diagnostics::SignalStats whole;
    xfade::diagnostics::SignalStats region[3];
    double true_peak[4] = {};       // dBTP
    double max_reduction_db[4] = {}; // limiter gain reduction (protected render only)
    std::uint64_t reduced_frames[4] = {}; // frames with more than 0.1 dB reduction
};

template <typename RegionOf>
RenderReport analyse(const std::vector<float>& x, const std::vector<double>* gain, RegionOf region_of) {
    RenderReport r;
    xfade::dsp::TruePeakMeter meters[4];
    for (auto& mtr : meters) mtr.prepare();
    std::uint64_t reduced[4] = {};
    double min_gain[4] = {1.0, 1.0, 1.0, 1.0};
    const size_t frames = x.size() / 2;
    for (size_t i = 0; i < frames; ++i) {
        const int reg = region_of(i);
        for (size_t ch = 0; ch < 2; ++ch) {
            r.whole.add(x[i * 2 + ch]);
            r.region[reg].add(x[i * 2 + ch]);
        }
        meters[reg].add(x[i * 2], x[i * 2 + 1]);
        meters[3].add(x[i * 2], x[i * 2 + 1]);
        if (gain) {
            const double g = (*gain)[i];
            for (int k : {reg, 3}) {
                min_gain[k] = std::min(min_gain[k], g);
                if (g < 0.98855) ++reduced[k]; // -0.1 dB
            }
        }
    }
    for (int k = 0; k < 4; ++k) {
        meters[k].flush();
        r.true_peak[k] = meters[k].peak_dbtp();
        r.max_reduction_db[k] = -20.0 * std::log10(min_gain[k]);
        r.reduced_frames[k] = reduced[k];
    }
    return r;
}

void write_report(std::ostream& m, const char* name, const RenderReport& r, bool with_gain) {
    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(r.whole.hash()));
    m << "  \"" << name << "\": {\n"
      << "    \"peak_dbfs\": " << r.whole.peak_dbfs() << ",\n"
      << "    \"true_peak_dbtp\": " << r.true_peak[3] << ",\n"
      << "    \"non_finite_samples\": " << r.whole.non_finite() << ",\n"
      << "    \"clipped_samples\": " << r.whole.clipped() << ",\n";
    if (with_gain)
        m << "    \"max_gain_reduction_db\": " << r.max_reduction_db[3] << ",\n"
          << "    \"frames_reduced_over_0_1_db\": " << r.reduced_frames[3] << ",\n";
    const char* region_names[3] = {"pre_roll", "fade", "post_roll"};
    for (int k = 0; k < 3; ++k) {
        m << "    \"" << region_names[k] << "\": {\"peak_dbfs\": " << r.region[k].peak_dbfs()
          << ", \"true_peak_dbtp\": " << r.true_peak[k] << ", \"clipped_samples\": " << r.region[k].clipped();
        if (with_gain)
            m << ", \"max_gain_reduction_db\": " << r.max_reduction_db[k]
              << ", \"frames_reduced_over_0_1_db\": " << r.reduced_frames[k];
        m << "},\n";
    }
    m << "    \"output_hash\": \"" << hash << "\"\n"
      << "  }";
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

    const size_t fade_end = fade_start + fade_len;

    // Baseline: plain equal-power crossfade, processed in host-sized blocks.
    std::vector<float> baseline(frames * 2, 0.0f);
    const auto block = static_cast<size_t>(spec.block_size);
    for (size_t block_start = 0; block_start < frames; block_start += block) {
        const size_t block_end = std::min(frames, block_start + block);
        for (size_t i = block_start; i < block_end; ++i) {
            double pos = 0.0;
            if (i >= fade_start) pos = static_cast<double>(i - fade_start) / static_cast<double>(fade_len);
            // B is silent before the fade starts, as it would be on an un-faded-up channel.
            const auto g = xfade::dsp::equal_power_gains(static_cast<float>(pos));
            for (size_t ch = 0; ch < 2; ++ch)
                baseline[i * 2 + ch] = g.a * a.samples[i * 2 + ch] + g.b * b.samples[i * 2 + ch];
        }
    }

    // Protected: the baseline through the true-peak limiter, block by block, with its look-ahead
    // latency removed so both renders stay sample-aligned with the spec timeline.
    xfade::dsp::TruePeakLimiter limiter;
    limiter.set_ceiling_db(spec.ceiling_dbtp, true);
    limiter.prepare(sr);
    const size_t latency = limiter.latency_samples();
    std::vector<float> limited(frames * 2, 0.0f);
    std::vector<double> gain(frames, 1.0);
    {
        std::vector<float> in_l(block), in_r(block), out_l(block), out_r(block);
        for (size_t block_start = 0; block_start < frames + latency; block_start += block) {
            const size_t n = std::min(block, frames + latency - block_start);
            for (size_t k = 0; k < n; ++k) {
                const size_t i = block_start + k;
                in_l[k] = i < frames ? baseline[i * 2] : 0.0f; // zero tail flushes the look-ahead
                in_r[k] = i < frames ? baseline[i * 2 + 1] : 0.0f;
            }
            for (size_t k = 0; k < n; ++k) {
                limiter.process(in_l[k], in_r[k], out_l[k], out_r[k]);
                const size_t i = block_start + k;
                if (i >= latency) gain[i - latency] = limiter.take_min_gain();
            }
            for (size_t k = 0; k < n; ++k) {
                const size_t i = block_start + k;
                if (i < latency) continue;
                limited[(i - latency) * 2] = out_l[k];
                limited[(i - latency) * 2 + 1] = out_r[k];
            }
        }
    }

    const auto region_of = [&](size_t i) { return i < fade_start ? 0 : i < fade_end ? 1 : 2; };
    const RenderReport base_report = analyse(baseline, nullptr, region_of);
    const RenderReport lim_report = analyse(limited, &gain, region_of);

    fs::create_directories(out_dir);
    write_wav(out_dir / "baseline.wav", baseline, sr);
    write_wav(out_dir / "protected.wav", limited, sr);

    std::ofstream m(out_dir / "metrics.json");
    m << "{\n"
      << "  \"benchmark\": \"" << spec.name << "\",\n"
      << "  \"sample_rate\": " << sr << ",\n"
      << "  \"block_size\": " << spec.block_size << ",\n"
      << "  \"frames\": " << frames << ",\n"
      << "  \"ceiling_dbtp\": " << spec.ceiling_dbtp << ",\n"
      << "  \"limiter_latency_samples\": " << latency << ",\n";
    write_report(m, "baseline_equal_power", base_report, false);
    m << ",\n";
    write_report(m, "protected_true_peak", lim_report, true);
    m << "\n}\n";

    std::cout << spec.name << ": baseline " << base_report.whole.peak_dbfs() << " dBFS / "
              << base_report.true_peak[3] << " dBTP (" << base_report.whole.clipped() << " clipped); protected "
              << lim_report.whole.peak_dbfs() << " dBFS / " << lim_report.true_peak[3] << " dBTP ("
              << lim_report.whole.clipped() << " clipped), max GR " << lim_report.max_reduction_db[3]
              << " dB\n";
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
