// Ported unchanged from Genesis-Evo src/core/true_peak.cpp (github.com/harij85/Genesis-Evo @ cec62aa).
#include "xfade/dsp/true_peak.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::dsp {
namespace {

constexpr double kKaiserBeta = 4.0;

// Modified Bessel function of the first kind, order 0 (power series; prepare-time only).
double besselI0(double x) noexcept {
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 40; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < 1e-17 * sum) break;
    }
    return sum;
}

double sinc(double x) noexcept {
    if (x == 0.0) return 1.0;
    const double px = std::numbers::pi_v<double> * x;
    return std::sin(px) / px;
}

} // namespace

void TruePeakDetector::prepare() noexcept {
    // Fractional-delay interpolators for the points m + k/16, k = 1..15, over x[m-15 .. m+16].
    const double half = static_cast<double>(kDelay);
    const double norm = besselI0(kKaiserBeta);
    for (int k = 1; k < kOversample; ++k) {
        double sum = 0.0;
        for (int j = 0; j < kTaps; ++j) {
            const double tau = static_cast<double>(k) / kOversample - static_cast<double>(j - (kDelay - 1));
            const double r = std::clamp(1.0 - (tau / half) * (tau / half), 0.0, 1.0);
            const double h = sinc(tau) * besselI0(kKaiserBeta * std::sqrt(r)) / norm;
            coefficients_[static_cast<std::size_t>(k - 1)][static_cast<std::size_t>(j)] = h;
            sum += h;
        }
        for (auto& c : coefficients_[static_cast<std::size_t>(k - 1)]) c /= sum; // unity DC gain
    }
    // Every grid point is |sum_j c_kj x_j| <= (sum_j |c_kj|) max|x|, and the parabolic refinement adds at
    // most a quarter of the largest grid point, so detectInterval(w) <= 1.25 * max_k sum_j |c_kj| * max|w|.
    // The relative margin covers rounding in the 32-term sums (< 1e-14) many times over.
    double absSum = 1.0;
    for (std::size_t k = 0; k + 1 < kOversample; ++k) {
        double a = 0.0;
        for (std::size_t j = 0; j < kTaps; ++j) {
            byTap_[j][k] = coefficients_[k][j];
            a += std::abs(coefficients_[k][j]);
        }
        absSum = std::max(absSum, a);
    }
    for (auto& lanes : byTap_) lanes[kOversample - 1] = 0.0; // padding lane, never read
    peakBound_ = 1.25 * absSum * (1.0 + 1e-9);
}

void TruePeakDetector::interpolate(const double* w, double* a15) const noexcept {
    // Tap-outer loop: 16 independent phase sums advance together. Each phase still adds
    // c_kj * x_j for j = 0..31 in order, exactly as a per-phase loop would.
    std::array<double, kOversample> acc{};
    for (std::size_t j = 0; j < kTaps; ++j) {
        const double x = w[j];
        for (std::size_t k = 0; k < kOversample; ++k) acc[k] += byTap_[j][k] * x;
    }
    for (std::size_t k = 0; k + 1 < kOversample; ++k) a15[k] = acc[k];
}

double TruePeakDetector::peakOf(const double* w, const double* a15) const noexcept {
    // Grid over [m, m+1]: |x[m]|, 15 interpolated points, |x[m+1]|; w[15] = x[m].
    std::array<double, kOversample + 1> a{};
    a[0] = std::abs(w[kDelay - 1]);
    for (std::size_t k = 0; k + 1 < kOversample; ++k) a[k + 1] = std::abs(a15[k]);
    a[kOversample] = std::abs(w[kDelay]);
    std::size_t best = 0;
    for (std::size_t i = 1; i < a.size(); ++i)
        if (a[i] > a[best]) best = i;
    double peak = a[best];
    if (best > 0 && best + 1 < a.size()) { // parabolic refinement of an interior maximum
        const double den = a[best - 1] - 2.0 * a[best] + a[best + 1];
        if (den < 0.0)
            peak = std::max(peak, a[best] - 0.25 * (a[best - 1] - a[best + 1]) * (a[best - 1] - a[best + 1]) / den);
    }
    return peak;
}

double TruePeakDetector::detectInterval(const double* w) const noexcept {
    std::array<double, kOversample - 1> points{};
    interpolate(w, points.data());
    return peakOf(w, points.data());
}

} // namespace xfade::dsp
