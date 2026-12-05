#pragma once

// Reading and writing a calibrated sensitivity matrix J (k components x 10 actuators, latent units per
// dB). Written by xfade_calibrate next to the pair's PCA model; loaded by the engine host before audio
// starts. A file for a different number of components or actuators is refused.

#include <cstddef>
#include <filesystem>
#include <string>

#include "xfade/latent/latent_controller.hpp"

namespace xfade::latent {

struct SensitivityFile {
    Sensitivity j{};
    std::size_t components = 0;
    double base_db = -3.0, delta_db = 1.5;
};

void save_sensitivity(const std::filesystem::path& path, const SensitivityFile& file, const std::string& note);
SensitivityFile load_sensitivity(const std::filesystem::path& path); // throws std::runtime_error

} // namespace xfade::latent
