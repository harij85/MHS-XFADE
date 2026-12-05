// MixerCore: endpoint isolation, invalid input, click suppression against a ramped reference,
// mode semantics, coherent peaks, and the brief §9 synthetic-fixture safety sweep (gate G3).

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "xfade/mixer/mixer_core.hpp"

using xfade::dsp::FaderCurve;
using xfade::mixer::MixerCore;
using xfade::mixer::MixerMode;

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;

struct Stereo {
    std::vector<float> l, r;
    explicit Stereo(std::size_t n, float value = 0.0f) : l(n, value), r(n, value) {}
};

MixerCore make_mixer(double fs = 48000.0) {
    MixerCore m;
    m.prepare(fs);
    return m;
}

// Runs the mixer in blocks; `before_block(start)` lets a test move the fader like a host would.
Stereo run(MixerCore& m, const Stereo& a, const Stereo& b, std::size_t block,
           const std::function<void(std::size_t)>& before_block = {}) {
    Stereo out(a.l.size());
    for (std::size_t s = 0; s < a.l.size(); s += block) {
        const std::size_t n = std::min(block, a.l.size() - s);
        if (before_block) before_block(s);
        m.process(a.l.data() + s, a.r.data() + s, b.l.data() + s, b.r.data() + s, out.l.data() + s,
                  out.r.data() + s, n);
    }
    return out;
}

Stereo sine(std::size_t n, double fs, double hz, float amp) {
    Stereo s(n);
    for (std::size_t i = 0; i < n; ++i) s.l[i] = s.r[i] = static_cast<float>(amp * std::sin(kTwoPi * hz * i / fs));
    return s;
}

double db(double x) { return 20.0 * std::log10(x); }

} // namespace

// Endpoint isolation: at position 0, B contributes nothing at all — the output is bit-identical to the
// same mixer with B silent. (A itself passes the EQ's allpass, so it is not a delayed copy of the input.)
TEST(MixerCore, AtPositionZeroOnlyAIsHeard) {
    const auto a = sine(9600, 48000.0, 440.0, 0.5f);
    Stereo noisy_b(9600), silent_b(9600);
    for (std::size_t i = 0; i < noisy_b.l.size(); ++i) noisy_b.l[i] = noisy_b.r[i] = (i % 7) * 0.1f;
    auto with_b = make_mixer(), without_b = make_mixer();
    const auto out = run(with_b, a, noisy_b, 128);
    const auto reference = run(without_b, a, silent_b, 128);
    EXPECT_EQ(out.l, reference.l);
    EXPECT_EQ(out.r, reference.r);
    float peak = 0.0f;
    for (std::size_t i = 4800; i < out.l.size(); ++i) peak = std::max(peak, std::abs(out.l[i]));
    EXPECT_NEAR(20.0f * std::log10(peak), 20.0f * std::log10(0.5f) - 1.0f, 0.1f); // A at -1 dB trim, flat EQ
}

TEST(MixerCore, AtPositionOneOnlyBIsHeard) {
    auto m = make_mixer();
    m.set_fader_position(1.0f);
    const auto a = sine(4800, 48000.0, 440.0, 0.9f); // loud A must vanish completely
    Stereo b(4800);
    const auto out = run(m, a, b, 128);
    for (std::size_t i = 1000; i < out.l.size(); ++i) ASSERT_EQ(out.l[i], 0.0f);
    EXPECT_EQ(m.gain_a(), 0.0f);
    EXPECT_EQ(m.gain_b(), 1.0f);
}

// Regression: a host sends the fader position every block; the endpoint must still be exact.
TEST(MixerCore, PositionResentEveryBlockStillReachesExactEndpoint) {
    auto m = make_mixer();
    const auto a = sine(9600, 48000.0, 440.0, 0.9f);
    Stereo b(9600);
    const auto out = run(m, a, b, 128, [&](std::size_t) { m.set_fader_position(1.0f); });
    EXPECT_EQ(m.gain_a(), 0.0f);
    for (std::size_t i = 2000; i < out.l.size(); ++i) ASSERT_EQ(out.l[i], 0.0f);
}

TEST(MixerCore, InvalidPositionKeepsTheLastValidOne) {
    auto m = make_mixer();
    EXPECT_TRUE(m.set_fader_position(0.3f));
    EXPECT_FALSE(m.set_fader_position(std::numeric_limits<float>::quiet_NaN()));
    EXPECT_FALSE(m.set_fader_position(std::numeric_limits<float>::infinity()));
    EXPECT_EQ(m.fader_position(), 0.3f);
    EXPECT_TRUE(m.set_fader_position(7.0f)); // out of range is valid input, clamped
    EXPECT_EQ(m.fader_position(), 1.0f);
}

// Click test against the expected ramped reference: with DC inputs A = +0.5 and B = -0.5 the output is
// 0.5 (gA - gB), so no sample-to-sample step may exceed what the gain ramps allow — even when the
// performer slams the fader end to end every block.
TEST(MixerCore, RapidFaderOscillationNeverStepsFasterThanTheRamps) {
    for (FaderCurve curve : {FaderCurve::EqualPower, FaderCurve::Linear, FaderCurve::Dipped, FaderCurve::FastCut}) {
        auto m = make_mixer();
        m.set_input_trim_db(0.0f);
        m.set_output_ceiling_db(0.0);
        m.set_curve(curve);
        const float ramp_ms = curve == FaderCurve::FastCut ? MixerCore::kCutRampMs : MixerCore::kNormalRampMs;
        const double max_step_per_gain = 1.0 / (ramp_ms * 48.0); // full-scale gain change spread over the ramp
        Stereo a(48000, 0.5f), b(48000, -0.5f);
        bool up = false;
        const auto out = run(m, a, b, 64, [&](std::size_t start) {
            if (start > 4800) m.set_fader_position((up = !up) ? 1.0f : 0.0f);
        });
        double worst = 0.0;
        for (std::size_t i = 4801; i < out.l.size(); ++i) worst = std::max(worst, std::abs(double(out.l[i]) - out.l[i - 1]));
        EXPECT_LE(worst, 0.5 * 2.0 * max_step_per_gain + 1e-6) << "curve " << static_cast<int>(curve);
        EXPECT_GT(worst, 0.0);
    }
}

TEST(MixerCore, BypassIsTheConventionalEqualPowerCrossfade) {
    auto m = make_mixer();
    m.set_curve(FaderCurve::FastCut);
    m.set_fader_position(0.5f);
    Stereo silence(4800);
    run(m, silence, silence, 128);
    EXPECT_EQ(m.gain_a(), 1.0f); // fast cut: both full at the centre
    m.set_mode(MixerMode::Bypass);
    run(m, silence, silence, 128);
    EXPECT_NEAR(m.gain_a(), std::sqrt(0.5f), 1e-6f);
    EXPECT_NEAR(m.gain_b(), std::sqrt(0.5f), 1e-6f);
    m.set_mode(MixerMode::Manual);
    run(m, silence, silence, 128);
    EXPECT_EQ(m.gain_a(), 1.0f);
}

// The pre-limiter meter shows exactly the coherent-peak rise the curves predict; the output stays safe.
TEST(MixerCore, CoherentPeaksAreMeteredAndContained) {
    for (auto [curve, expected_db] : {std::pair{FaderCurve::EqualPower, 3.01}, std::pair{FaderCurve::FastCut, 6.02}}) {
        auto m = make_mixer();
        m.set_input_trim_db(0.0f);
        m.set_curve(curve);
        m.set_fader_position(0.5f);
        const auto tone = sine(24000, 48000.0, 1000.0, 0.5f);
        run(m, tone, tone, 128);
        m.take_meters(); // discard the settling period
        run(m, tone, tone, 128);
        const auto meters = m.take_meters();
        EXPECT_NEAR(db(meters.mix_peak / 0.5), expected_db, 0.05);
        EXPECT_LE(meters.output_peak, std::pow(10.0f, -1.0f / 20.0f) * (1.0f + 1e-6f));
    }
}

TEST(MixerCore, ReportsLimiterLatency) {
    EXPECT_EQ(make_mixer(48000.0).latency_samples(), 72u);
    EXPECT_EQ(make_mixer(44100.0).latency_samples(), 67u);
}

// Brief §9 synthetic fixtures at 44.1/48 kHz and 64/128/256-sample blocks: the output is always
// finite and never above the -1 dBTP ceiling (sample peak), and silence in gives exact silence out.
TEST(MixerCore, SyntheticFixtureSafetySweep) {
    struct Fixture {
        std::string name;
        std::function<void(Stereo&, Stereo&, double)> fill;
    };
    const std::size_t n = 24000;
    std::uint64_t seed = 42;
    const auto noise = [&] {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<float>(static_cast<double>(seed >> 11) / 4503599627370496.0 - 1.0);
    };
    const std::vector<Fixture> fixtures = {
        {"impulses", [](Stereo& a, Stereo& b, double) { for (std::size_t i = 0; i < a.l.size(); i += 997) a.l[i] = b.r[i] = 1.0f; }},
        {"dc", [](Stereo& a, Stereo& b, double) { std::fill(a.l.begin(), a.l.end(), 0.9f); std::fill(b.r.begin(), b.r.end(), -0.9f); }},
        {"identical_tones", [](Stereo& a, Stereo& b, double fs) { a = sine(a.l.size(), fs, 220.0, 1.0f); b = a; }},
        {"opposite_polarity", [](Stereo& a, Stereo& b, double fs) {
             a = sine(a.l.size(), fs, 220.0, 1.0f); b = a;
             for (auto& v : b.l) v = -v;
             for (auto& v : b.r) v = -v; }},
        {"seeded_noise", [&](Stereo& a, Stereo& b, double) {
             for (std::size_t i = 0; i < a.l.size(); ++i) { a.l[i] = noise(); a.r[i] = noise(); b.l[i] = noise(); b.r[i] = noise(); } }},
        {"unequal_power", [](Stereo& a, Stereo& b, double fs) { a = sine(a.l.size(), fs, 100.0, 1.0f); b = sine(a.l.size(), fs, 3000.0, 0.1f); }},
        {"sweep", [](Stereo& a, Stereo& b, double fs) {
             double phase = 0.0;
             for (std::size_t i = 0; i < a.l.size(); ++i) {
                 phase += kTwoPi * (20.0 + 20000.0 * i / a.l.size()) / fs;
                 a.l[i] = a.r[i] = b.l[i] = static_cast<float>(std::sin(phase));
             } }},
        {"bursts", [](Stereo& a, Stereo& b, double fs) {
             const auto tone = sine(a.l.size(), fs, 60.0, 1.0f);
             for (std::size_t i = 0; i < a.l.size(); ++i) a.l[i] = a.r[i] = b.l[i] = ((i / 2400) % 2) ? tone.l[i] : 0.0f; }},
        {"non_finite_input", [](Stereo& a, Stereo& b, double fs) {
             a = sine(a.l.size(), fs, 440.0, 1.0f); b = a;
             for (std::size_t i = 0; i < a.l.size(); i += 501) {
                 a.l[i] = std::numeric_limits<float>::quiet_NaN();
                 b.r[i] = std::numeric_limits<float>::infinity();
             } }},
    };
    const float ceiling = std::pow(10.0f, -1.0f / 20.0f) * (1.0f + 1e-6f);

    for (double fs : {44100.0, 48000.0}) {
        for (std::size_t block : {64u, 128u, 256u}) {
            // Silence in, exact silence out.
            {
                auto m = make_mixer(fs);
                Stereo silent(n);
                const auto out = run(m, silent, silent, block, [&](std::size_t s) { m.set_fader_position(float(s) / n); });
                for (float v : out.l) ASSERT_EQ(v, 0.0f);
            }
            for (const auto& fx : fixtures) {
                Stereo a(n), b(n);
                fx.fill(a, b, fs);
                auto m = make_mixer(fs);
                m.set_input_trim_db(0.0f); // worst case: no headroom from trim
                int step = 0;
                const auto out = run(m, a, b, block, [&](std::size_t s) {
                    // A fade, then rapid oscillation, curve changes and invalid positions.
                    if (s < n / 2) m.set_fader_position(float(s) / float(n / 2));
                    else m.set_fader_position((++step % 2) ? 0.0f : 1.0f);
                    if (step % 7 == 3) m.set_curve(FaderCurve::FastCut);
                    if (step % 11 == 5) m.set_curve(FaderCurve::Dipped);
                    if (step % 13 == 0) m.set_fader_position(std::numeric_limits<float>::quiet_NaN());
                    if (step % 17 == 0) m.set_mode(step % 2 ? MixerMode::Bypass : MixerMode::Manual);
                });
                for (std::size_t i = 0; i < n; ++i) {
                    ASSERT_TRUE(std::isfinite(out.l[i]) && std::isfinite(out.r[i])) << fx.name << " fs " << fs << " block " << block;
                    ASSERT_LE(std::abs(out.l[i]), ceiling) << fx.name << " fs " << fs << " block " << block << " frame " << i;
                    ASSERT_LE(std::abs(out.r[i]), ceiling) << fx.name << " fs " << fs << " block " << block << " frame " << i;
                }
            }
        }
    }
}
