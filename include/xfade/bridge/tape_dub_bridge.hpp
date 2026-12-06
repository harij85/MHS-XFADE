#pragma once

// TapeDubBridge — Dub v2, "tape echo first, controlled space": the T03 Bridge generator, selectable
// beside Dub v1 (DubBridge, unchanged and still the default).
//
// The outgoing deck feeds a send (VirtualVca, kSendRampMs) into two wrapped Genesis-Evo effects:
//   time   fx::TapeEcho: tempo-synced dotted-1/8 / 1/4 repeats, band-limited saturating feedback
//          (<= 0.75), wow and flutter, a tape-style glide from the outgoing beat to the incoming one;
//   space  fx::ControlledSpace: a wide, long SpaceField fed through HP/LP send filters and a pre-delay,
//          ducked by the dry send and the repeats so it blooms in the gaps, decay bounded on release.
// The space hears the dry send and, more as the dial turns to Space, the repeats (echo into reverb, the
// classic dub throw).
//
// The Space <-> Time dial (set_space, 0 = all tape echo, 1 = all reverb, default kDefaultSpace):
//   returns   equal-power: echo x cos(pi s / 2), space x kSpaceTrim x sin(pi s / 2);
//   send      the repeats feed the space x (kEchoToSpaceMin + (1 - kEchoToSpaceMin) s).
// Every dial gain is a VirtualVca ramped over kDialRampMs, so the dial is safe to move (or automate) at
// any time: no gain ever steps. kSpaceTrim matches the space's level to the echo's, and the mixer's
// level matcher (Bridge <= dry - 3 dB) holds the loudness of either side to the same ceiling.
//
// Transition contract (as DubBridge, so the engine drives both the same way): the send opens while the
// transition builds; closing it (the throw) freezes the space so its catch hangs in the air; release_space()
// lets it decay (here, quickly: ControlledSpace::kReleaseT60). The echoes always decay on their own.
//
// prepare() allocates; everything else is real-time safe (no allocation, locks or I/O).

#include <cstddef>
#include <cstdint>

#include "xfade/dsp/virtual_vca.hpp"
#include "xfade/fx/controlled_space.hpp"
#include "xfade/fx/tape_echo.hpp"

namespace xfade::bridge {

class TapeDubBridge {
public:
    static constexpr float kSendRampMs = 30.0f;
    static constexpr float kDialRampMs = 50.0f;
    static constexpr float kDefaultSpace = 0.3f;
    static constexpr double kSpaceTrim = 0.55;      // space return vs echo return at equal dial weight
    static constexpr double kDrySpaceSend = 1.0;    // the dry send into the space
    static constexpr double kEchoToSpaceMin = 0.25; // the repeats into the space at dial 0

    void prepare(double sample_rate);
    void reset() noexcept; // keeps the dial

    void set_tempo_path(double from_period, double to_period) noexcept;
    void set_send(bool open) noexcept;
    void release_space() noexcept { space_.release(); }
    bool space_held() const noexcept { return space_.held(); }
    bool send_open() const noexcept { return send_open_; }

    // Space <-> Time, 0..1 (non-finite: ignored). Ramped; safe at any time.
    void set_space(float s) noexcept;
    float space() const noexcept { return dial_; }

    // Writes (does not mix) the wet echo + space for the outgoing deck's input.
    void process(const float* in_left, const float* in_right, float* out_left, float* out_right, std::size_t frames) noexcept;

    const fx::TapeEcho& echo() const noexcept { return echo_; }
    const fx::ControlledSpace& space_field() const noexcept { return space_; }
    // Energy written by each return since the last take (for render metrics; summed over both channels).
    struct Energy {
        double echo = 0.0, space = 0.0;
    };
    Energy take_energy() noexcept {
        const Energy e = energy_;
        energy_ = {};
        return e;
    }

private:
    void apply_dial() noexcept;

    fx::TapeEcho echo_;
    fx::ControlledSpace space_;
    dsp::VirtualVca send_, echo_return_, space_return_, echo_to_space_;
    bool send_open_ = false;
    float dial_ = kDefaultSpace;
    Energy energy_{};
};

} // namespace xfade::bridge
