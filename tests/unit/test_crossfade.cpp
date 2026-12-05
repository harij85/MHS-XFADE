#include <gtest/gtest.h>

#include <cmath>

#include "xfade/dsp/crossfade.hpp"

using xfade::dsp::equal_power_gains;

TEST(EqualPowerCrossfade, PowerIsConstantAcrossSweep) {
    for (int i = 0; i <= 1000; ++i) {
        const auto g = equal_power_gains(static_cast<float>(i) / 1000.0f);
        EXPECT_NEAR(g.a * g.a + g.b * g.b, 1.0f, 1e-6f) << "position " << i;
    }
}

TEST(EqualPowerCrossfade, EndpointsAreExact) {
    EXPECT_EQ(equal_power_gains(0.0f).a, 1.0f);
    EXPECT_EQ(equal_power_gains(0.0f).b, 0.0f);
    EXPECT_EQ(equal_power_gains(1.0f).a, 0.0f);
    EXPECT_EQ(equal_power_gains(1.0f).b, 1.0f);
}

TEST(EqualPowerCrossfade, OutOfRangePositionsClamp) {
    EXPECT_EQ(equal_power_gains(-3.0f).a, 1.0f);
    EXPECT_EQ(equal_power_gains(7.0f).b, 1.0f);
}

TEST(EqualPowerCrossfade, NonFinitePositionFallsBackToTrackA) {
    for (float bad : {std::nanf(""), INFINITY, -INFINITY}) {
        const auto g = equal_power_gains(bad);
        EXPECT_EQ(g.a, 1.0f);
        EXPECT_EQ(g.b, 0.0f);
    }
}

TEST(EqualPowerCrossfade, GainsAreMonotonic) {
    float prev_a = 2.0f, prev_b = -1.0f;
    for (int i = 0; i <= 100; ++i) {
        const auto g = equal_power_gains(static_cast<float>(i) / 100.0f);
        EXPECT_LE(g.a, prev_a);
        EXPECT_GE(g.b, prev_b);
        prev_a = g.a;
        prev_b = g.b;
    }
}
