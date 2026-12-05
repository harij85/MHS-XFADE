#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include <cstdint>
#include <memory>

#include "rt_guard.hpp"
#include "xfade/diagnostics/callback_timer.hpp"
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
