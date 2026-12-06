#pragma once

// TransitionController — turns the performer's fader movement into what the effects do.
//
// The performer owns the fader. This follows it: a deterministic state machine (plan.md §8) tracks
// where the transition is, and the selected strategy produces bounded per-band trims and Bridge
// settings for that moment. It never moves the fader and never boosts anything.
//
// States (from the fader's progress p, measured away from the side the transition started on):
//   Idle      p = 0, nothing happening          Prepare   0 < p < 0.1      Transition 0.1 – 0.5
//   Handover  0.5 – 0.9                         Resolve   0.9 – < 1        Complete   p = 1
//   Abort     the performer pressed abort: everything returns to the conventional crossfade until the
//             fader next rests at an end.
// Thresholds have hysteresis (kHysteresis) and states a minimum dwell (kMinDwellMs) so a wobbling fader
// cannot flap between them. Every change is counted for diagnostics.
//
// Strategies (outgoing deck o, incoming deck i):
//   T01 rhythmic continuity  i's bass is held out and o's bass held in until the swap: the first
//                            outgoing beat after p reaches 0.5 (immediately if there is no reliable beat).
//                            Bridge: slice re-sequencer, strongest mid-transition.
//   T02 spectral handover    i arrives highs first, o leaves highs first, mids follow, the bass swaps at
//                            p = 0.6. Bridge: groove–timbre transfer, strongest mid-transition.
//   T03 dub / spatial        o's bass goes first, its send feeds a tempo-gliding echo and a space; at the
//                            handover the send closes and the space holds what it caught; i arrives on
//                            its own after the midpoint — no beatmatching. Bridge: the dub network.
// T01/T02 peak the Bridge with w(p) = 4p(1-p): zero at both ends, so endpoints are untouched. T03's
// Bridge amount stays up to carry its tails; the engine lets them decay after the fader comes to rest.
//
// Audio thread, once per block; fixed-size state, no allocation.

#include <array>
#include <cstdint>

#include "xfade/rhythm/relationship.hpp"

namespace xfade::transition {

enum class Strategy : std::uint8_t { None, Auto, T01, T02, T03 };
enum class State : std::uint8_t { Idle, Prepare, Transition, Handover, Resolve, Complete, Abort };
enum class Generator : std::uint8_t { None, SliceResequencer, GrooveTimbre, Dub };

const char* strategy_name(Strategy s) noexcept;
const char* state_name(State s) noexcept;

// What the controller knows about the music (from the latest valid analysis snapshot).
struct MusicalContext {
    bool tempo_valid[2] = {false, false};
    double bpm[2] = {0.0, 0.0};
    double period[2] = {0.0, 0.0};          // beat length, samples
    std::uint64_t last_beat[2] = {0, 0};    // sample position
    // A-oriented tempo relationship from the snapshot (p = A beats, q = B beats); not found if unknown.
    // Use TransitionController::relationship() for the outgoing deck's view.
    rhythm::Relationship relationship{};
};

struct ControlFrame {
    std::array<float, 4> band[2] = {{1, 1, 1, 1}, {1, 1, 1, 1}}; // per deck (0 = A, 1 = B), low..high
    float bridge_amount = 0.0f;
    float morph = 0.0f;                     // transition progress handed to generators
    Generator generator = Generator::None;
    int outgoing = 0;                       // deck the transition leaves
    bool bass_swapped = false;
    bool abort_active = false;
    bool dub_send_open = false;   // T03: feed the dub network from the outgoing deck
    bool dub_release_space = false; // T03: let a held space decay
};

class TransitionController {
public:
    static constexpr float kHysteresis = 0.02f;
    static constexpr double kMinDwellMs = 100.0;
    static constexpr float kBridgeDepth = 0.6f;

    void prepare(double sample_rate) noexcept;
    void set_strategy(Strategy s) noexcept { requested_ = s; }
    void abort() noexcept { abort_requested_ = true; }

    // Once per block: fader position u (0 = A, 1 = B), the sample clock, and the music.
    const ControlFrame& update(float u, std::uint64_t now, const MusicalContext& music) noexcept;

    State state() const noexcept { return state_; }
    Strategy active_strategy() const noexcept { return active_; }
    std::uint64_t state_changes() const noexcept { return changes_; }
    // The music's tempo relationship seen from the current outgoing deck (p = outgoing beats per cycle),
    // refreshed on every update(); not found when unknown. Direction-free: A -> B and B -> A see the same
    // pair, mirrored. Informational for now (rhythmic bridge Phase 2): no strategy uses it yet.
    const rhythm::Relationship& relationship() const noexcept { return relationship_; }

private:
    void enter(State s, std::uint64_t now) noexcept;
    void orient(const MusicalContext& music) noexcept;
    Strategy choose(const MusicalContext& music) const noexcept;
    void apply_t01(float p, std::uint64_t now, const MusicalContext& music) noexcept;
    void apply_t02(float p) noexcept;
    void apply_t03(float p) noexcept;

    double sample_rate_ = 48000.0;
    Strategy requested_ = Strategy::Auto;
    Strategy active_ = Strategy::None;
    State state_ = State::Idle;
    std::uint64_t entered_at_ = 0;
    std::uint64_t changes_ = 0;
    int outgoing_ = 0;
    bool abort_requested_ = false;
    std::uint64_t swap_at_ = 0;
    bool swap_scheduled_ = false;
    ControlFrame frame_;
    rhythm::Relationship relationship_{};
};

} // namespace xfade::transition
