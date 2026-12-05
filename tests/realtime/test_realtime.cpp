#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include <algorithm>
#include <cstdint>
#include <memory>

#include "rt_guard.hpp"
#include "xfade/diagnostics/callback_timer.hpp"
#include "xfade/analysis/policy.hpp"
#include "xfade/features/listener.hpp"
#include "xfade/mixer/mixer_core.hpp"
#include "xfade/rt/spsc_ring.hpp"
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
