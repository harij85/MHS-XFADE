// Latent gate L1: mathematical validity of the PCA model.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <numeric>
#include <vector>

#include "xfade/latent/pca_model.hpp"

using namespace xfade::latent;

namespace {

struct Rng {
    std::uint64_t s;
    double uniform() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>(s >> 11) / 9007199254740992.0;
    }
    double gauss() { // Box–Muller
        const double u1 = std::max(uniform(), 1e-12), u2 = uniform();
        return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * 3.141592653589793 * u2);
    }
};

// Rows driven by 2 hidden factors plus a little noise: PCA should find 2 dominant components.
std::vector<FeatureVector> two_factor_rows(std::size_t n, std::uint64_t seed) {
    Rng r{seed};
    std::vector<FeatureVector> rows(n);
    for (auto& row : rows) {
        const double f1 = r.gauss() * 3.0, f2 = r.gauss();
        for (std::size_t d = 0; d < kDims; ++d)
            row[d] = static_cast<float>((d % 2 ? f1 : 0.5 * f1) + (d % 3 == 0 ? f2 : -f2) + 0.05 * r.gauss() + 10.0 * d);
    }
    return rows;
}

} // namespace

// Hand-checkable 3x3: eigenvalues of [[2,1,0],[1,2,0],[0,0,1]] are 3, 1, 1.
TEST(Pca, JacobiOnAKnownMatrix) {
    std::vector<double> v;
    const auto values = symmetric_eigen({2, 1, 0, 1, 2, 0, 0, 0, 1}, 3, v);
    EXPECT_NEAR(values[0], 3.0, 1e-12);
    EXPECT_NEAR(values[1], 1.0, 1e-12);
    EXPECT_NEAR(values[2], 1.0, 1e-12);
    EXPECT_NEAR(std::abs(v[0 * 3 + 0]), 1.0 / std::sqrt(2.0), 1e-12); // first eigenvector (1,1,0)/sqrt2
    EXPECT_NEAR(std::abs(v[1 * 3 + 0]), 1.0 / std::sqrt(2.0), 1e-12);
}

TEST(Pca, EigenvectorsOrthonormalAndVarianceSumsToOne) {
    const auto model = PcaModel::fit(two_factor_rows(2000, 1), 8);
    for (std::size_t a = 0; a < 8; ++a)
        for (std::size_t b = 0; b < 8; ++b) {
            double dot = 0.0;
            for (std::size_t f = 0; f < kDims; ++f) dot += double(model.loading(a, f)) * model.loading(b, f);
            EXPECT_NEAR(dot, a == b ? 1.0 : 0.0, 1e-6) << a << "," << b;
        }
    EXPECT_NEAR(model.cumulative_explained(kDims), 1.0, 1e-9);
    EXPECT_GT(model.cumulative_explained(2), 0.95); // two hidden factors explain nearly everything
    EXPECT_EQ(PcaModel::components_for(model.eigenvalues(), 0.9, 1, 8), 2u);
}

TEST(Pca, ProjectionAndReconstruction) {
    const auto rows = two_factor_rows(2000, 2);
    const auto model = PcaModel::fit(rows, 2);
    double worst = 0.0;
    for (std::size_t i = 0; i < 100; ++i) {
        LatentVector z;
        FeatureVector back;
        model.project(rows[i], z);
        model.reconstruct(z, back);
        for (std::size_t f = 0; f < kDims; ++f) worst = std::max(worst, std::abs(double(back[f]) - rows[i][f]) / model.scale(f));
    }
    EXPECT_LT(worst, 0.2); // only the 0.05-sd noise is lost (in standardised units)
    // The mean projects to the origin.
    FeatureVector mean;
    for (std::size_t f = 0; f < kDims; ++f) mean[f] = model.mean(f);
    LatentVector z;
    model.project(mean, z);
    for (std::size_t c = 0; c < 2; ++c) EXPECT_NEAR(z[c], 0.0f, 1e-4f);
}

TEST(Pca, DeterministicAndRoundTripsThroughAFile) {
    const auto rows = two_factor_rows(500, 3);
    const auto a = PcaModel::fit(rows, 4), b = PcaModel::fit(rows, 4);
    for (std::size_t c = 0; c < 4; ++c)
        for (std::size_t f = 0; f < kDims; ++f) ASSERT_EQ(a.loading(c, f), b.loading(c, f));
    const auto path = std::filesystem::temp_directory_path() / "xfade_pca_test.txt";
    a.save(path, "test");
    const auto loaded = PcaModel::load(path);
    ASSERT_EQ(loaded.k(), 4u);
    LatentVector za, zl;
    a.project(rows[7], za);
    loaded.project(rows[7], zl);
    for (std::size_t c = 0; c < 4; ++c) EXPECT_NEAR(za[c], zl[c], 1e-4f);
}

TEST(Pca, ConstantFeatureIsGuardedAndBadInputRejected) {
    auto rows = two_factor_rows(200, 4);
    for (auto& r : rows) r[5] = 7.0f; // never changes
    const auto model = PcaModel::fit(rows, 3);
    EXPECT_EQ(model.scale(5), static_cast<float>(PcaModel::kMinScale));
    LatentVector z;
    model.project(rows[0], z);
    for (std::size_t c = 0; c < 3; ++c) EXPECT_TRUE(std::isfinite(z[c]));
    EXPECT_THROW(PcaModel::fit({rows[0], rows[1]}, 2), std::invalid_argument);
    EXPECT_THROW(PcaModel::fit(rows, 9), std::invalid_argument);
}

TEST(Pca, MaskedFeaturesNeverInfluenceTheLatentState) {
    const auto rows = two_factor_rows(500, 5);
    const auto model = PcaModel::fit(rows, 3, PcaModel::core_features_mask());
    for (std::size_t c = 0; c < 3; ++c)
        for (std::size_t f = xfade::features::kCoreFeatureCount; f < kDims; ++f) EXPECT_NEAR(model.loading(c, f), 0.0f, 1e-6f);
    auto changed = rows[0];
    for (std::size_t f = xfade::features::kCoreFeatureCount; f < kDims; ++f) changed[f] += 100.0f; // only chroma moves
    LatentVector z0, z1;
    model.project(rows[0], z0);
    model.project(changed, z1);
    EXPECT_EQ(z0, z1);
    EXPECT_NEAR(model.cumulative_explained(xfade::features::kCoreFeatureCount), 1.0, 1e-9);
}
