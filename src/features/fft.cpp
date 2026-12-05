#include "xfade/features/fft.hpp"

#include <Accelerate/Accelerate.h>

#include <stdexcept>

namespace xfade::features {

RealFft::~RealFft() {
    if (setup_) vDSP_DFT_DestroySetup(static_cast<vDSP_DFT_Setup>(setup_));
}

void RealFft::prepare(std::size_t size) {
    if (size < 16 || (size & (size - 1)) != 0) throw std::invalid_argument("RealFft size must be a power of two >= 16");
    if (setup_) vDSP_DFT_DestroySetup(static_cast<vDSP_DFT_Setup>(setup_));
    setup_ = vDSP_DFT_zrop_CreateSetup(nullptr, static_cast<vDSP_Length>(size), vDSP_DFT_FORWARD);
    if (!setup_) throw std::runtime_error("vDSP_DFT_zrop_CreateSetup failed");
    size_ = size;
    even_.assign(size / 2, 0.0f);
    odd_.assign(size / 2, 0.0f);
    re_.assign(size / 2, 0.0f);
    im_.assign(size / 2, 0.0f);
}

void RealFft::power_spectrum(const float* input, float* power) noexcept {
    const std::size_t half = size_ / 2;
    // vDSP's real DFT takes the signal split into even and odd samples.
    for (std::size_t i = 0; i < half; ++i) {
        even_[i] = input[2 * i];
        odd_[i] = input[2 * i + 1];
    }
    vDSP_DFT_Execute(static_cast<vDSP_DFT_Setup>(setup_), even_.data(), odd_.data(), re_.data(), im_.data());

    // vDSP's zrop output is scaled by 2 and packs DC in re[0] and Nyquist in im[0].
    // One-sided power normalised so a unit-amplitude bin-centred sine (unwindowed) reads 1.
    const float scale = 1.0f / (static_cast<float>(size_) * static_cast<float>(size_));
    power[0] = re_[0] * re_[0] * scale * 0.25f;
    power[half] = im_[0] * im_[0] * scale * 0.25f;
    for (std::size_t k = 1; k < half; ++k) power[k] = (re_[k] * re_[k] + im_[k] * im_[k]) * scale;
}

} // namespace xfade::features
