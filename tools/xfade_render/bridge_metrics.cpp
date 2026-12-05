#include "bridge_metrics.hpp"

#include <array>
#include <cmath>
#include <memory>

#include "xfade/features/feature_extractor.hpp"

namespace xfade::render {

namespace {

using Mfcc = std::array<double, 8>;

// Mean MFCC 1–8 over the frames in [first, last) that carry signal.
Mfcc mean_mfcc(const tools::StereoAudio& audio, std::size_t first, std::size_t last) {
    auto extractor = std::make_unique<features::FeatureExtractor>();
    extractor->prepare(audio.sample_rate);
    std::vector<float> l(features::kWindowSize), r(features::kWindowSize);
    Mfcc sum{};
    int frames = 0;
    for (std::size_t end = first + features::kWindowSize; end <= last; end += features::kHopSize) {
        for (std::size_t k = 0; k < features::kWindowSize; ++k) {
            l[k] = audio.left(end - features::kWindowSize + k);
            r[k] = audio.right(end - features::kWindowSize + k);
        }
        features::FeatureFrame f;
        extractor->compute(l.data(), r.data(), end, f);
        if (!f.signal_present) continue;
        for (std::size_t n = 0; n < 8; ++n) sum[n] += f.values[features::kMfcc1 + n];
        ++frames;
    }
    if (frames > 0)
        for (auto& v : sum) v /= frames;
    return sum;
}

double distance(const Mfcc& x, const Mfcc& y) {
    double d = 0.0;
    for (std::size_t n = 0; n < 8; ++n) d += (x[n] - y[n]) * (x[n] - y[n]);
    return std::sqrt(d);
}

} // namespace

BridgeMetrics measure_bridge(const tools::StereoAudio& a, const tools::StereoAudio& b, const tools::StereoAudio& bridge,
                             const tools::StereoAudio& output, const Timeline& timeline) {
    BridgeMetrics m;
    const std::size_t first = timeline.fade_start, last = std::min(timeline.frames, timeline.fade_start + timeline.fade_length);
    double e_bridge = 0.0, e_out = 0.0;
    for (std::size_t i = first; i < last; ++i) {
        e_bridge += double(bridge.left(i)) * bridge.left(i) + double(bridge.right(i)) * bridge.right(i);
        e_out += double(output.left(i)) * output.left(i) + double(output.right(i)) * output.right(i);
    }
    m.contribution = e_out > 0.0 ? e_bridge / e_out : 0.0;

    const Mfcc ma = mean_mfcc(a, first, last), mb = mean_mfcc(b, first, last), mbr = mean_mfcc(bridge, first, last);
    m.distance_bridge_a = distance(mbr, ma);
    m.distance_bridge_b = distance(mbr, mb);
    m.distance_a_b = distance(ma, mb);
    m.novelty = m.distance_a_b > 0.0 ? std::min(m.distance_bridge_a, m.distance_bridge_b) / m.distance_a_b : 0.0;
    return m;
}

} // namespace xfade::render
