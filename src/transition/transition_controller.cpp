#include "xfade/transition/transition_controller.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::transition {

namespace {

float smoothstep(float x, float lo, float hi) noexcept {
    const float t = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

const char* strategy_name(Strategy s) noexcept {
    switch (s) {
    case Strategy::None: return "none";
    case Strategy::Auto: return "auto";
    case Strategy::T01: return "T01";
    case Strategy::T02: return "T02";
    case Strategy::T03: return "T03";
    case Strategy::T04: return "T04";
    }
    return "?";
}

const char* state_name(State s) noexcept {
    switch (s) {
    case State::Idle: return "idle";
    case State::Prepare: return "prepare";
    case State::Transition: return "transition";
    case State::Handover: return "handover";
    case State::Resolve: return "resolve";
    case State::Complete: return "complete";
    case State::Abort: return "abort";
    }
    return "?";
}

void TransitionController::prepare(double sample_rate) noexcept {
    sample_rate_ = sample_rate;
    state_ = State::Idle;
    active_ = Strategy::None;
    entered_at_ = changes_ = 0;
    outgoing_ = 0;
    abort_requested_ = swap_scheduled_ = false;
    frame_ = {};
    relationship_ = {};
}

void TransitionController::enter(State s, std::uint64_t now) noexcept {
    if (s == state_) return;
    state_ = s;
    entered_at_ = now;
    ++changes_;
}

Strategy TransitionController::choose(const MusicalContext& music) const noexcept {
    // T04 needs a shared cycle; without one the dub transition is the safe large-gap choice.
    if (requested_ == Strategy::T04) return relationship_.valid ? Strategy::T04 : Strategy::T03;
    if (requested_ != Strategy::Auto) return requested_;
    // Beatmatch-style continuity only when both tempi are reliable and within 3% (or at double/half);
    // a spectral handover when they are close-ish (within 8%); otherwise dub — never force a beatmatch.
    if (!(music.tempo_valid[0] && music.tempo_valid[1] && music.bpm[1] > 0.0)) return Strategy::T03;
    double gap = 1e9;
    for (double ratio : {1.0, 2.0, 0.5}) gap = std::min(gap, std::abs(music.bpm[0] / (music.bpm[1] * ratio) - 1.0));
    if (gap < 0.03) return Strategy::T01;
    if (gap < 0.08) return Strategy::T02;
    if (t04_in_auto_ && relationship_.valid) return Strategy::T04; // opt-in: a large gap with a shared cycle
    return Strategy::T03;
}

void TransitionController::orient(const MusicalContext& music) noexcept {
    relationship_ = rhythm::orient_relationship(music.relationship, outgoing_, music.period[0], music.period[1], sample_rate_);
}

const ControlFrame& TransitionController::update(float u, std::uint64_t now, const MusicalContext& music) noexcept {
    u = std::isfinite(u) ? std::clamp(u, 0.0f, 1.0f) : 0.0f;
    const auto dwell = static_cast<std::uint64_t>(kMinDwellMs * 1e-3 * sample_rate_);
    const bool dwelt = now >= entered_at_ + dwell;

    // Abort: conventional crossfade until the fader rests at an end again.
    if (abort_requested_) {
        abort_requested_ = false;
        if (state_ != State::Idle && state_ != State::Complete) enter(State::Abort, now);
    }
    if (state_ == State::Abort) {
        if (u == 0.0f || u == 1.0f) {
            enter(State::Idle, now);
            outgoing_ = u == 0.0f ? 0 : 1;
        }
        frame_ = {};
        frame_.abort_active = state_ == State::Abort;
        frame_.outgoing = outgoing_;
        if (state_ == State::Idle) orient(music);
        return frame_;
    }

    // Resting at an end: idle on the side we are on (that side's deck is the next outgoing one).
    // The start is an exact end too (like p = 1 for Complete): a fader pulled all the way back ends the
    // transition from any state, so the next move re-chooses the strategy and the outgoing deck and T04's
    // frozen relationship is released. (Before, hysteresis left it in Prepare for good at p = 0.)
    const bool back_at_start = u == (outgoing_ == 0 ? 0.0f : 1.0f);
    if (((state_ == State::Idle || state_ == State::Complete) && (u == 0.0f || u == 1.0f)) || back_at_start) {
        // The deck we rest on is the outgoing deck of the next transition (after a completed A -> B,
        // B becomes outgoing).
        outgoing_ = u == 0.0f ? 0 : 1;
        enter(State::Idle, now);
        active_ = Strategy::None;
        swap_scheduled_ = false;
        frame_ = {};
        frame_.outgoing = outgoing_;
        orient(music);
        return frame_;
    }

    // Progress away from the outgoing side.
    const float p = outgoing_ == 0 ? u : 1.0f - u;
    if (state_ == State::Idle) {
        orient(music); // freeze the outgoing deck's view for this transition
        active_ = choose(music);
        swap_scheduled_ = false;
    }

    // State from progress, with hysteresis (moving up needs +h, moving down -h) and minimum dwell.
    const auto band_of = [](float x) {
        return x >= 1.0f ? State::Complete : x >= 0.9f ? State::Resolve : x >= 0.5f ? State::Handover
               : x >= 0.1f ? State::Transition : x > 0.0f ? State::Prepare : State::Idle;
    };
    const State target = band_of(p);
    if (target == State::Complete) {
        enter(State::Complete, now); // the ends are exact: no hysteresis at p = 1
    } else if (target != state_) {
        // Hysteresis: moving forward, a state counts once p is kHysteresis past its threshold (and the
        // mirror image moving back). A jump (a cut) may cross several states at once.
        const bool moving_up = static_cast<int>(target) > static_cast<int>(state_);
        const State candidate = moving_up ? band_of(std::max(0.0f, p - kHysteresis)) : band_of(std::min(1.0f, p + kHysteresis));
        const bool progresses = moving_up ? static_cast<int>(candidate) > static_cast<int>(state_)
                                          : static_cast<int>(candidate) < static_cast<int>(state_);
        if (progresses && (dwelt || state_ == State::Idle)) enter(candidate, now);
    }

    frame_ = {};
    frame_.outgoing = outgoing_;
    frame_.morph = p;
    switch (active_) {
    case Strategy::T01: apply_t01(p, now, music); break;
    case Strategy::T02: apply_t02(p); break;
    case Strategy::T03: apply_t03(p); break;
    case Strategy::T04: apply_t04(p, now, music); break;
    default: break;
    }
    return frame_;
}

void TransitionController::apply_t01(float p, std::uint64_t now, const MusicalContext& music) noexcept {
    const int o = outgoing_, i = 1 - outgoing_;
    // Bass swap on the first outgoing beat after the midpoint.
    if (p >= 0.5f && !swap_scheduled_) {
        swap_scheduled_ = true;
        swap_at_ = now;
        if (music.tempo_valid[o] && music.period[o] > 0.0 && music.last_beat[o] <= now) {
            const double since = static_cast<double>(now - music.last_beat[o]);
            const double beats = std::ceil(since / music.period[o]);
            swap_at_ = music.last_beat[o] + static_cast<std::uint64_t>(beats * music.period[o]);
        }
    }
    if (p < 0.45f) swap_scheduled_ = false; // fader pulled back well before the swap: re-arm
    frame_.bass_swapped = swap_scheduled_ && now >= swap_at_;
    frame_.band[o][0] = frame_.bass_swapped ? 0.0f : 1.0f;
    frame_.band[i][0] = frame_.bass_swapped ? 1.0f : 0.0f;
    frame_.generator = Generator::SliceResequencer;
    frame_.bridge_amount = kBridgeDepth * 4.0f * p * (1.0f - p);
}

void TransitionController::apply_t04(float p, std::uint64_t now, const MusicalContext& music) noexcept {
    const int o = outgoing_, i = 1 - outgoing_;
    // Bass swap once p reaches 0.5: where both grids hit together if that comes within two shared cycles,
    // else T01's first outgoing beat (immediately if there is no reliable beat).
    if (p >= 0.5f && !swap_scheduled_) {
        swap_scheduled_ = true;
        swap_at_ = now;
        if (music.tempo_valid[o] && music.period[o] > 0.0 && music.last_beat[o] <= now) {
            const double since = static_cast<double>(now - music.last_beat[o]);
            const double beats = std::ceil(since / music.period[o]);
            swap_at_ = music.last_beat[o] + static_cast<std::uint64_t>(beats * music.period[o]);
            if (relationship_.valid && music.tempo_valid[i] && music.period[i] > 0.0) {
                const rhythm::Coincidence c = rhythm::next_coincidence(
                    static_cast<double>(music.last_beat[o]), music.period[o], static_cast<double>(music.last_beat[i]),
                    music.period[i], static_cast<double>(now), kCoincidenceToleranceMs * 1e-3 * sample_rate_,
                    2.0 * relationship_.cycle * sample_rate_);
                if (c.found && c.position >= static_cast<double>(now))
                    swap_at_ = static_cast<std::uint64_t>(std::llround(c.position));
            }
        }
    }
    if (p < 0.45f) swap_scheduled_ = false; // fader pulled back well before the swap: re-arm
    frame_.bass_swapped = swap_scheduled_ && now >= swap_at_;
    frame_.band[o][0] = frame_.bass_swapped ? 0.0f : 1.0f;
    frame_.band[i][0] = frame_.bass_swapped ? 1.0f : 0.0f;
    frame_.generator = Generator::SliceResequencer;
    frame_.bridge_amount = kBridgeDepth * 4.0f * p * (1.0f - p);
}

void TransitionController::apply_t02(float p) noexcept {
    const int o = outgoing_, i = 1 - outgoing_;
    // Incoming: highs first, mids next, bass last. Outgoing: the mirror image.
    frame_.band[i][3] = 1.0f;
    frame_.band[i][2] = smoothstep(p, 0.0f, 0.5f);
    frame_.band[i][1] = smoothstep(p, 0.3f, 0.7f);
    frame_.band[i][0] = p >= 0.6f ? 1.0f : 0.0f;
    frame_.band[o][3] = 1.0f - smoothstep(p, 0.0f, 0.6f);
    frame_.band[o][2] = 1.0f - smoothstep(p, 0.3f, 0.8f);
    frame_.band[o][1] = 1.0f - smoothstep(p, 0.5f, 0.9f);
    frame_.band[o][0] = p >= 0.6f ? 0.0f : 1.0f;
    frame_.bass_swapped = p >= 0.6f;
    frame_.generator = Generator::GrooveTimbre;
    frame_.bridge_amount = kBridgeDepth * 4.0f * p * (1.0f - p);
}

void TransitionController::apply_t03(float p) noexcept {
    const int o = outgoing_, i = 1 - outgoing_;
    // Outgoing: the bass leaves first (by p = 0.4), then the mids; the highs stay so the echoes have air.
    frame_.band[o][0] = 1.0f - smoothstep(p, 0.1f, 0.4f);
    frame_.band[o][1] = 1.0f - smoothstep(p, 0.3f, 0.7f);
    // Incoming: held back until the midpoint, then arrives on its own (full band).
    const float arrive = smoothstep(p, 0.45f, 0.7f);
    for (int b = 0; b < 4; ++b) frame_.band[i][b] = arrive;
    frame_.bass_swapped = p >= 0.5f;
    frame_.generator = Generator::Dub;
    // The send feeds the network while the transition builds; at the handover the space holds what it
    // caught; by Resolve it is released to decay. The Bridge stays up to carry the tails.
    frame_.dub_send_open = p > 0.0f && p < 0.5f;
    frame_.dub_release_space = p >= 0.9f;
    frame_.bridge_amount = kBridgeDepth * smoothstep(p, 0.0f, 0.15f);
}

} // namespace xfade::transition
