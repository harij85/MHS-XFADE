// LatentController and calibration on synthetic plants with known answers.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "xfade/latent/latent_controller.hpp"

using namespace xfade::latent;

namespace {

// A model whose components are simple: component c reads feature c directly (identity-like), so the
// "latent state" of a feature vector is easy to reason about.
PcaModel identity_model(std::size_t k) {
    std::vector<FeatureVector> rows;
    std::uint64_t s = 1;
    for (int i = 0; i < 3000; ++i) {
        FeatureVector r{};
        for (std::size_t f = 0; f < kDims; ++f) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            const double u = static_cast<double>(s >> 11) / 9007199254740992.0 - 0.5;
            r[f] = static_cast<float>(u * (f < k ? 10.0 * (k - f) : 0.01)); // first k features carry the variance
        }
        rows.push_back(r);
    }
    return PcaModel::fit(rows, k);
}

} // namespace

TEST(Calibration, FiniteDifferencesRecoverAKnownLinearPlant) {
    Sensitivity truth{};
    for (std::size_t c = 0; c < 4; ++c)
        for (std::size_t p = 0; p < kActuators; ++p)
            truth[c][p] = 0.1 * static_cast<double>(static_cast<int>(c) + 1) * (p % 3 == 0 ? 1.0 : -1.0) + 0.01 * static_cast<double>(p);
    const auto plant = [&](const Offsets& o) {
        LatentVector z{};
        for (std::size_t c = 0; c < 4; ++c)
            for (std::size_t p = 0; p < kActuators; ++p) z[c] += static_cast<float>(truth[c][p] * o[p]);
        return z;
    };
    Offsets base{};
    base.fill(-3.0f);
    const auto j = estimate_sensitivity(plant, base, 1.5, 4);
    const auto j_half = estimate_sensitivity(plant, base, 0.75, 4);
    for (std::size_t c = 0; c < 4; ++c)
        for (std::size_t p = 0; p < kActuators; ++p) {
            EXPECT_NEAR(j[c][p], truth[c][p], 1e-5);
            EXPECT_NEAR(j[c][p], j_half[c][p], 1e-5); // linear plant: half-delta agrees
        }
    EXPECT_EQ(estimate_sensitivity(plant, base, 1.5, 4)[2][7], j[2][7]); // deterministic
}

TEST(Calibration, RegularisedSolveMatchesADirectSolveAndSurvivesRankDeficiency) {
    std::array<std::array<double, kActuators>, kActuators> a{};
    std::array<double, kActuators> b{}, x{};
    for (std::size_t i = 0; i < kActuators; ++i) {
        a[i][i] = 2.0 + i;
        b[i] = 1.0;
    }
    ASSERT_TRUE(solve_regularised(a, 0.0, b, x));
    for (std::size_t i = 0; i < kActuators; ++i) EXPECT_NEAR(x[i], 1.0 / (2.0 + i), 1e-12);
    // All-zero A (no actuator does anything): only lambda keeps it solvable, and the answer stays finite.
    std::array<std::array<double, kActuators>, kActuators> zero{};
    ASSERT_TRUE(solve_regularised(zero, 0.1, b, x));
    for (double v : x) EXPECT_NEAR(v, 10.0, 1e-9);
    EXPECT_FALSE(solve_regularised(zero, 0.0, b, x)); // without lambda it must refuse, not produce inf
}

// Closed loop on a synthetic plant: the output's latent state is z_mix + J * offsets. The calibrated
// controller must reduce the tracking error steadily while every offset stays a bounded cut and every
// per-update change is limited.
TEST(LatentController, CalibratedControllerConvergesOnALinearPlant) {
    const auto model = identity_model(4);
    Sensitivity j{};
    for (std::size_t p = 0; p < kActuators; ++p) j[p % 4][p] = 0.2; // each cut (negative dB) lowers one component
    LatentController c;
    c.configure(model, &j);
    c.set_trajectory(Trajectory::Linear);
    c.set_mapping(Mapping::Calibrated);

    // A and B at the model mean (target z = 0); the un-adjusted output sits at z = +0.7 on every
    // component, so reaching the target needs cuts only. (A state that needs a boost is unreachable by
    // design: the controller only cuts.)
    FeatureVector a{};
    for (std::size_t f = 0; f < kDims; ++f) a[f] = model.mean(f);
    LatentVector z_base{};
    for (std::size_t k = 0; k < 4; ++k) z_base[k] = 0.7f;

    Offsets applied{};
    double first = 0.0, last = 0.0, previous = 1e9;
    for (int step = 0; step < 400; ++step) {
        LatentVector z = z_base; // the plant: what the output measures with the offsets currently applied
        for (std::size_t k = 0; k < 4; ++k)
            for (std::size_t p = 0; p < kActuators; ++p) z[k] += static_cast<float>(j[k][p] * applied[p]);
        FeatureVector out;
        model.reconstruct(z, out);
        const Offsets o = c.update(a, a, out, 0.5f);
        for (std::size_t p = 0; p < kActuators; ++p) {
            ASSERT_LE(o[p], 0.0f);
            ASSERT_GE(o[p], LatentController::kMinDb);
            ASSERT_LE(std::abs(o[p] - applied[p]), LatentController::kMaxStepDb + 1e-5);
        }
        if (step == 0) first = c.tracking_error();
        if (step > 0) ASSERT_LE(c.tracking_error(), previous + 1e-4) << "step " << step;
        previous = last = c.tracking_error();
        applied = o;
    }
    EXPECT_GT(first, 1.0);
    EXPECT_LT(last, 0.05 * first);
}

TEST(LatentController, EndpointsTargetTheTracksThemselves) {
    const auto model = identity_model(3);
    LatentController c;
    c.configure(model, nullptr);
    c.set_mapping(Mapping::Deterministic);
    FeatureVector a{}, b{};
    for (std::size_t f = 0; f < kDims; ++f) {
        a[f] = model.mean(f) + model.scale(f);
        b[f] = model.mean(f) - model.scale(f);
    }
    LatentVector za, zb;
    model.project(a, za);
    model.project(b, zb);
    for (auto t : {Trajectory::Linear, Trajectory::DJInformed}) {
        c.set_trajectory(t);
        c.update(a, b, a, 0.0f);
        for (std::size_t k = 0; k < 3; ++k) EXPECT_NEAR(c.target()[k], za[k], 1e-5f);
        c.update(a, b, b, 1.0f);
        for (std::size_t k = 0; k < 3; ++k) EXPECT_NEAR(c.target()[k], zb[k], 1e-5f);
    }
}

TEST(LatentController, OffsetsValidation) {
    LatentOffsets o;
    EXPECT_TRUE(offsets_in_bounds(o));
    o.db[3] = 1.0f; // a boost
    EXPECT_FALSE(offsets_in_bounds(o));
    o.db[3] = -40.0f;
    EXPECT_FALSE(offsets_in_bounds(o));
    o.db[3] = std::nanf("");
    EXPECT_FALSE(offsets_in_bounds(o));
}

// A target that needs a boost cannot be reached: the controller cuts nothing it can't justify and
// never produces a positive offset.
TEST(LatentController, NeverBoostsToReachAnUnreachableTarget) {
    const auto model = identity_model(4);
    Sensitivity j{};
    for (std::size_t p = 0; p < kActuators; ++p) j[p % 4][p] = 0.2;
    LatentController c;
    c.configure(model, &j);
    FeatureVector a{};
    for (std::size_t f = 0; f < kDims; ++f) a[f] = model.mean(f);
    LatentVector below{};
    for (std::size_t k = 0; k < 4; ++k) below[k] = -0.7f; // output below the target: only a boost would help
    FeatureVector out;
    model.reconstruct(below, out);
    for (int i = 0; i < 200; ++i) {
        const auto& o = c.update(a, a, out, 0.5f);
        for (float v : o) ASSERT_EQ(v, 0.0f);
    }
}
