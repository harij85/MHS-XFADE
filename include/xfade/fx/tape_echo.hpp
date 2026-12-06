#pragma once

// TapeEcho — a tempo-synced tape delay for the Dub v2 Bridge, built on Genesis-Evo's Timefield
// TimeModule and its ADR-0019 loop stage (third_party/genesis_evo, unchanged).
//
// What makes it "tape" rather than a clean digital delay, and where each part comes from:
//   - band-limited feedback (Genesis): every pass goes through the loop stage's DC blocker, used here as
//     a first-order high pass at kLoopHighPassHz, and the TimeModule's one-pole damping low pass at
//     kLoopLowPassHz. Repeat n has been through n high passes and n - 1 low passes: each repeat is
//     darker and thinner than the one before, like a worn tape loop.
//   - saturation (Genesis): the loop stage's soft curve (shape 0, ADAA) at kDriveDb. Its curve has
//     slope 1 at 0 and |f(u)| <= |u|, so it never adds loop gain, and its output is bounded by
//     1 / 10^(drive / 20) per pass: loud repeats round off, quiet ones pass clean.
//   - head bandwidth (Genesis primitives): a Butterworth low pass on the input (kHeadLowPassHz), so even
//     the first repeat is softer than the dry signal.
//   - wow and flutter (new, XFADE): two slow sines on the delay time, sized by their maximum *pitch*
//     deviation (kWowPitch, kFlutterPitch), so the modulation is the same at any tempo. A sine has a
//     continuous derivative: no steps in the read position, ever. Left and right run a quarter cycle
//     apart, which widens the repeats slightly. Deterministic (no random state).
//   - tape-style glide (new, XFADE): the echo period moves from the outgoing beat to the incoming beat
//     along a smoothstep over kGlideSeconds (the motor speeds up and settles, rather than v1's
//     constant-rate ramp). Rate and acceleration are both continuous from rest to rest.
//   - stereo offset: left repeats at kLeftBeats (dotted 1/8) and right at kRightBeats (1/4) of the
//     beat, so the echoes answer each other across the image. Genesis's TimeModule keeps a separate
//     line per channel with its own feedback; a true ping-pong needs cross-channel feedback, which it
//     does not have, so the offset is the Genesis-native way to width.
// Feedback is XFADE's bound (<= kMaxFeedback 0.75), well inside Genesis's 0.95; with the filters and
// the saturator all at most unity, the loop gain is at most the feedback on every pass.
//
// Direction-free: nothing here knows about decks; the engine passes the outgoing beat first.
// prepare() allocates (delay lines); everything else is real-time safe (no allocation, locks or I/O).

#include <array>
#include <cstddef>

#include "core/timefield/loop_shaper.hpp"
#include "core/timefield/primitives.hpp"
#include "core/timefield/time_module.hpp"

namespace xfade::fx {

class TapeEcho {
public:
    static constexpr double kMaxDelayS = 2.0;
    static constexpr double kMaxFeedback = 0.75;
    static constexpr double kFeedback = 0.62;
    static constexpr double kLoopHighPassHz = 220.0;  // the loop stage's DC blocker, per pass
    static constexpr double kLoopLowPassHz = 2400.0;  // TimeModule damping, per pass
    static constexpr double kHeadLowPassHz = 6500.0;  // input bandwidth
    static constexpr double kDriveDb = 3.0;           // the soft knee starts at -9 dBFS in the loop
    static constexpr double kInputGain = 1.0;         // into the tape: loud enough to be heard and to drive it
    static constexpr double kGlideSeconds = 4.0;
    static constexpr double kLeftBeats = 0.75;        // dotted 1/8
    static constexpr double kRightBeats = 1.0;        // 1/4
    static constexpr double kFallbackBeatS = 0.5;     // when no tempo is trusted (120 BPM)
    static constexpr double kWowHz = 0.47, kWowPitch = 0.0012;       // +-0.12 % pitch (about 2 cents)
    static constexpr double kFlutterHz = 5.7, kFlutterPitch = 0.0004; // +-0.04 %

    void prepare(double sample_rate);
    void reset() noexcept;

    // Beat periods in samples: the echo starts on `from` and glides to `to`. Invalid values fall back
    // to kFallbackBeatS (from) or stay on `from` (to). Call at the start of a transition, when the
    // lines are empty: the period is set, not glided, so no repeat is ever re-pitched by it.
    void set_tempo_path(double from_beat, double to_beat) noexcept;

    // One stereo sample in -> the repeats (wet only).
    void process(double in_left, double in_right, double& out_left, double& out_right) noexcept;

    double feedback() const noexcept { return feedback_; }
    double beat_samples() const noexcept { return beat_; }
    double delay_samples(int channel) const noexcept { return delay_[static_cast<std::size_t>(channel & 1)]; }

private:
    void update_delays() noexcept; // beat x beats per channel + wow + flutter

    double sample_rate_ = 48000.0;
    genesis::timefield::TimeModule time_;
    genesis::timefield::LoopShape shape_;
    genesis::timefield::TimeModule::Frame frame_{};
    genesis::timefield::BiquadCoefficients head_lp_{};
    std::array<genesis::timefield::Biquad, 2> head_{};
    double feedback_ = kFeedback;
    double in_scale_ = 1.0;

    // Glide: beat_ = from_ + (to_ - from_) * smoothstep(glide_pos_ / glide_len_).
    double beat_ = 0.0, from_ = 0.0, to_ = 0.0;
    double glide_pos_ = 0.0, glide_len_ = 1.0;
    double max_beat_ = 0.0;

    // Wow / flutter oscillator phases (cycles) and amplitudes (samples).
    double wow_phase_ = 0.0, flutter_phase_ = 0.0;
    double wow_inc_ = 0.0, flutter_inc_ = 0.0, wow_depth_ = 0.0, flutter_depth_ = 0.0;
    std::array<double, 2> delay_{};
};

} // namespace xfade::fx
