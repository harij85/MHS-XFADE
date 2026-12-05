#pragma once

// FaderGesture — describes how the performer is moving the crossfader (DJ mixer brief §8).
//
// Fed with timestamped positions on the control side, it tracks velocity, direction, how long the
// fader has rested, and how often it has reversed. A fast move may mean a cut, a slow one a blend,
// and resting near the centre may mean layering — but these are *heuristics*: the gesture is advisory
// input for the policy, never a reason to override the selected mode or the fader position itself.
//
// Control thread only (no audio-thread contract needed); no allocation.

#include <cmath>

namespace xfade::control {

enum class FaderDirection { Still, TowardA, TowardB };

struct FaderEvent {
    double time_s;  // host or sample clock, seconds; must not go backwards
    float position; // 0 = all A, 1 = all B
};

class FaderGesture {
public:
    // Movement slower than this (positions per second) counts as resting.
    static constexpr double kStillVelocity = 0.02;

    // Returns false (and changes nothing) for non-finite or out-of-order events.
    bool update(const FaderEvent& event) noexcept {
        if (!std::isfinite(event.time_s) || !std::isfinite(event.position)) return false;
        if (has_previous_ && event.time_s < last_time_s_) return false;

        if (!has_previous_) {
            has_previous_ = true;
            last_time_s_ = rest_start_s_ = event.time_s;
            position_ = event.position;
            return true;
        }

        const double dt = event.time_s - last_time_s_;
        if (dt > 0.0) velocity_ = (event.position - position_) / dt;

        const FaderDirection direction = std::abs(velocity_) < kStillVelocity ? FaderDirection::Still
                                         : velocity_ > 0.0                     ? FaderDirection::TowardB
                                                                               : FaderDirection::TowardA;
        // A reversal is a change between the two moving directions (resting in between doesn't reset it).
        if (direction != FaderDirection::Still) {
            if (last_moving_ != FaderDirection::Still && direction != last_moving_) ++reversals_;
            last_moving_ = direction;
            rest_start_s_ = event.time_s;
        }
        direction_ = direction;
        position_ = event.position;
        last_time_s_ = event.time_s;
        return true;
    }

    float position() const noexcept { return position_; }
    double velocity() const noexcept { return velocity_; } // positions per second, signed
    FaderDirection direction() const noexcept { return direction_; }
    unsigned reversals() const noexcept { return reversals_; }
    // Seconds since the fader last moved (0 while moving).
    double rest_time_s() const noexcept { return last_time_s_ - rest_start_s_; }

private:
    bool has_previous_ = false;
    double last_time_s_ = 0.0;
    double rest_start_s_ = 0.0;
    float position_ = 0.0f;
    double velocity_ = 0.0;
    FaderDirection direction_ = FaderDirection::Still;
    FaderDirection last_moving_ = FaderDirection::Still;
    unsigned reversals_ = 0;
};

} // namespace xfade::control
