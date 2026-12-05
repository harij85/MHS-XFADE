#include "xfade/latent/latent_controller.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::latent {

namespace {

float smoothstep(float x, float lo, float hi) noexcept {
    const float t = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

bool offsets_in_bounds(const LatentOffsets& o) noexcept {
    for (float v : o.db)
        if (!std::isfinite(v) || v > 0.0f || v < LatentController::kMinDb) return false;
    return std::isfinite(o.tracking_error);
}

void LatentController::configure(const PcaModel& model, const Sensitivity* sensitivity) noexcept {
    model_ = &model;
    has_sensitivity_ = sensitivity != nullptr;
    if (sensitivity) j_ = *sensitivity;
    // Each component's role from its strongest loading (latent brief §7.2: read the loadings first).
    for (std::size_t c = 0; c < model.k(); ++c) {
        std::size_t best = 0;
        for (std::size_t f = 1; f < kDims; ++f)
            if (std::abs(model.loading(c, f)) > std::abs(model.loading(c, best))) best = f;
        using namespace features;
        role_[c] = (best == kBandLowDb || best == kRmsDb || best == kBandLowMidDb) ? Role::BassBody
                   : (best == kBandHighDb || best == kBandHighMidDb || best == kCentroidHz || best == kSpreadHz)
                       ? Role::Brightness
                       : Role::Linear;
    }
    reset();
}

float LatentController::progress(std::size_t component, float u) const noexcept {
    if (trajectory_ == Trajectory::Linear) return u;
    switch (role_[component]) {
    case Role::BassBody: return smoothstep(u, 0.35f, 0.75f);   // bass and body change over late
    case Role::Brightness: return smoothstep(u, 0.0f, 0.6f);   // brightness leads
    default: return u;
    }
}

const Offsets& LatentController::update(const FeatureVector& a, const FeatureVector& b, const FeatureVector& out,
                                        float u, int outgoing) noexcept {
    if (!model_ || !std::isfinite(u)) return offsets_;
    u = std::clamp(u, 0.0f, 1.0f);
    LatentVector za, zb;
    model_->project(a, za);
    model_->project(b, zb);
    model_->project(out, observed_);
    LatentVector e{};
    double norm = 0.0;
    // Progress p away from the outgoing deck: u for A -> B, 1 - u for B -> A.
    const bool from_b = outgoing == 1;
    const float p = from_b ? 1.0f - u : u;
    for (std::size_t c = 0; c < model_->k(); ++c) {
        const float phi = progress(c, p);
        const float z_out = from_b ? zb[c] : za[c], z_in = from_b ? za[c] : zb[c];
        target_[c] = (1.0f - phi) * z_out + phi * z_in;
        e[c] = target_[c] - observed_[c];
        norm += static_cast<double>(e[c]) * e[c];
    }
    error_norm_ = std::sqrt(norm);
    if (mapping_ == Mapping::Calibrated && has_sensitivity_) calibrated_step(e);
    else deterministic_step(out);
    return offsets_;
}

void LatentController::calibrated_step(const LatentVector& e) noexcept {
    const std::size_t k = model_->k();
    // Normal equations: (J^T J + lambda I) step = J^T e.
    std::array<std::array<double, kActuators>, kActuators> jtj{};
    std::array<double, kActuators> jte{};
    for (std::size_t p = 0; p < kActuators; ++p) {
        for (std::size_t q = 0; q < kActuators; ++q)
            for (std::size_t c = 0; c < k; ++c) jtj[p][q] += j_[c][p] * j_[c][q];
        for (std::size_t c = 0; c < k; ++c) jte[p] += j_[c][p] * e[c];
    }
    double diag = 0.0;
    for (std::size_t p = 0; p < kActuators; ++p) diag += jtj[p][p];
    const double lambda = kLambda * std::max(diag / kActuators, 1e-9);
    std::array<double, kActuators> step{};
    if (!solve_regularised(jtj, lambda, jte, step)) return;
    for (std::size_t p = 0; p < kActuators; ++p) {
        const double s = std::clamp(kGain * step[p], -kMaxStepDb, kMaxStepDb);
        offsets_[p] = static_cast<float>(std::clamp(offsets_[p] + s, static_cast<double>(kMinDb), 0.0));
    }
}

void LatentController::deterministic_step(const FeatureVector& out) noexcept {
    // Baseline without J: compare the target's reconstructed band energies with the output's, and cut
    // (both decks equally) where the output is louder than the target. Width likewise via side/mid.
    FeatureVector target_x;
    model_->reconstruct(target_, target_x);
    for (int band = 0; band < 4; ++band) {
        const std::size_t f = features::kBandLowDb + static_cast<std::size_t>(band);
        const float excess = out[f] - target_x[f];
        const float want = std::clamp(-excess, kMinDb, 0.0f);
        for (int deck = 0; deck < 2; ++deck) {
            float& o = offsets_[actuator_band(deck, band)];
            o += static_cast<float>(std::clamp(static_cast<double>(want - o) * kGain, -kMaxStepDb, kMaxStepDb));
        }
    }
    const float width_excess = out[features::kSideMidDb] - target_x[features::kSideMidDb];
    for (int deck = 0; deck < 2; ++deck) {
        float& o = offsets_[actuator_width(deck)];
        const float want = std::clamp(-width_excess, kMinDb, 0.0f);
        o += static_cast<float>(std::clamp(static_cast<double>(want - o) * kGain, -kMaxStepDb, kMaxStepDb));
    }
}

bool solve_regularised(const std::array<std::array<double, kActuators>, kActuators>& a, double lambda,
                       const std::array<double, kActuators>& b, std::array<double, kActuators>& x) noexcept {
    // Cholesky of A + lambda I, then two triangular solves. Fixed size, no allocation.
    std::array<std::array<double, kActuators>, kActuators> l{};
    for (std::size_t i = 0; i < kActuators; ++i) {
        for (std::size_t j = 0; j <= i; ++j) {
            double s = a[i][j] + (i == j ? lambda : 0.0);
            for (std::size_t m = 0; m < j; ++m) s -= l[i][m] * l[j][m];
            if (i == j) {
                if (!(s > 0.0) || !std::isfinite(s)) return false;
                l[i][i] = std::sqrt(s);
            } else {
                l[i][j] = s / l[j][j];
            }
        }
    }
    std::array<double, kActuators> y{};
    for (std::size_t i = 0; i < kActuators; ++i) {
        double s = b[i];
        for (std::size_t m = 0; m < i; ++m) s -= l[i][m] * y[m];
        y[i] = s / l[i][i];
    }
    for (std::size_t i = kActuators; i-- > 0;) {
        double s = y[i];
        for (std::size_t m = i + 1; m < kActuators; ++m) s -= l[m][i] * x[m];
        x[i] = s / l[i][i];
    }
    for (double v : x)
        if (!std::isfinite(v)) return false;
    return true;
}

Sensitivity estimate_sensitivity(const std::function<LatentVector(const Offsets&)>& measure, const Offsets& base,
                                 double delta, std::size_t components) {
    Sensitivity j{};
    for (std::size_t p = 0; p < kActuators; ++p) {
        Offsets up = base, down = base;
        up[p] = static_cast<float>(base[p] + delta);
        down[p] = static_cast<float>(base[p] - delta);
        const LatentVector zu = measure(up), zd = measure(down);
        for (std::size_t c = 0; c < components; ++c) j[c][p] = (static_cast<double>(zu[c]) - zd[c]) / (2.0 * delta);
    }
    return j;
}

} // namespace xfade::latent
