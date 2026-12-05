// Gate G1 (curve math): finite, bounded, monotonic per-channel curves; exact endpoints;
// equal-power invariant within 1e-6; plus the documented centre gains and coherent-peak figures.

#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include "xfade/dsp/fader_curves.hpp"

using xfade::dsp::evaluate_curve;
using xfade::dsp::FaderCurve;

namespace {

constexpr FaderCurve kAllCurves[] = {FaderCurve::Linear, FaderCurve::EqualPower, FaderCurve::Dipped,
                                     FaderCurve::FastCut};

double db(double gain) { return 20.0 * std::log10(gain); }

} // namespace

TEST(FaderCurves, FiniteBoundedAndMonotonic) {
    for (FaderCurve curve : kAllCurves) {
        float prev_a = 2.0f, prev_b = -1.0f;
        for (int i = 0; i <= 10000; ++i) {
            const auto g = evaluate_curve(static_cast<float>(i) / 10000.0f, curve);
            ASSERT_TRUE(std::isfinite(g.a) && std::isfinite(g.b));
            ASSERT_GE(g.a, 0.0f);
            ASSERT_LE(g.a, 1.0f);
            ASSERT_GE(g.b, 0.0f);
            ASSERT_LE(g.b, 1.0f);
            ASSERT_LE(g.a, prev_a) << "A must never rise as the fader moves to B";
            ASSERT_GE(g.b, prev_b) << "B must never fall as the fader moves to B";
            prev_a = g.a;
            prev_b = g.b;
        }
    }
}

TEST(FaderCurves, EndpointsAreExact) {
    for (FaderCurve curve : kAllCurves) {
        EXPECT_EQ(evaluate_curve(0.0f, curve).a, 1.0f);
        EXPECT_EQ(evaluate_curve(0.0f, curve).b, 0.0f);
        EXPECT_EQ(evaluate_curve(1.0f, curve).a, 0.0f);
        EXPECT_EQ(evaluate_curve(1.0f, curve).b, 1.0f);
    }
}

TEST(FaderCurves, InvalidPositionsAreSafe) {
    const float bad[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity()};
    for (FaderCurve curve : kAllCurves) {
        for (float x : bad) {
            const auto g = evaluate_curve(x, curve);
            EXPECT_EQ(g.a, 1.0f);
            EXPECT_EQ(g.b, 0.0f);
        }
        EXPECT_EQ(evaluate_curve(-5.0f, curve).a, 1.0f); // out of range clamps
        EXPECT_EQ(evaluate_curve(5.0f, curve).b, 1.0f);
    }
    // A non-finite cut width falls back to the default instead of producing NaN.
    const auto g = evaluate_curve(0.5f, FaderCurve::FastCut, std::numeric_limits<float>::quiet_NaN());
    EXPECT_EQ(g.a, 1.0f);
}

TEST(FaderCurves, EqualPowerInvariant) {
    for (int i = 0; i <= 10000; ++i) {
        const auto g = evaluate_curve(static_cast<float>(i) / 10000.0f, FaderCurve::EqualPower);
        ASSERT_NEAR(g.a * g.a + g.b * g.b, 1.0f, 1e-6f);
    }
}

TEST(FaderCurves, CentreGainsMatchTheDesign) {
    EXPECT_NEAR(db(evaluate_curve(0.5f, FaderCurve::Linear).a), -6.02, 0.01);
    EXPECT_NEAR(db(evaluate_curve(0.5f, FaderCurve::EqualPower).a), -3.01, 0.01);
    EXPECT_NEAR(db(evaluate_curve(0.5f, FaderCurve::Dipped).a), -5.00, 0.01);
    EXPECT_NEAR(db(evaluate_curve(0.5f, FaderCurve::Dipped).b), -5.00, 0.01);
    EXPECT_EQ(evaluate_curve(0.5f, FaderCurve::FastCut).a, 1.0f);
    EXPECT_EQ(evaluate_curve(0.5f, FaderCurve::FastCut).b, 1.0f);
}

// Identical in-phase inputs at the centre: the sum's gain is a + b. This is why input trim exists.
TEST(FaderCurves, CoherentPeakAtCentre) {
    const auto sum_db = [](FaderCurve c) {
        const auto g = evaluate_curve(0.5f, c);
        return db(g.a + g.b);
    };
    EXPECT_NEAR(sum_db(FaderCurve::EqualPower), 3.01, 0.01);
    EXPECT_NEAR(sum_db(FaderCurve::FastCut), 6.02, 0.01);
    EXPECT_NEAR(sum_db(FaderCurve::Linear), 0.0, 0.01);
}

TEST(FaderCurves, FastCutReachesFullGainWithinTheCutWidth) {
    const auto g = evaluate_curve(0.05f, FaderCurve::FastCut, 0.05f);
    EXPECT_EQ(g.b, 1.0f);
    EXPECT_NEAR(evaluate_curve(0.025f, FaderCurve::FastCut, 0.05f).b, 0.5f, 1e-6f);
}
