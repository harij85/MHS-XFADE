#pragma once

// ControlledSpace — a wide, long reverb that stays out of the way: the Dub v2 Bridge's space, built on
// Genesis-Evo's SpaceField (third_party/genesis_evo, unchanged).
//
// Dub v1's space took the full-band send straight into a 4 s field: lows and mids piled up and it
// washed. Here the same Genesis field is kept long and wide, but controlled:
//   - send filters (Genesis primitives): two Butterworth high passes at kSendHighPassHz (24 dB/oct) and
//     one Butterworth low pass at kSendLowPassHz, so neither the kick and bass nor the hats feed it;
//   - pre-delay (SpaceField): a quarter of the outgoing beat, kept within [kMinPredelayMs,
//     kMaxPredelayMs], so the attack of each sound lands dry before its space;
//   - ducking (new, XFADE): the space's return is turned down while the key (the dry send and the
//     repeats) is loud and comes back in the gaps: a peak follower (kDuckAttackMs / kDuckReleaseMs),
//     kDuckRatio dB of cut per dB above kDuckThresholdDb, at most kDuckMaxDb. Genesis's Response unit is
//     self-keyed (it hears only what it processes), so the sidechain detector is XFADE's own; the gain
//     itself goes through a VirtualVca (ramped every kDuckTick samples, attenuation only);
//   - mid/side width: the return's mid is scaled by kMidGain (< 1), its side left at unity, so the space
//     sits wide around the centre rather than on top of it (attenuation only: never louder than the
//     field);
//   - bounded decay: kT60 while the transition plays; release() glides the decay to kReleaseT60 (in
//     the log domain over kReleaseGlideS, at control rate, through SpaceField::configure with glide) so
//     the field is 60 dB down within about kReleaseT60 + kReleaseGlideS of the release — always inside
//     the engine's kTailMaxS. A held (frozen) field never outlives the transition (same contract as v1).
//
// prepare() allocates (the FDN and delay lines); everything else is real-time safe.

#include <array>
#include <cstddef>

#include "core/timefield/primitives.hpp"
#include "core/timefield/space_field.hpp"
#include "xfade/dsp/virtual_vca.hpp"

namespace xfade::fx {

class ControlledSpace {
public:
    static constexpr double kT60 = 4.5;
    static constexpr double kReleaseT60 = 1.4;
    static constexpr double kReleaseGlideS = 0.6;
    static constexpr double kSize = 1.8;           // FDN size scale (Genesis: 0.25 .. 2): a large room
    static constexpr double kDamping = 0.45;       // highs decay at 0.45 x the T60
    static constexpr double kCrossoverHz = 2800.0;
    static constexpr double kDiffusion = 0.8;
    static constexpr double kMotionDepth = 0.2, kMotionHz = 0.17; // a slow chorus in the tail
    static constexpr double kEarlyGain = 0.35;     // mostly late field: wide, not roomy
    static constexpr double kSendHighPassHz = 280.0;
    static constexpr double kSendLowPassHz = 6000.0;
    static constexpr double kMinPredelayMs = 20.0, kMaxPredelayMs = 120.0;
    static constexpr double kDuckThresholdDb = -24.0;
    static constexpr double kDuckRatio = 0.5;      // dB of cut per dB over the threshold
    static constexpr double kDuckMaxDb = 9.0;
    static constexpr double kDuckAttackMs = 8.0, kDuckReleaseMs = 150.0;
    static constexpr std::size_t kDuckTick = 32;
    static constexpr double kMidGain = 0.7;

    void prepare(double sample_rate);
    void reset() noexcept;

    void set_beat(double beat_samples) noexcept;  // sets the pre-delay (once per transition)
    void set_freeze(bool on) noexcept;
    void release() noexcept;                      // unfreeze and shorten the decay
    bool held() const noexcept { return held_; }

    // in: the send (filtered here). key: what ducks the return (mono peak is taken).
    void process(double in_left, double in_right, double key_left, double key_right, double& out_left,
                 double& out_right) noexcept;

    double t60() const noexcept { return t60_; }
    float duck_gain() const noexcept { return duck_.gain(); }
    double predelay_samples() const noexcept { return predelay_; }

private:
    void configure(double t60, bool glide) noexcept;

    double sample_rate_ = 48000.0;
    genesis::timefield::SpaceField space_;
    genesis::timefield::BiquadCoefficients hp_{}, lp_{};
    std::array<std::array<genesis::timefield::Biquad, 3>, 2> send_filters_{}; // per channel: HP, HP, LP
    double predelay_ = 0.0;
    bool held_ = false;
    double t60_ = kT60;
    bool releasing_ = false;
    double release_step_ = 0.0; // per tick, in ln(T60)
    std::size_t tick_ = 0;

    double env_ = 0.0, attack_ = 0.0, release_coef_ = 0.0;
    float duck_ramp_ms_ = 1.0f;
    dsp::VirtualVca duck_;
};

} // namespace xfade::fx
