#pragma once

// True-peak detector: 16x Kaiser-windowed-sinc fractional-delay interpolation over a 32-sample
// window, plus parabolic refinement. Tracks inter-sample peaks to within 0.06 dB up to 0.45 fs.
// Ported unchanged from Genesis-Evo src/core/true_peak (github.com/harij85/Genesis-Evo @ cec62aa).
// prepare() is control-thread; everything else is real-time safe.

#include <array>
#include <cstddef>

namespace xfade::dsp {

class TruePeakDetector {
public:
    static constexpr int kOversample = 16;   // grid: 15 interpolated points per sample
    static constexpr int kTaps = 32;         // per phase
    static constexpr int kDelay = kTaps / 2; // future samples the detector needs

    void prepare() noexcept;

    // Peak of the interval [m, m+1) given the window x[m-15 .. m+16] (32 samples).
    double detectInterval(const double* window32) const noexcept;
    // detectInterval(w) <= peakBound() * max|w|: lets callers skip the detector exactly.
    double peakBound() const noexcept { return peakBound_; }

private:
    void interpolate(const double* w, double* a15) const noexcept;
    double peakOf(const double* w, const double* a15) const noexcept;

    std::array<std::array<double, kTaps>, kOversample - 1> coefficients_{};
    std::array<std::array<double, kOversample>, kTaps> byTap_{}; // tap-major copy (lane 15 = padding)
    double peakBound_ = 2.0;
};

} // namespace xfade::dsp
