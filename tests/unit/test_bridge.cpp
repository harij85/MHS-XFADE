// Sprint 3 Bridge material: capture rings, seamless loops, groove–timbre transfer, slice re-sequencer.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <vector>

#include "xfade/bridge/capture_ring.hpp"
#include "xfade/bridge/groove_timbre.hpp"
#include "xfade/bridge/slice_resequencer.hpp"
#include "xfade/rhythm/euclid.hpp"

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

// --- Rhythmic bridge Phase 4: Euclidean pattern and grains ---------------------------------------

namespace {

constexpr std::uint64_t kOrigin = 48000 * 4;  // grid origin: the newest held sample
constexpr std::size_t kStep = 12000;          // half of a 24000-sample beat

// A re-sequencer over two flat rings (A = a_level, B = b_level), both 120 BPM, seed 7.
struct Rig {
    std::unique_ptr<CaptureRing> ra, rb;
    SliceResequencer s;
    Rig(float a_level = 0.5f, float b_level = 0.5f) {
        ra = ring_with(std::vector<float>(48000 * 4, a_level));
        rb = ring_with(std::vector<float>(48000 * 4, b_level));
        s.prepare(kFs);
        EXPECT_TRUE(s.set_pool(0, *ra, kOrigin, 24000.0));
        EXPECT_TRUE(s.set_pool(1, *rb, kOrigin, 24000.0));
        s.set_grid(kOrigin, 24000.0, 7);
    }
    // Renders `frames` from the origin in `block`-sized calls; `gen` (optional, full length) is deck A's
    // and B's generated stream; `between(offset)` runs before each block (controls changing live).
    template <typename Between>
    std::vector<float> render(std::size_t frames, std::size_t block, float morph, const std::vector<float>* gen,
                              Between between) {
        std::vector<float> l(frames, 0.0f), r(frames, 0.0f);
        for (std::size_t off = 0; off < frames; off += block) {
            between(off);
            GeneratedBlock g;
            if (gen)
                for (int d = 0; d < 2; ++d) g.left[d] = g.right[d] = gen->data() + off;
            s.render(*ra, *rb, kOrigin + off, l.data() + off, r.data() + off, std::min(block, frames - off), morph, 1.0f, 0, g);
        }
        return l;
    }
    std::vector<float> render(std::size_t frames, std::size_t block = 128, float morph = 0.5f,
                              const std::vector<float>* gen = nullptr) {
        return render(frames, block, morph, gen, [](std::size_t) {});
    }
};

double max_step(const std::vector<float>& x) {
    double m = 0.0;
    for (std::size_t i = 1; i < x.size(); ++i) m = std::max(m, std::abs(static_cast<double>(x[i]) - x[i - 1]));
    return m;
}

double step_energy(const std::vector<float>& x, std::size_t step) {
    double e = 0.0;
    for (std::size_t i = step * kStep; i < (step + 1) * kStep && i < x.size(); ++i) e += static_cast<double>(x[i]) * x[i];
    return e;
}

} // namespace

TEST(EuclideanGrains, NoPatternIsBitIdenticalWhateverTheGrainControls) {
    Rig plain, tweaked;
    tweaked.s.set_grain_shape({30.0f, 200.0f, 0.5f, 0.2f});
    tweaked.s.set_grain_neural(1.0f);
    tweaked.s.set_pattern(xfade::rhythm::bjorklund(3, 8));
    tweaked.s.clear_pattern();
    std::vector<float> gen(48000 * 3, -0.3f);
    EXPECT_EQ(plain.render(48000 * 3), tweaked.render(48000 * 3, 128, 0.5f, &gen));
    EXPECT_FALSE(tweaked.s.has_pattern());
    // An empty pattern is "no pattern".
    tweaked.s.set_pattern({});
    EXPECT_FALSE(tweaked.s.has_pattern());
}

TEST(EuclideanGrains, OnlySetStepsSoundAndTheCycleStartsAtTheGridOrigin) {
    for (int rotation : {0, 3}) {
        Rig rig;
        const auto pattern = xfade::rhythm::bjorklund(3, 8, rotation);
        rig.s.set_pattern(pattern);
        const auto x = rig.render(kStep * 24); // three cycles
        for (std::size_t step = 0; step < 24; ++step) {
            if (pattern.pulse_at(static_cast<long long>(step)))
                EXPECT_GT(step_energy(x, step), 1.0) << "step " << step << " rotation " << rotation;
            else
                EXPECT_EQ(step_energy(x, step), 0.0) << "step " << step << " rotation " << rotation;
        }
        // Onsets: every grain starts exactly on its step boundary (the first non-zero sample after silence).
        for (std::size_t i = 1; i < x.size(); ++i)
            if (x[i] != 0.0f && x[i - 1] == 0.0f) {
                EXPECT_EQ((i - 1) % kStep, 0u) << "onset at " << i;
                EXPECT_TRUE(pattern.pulse_at(static_cast<long long>(i / kStep)));
            }
    }
}

TEST(EuclideanGrains, DefaultsAreExactlyThePlainGrainsOnTheSetSteps) {
    Rig plain, patterned;
    const auto pattern = xfade::rhythm::bjorklund(5, 8);
    patterned.s.set_pattern(pattern);
    patterned.s.set_grain_shape({}); // explicit defaults
    auto expected = plain.render(kStep * 16);
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (!pattern.pulse_at(static_cast<long long>(i / kStep))) expected[i] = 0.0f;
    EXPECT_EQ(patterned.render(kStep * 16), expected);
    // Neural without generated material is the real audio, bit for bit.
    Rig neural;
    neural.s.set_pattern(pattern);
    neural.s.set_grain_neural(1.0f);
    EXPECT_EQ(neural.render(kStep * 16), expected);
}

TEST(EuclideanGrains, AdrShapeMatchesTheSettings) {
    // One grain per cycle (E(1,8)) on flat 0.5 material.
    const auto grain = [](const GrainShape& shape) {
        Rig rig;
        rig.s.set_pattern(xfade::rhythm::bjorklund(1, 8));
        rig.s.set_grain_shape(shape);
        auto x = rig.render(kStep);
        for (auto& v : x) v /= 0.5f; // the envelope
        return x;
    };
    const auto ms = [](double v) { return static_cast<std::size_t>(v * 48.0); };
    // Attack 20 ms: half way at 10 ms, full at 20 ms.
    auto e = grain({20.0f, 0.0f, 0.0f, 0.5f});
    EXPECT_NEAR(e[ms(10)], 0.5, 0.01);
    EXPECT_NEAR(e[ms(20)], 1.0, 0.01);
    EXPECT_NEAR(e[ms(100)], 1.0, 1e-6);
    // Decay 100 ms to a 0.25 body after a 5 ms attack: half way (0.625) at 55 ms, 0.25 from 105 ms.
    e = grain({5.0f, 100.0f, 0.0f, 0.25f});
    EXPECT_NEAR(e[ms(55)], 0.625, 0.01);
    EXPECT_NEAR(e[ms(150)], 0.25, 1e-6);
    // Release 0.5 of the 250 ms grain: full until 125 ms, half at 187.5 ms, ~0 at the end.
    e = grain({1.0f, 0.0f, 0.5f, 0.5f});
    EXPECT_NEAR(e[ms(120)], 1.0, 1e-6);
    EXPECT_NEAR(e[ms(187.5)], 0.5, 0.01);
    EXPECT_LT(e[kStep - 1], 0.01);
    // Out-of-range and NaN values are clamped / defaulted.
    Rig rig;
    rig.s.set_grain_shape({0.0f, 1e9f, 2.0f, std::numeric_limits<float>::quiet_NaN()});
    EXPECT_EQ(rig.s.grain_shape().attack_ms, GrainShape::kMinAttackMs);
    EXPECT_EQ(rig.s.grain_shape().decay_ms, GrainShape::kMaxDecayMs);
    EXPECT_EQ(rig.s.grain_shape().release, GrainShape::kMaxRelease);
    EXPECT_EQ(rig.s.grain_shape().body, GrainShape{}.body);
}

TEST(EuclideanGrains, NoClicksAtAnySettingOrWhileTheControlsMove) {
    // Every ramp is at least the 2 ms edge fade, so a full-scale (0.5) grain changes by at most
    // 0.5/96 per sample per ramp; decay and release may overlap, hence the factor 2.
    const double bound = 2.0 * 0.5 / 96.0 + 1e-6;
    for (float a : {1.0f, 2.0f, 10.0f, 50.0f})
        for (float d : {0.0f, 0.1f, 5.0f, 500.0f})
            for (float r : {0.0f, 0.001f, 0.3f, 0.9f})
                for (float body : {0.0f, 0.5f, 1.0f}) {
                    Rig rig;
                    rig.s.set_pattern(xfade::rhythm::bjorklund(5, 8));
                    rig.s.set_grain_shape({a, d, r, body});
                    ASSERT_LE(max_step(rig.render(kStep * 8)), bound) << a << " " << d << " " << r << " " << body;
                }
    // Controls swept every block (64 frames), including neural with generated material appearing.
    Rig rig;
    rig.s.set_pattern(xfade::rhythm::bjorklund(7, 8));
    std::vector<float> gen(kStep * 16, -0.3f);
    std::uint64_t n = 0;
    const auto x = rig.render(kStep * 16, 64, 0.5f, &gen, [&](std::size_t) {
        ++n;
        rig.s.set_grain_shape({1.0f + static_cast<float>(n % 50), static_cast<float>((n * 7) % 300), static_cast<float>(n % 10) / 11.0f,
                               static_cast<float>(n % 5) / 4.0f});
        rig.s.set_grain_neural(static_cast<float>(n % 3) / 2.0f);
    });
    // The neural crossfade slews 0.8 (0.5 -> -0.3) over 5 ms: 0.8/240 per sample on top of the envelope.
    EXPECT_LE(max_step(x), bound + 0.8 / 240.0 + 1e-6);
}

TEST(EuclideanGrains, NeuralCrossfadesTowardsTheGeneratedMaterial) {
    std::vector<float> gen(kStep * 8, -0.3f);
    const auto at = [&](float amount) {
        Rig rig;
        rig.s.set_pattern(xfade::rhythm::bjorklund(8, 8));
        rig.s.set_grain_neural(amount);
        return rig.render(kStep * 8, 128, 0.5f, &gen);
    };
    // Mid-grain (past the edge fade and the 5 ms slew) the sample is real + amount x (generated - real).
    const std::size_t mid = kStep * 3 + kStep / 2;
    EXPECT_NEAR(at(1.0f)[mid], -0.3f, 1e-6);
    EXPECT_NEAR(at(0.5f)[mid], 0.1f, 1e-6);
    // Amount 0 with generated material present is bit-identical to none at all.
    Rig none;
    none.s.set_pattern(xfade::rhythm::bjorklund(8, 8));
    EXPECT_EQ(at(0.0f), none.render(kStep * 8));
}

TEST(EuclideanGrains, BlockSizeInvariantWithPatternAdrAndNeural) {
    std::vector<float> gen(kStep * 16);
    Noise n{5};
    for (auto& v : gen) v = 0.3f * n.next();
    const auto render = [&](std::size_t block) {
        Rig rig(0.5f, -0.4f);
        rig.s.set_pattern(xfade::rhythm::bjorklund(5, 12, 2));
        rig.s.set_grain_shape({12.0f, 80.0f, 0.4f, 0.3f});
        rig.s.set_grain_neural(0.6f);
        return rig.render(kStep * 16, block, 0.5f, &gen);
    };
    const auto x = render(64);
    EXPECT_EQ(x, render(1000));
    EXPECT_EQ(x, render(kStep * 16));
}
