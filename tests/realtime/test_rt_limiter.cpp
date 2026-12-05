#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "rt_guard.hpp"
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
