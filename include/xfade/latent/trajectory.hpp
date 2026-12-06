#pragma once

// Trajectory — the path a transition takes through a latent space: where the mix should be at fader
// position u (latent brief §7). One definition, used by the LatentController (which steers towards it)
// and the LatentMonitor (which draws it), so the picture is the path that steers the audio.
//
//   progress p    measured from the OUTGOING deck: p = u for A -> B, p = 1 - u for B -> A. Nothing is
//                 tied to deck A, so a B -> A transition is the exact mirror of A -> B.
//   per component z_t,c = (1 - phi_c(p)) z_out,c + phi_c(p) z_in,c, with
//                   Linear:      phi_c(p) = p
//                   DJInformed:  phi_c from the component's strongest loading — bass/body components
//                                change over late, brightness leads, others linearly.
//   excursion     + e * sin(pi p) * x_c   (amount e in [0, 1], off = 0)
//
// The excursion is ported from the latent-space-fader POC (Core.cpp control(), "Latent excursion ·
// bass / brightness dip"). How the POC maps onto XFADE:
//   POC  target = lerp(z_A, z_B, u) + depth * sin(pi u) * excursion,
//        excursion_k = -8 dB * w[k][low] / sd[low] - 5 dB * w[k][high] / sd[high]
//        (low = 20-180 Hz, high = 3-24 kHz band energy; u always measured from deck A).
//   XFADE
//     - lerp(z_A, z_B, u) is the Linear trajectory, with u replaced by the outgoing-deck progress p
//       (sin(pi p) = sin(pi u), so the bump itself is direction-free);
//     - the POC's "excursion depth" slider is the Excursion amount e. It is not the latent Depth d,
//       which still scales the applied offsets by d * w(u);
//     - the bands are FeatureSchema v1's band_low_db (20-180 Hz) and band_high_db (3 kHz-Nyquist),
//       with the same -8 / -5 dB move, projected through the pair's own loadings and scales;
//     - the excursion only moves the TARGET. The closed-loop controller turns the target into bounded
//       cuts (offsets in [kMinDb, 0] dB, weighted by d * w(u)). It never touches the fader's gain law
//       or the limiter, and e = 0 leaves the target bit-identical (the term is not even added).
//   (The POC applied its target through an open-loop band-energy estimate; XFADE measures the output.)
//
// Real-time safety: configure() is control/worker work (no allocation, fixed loops); progress() and
// target() are allocation-free and run on the analysis worker.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "xfade/features/feature_schema.hpp"
#include "xfade/latent/pca_model.hpp"

namespace xfade::latent {

enum class Trajectory : std::uint8_t { Linear, DJInformed };

class TrajectoryShape {
public:
    // The POC's excursion: a bass and brightness dip in the middle of the transition.
    static constexpr float kExcursionLowDb = -8.0f;
    static constexpr float kExcursionHighDb = -5.0f;

    // Reads the basis's loadings. Basis: k(), loading(component, feature), scale(feature) — a PcaModel,
    // or the display-only ViewMap.
    template <typename Basis>
    void configure(const Basis& basis) noexcept {
        k_ = basis.k();
        role_.fill(Role::Linear);
        direction_.fill(0.0f);
        for (std::size_t c = 0; c < k_ && c < kMaxComponents; ++c) {
            std::size_t best = 0;
            for (std::size_t f = 1; f < kDims; ++f)
                if (std::abs(basis.loading(c, f)) > std::abs(basis.loading(c, best))) best = f;
            using namespace features;
            role_[c] = (best == kBandLowDb || best == kRmsDb || best == kBandLowMidDb) ? Role::BassBody
                       : (best == kBandHighDb || best == kBandHighMidDb || best == kCentroidHz || best == kSpreadHz)
                           ? Role::Brightness
                           : Role::Linear;
            // z = W^T (x - mean) / sd, so a feature move dx shifts component c by w[c][f] dx_f / sd_f.
            direction_[c] = kExcursionLowDb * basis.loading(c, kBandLowDb) / basis.scale(kBandLowDb) +
                            kExcursionHighDb * basis.loading(c, kBandHighDb) / basis.scale(kBandHighDb);
            if (!std::isfinite(direction_[c])) direction_[c] = 0.0f;
        }
    }

    std::size_t k() const noexcept { return k_; }

    // phi_c(p): how far component c has moved from the outgoing deck at progress p.
    float progress(std::size_t component, float p, Trajectory trajectory) const noexcept;

    // The target at fader position u (0 = A, 1 = B). `outgoing`: the deck the transition leaves.
    // `excursion`: amount in [0, 1] (clamped; 0 or non-finite = off, target bit-identical).
    void target(const LatentVector& za, const LatentVector& zb, float u, int outgoing, Trajectory trajectory,
                float excursion, LatentVector& out) const noexcept;

    // The excursion direction x (latent units per unit amount), for tests and the monitor.
    const LatentVector& excursion_direction() const noexcept { return direction_; }

private:
    enum class Role : std::uint8_t { Linear, BassBody, Brightness };
    std::size_t k_ = 0;
    std::array<Role, kMaxComponents> role_{};
    LatentVector direction_{};
};

} // namespace xfade::latent
