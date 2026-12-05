#pragma once

// MixerCore — the deterministic two-channel mixer: XFADE's safety floor and manual fallback
// (DJ mixer brief §4, implementation plan v2 Sprint 1). Everything clever (listeners, policy, the
// generative Bridge) is layered on top of this and can always fall back to it.
//
// Signal path, per track:   input trim (VCA) -> 4-band spectral trims -> fader VCA (gain from the curve)
// then:                     A + B + Bridge (its own amount VCA) -> true-peak limiter -> out
// The spectral trims (Genesis BandSplitter, fx/spectral_processor.hpp) are attenuation-only and sit
// *before* the single full-range fader VCA, so band and fader gains are never squared (brief §6).
// The Bridge input (generated material, optional) is summed after the faders and is never subject to
// the fader law; set_bridge_amount() and kill_bridge() control it. Two rules keep it from simply
// adding level on top:
//   - gain staging: the Bridge is built from pre-trim captures, so it gets the same input trim;
//   - the dry decks make room: while the Bridge plays at amount b, the dry sum is scaled by
//     sqrt(1 - b^2) (energy-preserving for unrelated material), so the Bridge replaces rather than
//     piles on. At b = 0 the scale is exactly 1: endpoints and a silent Bridge are untouched;
//   - level match: an attenuation-only follower keeps the Bridge's level at or below the dry mix's
//     minus kBridgeHeadroomDb (attack 200 ms, release 1 s), so no generator can overpower the music
//     it came from. It never boosts.
//
// Modes:
//   Manual  the performer's position through the selected curve.
//   Bypass  the conventional crossfade: the performer's position through the equal-power curve,
//           whatever curve is selected. Trim and output protection stay on — safety is never bypassed.
// A mode or curve change ramps from the current gains; nothing ever jumps.
//
// Adaptive fade law (DJ mixer brief §5, optional, off by default):
//   With set_adaptive(true), validated PolicySnapshots from the analysis side blend the fade law
//   between linear and equal power by how correlated A and B are (see analysis/policy.hpp).
//   AdaptiveState:
//     Manual    adaptation off (the default): exactly the Sprint 1 behaviour, bit for bit.
//     Adaptive  a valid, confident snapshot newer than kStaleMs is in use.
//     Fallback  adaptation on but no usable snapshot (stale, invalid, low confidence, or the fast-cut
//               curve, which is never adapted): the blend ramps back to the manual curve.
//   The blend moves the fader *gains* only, through the same ramped VCAs, and both laws have exact
//   endpoints, so at either end of the fader the result is unchanged.
//
// Fader behaviour:
//   - Gains ramp per sample: 1 ms for the fast-cut curve (cuts must feel immediate), 5 ms otherwise.
//   - A new position re-targets from the current gain, so reversals mid-ramp are seamless.
//   - Endpoints are exact once the ramp settles: at 0 only A is heard, at 1 only B.
//   - A non-finite position is rejected and the last valid one kept.
//
// Threading: prepare() on the control thread; set_*() and process() on the audio thread (a host
// wrapper turns parameter events into set_*() calls between blocks). No allocation, no locks.

#include <array>
#include <cstddef>
#include <cstdint>

#include "xfade/analysis/policy.hpp"
#include "xfade/dsp/fader_curves.hpp"
#include "xfade/dsp/true_peak_limiter.hpp"
#include "xfade/dsp/virtual_vca.hpp"
#include "xfade/fx/spectral_processor.hpp"

namespace xfade::mixer {

enum class MixerMode { Manual, Bypass };
enum class AdaptiveState { Manual, Adaptive, Fallback };

// Levels since the last take_meters() call (linear peaks). "Mix" is before the limiter.
struct MixerMeters {
    float input_peak_a = 0.0f;
    float input_peak_b = 0.0f;
    float mix_peak = 0.0f;
    std::uint64_t mix_samples_over_full_scale = 0; // what would have clipped without the limiter
    float output_peak = 0.0f;
    float bridge_peak = 0.0f;                      // after the Bridge VCA
    float bridge_match_gain = 1.0f;                // level matcher's current attenuation (1 = none)
    double min_limiter_gain = 1.0;                 // 1 = no gain reduction
};

class MixerCore {
public:
    static constexpr float kNormalRampMs = 5.0f;
    static constexpr float kCutRampMs = 1.0f;
    static constexpr float kTrimRampMs = 20.0f;
    static constexpr float kDefaultInputTrimDb = -1.0f;
    static constexpr double kDefaultCeilingDb = -1.0;
    static constexpr float kBridgeRampMs = 50.0f;
    static constexpr float kBridgeKillMs = 2.0f;
    static constexpr float kBridgeHeadroomDb = 3.0f;
    static constexpr double kMatchAttackS = 0.2, kMatchReleaseS = 1.0;
    static constexpr std::size_t kChunk = 256;         // internal processing chunk (any host block size works)
    static constexpr double kStaleMs = 250.0;          // older policy snapshots are ignored
    static constexpr float kMinPolicyConfidence = 0.5f;
    static constexpr double kAdaptiveRampMs = 50.0;    // blend in/out and alpha smoothing

    // Control thread. Starts at position 0 (all A), Manual mode, equal-power curve.
    void prepare(double sample_rate) noexcept;

    // --- audio thread: performer and configuration controls -----------------------------------
    // Returns false if the position is not finite (it is ignored; the last valid position stays).
    bool set_fader_position(float position) noexcept;
    void set_curve(dsp::FaderCurve curve, float cut_width = dsp::kDefaultCutWidth) noexcept;
    void set_mode(MixerMode mode) noexcept;
    void set_input_trim_db(float db) noexcept;
    void set_output_ceiling_db(double db) noexcept;

    // Adaptive fade law. submit_policy() takes the newest snapshot drained from the analysis queue;
    // out-of-bounds snapshots are rejected (returns false) and the previous one is kept.
    void set_adaptive(bool enabled) noexcept { adaptive_enabled_ = enabled; }
    bool submit_policy(const analysis::PolicySnapshot& snapshot) noexcept;
    AdaptiveState adaptive_state() const noexcept { return adaptive_state_; }
    float adaptive_weight() const noexcept { return adaptive_weight_; } // 0 = manual curve, 1 = adapted
    // Sample clock: frames processed since prepare(); policy freshness is measured against it.
    std::uint64_t frames_processed() const noexcept { return frames_processed_; }

    // Per-deck spectral trims (0 = A, 1 = B; bands fx::SpectralProcessor::kLow .. kHigh).
    void set_band_gain(int deck, int band, float gain, float ramp_ms = fx::SpectralProcessor::kRampMs) noexcept;
    float band_gain(int deck, int band) const noexcept;

    // Stereo width per deck: the side signal (L - R) / 2 is scaled by `gain` in [0, 1] (1 = unchanged,
    // 0 = mono). At exactly 1 the stage is skipped, so it is bit-transparent until used.
    void set_width(int deck, float gain, float ramp_ms = fx::SpectralProcessor::kRampMs) noexcept {
        (deck == 0 ? width_a_ : width_b_).set_target(gain, ramp_ms);
    }
    float width(int deck) const noexcept { return (deck == 0 ? width_a_ : width_b_).gain(); }

    // Bridge bus level (0..1, ramped) and an instant, click-free kill (2 ms to silence).
    void set_bridge_amount(float amount, float ramp_ms = kBridgeRampMs) noexcept;
    void kill_bridge() noexcept { bridge_.set_target(0.0f, kBridgeKillMs); }
    float bridge_gain() const noexcept { return bridge_.gain(); }
    // Everything the Bridge passes on its way into the mix: amount x input trim x level match.
    float bridge_effective_gain() const noexcept { return bridge_.gain() * trim_a_.gain() * match_gain_; }
    bool bridge_silent() const noexcept { return bridge_.gain() == 0.0f && bridge_.settled(); }

    // Mixes one block. Outputs may alias inputs. Non-finite input samples are treated as silence.
    // bridge_left/right may be null (no generated material this block).
    void process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                 const float* bridge_left, const float* bridge_right, float* out_left, float* out_right,
                 std::size_t frames) noexcept;
    void process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                 float* out_left, float* out_right, std::size_t frames) noexcept {
        process(a_left, a_right, b_left, b_right, nullptr, nullptr, out_left, out_right, frames);
    }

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
    // Once per block: decides the adaptive state and advances the blend toward its target.
    void update_adaptive(std::size_t frames) noexcept;
    void process_chunk(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                       const float* bridge_left, const float* bridge_right, float* out_left, float* out_right,
                       std::size_t frames) noexcept;
    dsp::FaderCurve active_curve() const noexcept;

    dsp::VirtualVca trim_a_, trim_b_;
    dsp::VirtualVca fader_a_, fader_b_;
    dsp::TruePeakLimiter limiter_;
    fx::SpectralProcessor spectral_a_, spectral_b_;
    dsp::VirtualVca bridge_;
    dsp::VirtualVca width_a_, width_b_;
    // Bridge level matcher state: smoothed mean-square levels and the applied gain.
    double dry_power_ = 0.0, bridge_power_ = 0.0;
    float match_gain_ = 1.0f;
    // Per-chunk scratch: trimmed, then spectrally processed deck signals.
    std::array<float, kChunk> a_l_{}, a_r_{}, b_l_{}, b_r_{};
    MixerMeters meters_;

    float position_ = 0.0f;
    float cut_width_ = dsp::kDefaultCutWidth;
    dsp::FaderCurve curve_ = dsp::FaderCurve::EqualPower;
    MixerMode mode_ = MixerMode::Manual;

    double sample_rate_ = 48000.0;
    std::uint64_t frames_processed_ = 0;
    bool adaptive_enabled_ = false;
    bool has_policy_ = false;
    analysis::PolicySnapshot policy_{};
    AdaptiveState adaptive_state_ = AdaptiveState::Manual;
    float adaptive_weight_ = 0.0f; // smoothed 0..1
    float curve_blend_ = 1.0f;     // smoothed alpha
};

} // namespace xfade::mixer
