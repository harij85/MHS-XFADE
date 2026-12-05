#include <gtest/gtest.h>

#include <cstdint>
#include <thread>

#include "xfade/rt/spsc_ring.hpp"

using xfade::rt::SpscRing;

TEST(SpscRing, FifoOrderAndEmpty) {
    SpscRing<int, 8> ring;
    int v = 0;
    EXPECT_FALSE(ring.try_pop(v));
    for (int i = 0; i < 5; ++i) EXPECT_TRUE(ring.try_push(i));
    EXPECT_EQ(ring.size(), 5u);
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(ring.try_pop(v));
        EXPECT_EQ(v, i);
    }
    EXPECT_FALSE(ring.try_pop(v));
}

TEST(SpscRing, FullRejectsWithoutOverwriting) {
    SpscRing<int, 4> ring;
    for (int i = 0; i < 4; ++i) EXPECT_TRUE(ring.try_push(i));
    EXPECT_FALSE(ring.try_push(99)); // caller must count the drop
    int v = 0;
    ASSERT_TRUE(ring.try_pop(v));
    EXPECT_EQ(v, 0);                 // oldest item intact
    EXPECT_TRUE(ring.try_push(4));   // one slot freed
}

TEST(SpscRing, WrapsAroundManyTimes) {
    SpscRing<std::uint32_t, 4> ring;
    std::uint32_t v = 0;
    for (std::uint32_t i = 0; i < 1000; ++i) {
        ASSERT_TRUE(ring.try_push(i));
        ASSERT_TRUE(ring.try_pop(v));
        ASSERT_EQ(v, i);
    }
}

// One producer and one consumer thread, a million items: none lost, duplicated or reordered.
TEST(SpscRing, TwoThreadStressKeepsEveryItemInOrder) {
    constexpr std::uint64_t kItems = 1'000'000;
    SpscRing<std::uint64_t, 1024> ring;
    std::thread producer([&] {
        for (std::uint64_t i = 0; i < kItems;)
            if (ring.try_push(i)) ++i;
    });
    std::uint64_t expected = 0;
    std::uint64_t v = 0;
    while (expected < kItems) {
        if (!ring.try_pop(v)) continue;
        ASSERT_EQ(v, expected);
        ++expected;
    }
    producer.join();
    EXPECT_EQ(ring.size(), 0u);
}
