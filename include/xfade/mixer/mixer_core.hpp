#pragma once

// MixerCore — the deterministic two-channel mixer: XFADE's safety floor and manual fallback
// (DJ mixer brief §4, implementation plan v2 Sprint 1). Everything clever (listeners, policy, the
// generative Bridge) is layered on top of this and can always fall back to it.
//
// Signal path, per track:   input trim (VCA) -> fader VCA (gain from the fader curve) -> sum
// then:                     sum -> true-peak limiter -> out
//
// Modes:
//   Manual  the performer's position through the selected curve.
//   Bypass  the conventional crossfade: the performer's position through the equal-power curve,
//           whatever curve is selected. Trim and output protection stay on — safety is never bypassed.
// A mode or curve change ramps from the current gains; nothing ever jumps.
//
// Fader behaviour:
//   - Gains ramp per sample: 1 ms for the fast-cut curve (cuts must feel immediate), 5 ms otherwise.
//   - A new position re-targets from the current gain, so reversals mid-ramp are seamless.
//   - Endpoints are exact once the ramp settles: at 0 only A is heard, at 1 only B.
//   - A non-finite position is rejected and the last valid one kept.
//
// Threading: prepare() on the control thread; set_*() and process() on the audio thread (a host
// wrapper turns parameter events into set_*() calls between blocks). No allocation, no locks.

#include <cstddef>
#include <cstdint>

#include "xfade/dsp/fader_curves.hpp"
#include "xfade/dsp/true_peak_limiter.hpp"
#include "xfade/dsp/virtual_vca.hpp"

namespace xfade::mixer {

enum class MixerMode { Manual, Bypass };

// Levels since the last take_meters() call (linear peaks). "Mix" is before the limiter.
struct MixerMeters {
    float input_peak_a = 0.0f;
    float input_peak_b = 0.0f;
    float mix_peak = 0.0f;
    std::uint64_t mix_samples_over_full_scale = 0; // what would have clipped without the limiter
    float output_peak = 0.0f;
    double min_limiter_gain = 1.0;                 // 1 = no gain reduction
};

class MixerCore {
public:
    static constexpr float kNormalRampMs = 5.0f;
    static constexpr float kCutRampMs = 1.0f;
    static constexpr float kTrimRampMs = 20.0f;
    static constexpr float kDefaultInputTrimDb = -1.0f;
    static constexpr double kDefaultCeilingDb = -1.0;

    // Control thread. Starts at position 0 (all A), Manual mode, equal-power curve.
    void prepare(double sample_rate) noexcept;

    // --- audio thread: performer and configuration controls -----------------------------------
    // Returns false if the position is not finite (it is ignored; the last valid position stays).
    bool set_fader_position(float position) noexcept;
    void set_curve(dsp::FaderCurve curve, float cut_width = dsp::kDefaultCutWidth) noexcept;
    void set_mode(MixerMode mode) noexcept;
    void set_input_trim_db(float db) noexcept;
    void set_output_ceiling_db(double db) noexcept;

    // Mixes one block. Outputs may alias inputs. Non-finite input samples are treated as silence.
    void process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                 float* out_left, float* out_right, std::size_t frames) noexcept;

    // Returns the meters accumulated since the last call and starts a new measurement window.
    MixerMeters take_meters() noexcept;

    std::uint32_t latency_samples() const noexcept { return limiter_.latency_samples(); }
    float fader_position() const noexcept { return position_; }
    MixerMode mode() const noexcept { return mode_; }
    dsp::FaderCurve curve() const noexcept { return curve_; }
    // Current (ramping) fader gains — for tests and metering.
    float gain_a() const noexcept { return fader_a_.gain(); }
    float gain_b() const noexcept { return fader_b_.gain(); }

private:
    // Re-evaluates the active curve at the current position and ramps both faders to it.
    void retarget_faders() noexcept;
    dsp::FaderCurve active_curve() const noexcept;

    dsp::VirtualVca trim_a_, trim_b_;
    dsp::VirtualVca fader_a_, fader_b_;
    dsp::TruePeakLimiter limiter_;
    MixerMeters meters_;

    float position_ = 0.0f;
    float cut_width_ = dsp::kDefaultCutWidth;
    dsp::FaderCurve curve_ = dsp::FaderCurve::EqualPower;
    MixerMode mode_ = MixerMode::Manual;
};

} // namespace xfade::mixer
