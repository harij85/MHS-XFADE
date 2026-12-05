#include <gtest/gtest.h>

#include <limits>

#include "xfade/control/fader_gesture.hpp"

using xfade::control::FaderDirection;
using xfade::control::FaderGesture;

TEST(FaderGesture, VelocityAndDirection) {
    FaderGesture g;
    g.update({0.0, 0.0f});
    g.update({0.5, 0.25f});
    EXPECT_NEAR(g.velocity(), 0.5, 1e-9);
    EXPECT_EQ(g.direction(), FaderDirection::TowardB);
    g.update({1.0, 0.0f});
    EXPECT_EQ(g.direction(), FaderDirection::TowardA);
    EXPECT_EQ(g.reversals(), 1u);
}

TEST(FaderGesture, RestTimeGrowsWhileStillAndResetsOnMove) {
    FaderGesture g;
    g.update({0.0, 0.5f});
    g.update({1.0, 0.5f});
    g.update({3.0, 0.5f});
    EXPECT_EQ(g.direction(), FaderDirection::Still);
    EXPECT_NEAR(g.rest_time_s(), 3.0, 1e-9);
    g.update({3.1, 0.6f});
    EXPECT_EQ(g.rest_time_s(), 0.0);
}

TEST(FaderGesture, RapidOscillationCountsReversals) {
    FaderGesture g;
    for (int i = 0; i <= 20; ++i) g.update({i * 0.05, (i % 2) ? 1.0f : 0.0f});
    EXPECT_EQ(g.reversals(), 19u);
}

TEST(FaderGesture, RejectsInvalidAndOutOfOrderEvents) {
    FaderGesture g;
    g.update({1.0, 0.3f});
    EXPECT_FALSE(g.update({0.5, 0.9f})); // time went backwards
    EXPECT_FALSE(g.update({2.0, std::numeric_limits<float>::quiet_NaN()}));
    EXPECT_FALSE(g.update({std::numeric_limits<double>::infinity(), 0.4f}));
    EXPECT_EQ(g.position(), 0.3f);
}
