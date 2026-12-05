#include "xfade/fx/spectral_processor.hpp"

#include "xfade/features/feature_schema.hpp"

namespace xfade::fx {

using genesis::timefield::BandSplitter;
using genesis::timefield::butterworth;
using genesis::timefield::Section;

void SpectralProcessor::prepare(double sample_rate) noexcept {
    // Exactly as Genesis's band network sets its crossovers: Butterworth LP / HP / AP sections from the
    // same prewarped prototype, so LP^2 + HP^2 = AP holds digitally (Linkwitz–Riley 4th order).
    for (std::size_t k = 0; k < features::kBandSplitsHz.size(); ++k) {
        const double hz = features::kBandSplitsHz[k];
        splitter_.lowPass[k] = butterworth(Section::LowPass, hz, sample_rate);
        splitter_.highPass[k] = butterworth(Section::HighPass, hz, sample_rate);
        splitter_.allPass[k] = butterworth(Section::AllPass, hz, sample_rate);
    }
    for (auto& g : gains_) {
        g.prepare(sample_rate);
        g.snap(1.0f);
    }
    engage_.prepare(sample_rate);
    engage_.snap(0.0f);
    reset();
}

void SpectralProcessor::reset() noexcept { splitter_.clear(); }

void SpectralProcessor::set_band_gain(int band, float gain, float ramp_ms) noexcept {
    if (band < 0 || band >= kBands) return;
    gains_[static_cast<std::size_t>(band)].set_target(gain, ramp_ms); // VirtualVca: clamped to [0, 1]
}

void SpectralProcessor::process(float* left, float* right, std::size_t frames) noexcept {
    // Engage while any band is (or is heading) below unity; release once all are back at unity.
    bool all_unity = true;
    for (const auto& g : gains_) all_unity = all_unity && g.target() == 1.0f && g.gain() == 1.0f;
    engage_.set_target(all_unity ? 0.0f : 1.0f, kEngageMs);

    std::array<double, BandSplitter::kMaxBands> gain{}, out{};
    for (std::size_t i = 0; i < frames; ++i) {
        for (int b = 0; b < kBands; ++b) gain[static_cast<std::size_t>(b)] = gains_[static_cast<std::size_t>(b)].next();
        double sum_l = 0.0, sum_r = 0.0;
        // The filters always run, so their state is warm whenever the processed path is engaged.
        splitter_.shape(0, left[i], kBands, gain, phase_off_, phase_c_, out);
        for (int b = 0; b < kBands; ++b) sum_l += out[static_cast<std::size_t>(b)];
        splitter_.shape(1, right[i], kBands, gain, phase_off_, phase_c_, out);
        for (int b = 0; b < kBands; ++b) sum_r += out[static_cast<std::size_t>(b)];

        const float mix = engage_.next();
        if (mix == 0.0f) continue; // bypassed: leave the dry sample untouched (bit-exact)
        left[i] = static_cast<float>(left[i] + (sum_l - left[i]) * mix);
        right[i] = static_cast<float>(right[i] + (sum_r - right[i]) * mix);
    }
}

} // namespace xfade::fx
