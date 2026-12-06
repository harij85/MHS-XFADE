// TransitionController and XfadeEngine.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "xfade/engine/xfade_engine.hpp"
#include "xfade/mixer/mixer_core.hpp"
#include "xfade/transition/transition_controller.hpp"

using namespace xfade;
using transition::ControlFrame;
using transition::MusicalContext;
using transition::State;
using transition::Strategy;
using transition::TransitionController;

namespace {

TransitionController make(Strategy s) {
    TransitionController c;
    c.prepare(48000.0);
    c.set_strategy(s);
    return c;
}

void check_bounds(const ControlFrame& f) {
    for (int d = 0; d < 2; ++d)
        for (float g : f.band[d]) ASSERT_TRUE(g >= 0.0f && g <= 1.0f);
    ASSERT_TRUE(f.bridge_amount >= 0.0f && f.bridge_amount <= 1.0f);
}

} // namespace

TEST(TransitionController, StatesFollowTheFaderAndResetAtTheEnd) {
    auto c = make(Strategy::T02);
    MusicalContext music;
    std::vector<State> seen;
    std::uint64_t now = 0;
    for (int i = 0; i <= 2000; ++i, now += 128) { // ~5.3 s sweep A -> B
        const auto& f = c.update(static_cast<float>(i) / 2000.0f, now, music);
        check_bounds(f);
        if (seen.empty() || seen.back() != c.state()) seen.push_back(c.state());
    }
    for (int i = 0; i < 100; ++i, now += 128) c.update(1.0f, now, music); // resting on B
    seen.push_back(c.state());
    const std::vector<State> expected = {State::Idle, State::Prepare, State::Transition, State::Handover,
                                         State::Resolve, State::Complete, State::Idle};
    EXPECT_EQ(seen, expected);
}

TEST(TransitionController, HysteresisStopsFlapping) {
    auto c = make(Strategy::T02);
    MusicalContext music;
    std::uint64_t now = 0;
    for (int i = 0; i < 400; ++i, now += 128) c.update(0.3f, now, music);
    const auto before = c.state_changes();
    for (int i = 0; i < 4000; ++i, now += 128) c.update(i % 2 ? 0.505f : 0.495f, now, music); // wobble at 0.5
    EXPECT_LE(c.state_changes() - before, 1u);
}

TEST(TransitionController, AbortHoldsUntilTheFaderRestsAtAnEnd) {
    auto c = make(Strategy::T01);
    MusicalContext music;
    std::uint64_t now = 0;
    for (int i = 0; i < 300; ++i, now += 128) c.update(0.4f, now, music);
    c.abort();
    auto f = c.update(0.4f, now += 128, music);
    EXPECT_EQ(c.state(), State::Abort);
    EXPECT_TRUE(f.abort_active);
    EXPECT_EQ(f.bridge_amount, 0.0f);
    for (int b = 0; b < 4; ++b) EXPECT_EQ(f.band[1][b], 1.0f);
    c.update(0.7f, now += 128, music);
    EXPECT_EQ(c.state(), State::Abort);
    c.update(1.0f, now += 128, music);
    EXPECT_EQ(c.state(), State::Idle);
}

// T01: the bass swap waits for the first outgoing beat after the midpoint.
TEST(TransitionController, T01SwapsBassOnTheNextBeat) {
    auto c = make(Strategy::T01);
    MusicalContext music;
    music.tempo_valid[0] = music.tempo_valid[1] = true;
    music.bpm[0] = music.bpm[1] = 120.0;
    music.period[0] = music.period[1] = 24000.0;
    music.last_beat[0] = 100000;
    std::uint64_t now = 110000;
    for (int i = 0; i < 100; ++i, now += 128) c.update(0.3f, now, music);
    // Cross the midpoint at a known time; the swap must wait until the next beat of A.
    const std::uint64_t crossed = now;
    const std::uint64_t next_beat = 100000 + 24000 * ((crossed - 100000) / 24000 + 1);
    bool swapped = false;
    std::uint64_t swapped_at = 0;
    for (int i = 0; i < 400 && !swapped; ++i, now += 128) {
        const auto& f = c.update(0.6f, now, music);
        if (f.bass_swapped) {
            swapped = true;
            swapped_at = now;
            EXPECT_EQ(f.band[0][0], 0.0f);
            EXPECT_EQ(f.band[1][0], 1.0f);
        } else {
            EXPECT_EQ(f.band[1][0], 0.0f); // incoming bass held out until the swap
        }
    }
    ASSERT_TRUE(swapped);
    EXPECT_GE(swapped_at, next_beat);
    EXPECT_LT(swapped_at, next_beat + 128);
}

TEST(TransitionController, ReverseDirectionMakesBOutgoing) {
    auto c = make(Strategy::T02);
    MusicalContext music;
    std::uint64_t now = 0;
    for (int i = 0; i < 50; ++i, now += 128) c.update(1.0f, now, music); // resting on B
    const auto& f = c.update(0.8f, now, music);                          // moving back towards A
    EXPECT_EQ(f.outgoing, 1);
    EXPECT_NEAR(f.morph, 0.2f, 1e-6f);
}

// --- Engine ---------------------------------------------------------------------------------

namespace {

struct Signals {
    std::vector<float> a, b;
};

Signals music_like(std::size_t n) {
    Signals s{std::vector<float>(n), std::vector<float>(n)};
    std::uint64_t seed = 3;
    for (std::size_t i = 0; i < n; ++i) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        const float noise = static_cast<float>(static_cast<double>(seed >> 11) / 4503599627370496.0 - 1.0);
        const bool kick = (i % 24000) < 2400; // 120 BPM pulses
        s.a[i] = (kick ? 0.8f : 0.1f) * std::sin(0.01f * static_cast<float>(i)) + 0.05f * noise;
        s.b[i] = 0.4f * std::sin(0.07f * static_cast<float>(i)) + 0.1f * noise;
    }
    return s;
}

} // namespace

// Layering: with strategy None the engine is exactly the mixer, bit for bit.
TEST(XfadeEngine, StrategyNoneIsBitIdenticalToTheMixer) {
    const auto sig = music_like(48000 * 6);
    auto e = std::make_unique<engine::XfadeEngine>();
    e->set_strategy(Strategy::None);
    e->prepare(48000.0, engine::AnalysisMode::Offline);
    mixer::MixerCore m;
    m.prepare(48000.0);
    std::vector<float> eo(128), eor(128), mo(128), mor(128);
    for (std::size_t off = 0; off + 128 <= sig.a.size(); off += 128) {
        const float u = std::min(1.0f, static_cast<float>(off) / static_cast<float>(sig.a.size()) * 1.5f);
        e->set_fader_position(u);
        m.set_fader_position(u);
        e->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], eo.data(), eor.data(), 128);
        m.process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], mo.data(), mor.data(), 128);
        ASSERT_EQ(eo, mo) << off;
    }
}

TEST(XfadeEngine, FullTransitionsAreSafeAndAbortReturnsToClassic) {
    for (Strategy s : {Strategy::T01, Strategy::T02, Strategy::Auto}) {
        const auto sig = music_like(48000 * 20);
        auto e = std::make_unique<engine::XfadeEngine>();
        e->set_strategy(s);
        e->prepare(48000.0, engine::AnalysisMode::Offline, 11);
        std::vector<float> l(128), r(128);
        bool bridge_heard = false;
        const float ceiling = std::pow(10.0f, -1.0f / 20.0f) * (1.0f + 1e-6f);
        for (std::size_t off = 0; off + 128 <= sig.a.size(); off += 128) {
            const double t = static_cast<double>(off) / 48000.0;
            e->set_fader_position(static_cast<float>(std::clamp((t - 8.0) / 8.0, 0.0, 1.0))); // 8 s fade from 8 s
            e->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], l.data(), r.data(), 128);
            for (float v : l) {
                ASSERT_TRUE(std::isfinite(v));
                ASSERT_LE(std::abs(v), ceiling);
            }
            bridge_heard = bridge_heard || e->mixer().bridge_gain() > 0.1f;
        }
        EXPECT_EQ(e->diagnostics().state, State::Idle) << "rests on B after the fade";
        EXPECT_TRUE(bridge_heard) << transition::strategy_name(s);
    }
    // Abort mid-transition: classic crossfade (Bypass), Bridge killed.
    const auto sig = music_like(48000 * 12);
    auto e = std::make_unique<engine::XfadeEngine>();
    e->set_strategy(Strategy::T02);
    e->prepare(48000.0, engine::AnalysisMode::Offline);
    std::vector<float> l(128), r(128);
    std::size_t off = 0;
    for (; off < 48000 * 10; off += 128) {
        e->set_fader_position(off < 48000 * 6 ? 0.0f : 0.5f);
        e->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], l.data(), r.data(), 128);
    }
    e->abort();
    for (int i = 0; i < 40; ++i, off += 128) e->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], l.data(), r.data(), 128);
    EXPECT_EQ(e->diagnostics().state, State::Abort);
    EXPECT_EQ(e->mixer().mode(), mixer::MixerMode::Bypass);
    EXPECT_EQ(e->mixer().bridge_gain(), 0.0f);
}

// Regression: a cut straight to the middle crosses several states at once.
TEST(TransitionController, CutCrossesSeveralStatesAtOnce) {
    auto c = make(Strategy::T02);
    MusicalContext music;
    std::uint64_t now = 0;
    c.update(0.0f, now, music);
    c.update(0.6f, now += 128, music);
    EXPECT_EQ(c.state(), State::Handover);
}

// --- Rhythmic bridge Phase 2: the relationship seen from the outgoing deck ------------------------

namespace {

MusicalContext related_music(double bpm_a, double bpm_b) {
    MusicalContext m;
    for (int d = 0; d < 2; ++d) {
        m.tempo_valid[d] = true;
        m.bpm[d] = d == 0 ? bpm_a : bpm_b;
        m.period[d] = 60.0 * 48000.0 / m.bpm[d];
    }
    m.relationship = rhythm::find_relationship(m.period[0], m.period[1], 48000.0); // A-oriented, as the worker
    return m;
}

} // namespace

TEST(TransitionController, RelationshipIsSeenFromTheOutgoingDeck) {
    const MusicalContext music = related_music(120.0, 170.0);
    auto c = make(Strategy::T03);
    std::uint64_t now = 0;
    for (int i = 0; i < 10; ++i, now += 128) c.update(0.0f, now, music); // resting on A: A outgoing
    EXPECT_EQ(c.relationship().p, 12);
    EXPECT_EQ(c.relationship().q, 17);
    for (int i = 0; i <= 2000; ++i, now += 128) {
        c.update(static_cast<float>(i) / 2000.0f, now, music);
        ASSERT_EQ(c.relationship().p, 12); // stays A's view for the whole A -> B transition
    }
    for (int i = 0; i < 100; ++i, now += 128) c.update(1.0f, now, music); // resting on B: B outgoing
    const auto from_b = c.relationship();
    const auto searched = rhythm::find_relationship(music.period[1], music.period[0], 48000.0);
    EXPECT_TRUE(from_b.valid);
    EXPECT_EQ(from_b.p, 17);
    EXPECT_EQ(from_b.q, 12);
    EXPECT_EQ(from_b.cycle, searched.cycle);
    EXPECT_EQ(from_b.drift, searched.drift);
    // Not found in the music → not found from either side.
    MusicalContext unknown = music;
    unknown.relationship = {};
    c.update(1.0f, now += 128, unknown);
    EXPECT_FALSE(c.relationship().valid);
}

// Nothing audible may change: with or without a relationship, every frame is identical (no strategy
// uses it in Phase 2), for every strategy, both directions, abort included.
TEST(TransitionController, RelationshipDoesNotChangeAnyFrame) {
    MusicalContext with = related_music(120.0, 170.0);
    MusicalContext without = with;
    without.relationship = {};
    for (Strategy s : {Strategy::Auto, Strategy::T01, Strategy::T02, Strategy::T03}) {
        auto a = make(s), b = make(s);
        std::uint64_t now = 0;
        for (int i = 0; i < 9000; ++i, now += 128) {
            // A -> B, rest, B -> A with an abort in the middle, rest.
            const float u = i < 3000 ? static_cast<float>(i) / 2500.0f : i < 6000 ? 1.0f - static_cast<float>(i - 3500) / 2000.0f : 0.0f;
            if (i == 4500) {
                a.abort();
                b.abort();
            }
            const ControlFrame& fa = a.update(u, now, with);
            const ControlFrame& fb = b.update(u, now, without);
            for (int d = 0; d < 2; ++d)
                for (int band = 0; band < 4; ++band) ASSERT_EQ(fa.band[d][band], fb.band[d][band]);
            ASSERT_EQ(fa.bridge_amount, fb.bridge_amount);
            ASSERT_EQ(fa.morph, fb.morph);
            ASSERT_EQ(fa.generator, fb.generator);
            ASSERT_EQ(fa.outgoing, fb.outgoing);
            ASSERT_EQ(fa.bass_swapped, fb.bass_swapped);
            ASSERT_EQ(fa.abort_active, fb.abort_active);
            ASSERT_EQ(fa.dub_send_open, fb.dub_send_open);
            ASSERT_EQ(fa.dub_release_space, fb.dub_release_space);
            ASSERT_EQ(a.state(), b.state());
            ASSERT_EQ(a.active_strategy(), b.active_strategy());
        }
    }
}

// --- Rhythmic bridge Phase 3: T04 ----------------------------------------------------------------

namespace {

// Whether an outgoing beat lies in (from, to] with an incoming beat within `tol` samples of it.
bool coincidence_in(const MusicalContext& m, int o, std::uint64_t from, std::uint64_t to, double tol) {
    const int i = 1 - o;
    for (double beat = static_cast<double>(m.last_beat[o]); beat <= static_cast<double>(to); beat += m.period[o]) {
        if (beat <= static_cast<double>(from) - 1.0) continue;
        const double k = std::round((beat - static_cast<double>(m.last_beat[i])) / m.period[i]);
        if (std::fabs(beat - (static_cast<double>(m.last_beat[i]) + k * m.period[i])) <= tol) return true;
    }
    return false;
}

// Sweeps the fader from `from_u` to `to_u` over `blocks`; returns the block time of the first bass swap
// (0 if none) and the time p first reached 0.5.
struct SwapResult {
    std::uint64_t swapped_at = 0, crossed_half = 0, previous = 0;
};
SwapResult sweep_until_swap(TransitionController& c, const MusicalContext& music, std::uint64_t& now, float from_u,
                            float to_u, int blocks) {
    SwapResult r;
    for (int n = 0; n <= blocks; ++n, now += 128) {
        const float u = from_u + (to_u - from_u) * static_cast<float>(n) / static_cast<float>(blocks);
        const auto& f = c.update(u, now, music);
        if (r.crossed_half == 0 && f.morph >= 0.5f) r.crossed_half = now;
        if (f.bass_swapped) {
            r.swapped_at = now;
            r.previous = now - 128;
            return r;
        }
        if (c.state() != State::Idle) EXPECT_EQ(f.band[1 - f.outgoing][0], 0.0f); // incoming bass held out until the swap
    }
    return r;
}

} // namespace

TEST(TransitionControllerT04, StatesProgressAndTheBridgeIsTheSliceResequencer) {
    MusicalContext music = related_music(120.0, 170.0);
    auto c = make(Strategy::T04);
    std::vector<State> seen;
    std::uint64_t now = 0;
    for (int i = 0; i <= 2000; ++i, now += 128) {
        const float p = static_cast<float>(i) / 2000.0f;
        const auto& f = c.update(p, now, music);
        check_bounds(f);
        if (i > 0 && i < 2000) {
            EXPECT_EQ(c.active_strategy(), Strategy::T04);
            EXPECT_EQ(f.generator, transition::Generator::SliceResequencer);
            EXPECT_NEAR(f.bridge_amount, TransitionController::kBridgeDepth * 4.0f * p * (1.0f - p), 1e-6f);
            EXPECT_FLOAT_EQ(f.morph, p);
        }
        if (seen.empty() || seen.back() != c.state()) seen.push_back(c.state());
    }
    for (int i = 0; i < 100; ++i, now += 128) c.update(1.0f, now, music);
    seen.push_back(c.state());
    const std::vector<State> expected = {State::Idle, State::Prepare, State::Transition, State::Handover,
                                         State::Resolve, State::Complete, State::Idle};
    EXPECT_EQ(seen, expected);
    EXPECT_STREQ(transition::strategy_name(Strategy::T04), "T04");
}

TEST(TransitionControllerT04, BassSwapLandsOnACoincidenceInBothDirections) {
    for (int outgoing : {0, 1}) {
        SCOPED_TRACE(outgoing == 0 ? "A -> B" : "B -> A");
        MusicalContext music = related_music(120.0, 170.0);
        // The incoming grid starts 3 outgoing beats in: the grids meet there and every 6 s after.
        music.last_beat[outgoing] = 1000;
        music.last_beat[1 - outgoing] = 1000 + static_cast<std::uint64_t>(3.0 * music.period[outgoing]);
        auto c = make(Strategy::T04);
        std::uint64_t now = 200000;
        const float rest = outgoing == 0 ? 0.0f : 1.0f;
        for (int i = 0; i < 10; ++i, now += 128) c.update(rest, now, music);
        const SwapResult r = sweep_until_swap(c, music, now, rest, 1.0f - rest, 6000);
        ASSERT_NE(r.swapped_at, 0u);
        ASSERT_NE(r.crossed_half, 0u);
        EXPECT_GE(r.swapped_at, r.crossed_half);
        // The swap's block holds an outgoing beat with an incoming beat within 10 ms of it.
        EXPECT_TRUE(coincidence_in(music, outgoing, r.previous, r.swapped_at, 0.010 * 48000.0));
        // And it is the first such point after the midpoint, within two 6 s cycles.
        EXPECT_FALSE(coincidence_in(music, outgoing, r.crossed_half, r.previous, 0.010 * 48000.0));
        EXPECT_LE(r.swapped_at - r.crossed_half, static_cast<std::uint64_t>(12.0 * 48000.0));
    }
}

TEST(TransitionControllerT04, NoCoincidenceFallsBackToTheNextOutgoingBeat) {
    // 120 / 170 locked 14.7 ms apart: every beat pair is at least 14.7 ms apart, so no coincidence.
    MusicalContext music = related_music(120.0, 170.0);
    music.last_beat[0] = 1000;
    music.last_beat[1] = 1000 + 706;
    auto c = make(Strategy::T04);
    std::uint64_t now = 200000;
    for (int i = 0; i < 10; ++i, now += 128) c.update(0.0f, now, music);
    const SwapResult r = sweep_until_swap(c, music, now, 0.0f, 1.0f, 6000);
    ASSERT_NE(r.swapped_at, 0u);
    const std::uint64_t next_beat = 1000 + 24000 * ((r.crossed_half - 1000 + 23999) / 24000);
    EXPECT_GE(r.swapped_at, next_beat);
    EXPECT_LT(r.swapped_at, next_beat + 128);
}

TEST(TransitionControllerT04, ExplicitT04WithoutARelationshipPlaysT03) {
    for (MusicalContext music : {related_music(100.0, 151.3), MusicalContext{}}) {
        ASSERT_FALSE(music.relationship.valid);
        auto c = make(Strategy::T04);
        std::uint64_t now = 0;
        c.update(0.0f, now, music);
        const auto& f = c.update(0.3f, now += 128, music);
        EXPECT_EQ(c.active_strategy(), Strategy::T03);
        EXPECT_EQ(f.generator, transition::Generator::Dub);
    }
}

TEST(TransitionControllerT04, AutoIsUnchangedWithTheFlagOffAndOptsInWithItOn) {
    struct Case {
        double a, b;
        Strategy off, on;
    };
    // 120/126 is a 4.8 % gap (T02); 128/130 1.5 % (T01); 120/170 a related large gap; 100/151.3 unrelated.
    const Case cases[] = {{120.0, 170.0, Strategy::T03, Strategy::T04}, {170.0, 120.0, Strategy::T03, Strategy::T04},
                          {129.3, 107.7, Strategy::T03, Strategy::T04}, {100.0, 151.3, Strategy::T03, Strategy::T03},
                          {128.0, 130.0, Strategy::T01, Strategy::T01}, {120.0, 126.0, Strategy::T02, Strategy::T02},
                          {120.0, 240.0, Strategy::T01, Strategy::T01}};
    for (const Case& k : cases) {
        for (bool flag : {false, true}) {
            SCOPED_TRACE(std::to_string(k.a) + " / " + std::to_string(k.b) + (flag ? " flag on" : " flag off"));
            auto c = make(Strategy::Auto);
            c.set_t04_in_auto(flag);
            const MusicalContext music = related_music(k.a, k.b);
            std::uint64_t now = 0;
            c.update(0.0f, now, music);
            c.update(0.2f, now += 128, music);
            EXPECT_EQ(c.active_strategy(), flag ? k.on : k.off);
        }
    }
    // An unreliable tempo means T03 even with a valid relationship and the flag on.
    auto c = make(Strategy::Auto);
    c.set_t04_in_auto(true);
    MusicalContext music = related_music(120.0, 170.0);
    music.tempo_valid[1] = false;
    c.update(0.0f, 0, music);
    c.update(0.2f, 128, music);
    EXPECT_EQ(c.active_strategy(), Strategy::T03);
}

TEST(TransitionControllerT04, AbortBehavesAsForTheOtherStrategies) {
    auto c = make(Strategy::T04);
    const MusicalContext music = related_music(120.0, 170.0);
    std::uint64_t now = 0;
    for (int i = 0; i < 300; ++i, now += 128) c.update(0.4f, now, music);
    EXPECT_EQ(c.active_strategy(), Strategy::T04);
    c.abort();
    auto f = c.update(0.4f, now += 128, music);
    EXPECT_EQ(c.state(), State::Abort);
    EXPECT_TRUE(f.abort_active);
    EXPECT_EQ(f.bridge_amount, 0.0f);
    EXPECT_EQ(f.generator, transition::Generator::None);
    for (int d = 0; d < 2; ++d)
        for (int b = 0; b < 4; ++b) EXPECT_EQ(f.band[d][b], 1.0f);
    c.update(0.7f, now += 128, music);
    EXPECT_EQ(c.state(), State::Abort);
    c.update(1.0f, now += 128, music);
    EXPECT_EQ(c.state(), State::Idle);
}

TEST(TransitionControllerT04, RelationshipIsFrozenForTheTransition) {
    MusicalContext before = related_music(120.0, 170.0);
    before.last_beat[0] = 1000;
    before.last_beat[1] = 1000 + 72000;
    // Mid-transition the tracker revises B: now 135 BPM against A's 90 (2:3), a different grid.
    MusicalContext after = related_music(90.0, 135.0);
    after.last_beat[0] = 1000;
    after.last_beat[1] = 1000;
    auto c = make(Strategy::T04);
    std::uint64_t now = 200000;
    for (int i = 0; i < 10; ++i, now += 128) c.update(0.0f, now, before);
    for (int i = 1; i <= 300; ++i, now += 128) c.update(0.3f * static_cast<float>(i) / 300.0f, now, before);
    ASSERT_EQ(c.relationship().p, 12);
    for (int i = 0; i < 300; ++i, now += 128) {
        c.update(0.3f, now, after);
        ASSERT_EQ(c.relationship().p, 12);
        ASSERT_EQ(c.relationship().q, 17);
        ASSERT_EQ(c.active_strategy(), Strategy::T04);
    }
    // Complete on B: at rest the live view returns, now from B (the next outgoing deck): 135 vs 90 = 3:2.
    for (int i = 1; i <= 300; ++i, now += 128) c.update(0.3f + 0.7f * static_cast<float>(i) / 300.0f, now, after);
    for (int i = 0; i < 10; ++i, now += 128) c.update(1.0f, now, after);
    EXPECT_EQ(c.state(), State::Idle);
    EXPECT_EQ(c.relationship().p, 3);
    EXPECT_EQ(c.relationship().q, 2);
}

// Regression: a fader pulled all the way back to the start ends the transition (it used to stay in
// Prepare for good). The next move re-chooses the strategy and releases T04's frozen relationship.
TEST(TransitionController, PullBackToTheStartReturnsToIdle) {
    for (Strategy s : {Strategy::T02, Strategy::T04})
        for (int outgoing : {0, 1}) {
            SCOPED_TRACE(std::string(transition::strategy_name(s)) + (outgoing == 0 ? " A -> B" : " B -> A"));
            auto c = make(s);
            const float start = outgoing == 0 ? 0.0f : 1.0f;
            const auto at = [&](float p) { return outgoing == 0 ? p : 1.0f - p; };
            const MusicalContext before = related_music(120.0, 160.0); // 3:4
            const MusicalContext after = related_music(90.0, 135.0);   // 2:3
            std::uint64_t now = 0;
            for (int i = 0; i < 10; ++i, now += 128) c.update(start, now, before);
            // Into Prepare only, and separately deep into Transition (past its dwell), then all the way back.
            for (float depth : {0.05f, 0.3f}) {
                for (int i = 1; i <= 200; ++i, now += 128) c.update(at(depth * static_cast<float>(i) / 200.0f), now, before);
                for (int i = 0; i < 200; ++i, now += 128) c.update(at(depth), now, before);
                EXPECT_EQ(c.state(), depth < 0.1f ? State::Prepare : State::Transition);
                EXPECT_EQ(c.active_strategy(), s);
                for (int i = 1; i <= 200; ++i, now += 128) c.update(at(depth * (1.0f - static_cast<float>(i) / 200.0f)), now, before);
                const auto& f = c.update(start, now += 128, before);
                EXPECT_EQ(c.state(), State::Idle) << "depth " << depth;
                EXPECT_EQ(c.active_strategy(), Strategy::None);
                EXPECT_EQ(f.outgoing, outgoing);
                EXPECT_EQ(f.bridge_amount, 0.0f);
            }
            // The live view returns at rest, and the next transition freezes the new one.
            c.update(start, now += 128, after);
            EXPECT_EQ(c.relationship().p, outgoing == 0 ? 2 : 3);
            c.update(at(0.2f), now += 128, after);
            EXPECT_EQ(c.relationship().p, outgoing == 0 ? 2 : 3);
            EXPECT_NE(c.active_strategy(), Strategy::None);
        }
}

// --- Rhythmic bridge Phase 4: the engine sets T04's Euclidean pattern ----------------------------

namespace {

// Kick-led tracks at 120 BPM (A) and 160 BPM (B): 3:4 every 1.5 s, found by tempo tracker v1.
Signals related_tracks(std::size_t n) {
    Signals s{std::vector<float>(n), std::vector<float>(n)};
    for (std::size_t i = 0; i < n; ++i) {
        const double ta = static_cast<double>(i % 24000) / 48000.0, tb = static_cast<double>(i % 18000) / 48000.0;
        const double t = static_cast<double>(i) / 48000.0;
        s.a[i] = static_cast<float>(0.5 * std::exp(-ta * 18.0) * std::sin(2.0 * M_PI * 55.0 * ta) + 0.1 * std::sin(2.0 * M_PI * 110.0 * t));
        s.b[i] = static_cast<float>(0.45 * std::exp(-tb * 20.0) * std::sin(2.0 * M_PI * 62.0 * tb) +
                                    0.2 * std::exp(-tb * 12.0) * std::sin(2.0 * M_PI * 440.0 * t));
    }
    return s;
}

struct PatternTrace {
    bool pattern_at_prepare = false, pattern_after_tail = true;
    xfade::rhythm::EuclidPattern pattern{};
    Strategy strategy = Strategy::None;
    std::vector<float> out;
};

// 10 s at rest on A, a 10 s fade to B, 12 s at rest (the Bridge tail ends).
PatternTrace run_pattern_engine(Strategy strategy, bool set_defaults = false) {
    const auto sig = related_tracks(48000 * 32);
    auto e = std::make_unique<engine::XfadeEngine>();
    e->set_strategy(strategy);
    e->prepare(48000.0, engine::AnalysisMode::Offline, 3);
    if (set_defaults) {
        e->set_grain_adr(1.0f, 0.0f, 0.0f);
        e->set_grain_neural(0.0f);
    }
    PatternTrace trace;
    std::vector<float> l(128), r(128);
    for (std::size_t off = 0; off + 128 <= sig.a.size(); off += 128) {
        const double t = static_cast<double>(off) / 48000.0;
        e->set_fader_position(static_cast<float>(std::clamp((t - 10.0) / 10.0, 0.0, 1.0)));
        e->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], l.data(), r.data(), 128);
        trace.out.insert(trace.out.end(), l.begin(), l.end());
        if (e->diagnostics().state == State::Transition && !trace.pattern_at_prepare) {
            trace.pattern_at_prepare = e->slices().has_pattern();
            trace.pattern = e->slices().pattern();
            trace.strategy = e->diagnostics().strategy;
        }
    }
    trace.pattern_after_tail = e->slices().has_pattern();
    return trace;
}

} // namespace

// Regression (integration/beta2): with tempo v2 and a prior, the incoming deck is *reported* at the
// prior's level while a different pulse is the loudest heard. The relationship, T04's choice and its
// pattern must all use the reported level, consistently. B = clicks at 128 (louder) + 160 BPM, the
// set's tempo for B is 160; A = 120 BPM clicks. Reported 160 -> 3:4 -> E(4,6); heard 128 -> 15:16.
TEST(XfadeEngineT04, UsesTheTempoLevelReportedWithThePrior) {
    const std::size_t n = 48000 * 24;
    std::vector<float> a(n, 0.0f), b(n, 0.0f);
    const auto clicks = [](std::vector<float>& x, double bpm, float amp) {
        for (double t = 0.25 * 48000.0; t < static_cast<double>(x.size()); t += 60.0 / bpm * 48000.0) {
            const auto start = static_cast<std::size_t>(std::llround(t));
            for (std::size_t k = 0; k < 48 && start + k < x.size(); ++k)
                x[start + k] += static_cast<float>(amp * std::exp(-static_cast<double>(k) / 12.0) * ((k % 2) ? -1.0 : 1.0));
        }
    };
    clicks(a, 120.0, 0.8f);
    clicks(b, 128.0, 0.8f);
    clicks(b, 160.0, 0.7f);
    struct Seen {
        Strategy strategy = Strategy::None;
        double bpm_b = 0.0, period_b = 0.0, period_a = 0.0;
        xfade::rhythm::Relationship relationship{};
        xfade::rhythm::EuclidPattern pattern{};
    };
    const auto run = [&](double prior_b) {
        auto e = std::make_unique<engine::XfadeEngine>();
        e->set_strategy(Strategy::T04);
        e->set_tempo_version(xfade::features::TempoVersion::V2);
        e->prepare(48000.0, engine::AnalysisMode::Offline, 3);
        e->set_tempo_prior(1, prior_b);
        Seen seen;
        std::vector<float> l(128), r(128);
        for (std::size_t off = 0; off + 128 <= n; off += 128) {
            const double t = static_cast<double>(off) / 48000.0;
            e->set_fader_position(static_cast<float>(std::clamp((t - 12.0) / 8.0, 0.0, 1.0)));
            e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
            if (e->diagnostics().state == State::Transition && seen.strategy == Strategy::None) {
                seen.strategy = e->diagnostics().strategy;
                seen.bpm_b = e->latest_policy().deck[1].bpm;
                seen.period_b = e->latest_policy().deck[1].period;
                seen.period_a = e->latest_policy().deck[0].period;
                seen.relationship = e->relationship();
                seen.pattern = e->slices().pattern();
            }
        }
        return seen;
    };
    const Seen with_prior = run(160.0);
    EXPECT_NEAR(with_prior.bpm_b, 160.0, 1.0);
    EXPECT_NEAR(with_prior.period_b, 60.0 * 48000.0 / with_prior.bpm_b, 1e-3); // one level: period and bpm agree
    EXPECT_EQ(with_prior.strategy, Strategy::T04);
    EXPECT_EQ(with_prior.relationship.p, 3);
    EXPECT_EQ(with_prior.relationship.q, 4);
    // 3 beats of A = 4 of the reported 160 (frozen at Prepare, so a step of estimate wobble from here).
    EXPECT_NEAR(with_prior.relationship.cycle, 3.0 * with_prior.period_a / 48000.0, 0.005);
    EXPECT_NEAR(with_prior.relationship.cycle, 1.5, 0.01);
    EXPECT_EQ(with_prior.pattern.k, 4);
    EXPECT_EQ(with_prior.pattern.n, 6);
    // Without the prior the heard level is reported, and T04 follows that one instead.
    const Seen heard = run(0.0);
    EXPECT_NEAR(heard.bpm_b, 128.0, 1.0);
    EXPECT_EQ(heard.relationship.p, 15);
    EXPECT_EQ(heard.relationship.q, 16);
}

TEST(XfadeEngineT04, SetsTheEuclideanPatternOnlyForT04AndClearsItWithThePool) {
    const PatternTrace t04 = run_pattern_engine(Strategy::T04);
    ASSERT_EQ(t04.strategy, Strategy::T04);
    EXPECT_TRUE(t04.pattern_at_prepare);
    // A outgoing at 120 against 160: 3:4 -> n0 = 6, k = 8/2 = 4: E(4,6) on A's eighths.
    EXPECT_EQ(t04.pattern.k, 4);
    EXPECT_EQ(t04.pattern.n, 6);
    EXPECT_FALSE(t04.pattern_after_tail);
    const PatternTrace t01 = run_pattern_engine(Strategy::T01);
    EXPECT_EQ(t01.strategy, Strategy::T01);
    EXPECT_FALSE(t01.pattern_at_prepare);
    // Grain controls at their defaults are a no-op, bit for bit.
    EXPECT_EQ(run_pattern_engine(Strategy::T04, true).out, t04.out);
}

// --- Latent layer in the engine (Sprint 3L) ---------------------------------------------------

namespace {

xfade::latent::PcaModel tiny_model() {
    std::vector<xfade::latent::FeatureVector> rows;
    std::uint64_t s = 9;
    for (int i = 0; i < 500; ++i) {
        xfade::latent::FeatureVector r{};
        for (auto& v : r) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            v = static_cast<float>(static_cast<double>(s >> 11) / 9007199254740992.0);
        }
        rows.push_back(r);
    }
    return xfade::latent::PcaModel::fit(rows, 4);
}

} // namespace

// L0: latent loaded and enabled at depth 0 is bit-identical to the engine without it.
TEST(XfadeEngineLatent, DepthZeroIsBitIdentical) {
    const auto sig = music_like(48000 * 12);
    const auto model = tiny_model();
    auto plain = std::make_unique<engine::XfadeEngine>(), with = std::make_unique<engine::XfadeEngine>();
    for (auto* e : {plain.get(), with.get()}) {
        e->set_strategy(Strategy::T02);
        e->prepare(48000.0, engine::AnalysisMode::Offline, 3);
    }
    with->load_latent(model, nullptr);
    with->set_latent_enabled(true);
    with->set_latent_depth(0.0f);
    std::vector<float> pl(128), pr(128), wl(128), wr(128);
    for (std::size_t off = 0; off + 128 <= sig.a.size(); off += 128) {
        const float u = std::clamp(static_cast<float>(off) / (48000.0f * 10.0f), 0.0f, 1.0f);
        plain->set_fader_position(u);
        with->set_fader_position(u);
        plain->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], pl.data(), pr.data(), 128);
        with->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], wl.data(), wr.data(), 128);
        ASSERT_EQ(pl, wl) << off;
    }
}

// Calibration path: manual offsets are applied as cuts at full weight, and only ever cut.
TEST(XfadeEngineLatent, ManualOffsetsCutTheTargetedActuator) {
    const auto sig = music_like(48000 * 2);
    auto e = std::make_unique<engine::XfadeEngine>();
    e->set_strategy(Strategy::None);
    e->prepare(48000.0, engine::AnalysisMode::Live);
    e->set_fader_position(0.5f);
    xfade::latent::Offsets o{};
    o[xfade::latent::actuator_band(0, 0)] = -6.0f;
    o[xfade::latent::actuator_width(1)] = -12.0f;
    e->set_manual_offsets(&o);
    std::vector<float> l(128), r(128);
    for (std::size_t off = 0; off + 128 <= sig.a.size(); off += 128)
        e->process(&sig.a[off], &sig.a[off], &sig.b[off], &sig.b[off], l.data(), r.data(), 128);
    EXPECT_NEAR(e->mixer().band_gain(0, 0), std::pow(10.0f, -6.0f / 20.0f), 1e-5f);
    EXPECT_EQ(e->mixer().band_gain(1, 0), 1.0f);
    EXPECT_NEAR(e->mixer().width(1), std::pow(10.0f, -12.0f / 20.0f), 1e-5f);
    e->set_manual_offsets(nullptr);
    for (int i = 0; i < 100; ++i) e->process(&sig.a[0], &sig.a[0], &sig.b[0], &sig.b[0], l.data(), r.data(), 128);
    EXPECT_EQ(e->mixer().band_gain(0, 0), 1.0f); // back to the strategy's (none) values
}
