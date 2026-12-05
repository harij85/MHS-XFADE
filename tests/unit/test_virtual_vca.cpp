#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <vector>

#include "xfade/dsp/virtual_vca.hpp"

using xfade::dsp::VirtualVca;

namespace {

VirtualVca make_vca(float initial) {
    VirtualVca vca;
    vca.prepare(48000.0);
    vca.snap(initial);
    return vca;
}

} // namespace

TEST(VirtualVca, RampLandsExactlyOnTargetAtTheEnd) {
    auto vca = make_vca(1.0f);
    vca.set_target(0.25f, 10.0f); // 10 ms = 480 samples
    float g = 0.0f;
    for (int i = 0; i < 479; ++i) g = vca.next();
    EXPECT_GT(g, 0.25f);
    EXPECT_FALSE(vca.settled());
    EXPECT_EQ(vca.next(), 0.25f); // exact, not approximately
    EXPECT_TRUE(vca.settled());
    EXPECT_EQ(vca.next(), 0.25f);
}

TEST(VirtualVca, ExactEndpointsZeroAndUnity) {
    auto vca = make_vca(0.7f);
    vca.set_target(0.0f, 1.0f);
    for (int i = 0; i < 100; ++i) vca.next();
    EXPECT_EQ(vca.gain(), 0.0f);
    vca.set_target(1.0f, 1.0f);
    for (int i = 0; i < 100; ++i) vca.next();
    EXPECT_EQ(vca.gain(), 1.0f);
}

TEST(VirtualVca, ReversalRetargetsFromCurrentGainWithoutAJump) {
    auto vca = make_vca(1.0f);
    vca.set_target(0.0f, 10.0f);
    float prev = 1.0f;
    for (int i = 0; i < 240; ++i) prev = vca.next(); // halfway down
    vca.set_target(1.0f, 10.0f);                     // performer reverses the fader
    const float first = vca.next();
    EXPECT_GT(first, prev);                      // now moving up...
    EXPECT_LT(first - prev, 1.0f / 480.0f + 1e-6f); // ...by one small step, not a jump
}

TEST(VirtualVca, PerSampleStepIsBoundedByTheRamp) {
    auto vca = make_vca(0.0f);
    vca.set_target(1.0f, 2.0f); // 96 samples
    float prev = 0.0f, max_step = 0.0f;
    for (int i = 0; i < 200; ++i) {
        const float g = vca.next();
        max_step = std::max(max_step, std::abs(g - prev));
        prev = g;
    }
    EXPECT_LE(max_step, 1.0f / 96.0f + 1e-6f);
}

TEST(VirtualVca, InvalidTargetsAreIgnoredAndRangeIsClamped) {
    auto vca = make_vca(0.5f);
    vca.set_target(std::numeric_limits<float>::quiet_NaN(), 1.0f);
    vca.set_target(0.2f, std::numeric_limits<float>::infinity());
    EXPECT_EQ(vca.target(), 0.5f); // last valid target kept
    vca.set_target(7.0f, 0.0f);    // attenuation-only: clamped to unity
    vca.next();
    EXPECT_EQ(vca.gain(), 1.0f);
    vca.set_target(-3.0f, 0.0f);
    vca.next();
    EXPECT_EQ(vca.gain(), 0.0f);
}

TEST(VirtualVca, DecibelTrimAndLinkedStereo) {
    VirtualVca vca;
    vca.prepare(48000.0);
    vca.snap_db(-1.0f);
    EXPECT_NEAR(20.0f * std::log10(vca.gain()), -1.0f, 1e-5f);
    std::vector<float> l{1.0f, -0.5f, 0.25f}, r{0.1f, 0.2f, -0.3f};
    vca.process(l.data(), r.data(), l.size());
    for (std::size_t i = 0; i < l.size(); ++i) EXPECT_FLOAT_EQ(l[i] / r[i], (i == 0 ? 10.0f : i == 1 ? -2.5f : -0.25f / 0.3f));
}

// Regression: hosts re-send the same value every block. The ramp must still finish and land exactly.
TEST(VirtualVca, RepeatedSameTargetStillLandsExactly) {
    auto vca = make_vca(1.0f);
    for (int block = 0; block < 20; ++block) {
        vca.set_target(0.0f, 5.0f); // 240-sample ramp, re-sent every 128-sample block
        for (int i = 0; i < 128; ++i) vca.next();
    }
    EXPECT_EQ(vca.gain(), 0.0f);
    EXPECT_TRUE(vca.settled());
}
