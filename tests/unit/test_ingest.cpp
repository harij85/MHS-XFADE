#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "xfade/ingest/drift_estimator.hpp"
#include "xfade/ingest/ingest_port.hpp"

using xfade::ingest::AudioBlock;
using xfade::ingest::DriftEstimator;
using xfade::ingest::IngestPort;
using xfade::ingest::Source;

namespace {

std::vector<float> ramp(std::size_t n, float offset) {
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) v[i] = offset + static_cast<float>(i) * 1e-4f;
    return v;
}

} // namespace

// Whatever block size the host uses (including odd final blocks), the worker gets back exactly the
// same samples, with contiguous positions.
TEST(IngestPort, SampleExactAtEveryHostBlockSize) {
    const std::size_t total = 10007; // prime: forces a short final block
    const auto left = ramp(total, 0.1f);
    const auto right = ramp(total, -0.2f);
    for (std::size_t host_block : {32u, 64u, 128u, 256u, 512u, 1024u, 1000u}) {
        auto port = std::make_unique<IngestPort>();
        std::vector<float> got_l, got_r;
        std::uint64_t expected_position = 0;
        for (std::size_t s = 0; s < total; s += host_block) {
            const std::size_t n = std::min(host_block, total - s);
            port->push(Source::A, left.data() + s, right.data() + s, n, s / 48000.0, false);
            AudioBlock block;
            while (port->pop(Source::A, block)) {
                ASSERT_EQ(block.position, expected_position) << "block " << host_block;
                expected_position += block.frames;
                got_l.insert(got_l.end(), block.left, block.left + block.frames);
                got_r.insert(got_r.end(), block.right, block.right + block.frames);
            }
        }
        ASSERT_EQ(got_l, left) << "host block " << host_block;
        ASSERT_EQ(got_r, right);
        EXPECT_EQ(port->health(Source::A).blocks_dropped, 0u);
    }
}

TEST(IngestPort, SourcesAreIndependent) {
    auto port = std::make_unique<IngestPort>();
    const std::vector<float> a(128, 0.5f), b(128, -0.25f);
    port->push(Source::A, a.data(), a.data(), 128, 0.0, false);
    port->push(Source::A, a.data(), a.data(), 128, 0.0, false);
    port->push(Source::B, b.data(), b.data(), 128, 0.0, false);
    AudioBlock block;
    ASSERT_TRUE(port->pop(Source::B, block));
    EXPECT_EQ(block.left[0], -0.25f);
    EXPECT_EQ(block.position, 0u);
    EXPECT_FALSE(port->pop(Source::B, block));
    EXPECT_EQ(port->health(Source::A).blocks_pushed, 2u);
    EXPECT_EQ(port->health(Source::B).blocks_pushed, 1u);
}

// A stalled worker: the producer never blocks, drops are counted, and positions show the gap.
TEST(IngestPort, OverflowDropsNewestAndCounts) {
    auto port = std::make_unique<IngestPort>();
    const std::vector<float> x(128, 0.1f);
    const std::size_t pushes = IngestPort::kQueueBlocks + 10;
    for (std::size_t i = 0; i < pushes; ++i) port->push(Source::A, x.data(), x.data(), 128, 0.0, false);
    const auto health = port->health(Source::A);
    EXPECT_EQ(health.blocks_pushed, IngestPort::kQueueBlocks);
    EXPECT_EQ(health.blocks_dropped, 10u);
    EXPECT_EQ(health.max_queue_fill, IngestPort::kQueueBlocks);
    AudioBlock block;
    std::uint64_t last = 0;
    while (port->pop(Source::A, block)) last = block.position;
    EXPECT_EQ(last, (IngestPort::kQueueBlocks - 1) * 128u); // the oldest data is what was kept
    // Positions keep counting through the drop, so the next block reveals the gap.
    port->push(Source::A, x.data(), x.data(), 128, 0.0, false);
    ASSERT_TRUE(port->pop(Source::A, block));
    EXPECT_EQ(block.position, pushes * 128u);
}

TEST(IngestPort, SilenceAndXrunFlags) {
    auto port = std::make_unique<IngestPort>();
    std::vector<float> silent(64, 0.0f), quiet(64, 1e-6f), loud(64, 0.01f);
    port->push(Source::A, silent.data(), silent.data(), 64, 0.0, true);
    port->push(Source::A, quiet.data(), quiet.data(), 64, 0.0, false);
    port->push(Source::A, loud.data(), loud.data(), 64, 0.0, false);
    AudioBlock block;
    port->pop(Source::A, block);
    EXPECT_FALSE(block.signal_present);
    EXPECT_TRUE(block.host_xrun);
    port->pop(Source::A, block);
    EXPECT_FALSE(block.signal_present);
    port->pop(Source::A, block);
    EXPECT_TRUE(block.signal_present);
    EXPECT_EQ(port->health(Source::A).host_xruns, 1u);
}

// Audio thread pushing while a worker pops: nothing lost or reordered when the worker keeps up.
TEST(IngestPort, ConcurrentProducerAndConsumer) {
    auto port = std::make_unique<IngestPort>();
    constexpr std::size_t kBlocks = 20000;
    std::vector<float> x(128);
    std::thread producer([&] {
        for (std::size_t i = 0; i < kBlocks; ++i) {
            for (std::size_t k = 0; k < 128; ++k) x[k] = static_cast<float>(i);
            port->push(Source::A, x.data(), x.data(), 128, 0.0, false);
            if (i % 64 == 0) std::this_thread::yield(); // a real callback is periodic, not a busy loop
        }
    });
    std::uint64_t received = 0, expected_position = 0;
    AudioBlock block;
    while (received + port->health(Source::A).blocks_dropped < kBlocks) {
        if (!port->pop(Source::A, block)) continue;
        ASSERT_GE(block.position, expected_position);
        expected_position = block.position + block.frames;
        ++received;
    }
    producer.join();
    EXPECT_EQ(received + port->health(Source::A).blocks_dropped, kBlocks);
}

TEST(DriftEstimator, SameClockIsZero) {
    DriftEstimator d;
    for (int i = 0; i <= 20; ++i) d.observe(i * 1.0, static_cast<std::uint64_t>(i) * 48000, static_cast<std::uint64_t>(i) * 48000);
    EXPECT_EQ(d.drift_ppm(), 0.0);
    EXPECT_FALSE(d.drifting());
}

TEST(DriftEstimator, DetectsFiftyPpmWithinTenSeconds) {
    DriftEstimator d;
    for (int i = 0; i <= 10; ++i) {
        const double t = i;
        d.observe(t, static_cast<std::uint64_t>(t * 48000.0), static_cast<std::uint64_t>(t * 48000.0 * (1.0 + 50e-6)));
    }
    EXPECT_NEAR(d.drift_ppm(), 50.0, 1.0);
    EXPECT_TRUE(d.drifting());
}
