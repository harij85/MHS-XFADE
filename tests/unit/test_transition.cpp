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
