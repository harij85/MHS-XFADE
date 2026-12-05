// Gate G5 (FX / Bridge tails) for the dub network and strategy T03.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "xfade/bridge/dub_bridge.hpp"
#include "xfade/engine/xfade_engine.hpp"

using xfade::bridge::DubBridge;

namespace {

constexpr double kFs = 48000.0;

struct Noise {
    std::uint64_t s;
    float next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<float>(static_cast<double>(s >> 11) / 4503599627370496.0 - 1.0);
    }
};

// RMS (dBFS) of the dub output over `seconds` of input `level` noise (0 = silence).
double run_db(DubBridge& d, double seconds, float level, std::uint64_t seed = 1) {
    Noise n{seed};
    std::vector<float> in(128), l(128), r(128);
    double e = 0.0;
    std::size_t count = 0;
    for (std::size_t done = 0; done < static_cast<std::size_t>(seconds * kFs); done += 128) {
        for (auto& v : in) v = level * n.next();
        d.process(in.data(), in.data(), l.data(), r.data(), 128);
        for (std::size_t k = 0; k < 128; ++k) {
            EXPECT_TRUE(std::isfinite(l[k]) && std::isfinite(r[k]));
            e += double(l[k]) * l[k] + double(r[k]) * r[k];
        }
        count += 256;
    }
    return 10.0 * std::log10(e / static_cast<double>(count) + 1e-30);
}

std::unique_ptr<DubBridge> make_dub() {
    auto d = std::make_unique<DubBridge>();
    d->prepare(kFs);
    d->set_tempo_path(24000.0, 26750.0); // 120 -> ~107.7 BPM
    return d;
}

} // namespace

TEST(DubBridge, FeedbackIsBoundedByXfadesLimit) {
    auto d = make_dub();
    EXPECT_LE(d->feedback(), DubBridge::kMaxFeedback);
    EXPECT_LE(DubBridge::kMaxFeedback, 0.95); // inside Genesis's own bound
}

// Fed for 2 s, then released: the echoes and the space die away below -60 dBFS, and full-scale input for
// a long time never grows without bound.
TEST(DubBridge, TailsDecayBelowMinus60AfterRelease) {
    auto d = make_dub();
    d->set_send(true);
    const double fed = run_db(*d, 2.0, 0.5f);
    d->set_send(false);
    d->release_space();
    run_db(*d, 15.0, 0.0f);
    const double tail = run_db(*d, 1.0, 0.0f);
    EXPECT_GT(fed, -30.0);
    EXPECT_LT(tail, -60.0);

    auto loud = make_dub();
    loud->set_send(true);
    const double early = run_db(*loud, 5.0, 1.0f);
    const double late = run_db(*loud, 55.0, 1.0f); // 60 s of full-scale noise in total
    EXPECT_LT(late, early + 3.0) << "no runaway build-up";
}

// Closing the send freezes the space: what was captured hangs on (no decay) until released.
TEST(DubBridge, ClosedSendHoldsTheSpaceUntilReleased) {
    auto d = make_dub();
    d->set_send(true);
    run_db(*d, 2.0, 0.5f);
    d->set_send(false); // the throw: the space holds
    EXPECT_TRUE(d->space_held());
    run_db(*d, 8.0, 0.0f); // the echoes die away (feedback 0.55); the frozen space does not
    const double held = run_db(*d, 1.0, 0.0f);
    EXPECT_GT(held, -45.0);
    d->release_space();
    run_db(*d, 12.0, 0.0f);
    EXPECT_LT(run_db(*d, 1.0, 0.0f), -60.0);
}

// The echo time glides — never jumps — and reaches its target in kGlideSeconds.
TEST(DubBridge, DelayGlidesSmoothlyToTheIncomingTempo) {
    auto d = make_dub();
    std::vector<float> in(128, 0.0f), l(128), r(128);
    double previous = d->current_delay_samples(), max_step = 0.0;
    for (std::size_t done = 0; done < static_cast<std::size_t>((DubBridge::kGlideSeconds + 0.5) * kFs); done += 128) {
        d->process(in.data(), in.data(), l.data(), r.data(), 128);
        max_step = std::max(max_step, std::abs(d->current_delay_samples() - previous));
        previous = d->current_delay_samples();
    }
    EXPECT_NEAR(d->current_delay_samples(), 26750.0, 1e-6);
    EXPECT_LE(max_step, 128.0 * (26750.0 - 24000.0) / (DubBridge::kGlideSeconds * kFs) + 1e-6); // per block
}

// --- T03 in the engine ---------------------------------------------------------------------------

namespace {

std::vector<float> tone(std::size_t n, float f, float amp) {
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i) x[i] = amp * std::sin(f * static_cast<float>(i)) * ((i % 24000) < 6000 ? 1.0f : 0.3f);
    return x;
}

} // namespace

// A full T03 transition: safe, the Bridge carries the dub network, its tail outlives the fader and then
// finishes cleanly; a second transition starts from a clean state (no stale wet build-up).
TEST(DubStrategy, TailOutlivesTheFaderThenFinishesAndRepeatsCleanly) {
    const auto a = tone(48000 * 60, 0.02f, 0.5f), b = tone(48000 * 60, 0.09f, 0.4f);
    auto e = std::make_unique<xfade::engine::XfadeEngine>();
    e->set_strategy(xfade::transition::Strategy::T03);
    e->prepare(48000.0, xfade::engine::AnalysisMode::Offline, 3);
    std::vector<float> l(128), r(128);
    const float ceiling = std::pow(10.0f, -1.0f / 20.0f) * (1.0f + 1e-6f);
    bool heard_during = false, heard_after_rest = false, silent_again = false;
    std::size_t off = 0;
    const auto step = [&](float u) {
        e->set_fader_position(u);
        e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
        for (float v : l) {
            ASSERT_TRUE(std::isfinite(v));
            ASSERT_LE(std::abs(v), ceiling);
        }
        off += 128;
    };
    for (int pass = 0; pass < 2; ++pass) {
        const float from = pass == 0 ? 0.0f : 1.0f, to = 1.0f - from;
        for (int i = 0; i < 2000; ++i) step(from);                                       // rest
        for (int i = 0; i <= 3000; ++i) step(from + (to - from) * static_cast<float>(i) / 3000.0f); // ~8 s fade
        heard_during = heard_during || e->diagnostics().generator == xfade::transition::Generator::Dub;
        for (int i = 0; i < 100; ++i) step(to);
        heard_after_rest = heard_after_rest || e->mixer().bridge_gain() > 0.0f; // tail still sounding at rest
        for (int i = 0; i < 4000 && !e->mixer().bridge_silent(); ++i) step(to);
        silent_again = e->mixer().bridge_silent();
        ASSERT_TRUE(silent_again) << "tail must finish within the bound, pass " << pass;
    }
    EXPECT_TRUE(heard_during);
    EXPECT_TRUE(heard_after_rest);
    EXPECT_EQ(e->diagnostics().state, xfade::transition::State::Idle);
}

TEST(DubStrategy, KillSilencesTheBridgeWithinMilliseconds) {
    const auto a = tone(48000 * 20, 0.02f, 0.5f), b = tone(48000 * 20, 0.09f, 0.4f);
    auto e = std::make_unique<xfade::engine::XfadeEngine>();
    e->set_strategy(xfade::transition::Strategy::T03);
    e->prepare(48000.0, xfade::engine::AnalysisMode::Offline, 3);
    std::vector<float> l(128), r(128);
    std::size_t off = 0;
    for (int i = 0; i < 2000; ++i, off += 128) {
        e->set_fader_position(i < 500 ? 0.0f : std::min(0.4f, static_cast<float>(i - 500) / 2000.0f));
        e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
    }
    ASSERT_GT(e->mixer().bridge_gain(), 0.1f);
    e->kill_bridge();
    e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128); // 2.7 ms
    EXPECT_EQ(e->mixer().bridge_gain(), 0.0f);
    // The kill holds for the rest of this transition, however the fader moves.
    for (int i = 0; i < 1000; ++i, off += 128) {
        e->set_fader_position(0.4f + 0.3f * static_cast<float>(i) / 1000.0f);
        e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
        ASSERT_EQ(e->mixer().bridge_gain(), 0.0f);
    }
}
