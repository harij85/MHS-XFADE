#pragma once

// XFADE vendoring shim (not a Genesis-Evo file). filter_bank.hpp needs only this constant from
// core/partial_bank.hpp (1,100 lines of synth code XFADE does not use); the value and name are
// copied unchanged from partial_bank.hpp at tag phase2-completion-2026-11-25 (spectral-spec section 6).

#include <cstdint>

namespace genesis {

inline constexpr std::uint32_t kControlTickSamples = 16;

} // namespace genesis
