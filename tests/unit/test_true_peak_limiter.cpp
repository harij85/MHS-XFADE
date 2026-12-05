#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <utility>
#include <vector>

#include "xfade/dsp/true_peak_limiter.hpp"
#include "xfade/dsp/true_peak_meter.hpp"

using xfade::dsp::TruePeakLimiter;

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi_v<double>;

struct Lcg {
    std::uint64_t state;
    double uniform() { // [-1, 1)
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>(state >> 11) / 4503599627370496.0 - 1.0;
    }
};

TruePeakLimiter make_limiter(double fs, double ceiling_db) {
    TruePeakLimiter lim;
    lim.set_ceiling_db(ceiling_db, true);
    lim.prepare(fs);
    return lim;
}

std::vector<float> sine(double fs, double hz, double amplitude, std::size_t n, double phase = 0.0) {
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i)
        x[i] = static_cast<float>(amplitude * std::sin(kTwoPi * hz * static_cast<double>(i) / fs + phase));
    return x;
}

// Mono through both channels; returns the left output.
std::vector<float> run(TruePeakLimiter& lim, const std::vector<float>& in) {
    std::vector<float> out(in.size());
    float r = 0.0f;
    for (std::size_t i = 0; i < in.size(); ++i) lim.process(in[i], in[i], out[i], r);
    return out;
}

// Independent reference true peak: 64x band-limited (windowed-sinc, 256 taps) reconstruction.
// Deliberately a different and much longer interpolator than the limiter's 16x / 32-tap detector.
double reference_true_peak(const std::vector<float>& x) {
    constexpr int kOver = 64;
    constexpr int kHalf = 128;
    double peak = 0.0;
    for (float v : x) peak = std::max(peak, static_cast<double>(std::abs(v)));
    for (std::size_t m = kHalf; m + kHalf < x.size(); ++m) {
        for (int k = 1; k < kOver; ++k) {
            const double frac = static_cast<double>(k) / kOver;
            double acc = 0.0;
            for (int j = -kHalf + 1; j <= kHalf; ++j) {
                const double tau = frac - j;
                const double sinc = std::sin(std::numbers::pi * tau) / (std::numbers::pi * tau);
                const double window = 0.5 + 0.5 * std::cos(std::numbers::pi * tau / kHalf); // Hann
                acc += x[m + static_cast<std::size_t>(j)] * sinc * window;
            }
            peak = std::max(peak, std::abs(acc));
        }
    }
    return peak;
}

double db(double x) { return 20.0 * std::log10(x); }

} // namespace

static_assert(noexcept(std::declval<TruePeakLimiter&>().process(0.0f, 0.0f, std::declval<float&>(),
                                                                std::declval<float&>())));

// Ported from Genesis-Evo test_output_stage.cpp.
TEST(TruePeakDetector, UnityDcAndTracksTruePeaksTo006dB) {
    auto lim = make_limiter(48000.0, -1.0);
    std::array<double, TruePeakLimiter::kTaps> ones{};
    ones.fill(1.0);
    EXPECT_NEAR(lim.detect_interval(ones.data()), 1.0, 1e-12);
    double worst_db = 0.0;
    for (double f = 0.005; f <= 0.45; f += 0.005) { // cycles per sample, up to the Nyquist guard
        for (double ph : {0.1, 1.3, 2.9, 4.4}) {
            std::array<double, TruePeakLimiter::kTaps> w{};
            for (int j = 0; j < TruePeakLimiter::kTaps; ++j)
                w[static_cast<std::size_t>(j)] = std::sin(kTwoPi * f * (j - 15) + ph);
            double true_peak = 0.0;
            for (int s = 0; s < 512; ++s)
                true_peak = std::max(true_peak, std::abs(std::sin(kTwoPi * f * (s / 512.0) + ph)));
            worst_db = std::max(worst_db, db(true_peak / lim.detect_interval(w.data())));
        }
    }
    EXPECT_LE(worst_db, 0.06);
}

// Ported from Genesis-Evo test_output_stage.cpp.
TEST(TruePeakDetector, SkipBoundBoundsEveryDetectorValue) {
    auto lim = make_limiter(48000.0, -1.0);
    const double bound = lim.peak_bound();
    EXPECT_GT(bound, 1.25);
    EXPECT_LT(bound, 5.0);
    std::array<double, 32> w{};
    for (int k = 1; k < 16; ++k) {
        for (int j = 0; j < 32; ++j) {
            const double tau = static_cast<double>(k) / 16.0 - static_cast<double>(j - 15);
            w[static_cast<std::size_t>(j)] = std::sin(std::numbers::pi * tau) / tau >= 0.0 ? 1.0 : -1.0;
        }
        for (double scale : {1.0, 0.5, 1e-3}) {
            std::array<double, 32> s = w;
            for (auto& v : s) v *= scale;
            EXPECT_LE(lim.detect_interval(s.data()), bound * scale);
        }
    }
    std::uint64_t state = 12345;
    for (int i = 0; i < 20000; ++i) {
        double largest = 0.0;
        for (auto& v : w) {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            v = (static_cast<double>(state >> 11) / 9007199254740992.0) * 2.0 - 1.0;
            if (i % 3 == 0) v = v > 0 ? 1.0 : -1.0;
            largest = std::max(largest, std::abs(v));
        }
        ASSERT_LE(lim.detect_interval(w.data()), bound * largest);
    }
}

// Ported from Genesis-Evo test_output_stage.cpp.
TEST(TruePeakLimiter, NoOutputSampleExceedsTheCeiling) {
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        for (double ceiling_db : {-1.0, -12.0, 0.0}) {
            auto lim = make_limiter(fs, ceiling_db);
            const double c = std::pow(10.0, ceiling_db / 20.0);
            Lcg rng{static_cast<std::uint64_t>(fs)};
            std::vector<float> in = sine(fs, 997.0, 3.0, 20000);
            for (std::size_t i = 0; i < 20000; ++i) in.push_back(static_cast<float>(6.0 * rng.uniform()));
            for (double hz : {5000.0, 0.44 * fs}) {
                const auto s = sine(fs, hz, 2.5, 10000, 0.3);
                in.insert(in.end(), s.begin(), s.end());
            }
            float peak = 0.0f;
            for (float v : run(lim, in)) {
                ASSERT_TRUE(std::isfinite(v));
                peak = std::max(peak, std::abs(v));
            }
            EXPECT_LE(static_cast<double>(peak), c * (1.0 + 1e-7)) << fs << " Hz, " << ceiling_db << " dB";
        }
    }
}

// New for XFADE: the inter-sample peak of the output, measured by an independent 64x reconstruction,
// stays within the detector's 0.06 dB accuracy of the ceiling, while the unlimited input overshoots.
TEST(TruePeakLimiter, OutputTruePeakWithinCeilingByIndependentMeasure) {
    constexpr double fs = 48000.0;
    auto lim = make_limiter(fs, -1.0);
    // fs/4 sine at 45 degrees: samples sit at 0.707 of the true peak, the worst sample-peak blind spot.
    const auto in = sine(fs, fs / 4.0, 1.6, 4800, std::numbers::pi / 4.0);
    const auto out = run(lim, in);
    const std::vector<float> settled(out.begin() + 1000, out.end());
    const double out_tp = reference_true_peak(settled);
    EXPECT_GT(db(reference_true_peak(in)), 3.0);
    EXPECT_LE(db(out_tp), -1.0 + 0.06);
}

// Ported from Genesis-Evo test_output_stage.cpp (latency there includes the clip path; here it is L only).
TEST(TruePeakLimiter, LatencyAndQuietAudioPassesExactly) {
    const std::pair<double, std::uint32_t> expected[] = {
        {8000.0, 16}, {44100.0, 67}, {48000.0, 72}, {96000.0, 144}, {192000.0, 288}, {384000.0, 576}};
    for (auto [fs, latency] : expected) {
        auto lim = make_limiter(fs, -1.0);
        EXPECT_EQ(lim.latency_samples(), latency);
        EXPECT_EQ(TruePeakLimiter::latency_for(fs), latency);
        Lcg rng{7};
        std::vector<float> in(5000);
        for (auto& v : in) v = static_cast<float>(0.5 * rng.uniform()); // well below -1 dBTP
        const auto out = run(lim, in);
        for (std::size_t i = 0; i < latency; ++i) ASSERT_EQ(out[i], 0.0f);
        for (std::size_t i = latency; i < in.size(); ++i) ASSERT_EQ(out[i], in[i - latency]);
    }
}

// Ported from Genesis-Evo test_output_stage.cpp.
TEST(TruePeakLimiter, GainRecoversWithThe50msRelease) {
    constexpr double fs = 48000.0;
    auto lim = make_limiter(fs, -6.0);
    run(lim, sine(fs, 200.0, 1.0, 4800)); // 6 dB over the ceiling
    EXPECT_NEAR(lim.current_gain(), 0.5, 0.01);
    run(lim, sine(fs, 200.0, 0.1, 2400 + 72)); // one tau after the burst
    EXPECT_GT(lim.current_gain(), 0.5);
    EXPECT_LT(lim.current_gain(), 0.9);
    run(lim, sine(fs, 200.0, 0.1, 48000));
    EXPECT_GT(lim.current_gain(), 0.999);
}

// New for XFADE: both channels get the same gain, so a loud left never shifts the stereo image.
TEST(TruePeakLimiter, StereoLinkedGainPreservesImage) {
    constexpr double fs = 48000.0;
    auto lim = make_limiter(fs, -6.0);
    const auto loud = sine(fs, 200.0, 1.0, 9600);
    const auto quiet = sine(fs, 300.0, 0.2, 9600);
    std::vector<float> l(loud.size()), r(loud.size());
    lim.process_block(loud.data(), quiet.data(), l.data(), r.data(), loud.size());
    const std::size_t lat = lim.latency_samples();
    for (std::size_t i = 4800; i < loud.size(); ++i) {
        if (std::abs(loud[i - lat]) < 0.05f) continue;
        const double gl = l[i] / loud[i - lat];
        if (std::abs(quiet[i - lat]) > 0.05f) {
            ASSERT_NEAR(r[i] / quiet[i - lat], gl, 1e-5);
        }
    }
}

// New for XFADE: a corrupt sample is silenced, never propagated, and the limiter keeps working.
TEST(TruePeakLimiter, NonFiniteInputIsSanitised) {
    auto lim = make_limiter(48000.0, -1.0);
    auto in = sine(48000.0, 440.0, 0.5, 4000);
    in[1000] = std::numeric_limits<float>::quiet_NaN();
    in[1001] = std::numeric_limits<float>::infinity();
    in[1002] = -std::numeric_limits<float>::infinity();
    const auto out = run(lim, in);
    for (float v : out) ASSERT_TRUE(std::isfinite(v));
    EXPECT_EQ(out[1000 + lim.latency_samples()], 0.0f);
    EXPECT_EQ(out[3000], in[3000 - lim.latency_samples()]);
}

// New for XFADE: block processing (including in place, any block size) equals per-sample processing.
TEST(TruePeakLimiter, BlockProcessingMatchesPerSample) {
    constexpr double fs = 48000.0;
    Lcg rng{99};
    std::vector<float> l(10000), r(10000);
    for (std::size_t i = 0; i < l.size(); ++i) {
        l[i] = static_cast<float>(2.0 * rng.uniform());
        r[i] = static_cast<float>(1.5 * rng.uniform());
    }
    auto ref = make_limiter(fs, -1.0);
    std::vector<float> rl(l.size()), rr(l.size());
    for (std::size_t i = 0; i < l.size(); ++i) ref.process(l[i], r[i], rl[i], rr[i]);
    for (std::size_t block : {1u, 7u, 64u, 128u, 1024u}) {
        auto lim = make_limiter(fs, -1.0);
        std::vector<float> bl = l, br = r; // processed in place
        for (std::size_t s = 0; s < bl.size(); s += block) {
            const std::size_t n = std::min(block, bl.size() - s);
            lim.process_block(bl.data() + s, br.data() + s, bl.data() + s, br.data() + s, n);
        }
        ASSERT_EQ(bl, rl) << "block " << block;
        ASSERT_EQ(br, rr) << "block " << block;
    }
}

// New for XFADE: a ceiling change glides (no gain step) and is then honoured.
TEST(TruePeakLimiter, CeilingChangeIsSmoothAndHonoured) {
    constexpr double fs = 48000.0;
    auto lim = make_limiter(fs, -1.0);
    const auto in = sine(fs, 100.0, 1.5, 48000);
    std::vector<float> out(in.size());
    float r = 0.0f;
    double max_gain_step = 0.0, prev_gain = 1.0;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (i == 12000) lim.set_ceiling_db(-12.0, false);
        lim.process(in[i], in[i], out[i], r);
        max_gain_step = std::max(max_gain_step, std::abs(lim.current_gain() - prev_gain));
        prev_gain = lim.current_gain();
    }
    float tail_peak = 0.0f;
    for (std::size_t i = 36000; i < out.size(); ++i) tail_peak = std::max(tail_peak, std::abs(out[i]));
    EXPECT_LE(tail_peak, std::pow(10.0, -12.0 / 20.0) * (1.0 + 1e-7));
    EXPECT_LT(max_gain_step, 0.01); // per-sample gain change stays tiny after the initial attack
}

TEST(TruePeakMeter, SeesInterSamplePeaksThatSamplePeakMisses) {
    constexpr double fs = 48000.0;
    xfade::dsp::TruePeakMeter meter;
    meter.prepare();
    auto x = sine(fs, fs / 4.0, 0.5, 4800, std::numbers::pi / 4.0); // samples at 0.354, true peak 0.5
    // Raised-cosine fade in/out: an abrupt onset genuinely overshoots once band-limited (Gibbs),
    // which would hide the steady-state reading this test is about.
    for (std::size_t i = 0; i < 480; ++i) {
        const float w = static_cast<float>(0.5 - 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / 480.0));
        x[i] *= w;
        x[x.size() - 1 - i] *= w;
    }
    float sample_peak = 0.0f;
    for (float v : x) {
        meter.add(v, -v);
        sample_peak = std::max(sample_peak, std::abs(v));
    }
    meter.flush();
    EXPECT_NEAR(sample_peak, 0.3536f, 1e-3f);
    EXPECT_NEAR(meter.peak_dbtp(), db(0.5), 0.06);
}

// The limiter's guarantee: sample peak never exceeds the ceiling (exact); true peak stays within the
// detector's 0.06 dB accuracy of it. On full-band noise (energy above 0.45 fs, where the detector is least
// accurate, and gain changing inside the 32-sample window) the measured overshoot is ~0.04 dB.
TEST(TruePeakMeter, LimiterTruePeakWithinDetectorAccuracyOnFullBandNoise) {
    constexpr double fs = 48000.0;
    auto lim = make_limiter(fs, -1.0);
    xfade::dsp::TruePeakMeter meter;
    meter.prepare();
    Lcg rng{5};
    for (int i = 0; i < 48000; ++i) {
        float l, r;
        lim.process(static_cast<float>(3.0 * rng.uniform()), static_cast<float>(3.0 * rng.uniform()), l, r);
        meter.add(l, r);
    }
    meter.flush();
    EXPECT_LE(meter.peak_dbtp(), -1.0 + 0.06);
}
