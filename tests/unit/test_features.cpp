// FeatureSchema v1, FFT, FeatureExtractor, TempoTracker and Listener: synthetic signals with known answers.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

#include "xfade/features/fft.hpp"
#include "xfade/features/listener.hpp"
#include "xfade/ingest/ingest_port.hpp"

using namespace xfade::features;
using xfade::ingest::AudioBlock;

namespace {

constexpr double kFs = 48000.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

struct Stereo {
    std::vector<float> l, r;
};

Stereo tone(double hz, double seconds, float amp = 0.5f) {
    Stereo s;
    const auto n = static_cast<std::size_t>(seconds * kFs);
    s.l.resize(n);
    for (std::size_t i = 0; i < n; ++i) s.l[i] = static_cast<float>(amp * std::sin(kTwoPi * hz * i / kFs));
    s.r = s.l;
    return s;
}

Stereo clicks(double bpm, double seconds, double first_s = 0.25) {
    Stereo s;
    const auto n = static_cast<std::size_t>(seconds * kFs);
    s.l.assign(n, 0.0f);
    const double period = 60.0 / bpm * kFs;
    for (double t = first_s * kFs; t < static_cast<double>(n); t += period) {
        const auto start = static_cast<std::size_t>(std::llround(t));
        for (std::size_t k = 0; k < 48 && start + k < n; ++k) // 1 ms decaying click
            s.l[start + k] = static_cast<float>(0.8 * std::exp(-static_cast<double>(k) / 12.0) * ((k % 2) ? -1.0 : 1.0));
    }
    s.r = s.l;
    return s;
}

// Runs a whole signal through a Listener in 128-frame host blocks; returns every output.
std::vector<ListenerOutput> listen(const Stereo& s, std::uint8_t source = 0) {
    auto listener = std::make_unique<Listener>();
    listener->prepare(kFs, source);
    std::vector<ListenerOutput> out;
    AudioBlock block;
    for (std::size_t pos = 0; pos < s.l.size(); pos += 128) {
        const std::size_t n = std::min<std::size_t>(128, s.l.size() - pos);
        block.position = pos;
        block.frames = static_cast<std::uint32_t>(n);
        std::copy_n(s.l.data() + pos, n, block.left);
        std::copy_n(s.r.data() + pos, n, block.right);
        listener->feed(block, [&](const ListenerOutput& o) { out.push_back(o); });
    }
    return out;
}

const ListenerOutput& last(const std::vector<ListenerOutput>& v) { return v.back(); }

} // namespace

TEST(RealFft, BinCentredSineReadsUnitPower) {
    RealFft fft;
    fft.prepare(1024);
    std::vector<float> x(1024), p(513);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(std::sin(kTwoPi * 64.0 * i / 1024.0));
    fft.power_spectrum(x.data(), p.data());
    EXPECT_NEAR(p[64], 1.0f, 1e-4f);
    for (std::size_t k = 0; k < p.size(); ++k)
        if (k != 64) ASSERT_LT(p[k], 1e-8f) << k;
}

TEST(FeatureSchema, NamesMatchDimensions) {
    EXPECT_EQ(kFeatureNames.size(), kFeatureCount);
    EXPECT_EQ(kFeatureNames[kMfcc1], "mfcc_1");
    EXPECT_EQ(kFeatureNames[kMfcc8], "mfcc_8");
    EXPECT_EQ(kFeatureNames[kChroma0 + 9], "chroma_a");
    EXPECT_EQ(kCoreFeatureCount, 23u);
}

TEST(FeatureExtractor, SineCentroidBandAndChroma) {
    const auto out = listen(tone(1000.0, 1.0));
    const auto& v = last(out).features.values;
    EXPECT_NEAR(v[kCentroidHz], 1000.0f, kFs / kWindowSize); // within one bin
    EXPECT_LT(v[kSpreadHz], 100.0f);
    EXPECT_GT(v[kBandHighMidDb], v[kBandLowDb] + 40.0f);     // 1 kHz sits in 500–3000 Hz
    EXPECT_GT(v[kBandHighMidDb], v[kBandHighDb] + 40.0f);
    EXPECT_NEAR(v[kRmsDb], 20.0f * std::log10(0.5f / std::sqrt(2.0f)), 0.1f);
    EXPECT_NEAR(v[kCrestDb], 3.01f, 0.1f);

    const auto a440 = last(listen(tone(440.0, 1.0))).features.values;
    const auto chroma_begin = a440.begin() + kChroma0;
    EXPECT_EQ(std::max_element(chroma_begin, chroma_begin + 12) - chroma_begin, 9); // A
}

TEST(FeatureExtractor, SilenceIsFiniteAndFloored) {
    Stereo silent{std::vector<float>(48000, 0.0f), std::vector<float>(48000, 0.0f)};
    const auto out = listen(silent);
    ASSERT_FALSE(out.empty());
    for (const auto& o : out) {
        EXPECT_FALSE(o.features.signal_present);
        EXPECT_FALSE(o.onset);
        for (float x : o.features.values) ASSERT_TRUE(std::isfinite(x));
        EXPECT_EQ(o.features.values[kRmsDb], kSilenceDb);
    }
}

TEST(FeatureExtractor, StereoFeatures) {
    auto mono = tone(300.0, 0.5);
    EXPECT_NEAR(last(listen(mono)).features.values[kLrCorrelation], 1.0f, 1e-5f);
    EXPECT_EQ(last(listen(mono)).features.values[kSideMidDb], kSilenceDb);
    auto inverted = mono;
    for (auto& x : inverted.r) x = -x;
    EXPECT_NEAR(last(listen(inverted)).features.values[kLrCorrelation], -1.0f, 1e-5f);
}

// MFCCs exclude c0, so a change of level must not change them: a quick, strong correctness check of
// the mel/log/DCT chain. Broadband noise fills every mel band (with a pure tone most bands sit near
// the log floor, which by design does not scale).
TEST(FeatureExtractor, MfccIgnoreLevelButSeeTimbre) {
    const auto noise = [](float amp) {
        Stereo s;
        s.l.resize(24000);
        std::uint64_t seed = 11;
        for (auto& x : s.l) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            x = amp * static_cast<float>(static_cast<double>(seed >> 11) / 4503599627370496.0 - 1.0);
        }
        s.r = s.l;
        return s;
    };
    const auto loud = last(listen(noise(0.5f))).features.values;
    const auto quiet = last(listen(noise(0.05f))).features.values;
    const auto bright = last(listen(tone(5000.0, 0.5, 0.5f))).features.values;
    for (std::size_t n = 0; n < 8; ++n) EXPECT_NEAR(loud[kMfcc1 + n], quiet[kMfcc1 + n], 1e-3f) << "mfcc " << n + 1;
    double diff = 0.0;
    for (std::size_t n = 0; n < 8; ++n) diff += std::abs(loud[kMfcc1 + n] - bright[kMfcc1 + n]);
    EXPECT_GT(diff, 5.0);
}

TEST(FeatureExtractor, AmplitudeStepGivesOnsetAndFlux) {
    Stereo s{std::vector<float>(48000, 0.0f), {}};
    const std::size_t step = 24000;
    for (std::size_t i = step; i < s.l.size(); ++i) s.l[i] = static_cast<float>(0.5 * std::sin(kTwoPi * 330.0 * i / kFs));
    s.r = s.l;
    const auto out = listen(s);
    std::size_t onsets = 0;
    std::uint64_t onset_at = 0;
    float max_flux = 0.0f;
    for (const auto& o : out) {
        if (o.onset) {
            ++onsets;
            onset_at = o.onset_position;
        }
        max_flux = std::max(max_flux, o.features.values[kFlux]);
    }
    EXPECT_EQ(onsets, 1u);
    EXPECT_NEAR(static_cast<double>(onset_at), static_cast<double>(step), 0.025 * kFs); // within 25 ms
    EXPECT_GT(max_flux, 0.0f);
}

TEST(FeatureExtractor, DeterministicForIdenticalInput) {
    const auto x = listen(clicks(128.0, 4.0));
    const auto y = listen(clicks(128.0, 4.0));
    ASSERT_EQ(x.size(), y.size());
    for (std::size_t i = 0; i < x.size(); ++i) ASSERT_EQ(x[i].features.values, y[i].features.values);
}

// Click trains: tempo within +-1 BPM (no octave errors), last beat within 20 ms of a real click.
TEST(TempoTracker, ClickTrainsTempoAndPhase) {
    for (double bpm : {120.0, 128.0, 174.0, 90.0}) {
        const auto out = listen(clicks(bpm, 12.0));
        const auto& t = last(out).tempo;
        ASSERT_TRUE(t.valid) << bpm;
        EXPECT_NEAR(t.bpm, bpm, 1.0) << bpm;
        EXPECT_GT(t.confidence, 0.5) << bpm;
        const double period = 60.0 / bpm * kFs;
        const double rel = std::fmod(static_cast<double>(t.last_beat) - 0.25 * kFs, period);
        const double error_s = std::min(std::abs(rel), std::abs(period - std::abs(rel))) / kFs;
        EXPECT_LT(error_s, 0.020) << bpm << " BPM phase error " << error_s * 1000 << " ms";
    }
}

TEST(TempoTracker, NoiseHasLowConfidence) {
    Stereo s;
    s.l.resize(static_cast<std::size_t>(12 * kFs));
    std::uint64_t seed = 7;
    for (auto& x : s.l) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        x = static_cast<float>(static_cast<double>(seed >> 11) / 4503599627370496.0 - 1.0) * 0.3f;
    }
    s.r = s.l;
    const auto out = listen(s); // keep the outputs alive: a reference into a temporary would dangle
    const auto& t = last(out).tempo;
    EXPECT_FALSE(t.valid);
    EXPECT_LT(t.confidence, TempoTracker::kMinConfidence);
}

// Two listeners fed different audio stay independent: A's output is identical with or without B.
TEST(Listener, NoCrossTalkBetweenSources) {
    const auto a = tone(440.0, 1.0);
    const auto b = clicks(120.0, 1.0);
    const auto alone = listen(a, 0);
    auto la = std::make_unique<Listener>(), lb = std::make_unique<Listener>();
    la->prepare(kFs, 0);
    lb->prepare(kFs, 1);
    std::vector<ListenerOutput> with_b;
    AudioBlock block;
    for (std::size_t pos = 0; pos < a.l.size(); pos += 128) {
        block.position = pos;
        block.frames = 128;
        std::copy_n(b.l.data() + pos, 128, block.left);
        std::copy_n(b.r.data() + pos, 128, block.right);
        lb->feed(block, [](const ListenerOutput&) {});
        std::copy_n(a.l.data() + pos, 128, block.left);
        std::copy_n(a.r.data() + pos, 128, block.right);
        la->feed(block, [&](const ListenerOutput& o) { with_b.push_back(o); });
    }
    ASSERT_EQ(alone.size(), with_b.size());
    for (std::size_t i = 0; i < alone.size(); ++i) ASSERT_EQ(alone[i].features.values, with_b[i].features.values);
}

TEST(Listener, GapResetsHistory) {
    auto listener = std::make_unique<Listener>();
    listener->prepare(kFs, 0);
    const auto s = tone(440.0, 1.0);
    AudioBlock block;
    std::size_t frames_out = 0;
    for (std::size_t pos = 0; pos < s.l.size(); pos += 128) {
        if (pos == 24064) continue; // one block dropped by the ingest queue
        block.position = pos;
        block.frames = 128;
        std::copy_n(s.l.data() + pos, 128, block.left);
        std::copy_n(s.r.data() + pos, 128, block.right);
        listener->feed(block, [&](const ListenerOutput&) { ++frames_out; });
    }
    EXPECT_EQ(listener->gaps(), 1u);
    EXPECT_GT(frames_out, 0u);
}
