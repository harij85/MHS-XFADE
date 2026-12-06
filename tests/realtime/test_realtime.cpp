#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include <algorithm>
#include <cstdint>
#include <memory>

#include "rt_guard.hpp"
#include "xfade/diagnostics/callback_timer.hpp"
#include "xfade/analysis/policy.hpp"
#include "xfade/engine/xfade_engine.hpp"
#include "xfade/features/listener.hpp"
#include "xfade/mixer/mixer_core.hpp"
#include "xfade/rt/spsc_ring.hpp"
#include "xfade/rhythm/euclid.hpp"
#include "xfade/rhythm/relationship.hpp"
#include "xfade/dsp/true_peak_limiter.hpp"

using xfade::dsp::TruePeakLimiter;
using xfade::test::RtGuard;

TEST(RtGuard, DetectsAllocation) {
    RtGuard guard;
    // Direct operator calls: a new-expression/delete pair may legally be elided by the compiler.
    void* p = ::operator new(16);
    ::operator delete(p);
    EXPECT_EQ(guard.allocations(), 1u);
    EXPECT_EQ(guard.deallocations(), 1u);
}

TEST(RealtimeLimiter, ProcessBlockMakesNoAllocations) {
    TruePeakLimiter lim;
    lim.prepare(48000.0);
    std::vector<float> l(128), r(128);
    std::size_t allocations = 0;
    for (int block = 0; block < 10000; ++block) {
        for (std::size_t i = 0; i < l.size(); ++i) {
            l[i] = 2.0f * std::sin(0.05f * static_cast<float>(block * 128 + static_cast<int>(i)));
            r[i] = -l[i];
        }
        if (block == 5000) lim.set_ceiling_db(-6.0, false);
        RtGuard guard;
        lim.process_block(l.data(), r.data(), l.data(), r.data(), l.size());
        allocations += guard.allocations() + guard.deallocations();
    }
    EXPECT_EQ(allocations, 0u);
}

TEST(RealtimeMixer, ProcessAndControlsMakeNoAllocations) {
    xfade::mixer::MixerCore mixer;
    mixer.prepare(48000.0);
    std::vector<float> al(128), ar(128), bl(128), br(128), ol(128), orr(128);
    std::size_t allocations = 0;
    for (int block = 0; block < 10000; ++block) {
        for (std::size_t i = 0; i < al.size(); ++i) {
            const float t = static_cast<float>(block * 128 + static_cast<int>(i));
            al[i] = ar[i] = std::sin(0.03f * t);
            bl[i] = br[i] = std::sin(0.05f * t);
        }
        RtGuard guard;
        mixer.set_fader_position(static_cast<float>(block % 100) / 99.0f);
        if (block % 250 == 0) mixer.set_curve(block % 500 ? xfade::dsp::FaderCurve::FastCut : xfade::dsp::FaderCurve::Dipped);
        if (block % 333 == 0) mixer.set_mode(block % 666 ? xfade::mixer::MixerMode::Bypass : xfade::mixer::MixerMode::Manual);
        mixer.process(al.data(), ar.data(), bl.data(), br.data(), ol.data(), orr.data(), al.size());
        mixer.take_meters();
        allocations += guard.allocations() + guard.deallocations();
    }
    EXPECT_EQ(allocations, 0u);
}

TEST(RealtimeTimingAndQueues, CallbackTimerAndSpscRingMakeNoAllocations) {
    auto timer = std::make_unique<xfade::diagnostics::CallbackTimer>();
    timer->prepare(48000.0, 128);
    auto ring = std::make_unique<xfade::rt::SpscRing<std::uint64_t, 256>>();
    RtGuard guard;
    for (std::uint64_t i = 0; i < 100000; ++i) {
        xfade::diagnostics::ScopedCallbackTiming timing(*timer);
        ring->try_push(i);
        std::uint64_t v;
        ring->try_pop(v);
    }
    EXPECT_EQ(guard.allocations() + guard.deallocations(), 0u);
}

// Rhythm maths (rhythmic bridge experiment) runs on the analysis worker; like the listener it must
// have bounded cost, so it never allocates, valid input or not.
TEST(RealtimeRhythm, RhythmMathsMakeNoAllocations) {
    RtGuard guard;
    std::uint64_t sink = 0;
    for (int n = 0; n <= 65; ++n)
        for (int k = -1; k <= n + 1; ++k) sink += xfade::rhythm::bjorklund(k, n, k - n).bits;
    for (double bpm_out = 70.0; bpm_out <= 180.0; bpm_out += 3.7)
        for (double bpm_in = 70.0; bpm_in <= 180.0; bpm_in += 4.1) {
            const double to = 2880000.0 / bpm_out, ti = 2880000.0 / bpm_in;
            const auto rel = xfade::rhythm::find_relationship(to, ti, 48000.0);
            sink += xfade::rhythm::bridge_pattern(rel).bits;
            sink += xfade::rhythm::next_coincidence(0.0, to, 100.0, ti, 1000.0, 480.0, 768000.0).found ? 1u : 0u;
            sink += static_cast<std::uint64_t>(xfade::rhythm::related_echo_period(to, ti));
        }
    EXPECT_EQ(guard.allocations() + guard.deallocations(), 0u);
    EXPECT_NE(sink, 0u);
}

// Phase 2: where the snapshot is consumed on the audio thread — the mixer's bounds check (relationship
// included) and the controller re-orienting it every block — nothing allocates.
TEST(RealtimeRhythm, SnapshotRelationshipConsumptionMakesNoAllocations) {
    xfade::mixer::MixerCore mixer;
    mixer.prepare(48000.0);
    xfade::transition::TransitionController controller;
    controller.prepare(48000.0);
    controller.set_strategy(xfade::transition::Strategy::T03);
    xfade::analysis::PolicySnapshot policy;
    policy.valid = true;
    policy.confidence = 1.0f;
    xfade::transition::MusicalContext music;
    for (int d = 0; d < 2; ++d) {
        music.tempo_valid[d] = policy.deck[d].tempo_valid = true;
        music.period[d] = policy.deck[d].period = 2880000.0 / (d == 0 ? 120.0 : 170.0);
    }
    policy.relationship = xfade::rhythm::find_relationship(music.period[0], music.period[1], 48000.0);
    music.relationship = policy.relationship;
    std::size_t allocations = 0, accepted = 0, seen = 0;
    for (int n = 0; n < 8000; ++n) {
        policy.position = static_cast<std::uint64_t>(n) * 128;
        if (n % 3 == 0) policy.relationship.cycle = n % 2 ? 6.0 : -1.0; // corrupt every sixth: rejected
        RtGuard guard;
        accepted += mixer.submit_policy(policy) ? 1u : 0u;
        const float u = static_cast<float>(n % 4000) / 3999.0f;
        controller.update(n < 4000 ? u : 1.0f - u, policy.position, music);
        seen += controller.relationship().valid ? 1u : 0u;
        allocations += guard.allocations() + guard.deallocations();
        policy.relationship = music.relationship;
    }
    EXPECT_EQ(allocations, 0u);
    EXPECT_GT(accepted, 0u);
    EXPECT_LT(accepted, 8000u);
    EXPECT_EQ(seen, 8000u);
}

// Phase 3: T04 on the audio thread (state machine, frozen relationship, coincidence search for the bass
// swap) allocates nothing, in both directions and through an abort.
// Phase 4: Euclidean grains (pattern, ADR, neural crossfade) render without allocating, with every
// control changing between blocks.
TEST(RealtimeRhythm, EuclideanGrainsMakeNoAllocations) {
    auto ra = std::make_unique<xfade::bridge::CaptureRing>(), rb = std::make_unique<xfade::bridge::CaptureRing>();
    std::vector<float> x(48000 * 4);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = 0.4f * std::sin(0.013f * static_cast<float>(i));
    for (auto* r : {ra.get(), rb.get()}) {
        r->prepare(48000.0, 4.0);
        r->write(x.data(), x.data(), x.size());
    }
    xfade::bridge::SliceResequencer s;
    s.prepare(48000.0);
    s.set_pool(0, *ra, 48000 * 4, 24000.0);
    s.set_pool(1, *rb, 48000 * 4, 20000.0);
    s.set_grid(48000 * 4, 24000.0, 3);
    std::vector<float> gen(128, -0.2f), l(128), r(128);
    std::size_t allocations = 0;
    for (int n = 0; n < 6000; ++n) {
        RtGuard guard;
        if (n % 500 == 0) s.set_pattern(xfade::rhythm::bjorklund(1 + n / 500, 13, n / 500));
        s.set_grain_shape({1.0f + static_cast<float>(n % 49), static_cast<float>(n % 700), static_cast<float>(n % 9) / 10.0f,
                           static_cast<float>(n % 4) / 3.0f});
        s.set_grain_neural(static_cast<float>(n % 5) / 4.0f);
        xfade::bridge::GeneratedBlock g;
        if (n % 3) g.left[0] = g.right[0] = gen.data();
        s.render(*ra, *rb, 48000 * 4 + static_cast<std::uint64_t>(n) * 128, l.data(), r.data(), 128, 0.5f, 1.0f, 0, g);
        allocations += guard.allocations() + guard.deallocations();
    }
    EXPECT_EQ(allocations, 0u);
}

// Phase 4: the whole engine playing T04 with Euclidean grains (live and offline analysis), grain
// controls moving and the continuation enabled, allocates nothing in process().
TEST(RealtimeRhythm, EngineT04WithGrainsMakesNoAllocations) {
    const std::size_t total = 48000 * 24;
    std::vector<float> a(total), b(total);
    for (std::size_t i = 0; i < total; ++i) {
        const double ta = static_cast<double>(i % 24000) / 48000.0, tb = static_cast<double>(i % 18000) / 48000.0;
        a[i] = static_cast<float>(0.5 * std::exp(-ta * 18.0) * std::sin(2.0 * M_PI * 55.0 * ta));
        b[i] = static_cast<float>(0.45 * std::exp(-tb * 20.0) * std::sin(2.0 * M_PI * 62.0 * tb));
    }
    for (auto mode : {xfade::engine::AnalysisMode::Offline, xfade::engine::AnalysisMode::Live}) {
        auto engine = std::make_unique<xfade::engine::XfadeEngine>();
        engine->set_strategy(xfade::transition::Strategy::T04);
        engine->prepare(48000.0, mode, 5);
        engine->set_continuation(true);
        std::vector<float> l(128), r(128);
        std::size_t allocations = 0;
        for (std::size_t off = 0; off + 128 <= total; off += 128) {
            const auto n = off / 128;
            RtGuard guard;
            engine->set_fader_position(std::clamp(static_cast<float>(off) / 48000.0f / 8.0f - 1.0f, 0.0f, 1.0f));
            engine->set_grain_adr(1.0f + static_cast<float>(n % 40), static_cast<float>(n % 300), static_cast<float>(n % 8) / 10.0f);
            engine->set_grain_neural(static_cast<float>(n % 3) / 2.0f);
            engine->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
            allocations += guard.allocations() + guard.deallocations();
        }
        EXPECT_EQ(allocations, 0u);
    }
}

TEST(RealtimeRhythm, T04ControllerMakesNoAllocations) {
    xfade::transition::TransitionController controller;
    controller.prepare(48000.0);
    controller.set_strategy(xfade::transition::Strategy::T04);
    xfade::transition::MusicalContext music;
    for (int d = 0; d < 2; ++d) {
        music.tempo_valid[d] = true;
        music.period[d] = 2880000.0 / (d == 0 ? 120.0 : 170.0);
    }
    music.last_beat[0] = 1000;
    music.last_beat[1] = 73000;
    music.relationship = xfade::rhythm::find_relationship(music.period[0], music.period[1], 48000.0);
    std::size_t allocations = 0, t04_blocks = 0, swapped = 0;
    for (int n = 0; n < 12000; ++n) {
        const std::uint64_t now = 100000 + static_cast<std::uint64_t>(n) * 128;
        const float u = n < 4000 ? static_cast<float>(n) / 3999.0f : n < 8000 ? 1.0f - static_cast<float>(n - 4000) / 3999.0f : 0.5f;
        RtGuard guard;
        if (n == 10000) controller.abort();
        const auto& f = controller.update(u, now, music);
        allocations += guard.allocations() + guard.deallocations();
        t04_blocks += controller.active_strategy() == xfade::transition::Strategy::T04 ? 1u : 0u;
        swapped += f.bass_swapped ? 1u : 0u;
    }
    EXPECT_EQ(allocations, 0u);
    EXPECT_GT(t04_blocks, 6000u);
    EXPECT_GT(swapped, 0u);
}

// The listener runs on the analysis worker, not the audio thread, but it must still never allocate
// per hop: workers share the CPU with audio and must have bounded, predictable cost.
TEST(RealtimeAnalysis, ListenerFeedAndAdaptiveMixerMakeNoAllocations) {
    auto listener = std::make_unique<xfade::features::Listener>();
    listener->prepare(48000.0, 0);
    auto block = std::make_unique<xfade::ingest::AudioBlock>();
    xfade::mixer::MixerCore mixer;
    mixer.prepare(48000.0);
    mixer.set_adaptive(true);
    std::vector<float> a(128), out_l(128), out_r(128);
    std::size_t allocations = 0, frames = 0;
    for (int n = 0; n < 4000; ++n) {
        for (std::size_t i = 0; i < 128; ++i) a[i] = std::sin(0.01f * static_cast<float>(n * 128 + static_cast<int>(i)));
        block->position = static_cast<std::uint64_t>(n) * 128;
        block->frames = 128;
        std::copy(a.begin(), a.end(), block->left);
        std::copy(a.begin(), a.end(), block->right);
        xfade::analysis::PolicySnapshot policy;
        policy.position = block->position;
        policy.valid = true;
        policy.confidence = 1.0f;
        policy.curve_blend = static_cast<float>(n % 10) / 10.0f;
        RtGuard guard;
        listener->feed(*block, [&](const xfade::features::ListenerOutput&) { ++frames; });
        mixer.submit_policy(policy);
        mixer.set_fader_position(static_cast<float>(n % 50) / 49.0f);
        mixer.process(a.data(), a.data(), a.data(), a.data(), out_l.data(), out_r.data(), 128);
        allocations += guard.allocations() + guard.deallocations();
    }
    EXPECT_GT(frames, 900u);
    EXPECT_EQ(allocations, 0u);
}

// TempoTrackerV2 through the Listener: clicks so every update runs the full path (autocorrelation,
// hypotheses, prior, comb refinement), with the prior changed mid-stream inside the guard.
TEST(RealtimeAnalysis, ListenerTempoV2MakesNoAllocations) {
    auto listener = std::make_unique<xfade::features::Listener>();
    listener->prepare(48000.0, 0, xfade::features::TempoVersion::V2);
    listener->set_tempo_prior_bpm(170.0);
    auto block = std::make_unique<xfade::ingest::AudioBlock>();
    std::size_t allocations = 0, valid = 0;
    const std::uint64_t period = 48000 * 60 / 113; // a 113 BPM click (2/3 of the prior)
    for (int n = 0; n < 8000; ++n) {
        block->position = static_cast<std::uint64_t>(n) * 128;
        block->frames = 128;
        for (std::size_t i = 0; i < 128; ++i) {
            const std::uint64_t t = block->position + i;
            const float click = (t % period) < 48 ? 0.8f : 0.0f;
            block->left[i] = block->right[i] = click;
        }
        RtGuard guard;
        // The prior follows the transport tempo: change it mid-stream (none, a related level, NaN).
        if (n % 1500 == 0) listener->set_tempo_prior_bpm((n / 1500) % 3 == 0 ? 170.0 : (n / 1500) % 3 == 1 ? 0.0 : std::nan(""));
        listener->feed(*block, [&](const xfade::features::ListenerOutput& o) { valid += o.tempo.valid ? 1 : 0; });
        allocations += guard.allocations() + guard.deallocations();
    }
    EXPECT_GT(valid, 1000u);
    EXPECT_EQ(allocations, 0u);
}

// The whole engine, live mode (analysis on its worker): a full T01 and T02 transition, abort included,
// with zero allocations in process().
TEST(RealtimeEngine, ProcessMakesNoAllocations) {
    // Offline mode runs the analysis inline in process(), so listeners, edge tracking and both generators
    // are all inside the guard; Live mode covers the audio-thread side alone.
    for (auto mode : {xfade::engine::AnalysisMode::Offline, xfade::engine::AnalysisMode::Live})
    for (auto strategy : {xfade::transition::Strategy::T01, xfade::transition::Strategy::T02}) {
        auto engine = std::make_unique<xfade::engine::XfadeEngine>();
        engine->set_strategy(strategy);
        engine->prepare(48000.0, mode, 5);
        std::vector<float> a(128), b(128), l(128), r(128);
        std::size_t allocations = 0;
        bool bridge_heard = false;
        for (int n = 0; n < 6000; ++n) { // 16 s
            for (std::size_t i = 0; i < 128; ++i) {
                const float t = static_cast<float>(n * 128 + static_cast<int>(i));
                a[i] = 0.5f * std::sin(0.02f * t) * ((n % 188) < 20 ? 1.0f : 0.2f);
                b[i] = 0.4f * std::sin(0.11f * t);
            }
            RtGuard guard;
            engine->set_fader_position(std::clamp(static_cast<float>(n - 1500) / 3000.0f, 0.0f, 1.0f));
            if (n == 3500) engine->abort();
            engine->process(a.data(), a.data(), b.data(), b.data(), l.data(), r.data(), 128);
            allocations += guard.allocations() + guard.deallocations();
            bridge_heard = bridge_heard || engine->mixer().bridge_gain() > 0.05f;
        }
        EXPECT_EQ(allocations, 0u) << xfade::transition::strategy_name(strategy);
        if (mode == xfade::engine::AnalysisMode::Offline) EXPECT_TRUE(bridge_heard) << xfade::transition::strategy_name(strategy);
    }
}

// The engine with the latent layer active (offline: output listener + controller run inline) makes no
// allocations either.
TEST(RealtimeEngine, LatentLayerMakesNoAllocations) {
    std::vector<xfade::latent::FeatureVector> rows;
    std::uint64_t s = 4;
    for (int i = 0; i < 300; ++i) {
        xfade::latent::FeatureVector r{};
        for (auto& v : r) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            v = static_cast<float>(static_cast<double>(s >> 11) / 9007199254740992.0);
        }
        rows.push_back(r);
    }
    const auto model = xfade::latent::PcaModel::fit(rows, 4);
    xfade::latent::Sensitivity j{};
    for (std::size_t p = 0; p < xfade::latent::kActuators; ++p) j[p % 4][p] = 0.1;
    auto engine = std::make_unique<xfade::engine::XfadeEngine>();
    engine->set_strategy(xfade::transition::Strategy::T02);
    engine->prepare(48000.0, xfade::engine::AnalysisMode::Offline, 2);
    engine->load_latent(model, &j);
    engine->set_latent_enabled(true);
    engine->set_latent_depth(1.0f);
    std::vector<float> a(128), b(128), l(128), r(128);
    std::size_t allocations = 0;
    bool active = false;
    for (int n = 0; n < 4000; ++n) {
        for (std::size_t i = 0; i < 128; ++i) {
            const float t = static_cast<float>(n * 128 + static_cast<int>(i));
            a[i] = 0.5f * std::sin(0.02f * t);
            b[i] = 0.4f * std::sin(0.13f * t);
        }
        RtGuard guard;
        engine->set_fader_position(std::clamp(static_cast<float>(n - 800) / 2400.0f, 0.0f, 1.0f));
        engine->process(a.data(), a.data(), b.data(), b.data(), l.data(), r.data(), 128);
        allocations += guard.allocations() + guard.deallocations();
        active = active || engine->diagnostics().latent_active;
    }
    EXPECT_TRUE(active);
    EXPECT_EQ(allocations, 0u);
}

// The device host (what xfade~ runs in Live) makes no allocations in process(), including the block
// where it takes a freshly built engine and the crossfade that retires the old one.
#include "device_host.hpp"

TEST(RealtimeDeviceHost, ProcessAndEngineSwapMakeNoAllocations) {
    auto host = std::make_unique<xfade::host::DeviceHost>();
    host->prepare(48000.0, false);
    host->set_mode(3);
    std::vector<double> a(128), b(128), l(128), r(128);
    const double* ins[4] = {a.data(), a.data(), b.data(), b.data()};
    double* outs[2] = {l.data(), r.data()};
    std::size_t allocations = 0;
    for (int n = 0; n < 3000; ++n) {
        for (std::size_t i = 0; i < 128; ++i) {
            const double t = static_cast<double>(n * 128 + static_cast<int>(i));
            a[i] = 0.5 * std::sin(0.02 * t);
            b[i] = 0.4 * std::sin(0.09 * t);
        }
        if (n == 1500) host->prepare(44100.0, false); // main thread builds a new engine (allocates)
        host->set_position(std::clamp(static_cast<float>(n - 500) / 2000.0f, 0.0f, 1.0f));
        if (n == 1000) host->kill_bridge();
        {
            RtGuard guard;
            host->process(ins, outs, 128);
            allocations += guard.allocations() + guard.deallocations();
        }
        if (n % 10 == 0) host->collect_garbage(); // main thread frees the retired engine
    }
    EXPECT_EQ(allocations, 0u);
}

// Sprint 6N: the engine with continuation listening, generating, writing back and clearing makes no
// allocations (offline analysis: the worker side runs inline too, and must not allocate either).
TEST(RealtimeEngine, ContinuationMakesNoAllocations) {
    auto e = std::make_unique<xfade::engine::XfadeEngine>();
    e->set_strategy(xfade::transition::Strategy::T03);
    e->prepare(48000.0, xfade::engine::AnalysisMode::Offline, 4);
    e->set_continuation(true);
    std::vector<float> a(128), b(128), l(128), r(128);
    std::size_t allocations = 0;
    bool generated = false, cleared = false;
    for (int n = 0; n < 15000; ++n) { // 40 s
        const bool a_playing = n < 6000;  // A ends at 16 s
        for (std::size_t i = 0; i < 128; ++i) {
            const float t = static_cast<float>(n * 128 + static_cast<int>(i));
            a[i] = a_playing ? 0.5f * std::sin(0.02f * t) * ((n % 188) < 20 ? 1.0f : 0.2f) : 0.0f;
            b[i] = 0.4f * std::sin(0.09f * t);
        }
        e->set_fader_position(n < 12000 ? 0.3f : 1.0f);
        RtGuard guard;
        e->process(a.data(), a.data(), b.data(), b.data(), l.data(), r.data(), 128);
        allocations += guard.allocations() + guard.deallocations();
        const auto st = e->diagnostics().continuation[0];
        generated = generated || st == xfade::generate::Continuation::State::Generating;
        cleared = cleared || (generated && st == xfade::generate::Continuation::State::Clearing);
    }
    EXPECT_TRUE(generated);
    EXPECT_TRUE(cleared);
    EXPECT_EQ(allocations, 0u);
}

// Latent visualiser: the monitor (telemetry, display-only map refits, continuation ring view) runs on
// the analysis worker; offline it runs inline in process(), so it must not allocate either. With and
// without a pair model, with the excursion and continuation on, and while the main thread reads.
TEST(RealtimeEngine, LatentMonitorAndViewMapMakeNoAllocations) {
    std::vector<xfade::latent::FeatureVector> rows;
    std::uint64_t s = 6;
    for (int i = 0; i < 300; ++i) {
        xfade::latent::FeatureVector r{};
        for (auto& v : r) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            v = static_cast<float>(static_cast<double>(s >> 11) / 9007199254740992.0);
        }
        rows.push_back(r);
    }
    const auto model = xfade::latent::PcaModel::fit(rows, 4);
    for (bool with_model : {false, true}) {
        auto engine = std::make_unique<xfade::engine::XfadeEngine>();
        engine->set_strategy(xfade::transition::Strategy::T03);
        engine->prepare(48000.0, xfade::engine::AnalysisMode::Offline, 5);
        if (with_model) {
            engine->load_latent(model, nullptr);
            engine->set_latent_enabled(true);
            engine->set_latent_excursion(0.8f);
        }
        engine->set_continuation(true);
        engine->enable_monitor();
        std::vector<float> a(128), b(128), l(128), r(128);
        std::size_t allocations = 0, reads = 0;
        for (int n = 0; n < 9000; ++n) { // 24 s: A ends at 16 s and is continued
            const bool a_playing = n < 6000;
            for (std::size_t i = 0; i < 128; ++i) {
                const float t = static_cast<float>(n * 128 + static_cast<int>(i));
                a[i] = a_playing ? 0.5f * std::sin(0.02f * t) * ((n * 128 + static_cast<int>(i)) % 24000 < 6000 ? 1.0f : 0.3f) : 0.0f;
                b[i] = 0.4f * std::sin(0.13f * t);
            }
            xfade::analysis::LatentTelemetry telemetry;
            {
                RtGuard guard;
                engine->set_fader_position(std::clamp(static_cast<float>(n - 4000) / 4500.0f, 0.0f, 1.0f));
                engine->process(a.data(), a.data(), b.data(), b.data(), l.data(), r.data(), 128);
                if (engine->read_telemetry(telemetry)) ++reads;
                allocations += guard.allocations() + guard.deallocations();
            }
        }
        EXPECT_GT(reads, 600u);
        if (!with_model) EXPECT_GT(engine->monitor()->view().fits(), 2u) << "the refits ran inside the guard";
        EXPECT_EQ(allocations, 0u) << (with_model ? "with model" : "view map");
    }
}

// Dub v2 (tape echo + controlled space), offline and live: a whole T03 transition with the Space <-> Time
// dial swept and slammed, a kill, the throw, the release and the tail all inside the guard.
TEST(RealtimeEngine, DubV2WithDialSweepsMakesNoAllocations) {
    for (auto mode : {xfade::engine::AnalysisMode::Offline, xfade::engine::AnalysisMode::Live}) {
        auto engine = std::make_unique<xfade::engine::XfadeEngine>();
        engine->set_strategy(xfade::transition::Strategy::T03);
        engine->set_dub_version(2);
        engine->prepare(48000.0, mode, 5);
        std::vector<float> a(128), b(128), l(128), r(128);
        std::size_t allocations = 0;
        bool bridge_heard = false;
        for (int n = 0; n < 7000; ++n) { // 18.7 s
            for (std::size_t i = 0; i < 128; ++i) {
                const float t = static_cast<float>(n * 128 + static_cast<int>(i));
                a[i] = 0.5f * std::sin(0.02f * t) * ((n % 188) < 20 ? 1.0f : 0.2f);
                b[i] = 0.4f * std::sin(0.11f * t);
            }
            RtGuard guard;
            engine->set_fader_position(std::clamp(static_cast<float>(n - 1000) / 3000.0f, 0.0f, 1.0f));
            engine->set_dub_space(n % 50 < 25 ? 0.5f + 0.5f * std::sin(0.05f * static_cast<float>(n)) : static_cast<float>(n % 2));
            if (n == 5000) engine->kill_bridge();
            engine->process(a.data(), a.data(), b.data(), b.data(), l.data(), r.data(), 128);
            allocations += guard.allocations() + guard.deallocations();
            bridge_heard = bridge_heard || engine->mixer().bridge_gain() > 0.05f;
        }
        EXPECT_EQ(allocations, 0u);
        if (mode == xfade::engine::AnalysisMode::Offline) {
            EXPECT_TRUE(bridge_heard);
            EXPECT_EQ(engine->active_dub_version(), 2);
        }
    }
}
