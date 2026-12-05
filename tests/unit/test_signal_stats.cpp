#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "xfade/diagnostics/signal_stats.hpp"

using xfade::diagnostics::SignalStats;

TEST(SignalStats, CountsNonFiniteAndClipped) {
    SignalStats s;
    s.add(0.5f);
    s.add(-1.5f);
    s.add(std::numeric_limits<float>::quiet_NaN());
    s.add(std::numeric_limits<float>::infinity());
    EXPECT_EQ(s.samples(), 4u);
    EXPECT_EQ(s.non_finite(), 2u);
    EXPECT_EQ(s.clipped(), 1u);
    EXPECT_FLOAT_EQ(s.peak(), 1.5f);
}

TEST(SignalStats, PeakDbfs) {
    SignalStats s;
    s.add(0.5f);
    EXPECT_NEAR(s.peak_dbfs(), -6.0206, 1e-3);
    SignalStats silent;
    silent.add(0.0f);
    EXPECT_TRUE(std::isinf(silent.peak_dbfs()));
}

TEST(SignalStats, HashIsDeterministicAndContentSensitive) {
    SignalStats a, b, c;
    for (int i = 0; i < 100; ++i) {
        const float v = std::sin(static_cast<float>(i) * 0.1f);
        a.add(v);
        b.add(v);
        c.add(i == 50 ? v + 1e-7f : v);
    }
    EXPECT_EQ(a.hash(), b.hash());
    EXPECT_NE(a.hash(), c.hash());
}
