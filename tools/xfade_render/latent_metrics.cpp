#include "latent_metrics.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "xfade/features/feature_extractor.hpp"

namespace xfade::render {

namespace {

// Features of the window ending at `end`; returns false for silence.
bool features_at(features::FeatureExtractor& x, const tools::StereoAudio& audio, std::size_t end,
                 std::vector<float>& l, std::vector<float>& r, latent::FeatureVector& out) {
    for (std::size_t k = 0; k < features::kWindowSize; ++k) {
        l[k] = audio.left(end - features::kWindowSize + k);
        r[k] = audio.right(end - features::kWindowSize + k);
    }
    features::FeatureFrame f;
    x.compute(l.data(), r.data(), end, f);
    std::copy(f.values.begin(), f.values.end(), out.begin());
    return f.signal_present;
}

} // namespace

TrackingMetrics measure_tracking(const tools::StereoAudio& a, const tools::StereoAudio& b, const tools::StereoAudio& output,
                                 const Timeline& timeline, const latent::PcaModel& model, latent::Trajectory trajectory) {
    // One extractor per signal: each keeps its own onset history, as a live listener would.
    auto xa = std::make_unique<features::FeatureExtractor>(), xb = std::make_unique<features::FeatureExtractor>(),
         xo = std::make_unique<features::FeatureExtractor>();
    for (auto* x : {xa.get(), xb.get(), xo.get()}) x->prepare(timeline.sample_rate);
    latent::LatentController paths; // only used for its trajectory definition (phi_c)
    paths.configure(model, nullptr);
    paths.set_trajectory(trajectory);

    std::vector<float> l(features::kWindowSize), r(features::kWindowSize);
    TrackingMetrics m;
    double sum = 0.0, reachable = 0.0, total = 0.0;
    const std::size_t first = timeline.fade_start + features::kWindowSize;
    const std::size_t last = std::min(timeline.frames, timeline.fade_start + timeline.fade_length);
    // Start the extractors a little before the fade so their onset state is warm.
    for (std::size_t end = timeline.fade_start; end + features::kHopSize <= last; end += features::kHopSize) {
        if (end < features::kWindowSize) continue;
        latent::FeatureVector fa, fb, fo;
        const bool ha = features_at(*xa, a, end, l, r, fa);
        const bool hb = features_at(*xb, b, end, l, r, fb);
        const bool ho = features_at(*xo, output, end, l, r, fo);
        if (end < first || !(ha && hb && ho)) continue;
        latent::LatentVector za, zb, zo;
        model.project(fa, za);
        model.project(fb, zb);
        model.project(fo, zo);
        const auto u = static_cast<float>(timeline.fader_position(end - features::kWindowSize / 2));
        double e = 0.0;
        for (std::size_t c = 0; c < model.k(); ++c) {
            const float phi = paths.progress(c, u);
            const double d = (1.0 - phi) * za[c] + phi * zb[c] - zo[c];
            e += d * d;
            m.mean_signed[c] += d;
            if (d < 0.0) reachable += d * d;
            total += d * d;
        }
        e = std::sqrt(e);
        sum += e;
        m.max_error = std::max(m.max_error, e);
        ++m.frames;
    }
    m.mean_error = m.frames ? sum / m.frames : 0.0;
    for (auto& v : m.mean_signed) v = m.frames ? v / m.frames : 0.0;
    m.reachable_share = total > 0.0 ? reachable / total : 0.0;
    return m;
}

} // namespace xfade::render
