// Sprint 3 Bridge material: capture rings, seamless loops, groove–timbre transfer, slice re-sequencer.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

#include "xfade/bridge/capture_ring.hpp"
#include "xfade/bridge/groove_timbre.hpp"
#include "xfade/bridge/slice_resequencer.hpp"

using namespace xfade::bridge;

namespace {

constexpr double kFs = 48000.0;

std::unique_ptr<CaptureRing> ring_with(const std::vector<float>& l, double seconds = 4.0) {
    auto ring = std::make_unique<CaptureRing>();
    ring->prepare(kFs, seconds);
    ring->write(l.data(), l.data(), l.size());
    return ring;
}

struct Noise {
    std::uint64_t s;
    float next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<float>(static_cast<double>(s >> 11) / 4503599627370496.0 - 1.0);
    }
};

double pearson(const std::vector<double>& x, const std::vector<double>& y) {
    double mx = 0, my = 0;
    for (std::size_t i = 0; i < x.size(); ++i) mx += x[i], my += y[i];
    mx /= x.size(), my /= y.size();
    double sxy = 0, sx = 0, sy = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        sxy += (x[i] - mx) * (y[i] - my);
        sx += (x[i] - mx) * (x[i] - mx);
        sy += (y[i] - my) * (y[i] - my);
    }
    return sxy / std::sqrt(sx * sy);
}

} // namespace

TEST(CaptureRing, HoldsTheLastSecondsSampleExactly) {
    std::vector<float> x(48000 * 6);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(i % 1000) * 1e-3f;
    auto ring = ring_with(x, 4.0); // keeps the last 4 s of 6
    EXPECT_EQ(ring->newest(), x.size());
    EXPECT_EQ(ring->oldest(), x.size() - 48000 * 4);
    float l, r;
    for (std::uint64_t pos : {x.size() - 1, x.size() - 48000 * 4, x.size() - 12345}) {
        ring->frame(pos, l, r);
        EXPECT_EQ(l, x[pos]);
    }
    ring->frame(1000, l, r); // overwritten long ago
    EXPECT_EQ(l, 0.0f);
    EXPECT_FALSE(ring->contains({1000, 10}));
}

TEST(CaptureRing, FrozenAudioIsNeverOverwritten) {
    std::vector<float> first(48000, 0.25f), later(48000 * 8, -0.5f);
    auto ring = ring_with(first, 4.0);
    ring->freeze();
    ring->write(later.data(), later.data(), later.size()); // 8 s more: would wrap twice
    EXPECT_EQ(ring->position(), first.size() + later.size());
    EXPECT_TRUE(ring->contains({0, 48000}));
    float l, r;
    ring->frame(24000, l, r);
    EXPECT_EQ(l, 0.25f);
    ring->unfreeze();
    EXPECT_FALSE(ring->contains({0, 48000})); // after unfreezing, only new audio counts
}

// The loop's wrap continues exactly as the recording continued into the loop start: no click,
// even for a length that is not a whole number of periods.
TEST(LoopPlayer, SeamIsClickFreeAtAnyLength) {
    std::vector<float> x(48000 * 3);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(0.8 * std::sin(2.0 * std::numbers::pi * 110.0 * i / kFs));
    auto ring = ring_with(x);
    double max_step_source = 0.0;
    for (std::size_t i = 1; i < x.size(); ++i) max_step_source = std::max(max_step_source, std::abs(double(x[i]) - x[i - 1]));
    for (std::uint64_t length : {12345ull, 20000ull, 48000ull}) {
        LoopPlayer loop;
        loop.set_fragment({48000, length}, 480);
        std::vector<float> l(length * 3, 0.0f), r(length * 3, 0.0f);
        loop.render(*ring, l.data(), r.data(), l.size(), 1.0f);
        double max_step = 0.0;
        for (std::size_t i = 1; i < l.size(); ++i) max_step = std::max(max_step, std::abs(double(l[i]) - l[i - 1]));
        // An equal-power blend of two differently phased copies can swell up to sqrt(2): a smooth bulge,
        // not a click. A click (an unblended wrap) is shown below to be far larger.
        EXPECT_LE(max_step, std::sqrt(2.0) * max_step_source) << "length " << length;

        LoopPlayer raw;
        raw.set_fragment({48000, length}, 0); // no seam: the wrap jumps
        std::vector<float> rl(length * 3, 0.0f), rr(length * 3, 0.0f);
        raw.render(*ring, rl.data(), rr.data(), rl.size(), 1.0f);
        double raw_step = 0.0;
        for (std::size_t i = 1; i < rl.size(); ++i) raw_step = std::max(raw_step, std::abs(double(rl[i]) - rl[i - 1]));
        if (length != 48000) EXPECT_GT(raw_step, 5.0 * max_step_source) << "control: a seamless wrap must matter";
    }
}

// G2: the output carries B's sound but A's rhythm (its envelope follows A's gating), and relaxes to
// B unshaped as morph -> 1.
TEST(GrooveTimbre, BTakesAsRhythmAndRelaxesWithMorph) {
    const std::size_t n = 48000 * 2;
    Noise na{1}, nb{2};
    std::vector<float> a(n), b(n), out_l(n), out_r(n);
    for (std::size_t i = 0; i < n; ++i) {
        const bool gate_on = (i / 12000) % 2 == 0; // A: 250 ms on / 250 ms off (8th notes at 120 BPM)
        a[i] = gate_on ? 0.5f * na.next() : 0.0f;
        b[i] = 0.3f * nb.next();                  // B: steady
    }
    const auto envelope_corr = [&](float morph) {
        GrooveTimbre g;
        g.prepare(kFs);
        g.process(a.data(), a.data(), b.data(), b.data(), out_l.data(), out_r.data(), n, morph);
        std::vector<double> env_out, gate;
        for (std::size_t blk = 12000; blk + 480 <= n; blk += 480) { // 10 ms windows after settling
            double e = 0.0;
            for (std::size_t i = blk; i < blk + 480; ++i) e += double(out_l[i]) * out_l[i];
            env_out.push_back(std::sqrt(e / 480.0));
            gate.push_back(((blk / 12000) % 2 == 0) ? 1.0 : 0.0);
        }
        return pearson(env_out, gate);
    };
    EXPECT_GT(envelope_corr(0.0f), 0.7);  // B is pulsing with A's groove
    EXPECT_LT(envelope_corr(1.0f), 0.2);  // fully morphed: B as itself, no imposed rhythm
}

TEST(SliceResequencer, MorphDecidesTheSourceAndChoicesAreDeterministic) {
    std::vector<float> x(48000 * 4, 0.1f);
    auto ra = ring_with(x), rb = ring_with(x);
    SliceResequencer s;
    s.prepare(kFs);
    // 8 beats ending at the newest held sample (4 s of audio; beats of 0.5 s and 0.4167 s).
    ASSERT_TRUE(s.set_pool(0, *ra, 48000 * 4, 24000.0));
    ASSERT_TRUE(s.set_pool(1, *rb, 48000 * 4, 20000.0));
    s.set_grid(48000 * 4, 24000.0, 42);
    int from_b_at_0 = 0, from_b_at_1 = 0, from_b_at_half = 0;
    for (int step = 0; step < 2000; ++step) {
        from_b_at_0 += s.choose(step, 0.0f, 0).source == 1;
        from_b_at_1 += s.choose(step, 1.0f, 0).source == 1;
        from_b_at_half += s.choose(step, 0.5f, 0).source == 1;
        EXPECT_EQ(s.choose(step, 0.5f, 0).beat, s.choose(step, 0.5f, 0).beat); // a pure function of the step
    }
    EXPECT_EQ(from_b_at_0, 0);
    EXPECT_EQ(from_b_at_1, 2000);
    EXPECT_NEAR(from_b_at_half, 1000, 100);
}

TEST(SliceResequencer, RenderIsBlockSizeInvariantAndClickFree) {
    // A holds +0.5, B holds -0.5: every step is a flat slice with 2 ms fades at its edges.
    std::vector<float> a(48000 * 4, 0.5f), b(48000 * 4, -0.5f);
    auto ra = ring_with(a), rb = ring_with(b);
    const auto render = [&](std::size_t block) {
        SliceResequencer s;
        s.prepare(kFs);
        EXPECT_TRUE(s.set_pool(0, *ra, 48000 * 4, 24000.0));
        EXPECT_TRUE(s.set_pool(1, *rb, 48000 * 4, 24000.0));
        s.set_grid(48000 * 4, 24000.0, 7);
        std::vector<float> l(48000 * 2, 0.0f), r(48000 * 2, 0.0f);
        for (std::size_t off = 0; off < l.size(); off += block)
            s.render(*ra, *rb, 48000 * 4 + off, l.data() + off, r.data() + off, std::min(block, l.size() - off), 0.5f, 1.0f, 0);
        return l;
    };
    const auto x = render(64), y = render(1000);
    EXPECT_EQ(x, y);
    double max_step = 0.0;
    for (std::size_t i = 1; i < x.size(); ++i) max_step = std::max(max_step, std::abs(double(x[i]) - x[i - 1]));
    EXPECT_LE(max_step, 0.5 / 96.0 + 1e-6); // the 2 ms fade is the steepest change
    EXPECT_GT(max_step, 0.0);
}

TEST(SliceResequencer, UnheldPoolIsRejected) {
    std::vector<float> x(48000, 0.1f);
    auto ring = ring_with(x);
    SliceResequencer s;
    s.prepare(kFs);
    EXPECT_FALSE(s.set_pool(0, *ring, 48000, 24000.0)); // 8 beats of 0.5 s don't fit in 1 s
    EXPECT_FALSE(s.ready());
}
