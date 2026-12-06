#pragma once

// ViewMap — a display-only 2-D map of the two decks, for the latent visualiser when no pair model is
// loaded (user decision, 2026-12-06). It NEVER steers the audio: nothing in the engine reads it except
// the LatentMonitor, which only publishes points for drawing.
//
// What it is: the same PCA as PcaModel (standardise -> covariance -> cyclic Jacobi, the shared
// jacobi_diagonalise core), on XFADE's own listener features (FeatureSchema v1, the 23 core features —
// chroma masked as in the pair models), refitted every few seconds from the most recent ~60 s of both
// decks. Balanced: the same number of recent frames from each deck (the decks weigh equally whichever
// one is outgoing), so the map is direction-free.
//
// Stable picture: a refit can swap two components or flip a sign (eigenvectors are only defined up to
// sign). Each new basis is matched to the previous one (order and sign) so points do not jump.
//
// Bounded: rows live in a fixed ring (2 x kRowsPerDeck x 23 floats, ~110 KB, allocated with the object);
// a fit is O(rows x 23^2) + a 23 x 23 Jacobi, with no allocation. Analysis worker only (one thread).

#include <array>
#include <cstddef>
#include <cstdint>

#include "xfade/features/feature_schema.hpp"
#include "xfade/latent/pca_model.hpp"

namespace xfade::latent {

class ViewMap {
public:
    static constexpr std::size_t kUsed = features::kCoreFeatureCount; // 23: everything except chroma
    static constexpr std::size_t kComponents = 2;
    static constexpr std::size_t kRowsPerDeck = 600;   // 60 s at the 10 Hz row rate
    static constexpr std::size_t kMinRows = 50;        // 5 s of a deck before it shapes the map
    static constexpr double kRowHz = 10.0;

    // Keep a feature frame of `deck` (0 = A, 1 = B). Only frames with signal should be added.
    void add(int deck, const FeatureVector& x) noexcept;
    void clear() noexcept;
    std::size_t rows(int deck) const noexcept { return count_[deck & 1]; }

    // Refit from the recent rows. Returns true if a basis exists afterwards (an earlier one is kept if
    // there are too few rows now).
    bool fit() noexcept;

    bool valid() const noexcept { return valid_; }
    std::size_t k() const noexcept { return valid_ ? kComponents : 0; }
    std::uint64_t fits() const noexcept { return fits_; }
    // PcaModel-like accessors (full schema indices; chroma loadings are 0), so a TrajectoryShape can
    // be configured from this map exactly as from a pair model.
    float loading(std::size_t component, std::size_t feature) const noexcept;
    float scale(std::size_t feature) const noexcept { return feature < kUsed ? scale_[feature] : 1.0f; }
    double explained_variance(std::size_t component) const noexcept {
        return component < kComponents ? explained_[component] : 0.0;
    }
    void project(const FeatureVector& x, LatentVector& z) const noexcept;

private:
    using Row = std::array<float, kUsed>;
    std::array<std::array<Row, kRowsPerDeck>, 2> rows_{};
    std::array<std::size_t, 2> head_{}, count_{};

    bool valid_ = false;
    std::uint64_t fits_ = 0;
    std::array<float, kUsed> mean_{}, scale_{};
    std::array<std::array<float, kUsed>, kComponents> w_{};
    std::array<double, kComponents> explained_{};

    // Fit work space (fixed size: no allocation on the worker).
    std::array<double, kUsed * kUsed> cov_{}, vectors_{};
};

} // namespace xfade::latent
