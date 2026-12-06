#pragma once

// DubBridge — Bridge generator G5: the dub engineer's way between two tracks (T03).
//
// The outgoing deck feeds a send into two Genesis-Evo effects (third_party/genesis_evo, unchanged):
//   echo   TimeModule: a stereo delay with damped feedback. Its time glides from the outgoing beat to
//          the incoming beat (or stays fixed when either tempo is unreliable), so the echoes walk one
//          tempo onto the other — no forced beatmatching. Feedback is capped at kMaxFeedback (0.75, DJ
//          mixer brief §7), well inside Genesis's own 0.95 bound, and damped in the loop.
//   space  SpaceField: early reflections and an FDN late field, exact decay time. While the send is open
//          the space fills from the outgoing track. Closing the send *freezes* it (Genesis's freeze closes
//          the input and makes the network lossless), so the captured outgoing texture hangs in the air;
//          release_space() lets it decay with its normal T60.
// The engine opens the send while the transition builds, closes it at the handover (the "throw"), and
// releases the space at Resolve; after that the echoes and space decay on their own (tails are
// independent of the dry decks). A held freeze never outlives the transition.
//
// prepare() allocates (delay lines, FDN); process() is real-time safe.

#include <cstddef>

#include "core/timefield/space_field.hpp"
#include "core/timefield/time_module.hpp"
#include "xfade/dsp/virtual_vca.hpp"

namespace xfade::bridge {

class DubBridge {
public:
    static constexpr double kMaxDelayS = 2.0;
    static constexpr double kMaxFeedback = 0.75;
    static constexpr double kFeedback = 0.55;
    static constexpr double kDampingHz = 2500.0;    // one-pole low pass in the echo loop
    static constexpr double kGlideSeconds = 4.0;    // time for the echo period to walk from A's beat to B's
    static constexpr double kFallbackDelayS = 0.375;
    static constexpr double kSpaceT60S = 4.0;
    static constexpr float kSendRampMs = 30.0f;
    static constexpr float kSpaceMix = 0.5f;

    void prepare(double sample_rate);
    void reset() noexcept;

    // Echo period targets (samples). The delay starts at `from` and glides to `to`; non-positive or
    // invalid values fall back to a fixed kFallbackDelayS.
    void set_tempo_path(double from_period, double to_period) noexcept;
    void set_send(bool open) noexcept;
    void release_space() noexcept { space_.setFreeze(false); space_held_ = false; }
    bool space_held() const noexcept { return space_held_; }
    bool send_open() const noexcept { return send_open_; }

    // Writes (does not mix) the wet echo + space for the outgoing deck's input.
    void process(const float* in_left, const float* in_right, float* out_left, float* out_right, std::size_t frames) noexcept;

    double current_delay_samples() const noexcept { return delay_; }
    double feedback() const noexcept { return frame_.feedback; }
    // Energy written by the echo and the space since the last take (render metrics only; both channels).
    struct Energy {
        double echo = 0.0, space = 0.0;
    };
    Energy take_energy() noexcept {
        const Energy e = energy_;
        energy_ = {};
        return e;
    }

private:
    double sample_rate_ = 48000.0;
    genesis::timefield::TimeModule echo_;
    genesis::timefield::SpaceField space_;
    genesis::timefield::TimeModule::Frame frame_{};
    dsp::VirtualVca send_;
    bool send_open_ = false;
    bool space_held_ = false;
    double delay_ = 0.0, delay_target_ = 0.0, glide_step_ = 0.0;
    Energy energy_{};
};

} // namespace xfade::bridge
