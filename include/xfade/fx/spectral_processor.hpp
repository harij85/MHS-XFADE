#pragma once

// SpectralProcessor — one deck's 4-band EQ / isolator (DJ mixer brief §6), built on Genesis-Evo's
// BandSplitter (third_party/genesis_evo, unchanged).
//
// The deck is split at 180 / 500 / 3000 Hz (features::kBandSplitsHz, shared with the listeners) by a
// Linkwitz–Riley 4th-order tree. Each band passes the allpasses of the crossovers it skipped, so the
// four bands always sum to an *allpass* of the input: flat magnitude at every frequency, zero latency,
// phase documented (it is the phase of three LR4 crossovers). Each band then gets a gain.
//
// Topology (brief §6, "choose and document one"): these band gains are bounded *trims* in [0, 1]
// applied before the deck's single full-range fader VCA. The fader is never duplicated per band, so
// gains are never squared.
//
// Band gains ramp linearly per sample over kRampMs (no clicks); a target equal to the current one is a
// no-op, like VirtualVca.
//
// Transparent when unused: the allpass sum is flat in level but rotates phase near each crossover,
// and on mastered (peak-limited) material that rotation alone raises sample peaks by several dB
// (measured: 4–5 dB more limiter gain reduction on the fixtures). So while every band is at unity the
// output is the *dry* input, bit for bit. When any band is cut, the output crossfades (linearly, over
// kEngageMs) from dry to the processed bands, and back once every band has returned to unity. The
// filters run all the time, so engaging never starts from a cold state.
//
// prepare() on the control thread; set_band_gain() / process() on the audio thread (no allocation).

#include <array>
#include <cstddef>

#include "core/timefield/band_splitter.hpp"
#include "xfade/dsp/virtual_vca.hpp"

namespace xfade::fx {

class SpectralProcessor {
public:
    static constexpr int kBands = 4;
    static constexpr float kRampMs = 30.0f;
    static constexpr float kEngageMs = 20.0f;
    enum Band : int { kLow = 0, kLowMid = 1, kHighMid = 2, kHigh = 3 };

    void prepare(double sample_rate) noexcept;
    void reset() noexcept;

    // Attenuation-only target for one band, ramped over kRampMs (ramp_ms overrides, e.g. for a cut).
    void set_band_gain(int band, float gain, float ramp_ms = kRampMs) noexcept;
    float band_gain(int band) const noexcept { return gains_[static_cast<std::size_t>(band)].gain(); }
    float band_target(int band) const noexcept { return gains_[static_cast<std::size_t>(band)].target(); }

    // In place, stereo.
    void process(float* left, float* right, std::size_t frames) noexcept;

    // 0 = dry (bypassed, bit-exact), 1 = fully processed.
    float engagement() const noexcept { return engage_.gain(); }

private:
    genesis::timefield::BandSplitter splitter_;
    std::array<dsp::VirtualVca, kBands> gains_;
    dsp::VirtualVca engage_; // dry -> processed crossfade
    std::array<bool, genesis::timefield::BandSplitter::kMaxBands> phase_off_{};
    std::array<double, genesis::timefield::BandSplitter::kMaxBands> phase_c_{};
};

} // namespace xfade::fx
