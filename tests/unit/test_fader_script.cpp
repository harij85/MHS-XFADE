#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>

#include "fader_script.hpp"

using xfade::dsp::FaderCurve;
using xfade::live::fader_script;
using xfade::mixer::MixerMode;

TEST(FaderScript, DeterministicAndPeriodic) {
    for (std::uint64_t f = 0; f < 48000ull * 60; f += 4801) {
        const auto x = fader_script(f, 48000.0);
        const auto y = fader_script(f + 48000ull * 60, 48000.0); // one cycle later
        ASSERT_EQ(x.position, y.position);
        ASSERT_EQ(x.curve, y.curve);
        ASSERT_EQ(x.mode, y.mode);
    }
}

TEST(FaderScript, PositionsAlwaysValid) {
    for (std::uint64_t f = 0; f < 44100ull * 60; f += 128) {
        const float p = fader_script(f, 44100.0).position;
        ASSERT_TRUE(std::isfinite(p));
        ASSERT_GE(p, 0.0f);
        ASSERT_LE(p, 1.0f);
    }
}

TEST(FaderScript, CoversEveryPerformerAction) {
    const auto at = [](double s) { return fader_script(static_cast<std::uint64_t>(s * 48000.0), 48000.0); };
    EXPECT_EQ(at(1.0).position, 0.0f);   // holding A
    EXPECT_NEAR(at(6.0).position, 0.5f, 1e-6f); // mid transition A -> B
    EXPECT_EQ(at(15.0).position, 1.0f);  // holding B
    EXPECT_EQ(at(35.0).position, 0.0f);  // back on A
    EXPECT_EQ(at(46.0).position, 0.5f);  // layering at the centre
    EXPECT_EQ(at(46.0).curve, FaderCurve::Dipped);
    EXPECT_EQ(at(50.07).position, 1.0f); // rapid reversal burst
    EXPECT_EQ(at(50.12).position, 0.0f);
    EXPECT_EQ(at(50.07).curve, FaderCurve::FastCut);
    EXPECT_EQ(at(52.3).position, 1.0f);  // cut
    EXPECT_EQ(at(58.0).mode, MixerMode::Bypass);
}
