#pragma once

// LatentController — Layer 2: steers the mix through the shared PCA space (latent brief §7–9).
//
// Inputs every update (analysis worker, ~30 Hz): the latest feature frames of A, B and the actual
// output, and the fader position u. It projects all three into the pair's PcaModel and:
//   target   V1 linear:        z_t = (1 - u) z_A + u z_B
//            V2 DJ-informed:   per component, z_t,c = (1 - phi_c(u)) z_A,c + phi_c(u) z_B,c, where
//                              phi_c is chosen from the component's strongest loading: bass/body
//                              components move late (as DJs swap bass late), brightness early, others
//                              linearly. Tied to loadings, never assumed.
//            + excursion:      optional bass/brightness dip mid-transition, e * sin(pi p) * x (ported from
//                              the latent-space-fader POC; e = 0 = off, bit-identical). The path itself
//                              is defined once in latent/trajectory.hpp (also drawn by the LatentMonitor).
//   error    e = z_t - z_out  (closed loop: z_out is measured from the real output by a third listener)
//   control  Calibrated (V4): one regularised solve per update with the measured sensitivity matrix J
//                              (k components x p actuators): step = (J^T J + lambda I)^-1 J^T e, scaled by
//                              kGain, limited to kMaxStepDb per actuator, integrated and clamped.
//            Deterministic:     the comparison baseline, no J: reconstruct the target features and cut
//                              each band (both decks) by how much the output exceeds the target there,
//                              and narrow the width if the output is wider than the target.
//   output   offsets in dB per actuator, all in [kMinDb, 0]: cuts only, never boosts.
// The engine then applies them as theta = theta_DJ x 10^(d w(u) offset / 20) (depth d, envelope w).
//
// Analysis worker only. Fixed-size arithmetic (p = 10, k <= 8): no allocation, no iteration count that
// depends on the data.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "xfade/latent/pca_model.hpp"
#include "xfade/latent/trajectory.hpp"

namespace xfade::latent {

// Actuators: per deck (0 = A, 1 = B) the 4 band trims of the spectral EQ, then the stereo width.
inline constexpr std::size_t kActuators = 10;
inline constexpr std::size_t actuator_band(int deck, int band) noexcept { return static_cast<std::size_t>(deck * 5 + band); }
inline constexpr std::size_t actuator_width(int deck) noexcept { return static_cast<std::size_t>(deck * 5 + 4); }
using Offsets = std::array<float, kActuators>; // dB, <= 0
using Sensitivity = std::array<std::array<double, kActuators>, kMaxComponents>; // J[component][actuator], z per dB

enum class Mapping : std::uint8_t { Deterministic, Calibrated };

struct LatentOffsets {
    std::uint64_t position = 0; // sample clock of the analysis it came from
    bool valid = false;
    Offsets db{};
    float tracking_error = 0.0f; // |z_t - z_out| (diagnostics)
};

bool offsets_in_bounds(const LatentOffsets& o) noexcept;

class LatentController {
public:
    static constexpr float kMinDb = -12.0f;
    static constexpr double kGain = 0.3;        // fraction of the computed correction applied per update
    static constexpr double kMaxStepDb = 0.5;   // per actuator per update (~15 dB/s at 30 Hz)
    static constexpr double kLambda = 0.05;     // ridge term, relative to the mean diagonal of J^T J

    void configure(const PcaModel& model, const Sensitivity* sensitivity) noexcept;
    void set_trajectory(Trajectory t) noexcept { trajectory_ = t; }
    // Excursion amount e in [0, 1] (0 = off). Moves only the target, so it only changes the bounded cuts.
    void set_excursion(float e) noexcept { excursion_ = std::isfinite(e) ? std::clamp(e, 0.0f, 1.0f) : 0.0f; }
    float excursion() const noexcept { return excursion_; }
    const TrajectoryShape& shape() const noexcept { return shape_; }
    void set_mapping(Mapping m) noexcept { mapping_ = m; }
    void reset() noexcept { offsets_.fill(0.0f); }
    bool ready() const noexcept { return model_ != nullptr && (mapping_ == Mapping::Deterministic || has_sensitivity_); }

    // One control update. Returns the new offsets (also kept as the controller's state).
    // `outgoing`: the deck the transition leaves (0 = A, 1 = B). The trajectory is measured from the
    // outgoing deck's state, so a B -> A transition is the exact mirror of A -> B (the DJ-informed
    // timing — bass late, brightness early — belongs to the transition, not to deck A).
    const Offsets& update(const FeatureVector& a, const FeatureVector& b, const FeatureVector& out, float u,
                          int outgoing = 0) noexcept;

    const LatentVector& target() const noexcept { return target_; }
    const LatentVector& observed() const noexcept { return observed_; }
    double tracking_error() const noexcept { return error_norm_; }
    // phi_c(u) for component c (exposed for tests and the monitor).
    float progress(std::size_t component, float u) const noexcept;

private:
    void calibrated_step(const LatentVector& e) noexcept;
    void deterministic_step(const FeatureVector& out) noexcept;

    const PcaModel* model_ = nullptr;
    Sensitivity j_{};
    bool has_sensitivity_ = false;
    TrajectoryShape shape_;
    Trajectory trajectory_ = Trajectory::Linear;
    float excursion_ = 0.0f;
    Mapping mapping_ = Mapping::Calibrated;
    Offsets offsets_{};
    LatentVector target_{}, observed_{};
    double error_norm_ = 0.0;
};

// Finite-difference sensitivity: measure(offsets) -> latent state. Central differences of size `delta`
// (dB) around `base`, per actuator. Used offline by xfade_calibrate and by the tests (synthetic plants).
Sensitivity estimate_sensitivity(const std::function<LatentVector(const Offsets&)>& measure, const Offsets& base,
                                 double delta, std::size_t components);

// Solves (A + lambda I) x = b for a symmetric positive-definite p x p A (Cholesky). Exposed for tests.
bool solve_regularised(const std::array<std::array<double, kActuators>, kActuators>& a, double lambda,
                       const std::array<double, kActuators>& b, std::array<double, kActuators>& x) noexcept;

} // namespace xfade::latent
