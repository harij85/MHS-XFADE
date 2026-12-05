// SpectralProcessor (Genesis BandSplitter): gate G4 reconstruction and band isolation.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

#include "xfade/fx/spectral_processor.hpp"

using xfade::fx::SpectralProcessor;

namespace {

constexpr double kFs = 48000.0;

// RMS gain (dB) of the processor for a sine at `hz`, measured after the filters settle.
double gain_db(SpectralProcessor& p, double hz) {
    p.reset();
    const std::size_t n = 48000;
    std::vector<float> l(n), r(n);
    for (std::size_t i = 0; i < n; ++i) l[i] = r[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * hz * i / kFs));
    std::vector<float> in = l;
    p.process(l.data(), r.data(), n);
    double si = 0.0, so = 0.0;
    for (std::size_t i = n / 2; i < n; ++i) {
        si += double(in[i]) * in[i];
        so += double(l[i]) * l[i];
    }
    return 10.0 * std::log10(so / si);
}

SpectralProcessor make(double fs = kFs) {
    SpectralProcessor p;
    p.prepare(fs);
    return p;
}

} // namespace

// G4: with the processed path engaged and all band gains at 1, the summed bands are flat within
// +-0.5 dB from 30 Hz to 18 kHz (the LR4 tree with allpass compensation is an allpass: ideally 0 dB).
// A band at 0.9999 keeps the processed path engaged while being 0.0009 dB from unity.
TEST(SpectralProcessor, G4ReconstructionIsFlat) {
    for (double fs : {44100.0, 48000.0}) {
        auto p = make(fs);
        p.set_band_gain(0, 0.9999f, 0.0f);
        double worst = 0.0;
        for (double hz = 30.0; hz <= 18000.0; hz *= 1.1) worst = std::max(worst, std::abs(gain_db(p, hz)));
        EXPECT_LE(worst, 0.5) << fs;
        EXPECT_LE(worst, 0.05) << "allpass sum should be essentially exact, fs " << fs;
    }
}

TEST(SpectralProcessor, ZeroLatencyImpulseHasEnergyAtTheStart) {
    auto p = make();
    p.set_band_gain(0, 0.9999f, 0.0f);
    std::vector<float> warm(4096, 0.0f), warm_r(4096, 0.0f);
    p.process(warm.data(), warm_r.data(), warm.size()); // let the 20 ms engage ramp finish
    std::vector<float> l(4096, 0.0f), r(4096, 0.0f);
    l[0] = r[0] = 1.0f;
    p.process(l.data(), r.data(), l.size());
    EXPECT_GT(std::abs(l[0]), 0.0f); // no added delay: the response starts at sample 0
    double energy = 0.0;
    for (float v : l) energy += double(v) * v;
    EXPECT_NEAR(energy, 1.0, 0.01); // allpass: energy preserved
}

TEST(SpectralProcessor, CuttingABandRemovesItsContent) {
    auto p = make();
    p.set_band_gain(SpectralProcessor::kLow, 0.0f, 0.0f);
    EXPECT_LT(gain_db(p, 60.0), -30.0);  // bass gone
    EXPECT_GT(gain_db(p, 2000.0), -0.5); // highs untouched
    p.set_band_gain(SpectralProcessor::kLow, 1.0f, 0.0f);
    p.set_band_gain(SpectralProcessor::kHigh, 0.0f, 0.0f);
    EXPECT_LT(gain_db(p, 10000.0), -30.0);
    EXPECT_GT(gain_db(p, 100.0), -0.5);
}

TEST(SpectralProcessor, GainsAreAttenuationOnlyAndRamped) {
    auto p = make();
    p.set_band_gain(0, 4.0f);
    EXPECT_EQ(p.band_target(0), 1.0f);
    p.set_band_gain(0, 0.0f, 10.0f); // 480-sample ramp
    std::vector<float> l(240, 0.0f), r(240, 0.0f);
    p.process(l.data(), r.data(), l.size());
    EXPECT_NEAR(p.band_gain(0), 0.5f, 0.01f); // halfway after half the ramp
}

// Unused EQ is transparent: every band at unity gives the dry input bit for bit (no phase rotation).
TEST(SpectralProcessor, BitExactBypassAtUnityAndCleanEngage) {
    auto p = make();
    std::vector<float> l(9600), r(9600);
    for (std::size_t i = 0; i < l.size(); ++i) l[i] = r[i] = static_cast<float>(0.7 * std::sin(0.05 * i) + 0.2 * std::sin(0.31 * i));
    auto dry = l;
    p.process(l.data(), r.data(), l.size());
    EXPECT_EQ(l, dry);
    EXPECT_EQ(p.engagement(), 0.0f);

    // Cut the bass: engages over 20 ms, then returning to unity releases back to bit-exact dry.
    p.set_band_gain(0, 0.0f);
    std::vector<float> a = dry, ar = dry;
    p.process(a.data(), ar.data(), a.size());
    EXPECT_EQ(p.engagement(), 1.0f);
    p.set_band_gain(0, 1.0f);
    std::vector<float> b = dry, br = dry;
    p.process(b.data(), br.data(), b.size()); // gain ramps back (30 ms), then the path releases (20 ms)
    std::vector<float> c = dry, cr = dry;
    p.process(c.data(), cr.data(), c.size()); // the release (20 ms) starts at this block, once all are unity
    EXPECT_EQ(p.engagement(), 0.0f);
    std::vector<float> d = dry, dr = dry;
    p.process(d.data(), dr.data(), d.size());
    EXPECT_EQ(d, dry); // fully released: bit-exact dry again
}
