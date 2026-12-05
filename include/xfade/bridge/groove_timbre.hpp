#pragma once

// GrooveTimbre — Bridge generator G2: Track B's sound playing Track A's groove.
//
// B runs through Genesis-Evo's resonant FilterBank (12 band-passes, 40 Hz – 10 kHz). A runs through a
// matching bank of envelope followers (the same TPT band-pass at the same centres and Q). Every control
// tick (16 samples) each of B's bands is set to A's envelope in that band, relative to A's loudest band
// over the last couple of seconds (a slowly decaying peak hold), so when A goes quiet B goes quiet too:
// B's timbre is shaped in time by A's rhythm — new material that belongs to neither track alone.
//
// morph (0..1) moves the band levels from A's envelopes (0) to neutral, all bands open (1), so as the
// transition progresses the result relaxes into B as itself.
//
// prepare() on the control thread; process() on the audio thread (no allocation).

#include <array>
#include <cstddef>
#include <cstdint>

#include "core/filter_bank.hpp"

namespace xfade::bridge {

class GrooveTimbre {
public:
    static constexpr int kBands = 12;
    static constexpr double kStartHz = 40.0;
    static constexpr double kResonance = 0.3;
    static constexpr double kAttackMs = 5.0;
    static constexpr double kReleaseMs = 120.0;
    static constexpr double kReferenceReleaseS = 2.0; // how fast the "loudest recent band" reference decays

    void prepare(double sample_rate) noexcept;
    void reset() noexcept;

    // Writes (does not mix) out = B through the bank shaped by A's band envelopes.
    void process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                 float* out_left, float* out_right, std::size_t frames, float morph) noexcept;

    // Current normalised band levels (diagnostics and tests).
    const std::array<double, kBands>& levels() const noexcept { return levels_; }

private:
    genesis::FilterBank bank_;
    // Envelope-follower band-passes on A (mono), same topology as the bank: TPT state-variable filter.
    std::array<double, kBands> g_{}, two_r_{}, h_{}, s1_{}, s2_{}, envelope_{};
    std::array<double, kBands> levels_{};
    double attack_ = 0.0, release_ = 0.0;
    double reference_ = 0.0, reference_keep_ = 0.0; // slowly decaying max of A's band envelopes
    std::uint32_t tick_ = 0;
};

} // namespace xfade::bridge
