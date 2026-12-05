#pragma once

// RealFft — a power-of-two real FFT on Apple Accelerate (vDSP), returning the power spectrum.
//
// power_spectrum() fills bins 0..N/2 with |X[k]|^2 / N^2 * 4 (one-sided, so a full-scale sine of
// amplitude 1 at a bin centre reads ~1 before windowing). Used by the listeners on the analysis
// worker. prepare() allocates; power_spectrum() does not.

#include <cstddef>
#include <vector>

namespace xfade::features {

class RealFft {
public:
    RealFft() = default;
    ~RealFft();
    RealFft(const RealFft&) = delete;
    RealFft& operator=(const RealFft&) = delete;

    // size must be a power of two >= 16. Control thread.
    void prepare(std::size_t size);
    std::size_t size() const noexcept { return size_; }

    // input: `size` real samples (already windowed). power: size / 2 + 1 bins.
    void power_spectrum(const float* input, float* power) noexcept;

private:
    std::size_t size_ = 0;
    void* setup_ = nullptr; // vDSP_DFT_Setup
    std::vector<float> even_, odd_, re_, im_;
};

} // namespace xfade::features
