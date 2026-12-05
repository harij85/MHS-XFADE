// xfade_calibrate — measure how XFADE's actuators move a track pair's latent state (latent brief §8.2).
//
//   xfade_calibrate <spec.ini> <model.txt> <sensitivity_out.txt> [--root .]
//
// Offline, never in the audio callback. For each operating point (fader u = 0.3 / 0.5 / 0.7) and each of
// three segments of the fixture's overlap, the real XfadeEngine (strategy None, so only the actuators
// act) renders 3 s with every actuator at the base cut (-3 dB) except one nudged by +-delta; the last 2 s
// of output are measured with XFADE's own FeatureExtractor and projected into the pair's PCA model.
// Central differences give J (latent units per dB), averaged over the 9 operating points.
//
// Reports, as evidence for LATENT_DSP_MAPPING: column norms (what each actuator can move), the
// conditioning of J^T J, how many latent directions are controllable at all, repeatability across the
// 9 points, and a half-delta linearity check.

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include "audio_file.hpp"
#include "benchmark_spec.hpp"
#include "xfade/engine/xfade_engine.hpp"
#include "xfade/features/feature_extractor.hpp"
#include "xfade/latent/latent_controller.hpp"
#include "xfade/latent/pca_model.hpp"
#include "xfade/latent/sensitivity_io.hpp"

namespace fs = std::filesystem;
using namespace xfade;

namespace {

constexpr double kBaseDb = -3.0, kDeltaDb = 1.5;
constexpr double kSegmentS = 3.0, kSettleS = 1.0;
const char* kActuatorNames[latent::kActuators] = {"A low", "A lowmid", "A highmid", "A high", "A width",
                                                   "B low", "B lowmid", "B highmid", "B high", "B width"};

struct Clip {
    tools::StereoAudio a, b;
    int rate = 0;
};

// Mean latent state of the engine output for one segment, fader held at u, with the given offsets.
latent::LatentVector measure(const Clip& clip, std::size_t start, float u, const latent::Offsets& offsets,
                             const latent::PcaModel& model) {
    auto engine = std::make_unique<engine::XfadeEngine>();
    engine->set_strategy(transition::Strategy::None);
    engine->prepare(clip.rate, engine::AnalysisMode::Live, 1); // no worker started: actuators only
    engine->set_manual_offsets(&offsets);
    engine->set_fader_position(u);

    const auto frames = static_cast<std::size_t>(kSegmentS * clip.rate);
    tools::StereoAudio out;
    out.sample_rate = clip.rate;
    out.samples.assign(frames * 2, 0.0f);
    std::vector<float> al(128), ar(128), bl(128), br(128), ol(128), orr(128);
    for (std::size_t off = 0; off < frames; off += 128) {
        const std::size_t n = std::min<std::size_t>(128, frames - off);
        for (std::size_t k = 0; k < n; ++k) {
            const std::size_t i = std::min(start + off + k, clip.a.frames() - 1);
            al[k] = clip.a.left(i), ar[k] = clip.a.right(i), bl[k] = clip.b.left(i), br[k] = clip.b.right(i);
        }
        engine->process(al.data(), ar.data(), bl.data(), br.data(), ol.data(), orr.data(), n);
        for (std::size_t k = 0; k < n; ++k) {
            out.samples[(off + k) * 2] = ol[k];
            out.samples[(off + k) * 2 + 1] = orr[k];
        }
    }

    auto extractor = std::make_unique<features::FeatureExtractor>();
    extractor->prepare(clip.rate);
    std::vector<float> l(features::kWindowSize), r(features::kWindowSize);
    latent::LatentVector sum{};
    int count = 0;
    for (std::size_t end = static_cast<std::size_t>(kSettleS * clip.rate) + features::kWindowSize; end <= frames;
         end += features::kHopSize) {
        for (std::size_t k = 0; k < features::kWindowSize; ++k) {
            l[k] = out.left(end - features::kWindowSize + k);
            r[k] = out.right(end - features::kWindowSize + k);
        }
        features::FeatureFrame f;
        extractor->compute(l.data(), r.data(), end, f);
        latent::FeatureVector x;
        std::copy(f.values.begin(), f.values.end(), x.begin());
        latent::LatentVector z;
        model.project(x, z);
        for (std::size_t c = 0; c < model.k(); ++c) sum[c] += z[c];
        ++count;
    }
    for (auto& v : sum) v /= static_cast<float>(std::max(count, 1));
    return sum;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: xfade_calibrate <spec.ini> <model.txt> <sensitivity_out.txt> [--root .]\n";
        return 2;
    }
    fs::path root = fs::current_path();
    for (int i = 4; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--root") root = argv[i + 1];
    try {
        const auto spec = tools::load_benchmark_spec(argv[1], root);
        const auto model = latent::PcaModel::load(argv[2]);
        const double length = spec.pre_roll_s + spec.fade_s + spec.post_roll_s;
        Clip clip{tools::read_stereo_clip(spec.a_file, spec.a_out_s - spec.pre_roll_s, length),
                  tools::read_stereo_clip(spec.b_file, spec.b_in_s - spec.pre_roll_s, length), 0};
        clip.rate = clip.a.sample_rate;
        const auto fade_start = static_cast<std::size_t>(spec.pre_roll_s * clip.rate);
        const auto fade_len = static_cast<std::size_t>(spec.fade_s * clip.rate);
        const auto seg = static_cast<std::size_t>(kSegmentS * clip.rate);

        latent::Offsets base{};
        base.fill(static_cast<float>(kBaseDb));
        const std::size_t k = model.k();
        std::vector<latent::Sensitivity> estimates;
        for (float u : {0.3f, 0.5f, 0.7f})
            for (double where : {0.15, 0.45, 0.75}) {
                const std::size_t start = std::min(fade_start + static_cast<std::size_t>(where * fade_len), clip.a.frames() - seg);
                estimates.push_back(latent::estimate_sensitivity(
                    [&](const latent::Offsets& o) { return measure(clip, start, u, o, model); }, base, kDeltaDb, k));
            }
        // Half-delta linearity check at the middle operating point.
        const std::size_t mid = std::min(fade_start + fade_len * 45 / 100, clip.a.frames() - seg);
        const auto half = latent::estimate_sensitivity(
            [&](const latent::Offsets& o) { return measure(clip, mid, 0.5f, o, model); }, base, kDeltaDb / 2.0, k);

        latent::SensitivityFile file;
        file.components = k;
        file.base_db = kBaseDb;
        file.delta_db = kDeltaDb;
        double spread_sum = 0.0, mag_sum = 0.0;
        for (std::size_t c = 0; c < k; ++c)
            for (std::size_t p = 0; p < latent::kActuators; ++p) {
                double mean = 0.0, var = 0.0;
                for (const auto& e : estimates) mean += e[c][p];
                mean /= static_cast<double>(estimates.size());
                for (const auto& e : estimates) var += (e[c][p] - mean) * (e[c][p] - mean);
                file.j[c][p] = mean;
                spread_sum += std::sqrt(var / static_cast<double>(estimates.size()));
                mag_sum += std::abs(mean);
            }
        double lin_diff = 0.0, lin_mag = 0.0;
        for (std::size_t c = 0; c < k; ++c)
            for (std::size_t p = 0; p < latent::kActuators; ++p) {
                lin_diff += std::abs(half[c][p] - estimates[4][c][p]);
                lin_mag += std::abs(estimates[4][c][p]);
            }

        // Conditioning and controllable directions: eigenvalues of J J^T (k x k).
        std::vector<double> jjt(k * k, 0.0), vectors;
        for (std::size_t a = 0; a < k; ++a)
            for (std::size_t b = 0; b < k; ++b)
                for (std::size_t p = 0; p < latent::kActuators; ++p) jjt[a * k + b] += file.j[a][p] * file.j[b][p];
        const auto eig = latent::symmetric_eigen(jjt, k, vectors);
        const double top = std::max(eig.front(), 1e-30);
        std::size_t controllable = 0;
        for (double e : eig) controllable += std::sqrt(std::max(e, 0.0) / top) > 0.05;

        latent::save_sensitivity(argv[3], file, spec.name + " operating points u=0.3/0.5/0.7 x 3 segments");
        std::cout << spec.name << ": J " << k << "x" << latent::kActuators << " written to " << argv[3] << "\n"
                  << "  repeatability (mean |sd| / mean |J| over 9 points): " << spread_sum / std::max(mag_sum, 1e-12) << "\n"
                  << "  half-delta linearity (relative difference): " << lin_diff / std::max(lin_mag, 1e-12) << "\n"
                  << "  singular values (sqrt eig J J^T):";
        for (double e : eig) std::cout << ' ' << std::sqrt(std::max(e, 0.0));
        std::cout << "\n  condition number: " << std::sqrt(top / std::max(eig.back(), 1e-30)) << ", controllable directions (> 5% of max): "
                  << controllable << " of " << k << "\n  column norms (latent units per dB):";
        for (std::size_t p = 0; p < latent::kActuators; ++p) {
            double n = 0.0;
            for (std::size_t c = 0; c < k; ++c) n += file.j[c][p] * file.j[c][p];
            std::cout << "\n    " << kActuatorNames[p] << ": " << std::sqrt(n);
        }
        std::cout << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "xfade_calibrate: " << e.what() << "\n";
        return 1;
    }
}
