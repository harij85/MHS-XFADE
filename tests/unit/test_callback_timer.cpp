#include <gtest/gtest.h>

#include <memory>

#include "xfade/diagnostics/callback_timer.hpp"

using xfade::diagnostics::CallbackTimer;

namespace {

std::unique_ptr<CallbackTimer> make_timer() {
    auto timer = std::make_unique<CallbackTimer>(); // ~80 KB: keep it off the test's stack
    timer->prepare(48000.0, 128);                   // deadline 2.667 ms
    return timer;
}

} // namespace

TEST(CallbackTimer, DeadlineFromBlockAndRate) {
    auto t = make_timer();
    EXPECT_EQ(t->deadline_ns(), 2'666'666u);
    t->prepare(44100.0, 256);
    EXPECT_EQ(t->deadline_ns(), 5'804'988u);
}

TEST(CallbackTimer, PercentilesMaxAndMisses) {
    auto t = make_timer();
    for (int i = 0; i < 98; ++i) t->record_ns(100'000); // 0.1 ms
    t->record_ns(500'000);                             // 0.5 ms
    t->record_ns(3'000'000);                           // 3 ms: over the deadline
    EXPECT_EQ(t->count(), 100u);
    EXPECT_EQ(t->percentile_ns(0.50), 101'000u);       // upper edge of the 100 µs bin
    EXPECT_EQ(t->percentile_ns(0.99), 501'000u);
    EXPECT_EQ(t->percentile_ns(1.00), 3'001'000u);
    EXPECT_EQ(t->max_ns(), 3'000'000u);
    EXPECT_EQ(t->deadline_misses(), 1u);
}

TEST(CallbackTimer, OverflowBeyondTenMilliseconds) {
    auto t = make_timer();
    t->record_ns(50'000'000); // 50 ms stall
    EXPECT_EQ(t->overflow_count(), 1u);
    EXPECT_EQ(t->percentile_ns(0.99), 50'000'000u); // reported as the max, never hidden
    EXPECT_EQ(t->deadline_misses(), 1u);
}

TEST(CallbackTimer, MeasuresRealElapsedTime) {
    auto t = make_timer();
    {
        xfade::diagnostics::ScopedCallbackTiming scope(*t);
        volatile double x = 0.0;
        for (int i = 0; i < 100000; ++i) x = x + 1.0;
    }
    EXPECT_EQ(t->count(), 1u);
    EXPECT_GT(t->max_ns(), 0u);
}

TEST(CallbackTimer, EmptyTimerReportsZero) {
    auto t = make_timer();
    EXPECT_EQ(t->percentile_ns(0.99), 0u);
}
