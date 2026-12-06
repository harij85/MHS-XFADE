#pragma once

// PcaModel — the shared latent space of one track pair (latent brief §6).
//
// One basis is fitted on feature frames from *both* tracks (balanced: equal frames from each), so A and
// B land in the same coordinate system. Fitting:
//   1. standardise every feature:  x~ = (x - mean) / max(sd, eps)
//   2. covariance C = X~^T X~ / (N - 1)            (double precision)
//   3. symmetric eigendecomposition C = V L V^T    (cyclic Jacobi: deterministic, no dependencies)
//   4. keep the k leading components W = V[:, 1..k]
// Inference: z = W^T x~ (project) and x^ = mean + sd ⊙ (W z) (reconstruct).
//
// A feature mask selects which schema features the space is built from (masked features get zero
// loadings, so they never influence z). The default masks out the 12 chroma features: they are noisy,
// dominated 5 of 8 components in the first fits (only ~73% variance explained), and no XFADE actuator
// can steer them — an EQ cut does not change which notes are playing.
//
// The model records the FeatureSchema version, dimension and mask; a file written for another schema
// is refused at load. Fitting and file I/O are offline / control-thread work; project() and reconstruct()
// are allocation-free and run on the analysis worker.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "xfade/features/feature_schema.hpp"

namespace xfade::latent {

inline constexpr std::size_t kDims = features::kFeatureCount;
inline constexpr std::size_t kMaxComponents = 8;
using FeatureVector = std::array<float, kDims>;
using LatentVector = std::array<float, kMaxComponents>; // only the first k() entries are used

class PcaModel {
public:
    static constexpr double kMinScale = 1e-6;

    // Fit on rows of features (any number of rows >= 3). `components`: how many to keep (1..8).
    // Throws std::invalid_argument on bad input.
    using Mask = std::array<bool, kDims>; // true = used
    static Mask core_features_mask() noexcept; // everything except chroma
    static PcaModel fit(const std::vector<FeatureVector>& rows, std::size_t components, const Mask& mask);
    static PcaModel fit(const std::vector<FeatureVector>& rows, std::size_t components) {
        Mask all{};
        all.fill(true);
        return fit(rows, components, all);
    }
    bool uses(std::size_t feature) const noexcept { return mask_[feature]; }

    void project(const FeatureVector& x, LatentVector& z) const noexcept;
    void reconstruct(const LatentVector& z, FeatureVector& x) const noexcept;

    std::size_t k() const noexcept { return k_; }
    bool valid() const noexcept { return k_ > 0; }
    double explained_variance(std::size_t component) const noexcept;   // share of total variance
    double cumulative_explained(std::size_t components) const noexcept;
    float loading(std::size_t component, std::size_t feature) const noexcept { return w_[component][feature]; }
    float mean(std::size_t feature) const noexcept { return mean_[feature]; }
    float scale(std::size_t feature) const noexcept { return scale_[feature]; }

    // Versioned text file. load() throws std::runtime_error on a schema mismatch or a malformed file.
    void save(const std::filesystem::path& path, const std::string& note) const;
    static PcaModel load(const std::filesystem::path& path);

    // Smallest number of components reaching `share` of the variance, clamped to [lo, hi].
    static std::size_t components_for(const std::vector<double>& eigenvalues, double share, std::size_t lo, std::size_t hi);

    // All eigenvalues of the fitted covariance, descending (fit diagnostics).
    const std::vector<double>& eigenvalues() const noexcept { return eigenvalues_; }

private:
    std::size_t k_ = 0;
    FeatureVector mean_{}, scale_{};
    Mask mask_{};
    std::array<FeatureVector, kMaxComponents> w_{}; // w_[c][f]: loading of feature f on component c
    std::vector<double> eigenvalues_;
};

// Symmetric eigendecomposition (cyclic Jacobi), exposed for tests. `a` is n x n row-major and is
// destroyed; returns eigenvalues descending, with matching unit eigenvectors as the columns of `vectors`.
std::vector<double> symmetric_eigen(std::vector<double> a, std::size_t n, std::vector<double>& vectors);

// The allocation-free core of symmetric_eigen: cyclic Jacobi rotations on `a` (n x n row-major, left
// with the eigenvalues on its diagonal, unsorted) and the eigenvectors as the columns of `vectors`
// (n x n, overwritten). Bounded work (at most 100 sweeps). Used by the display-only ViewMap on the worker.
void jacobi_diagonalise(double* a, std::size_t n, double* vectors) noexcept;

} // namespace xfade::latent
