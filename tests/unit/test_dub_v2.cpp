// Dub v2 (tape echo first, controlled space): fx::TapeEcho, fx::ControlledSpace, bridge::TapeDubBridge
// and v2 in the engine (strategy T03, set_dub_version(2), the Space <-> Time dial).

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

#include "xfade/bridge/tape_dub_bridge.hpp"
#include "xfade/engine/xfade_engine.hpp"
#include "xfade/fx/controlled_space.hpp"
#include "xfade/fx/tape_echo.hpp"

using xfade::bridge::TapeDubBridge;
using xfade::fx::ControlledSpace;
using xfade::fx::TapeEcho;

namespace {

constexpr double kFs = 48000.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

struct Noise {
    std::uint64_t s;
    double next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>(s >> 11) / 4503599627370496.0 - 1.0;
    }
};

double db(double power) { return 10.0 * std::log10(power + 1e-30); }

std::unique_ptr<TapeEcho> make_echo(double from = 24000.0, double to = 24000.0) {
    auto e = std::make_unique<TapeEcho>();
    e->prepare(kFs);
    e->set_tempo_path(from, to);
    return e;
}

// Energy below `lo_hz`, above `hi_hz` and in total of x[start, start + n) (naive DFT, Hann window).
struct Bands {
    double low = 0.0, high = 0.0, total = 0.0;
};
Bands band_energy(const std::vector<double>& x, std::size_t start, std::size_t n, double lo_hz, double hi_hz) {
    Bands b;
    for (std::size_t k = 1; k < n / 2; ++k) {
        std::complex<double> acc{};
        for (std::size_t i = 0; i < n; ++i) {
            const double w = 0.5 - 0.5 * std::cos(kTwoPi * static_cast<double>(i) / static_cast<double>(n));
            acc += w * x[start + i] * std::polar(1.0, -kTwoPi * static_cast<double>(k * i) / static_cast<double>(n));
        }
        const double e = std::norm(acc), f = static_cast<double>(k) * kFs / static_cast<double>(n);
        b.total += e;
        if (f < lo_hz) b.low += e;
        if (f > hi_hz) b.high += e;
    }
    return b;
}

} // namespace

// --- TapeEcho -------------------------------------------------------------------------------------

TEST(TapeEcho, FeedbackIsBoundedAndNothingBuildsUp) {
    auto e = make_echo();
    EXPECT_LE(e->feedback(), TapeEcho::kMaxFeedback);
    EXPECT_LE(TapeEcho::kMaxFeedback, 0.95); // inside Genesis's own bound
    Noise n{3};
    double early = 0.0, late = 0.0, peak = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(60 * kFs); ++i) { // 60 s of full-scale noise
        const double x = n.next();
        double l, r;
        e->process(x, -x, l, r);
        ASSERT_TRUE(std::isfinite(l) && std::isfinite(r));
        peak = std::max({peak, std::abs(l), std::abs(r)});
        if (i < 5 * kFs) early += l * l + r * r;
        if (i >= 55 * kFs) late += l * l + r * r;
    }
    EXPECT_LT(db(late), db(early) + 1.0) << "no build-up over a minute";
    EXPECT_LE(peak, 1.0);
}

// An impulse: each repeat has been through one more pass of the loop's high and low pass, so it has
// less energy above 3 kHz and below 150 Hz (relative to its total) than the repeat before: darker and
// thinner. Each repeat is also quieter (loop gain <= feedback).
TEST(TapeEcho, RepeatsGetDarkerAndThinnerEachPass) {
    auto e = make_echo(24000.0, 24000.0); // no glide: repeats every 0.75 x 24000 samples on the left
    const std::size_t period = 18000, total = 6 * period;
    std::vector<double> left(total);
    for (std::size_t i = 0; i < total; ++i) {
        double l, r;
        e->process(i == 0 ? 0.2 : 0.0, i == 0 ? 0.2 : 0.0, l, r);
        left[i] = l;
    }
    double prev_high = 2.0, prev_low = 2.0, prev_total = 1e30;
    for (int pass = 1; pass <= 4; ++pass) {
        const auto b = band_energy(left, static_cast<std::size_t>(pass) * period - 512, 2048, 150.0, 3000.0);
        const double high = b.high / b.total, low = b.low / b.total;
        EXPECT_LT(high, prev_high) << "pass " << pass << " is not darker";
        EXPECT_LT(low, prev_low) << "pass " << pass << " is not thinner";
        EXPECT_LT(b.total, prev_total) << "pass " << pass << " is not quieter";
        prev_high = high;
        prev_low = low;
        prev_total = b.total;
    }
}

// The saturator never adds level: even a wildly over-range input gives bounded repeats, and pushing the
// input 24 dB harder raises the repeats by much less (it rounds off). Bound: the soft curve's output is
// at most 1 / G (G = 10^(drive / 20)) and the loop's DC blocker has an impulse-response L1 norm of
// 1 + R < 2, so no repeat can exceed 2 / G whatever goes in.
TEST(TapeEcho, SaturationIsBounded) {
    const auto run = [](double level) {
        auto e = make_echo();
        Noise n{9};
        double peak = 0.0, power = 0.0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(10 * kFs); ++i) {
            const double x = level * n.next();
            double l, r;
            e->process(x, x, l, r);
            peak = std::max({peak, std::abs(l), std::abs(r)});
            power += l * l;
        }
        return std::pair{peak, db(power)};
    };
    const auto [peak_hot, power_hot] = run(8.0);   // +18 dB over full scale
    const auto [peak_nominal, power_nominal] = run(0.5);
    EXPECT_LE(peak_hot, 2.0 / std::pow(10.0, TapeEcho::kDriveDb / 20.0));
    EXPECT_LT(power_hot - power_nominal, 18.0) << "24 dB more in, at least 6 dB less out";
    EXPECT_GT(power_hot, power_nominal);
    EXPECT_LT(peak_nominal, peak_hot);
}

// The echo time glides (smoothstep) to the incoming beat: no step, and its rate of change is itself
// continuous. Wow and flutter add only small, smooth motion.
TEST(TapeEcho, GlideAndWowNeverStepTheDelay) {
    auto e = make_echo(24000.0, 28800.0); // a 20% tempo gap
    double prev[2] = {e->delay_samples(0), e->delay_samples(1)}, prev_rate[2] = {0.0, 0.0};
    double max_rate = 0.0, max_accel = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>((TapeEcho::kGlideSeconds + 1.0) * kFs); ++i) {
        double l, r;
        e->process(0.0, 0.0, l, r);
        for (int ch = 0; ch < 2; ++ch) {
            const double rate = e->delay_samples(ch) - prev[ch];
            if (i > 0) max_accel = std::max(max_accel, std::abs(rate - prev_rate[ch]));
            max_rate = std::max(max_rate, std::abs(rate));
            prev[ch] = e->delay_samples(ch);
            prev_rate[ch] = rate;
        }
    }
    EXPECT_NEAR(e->beat_samples(), 28800.0, 1e-6);
    // smoothstep peaks at 1.5x the mean rate; right channel moves 1 beat per beat; plus wow and flutter.
    const double bound = 1.5 * 4800.0 / (TapeEcho::kGlideSeconds * kFs) + TapeEcho::kWowPitch + TapeEcho::kFlutterPitch;
    EXPECT_LE(max_rate, bound * 1.001);
    EXPECT_LT(max_rate, 0.05);   // under 5% pitch at the steepest point of the glide
    EXPECT_LT(max_accel, 1e-5);  // the rate itself never jumps
}

// A sustained tone through the gliding echo: the output never steps (sample-to-sample change stays within
// what a smooth signal of that frequency and level can do).
TEST(TapeEcho, NoClicksDuringTheGlide) {
    auto e = make_echo(24000.0, 28800.0);
    const double f = 1000.0;
    double max_step = 0.0, peak = 0.0, prev = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(6 * kFs); ++i) {
        const double x = 0.3 * std::sin(kTwoPi * f * static_cast<double>(i) / kFs);
        double l, r;
        e->process(x, x, l, r);
        if (i > 0) max_step = std::max(max_step, std::abs(l - prev));
        peak = std::max(peak, std::abs(l));
        prev = l;
    }
    // A sine of peak P at f moves at most 2 pi f P / fs per sample; the glide shifts pitch by < 5%.
    EXPECT_LE(max_step, 1.05 * kTwoPi * f / kFs * peak * 1.1);
}

// --- ControlledSpace --------------------------------------------------------------------------------

// The space is turned down while the key is loud and blooms back in the gap.
TEST(ControlledSpace, DucksUnderTheKeyAndBloomsInTheGaps) {
    const auto run = [](double key_level, double& gap_db) {
        auto s = std::make_unique<ControlledSpace>();
        s->prepare(kFs);
        s->set_beat(24000.0);
        Noise n{5};
        double under = 0.0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(3 * kFs); ++i) {
            const double x = 0.3 * n.next();
            double l, r;
            s->process(x, x, key_level * n.next(), key_level * n.next(), l, r);
            if (i >= 2 * kFs) under += l * l + r * r;
        }
        // Gap: the key stops (the send keeps feeding the space a little longer).
        double gap = 0.0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(1.5 * kFs); ++i) {
            const double x = 0.3 * n.next();
            double l, r;
            s->process(x, x, 0.0, 0.0, l, r);
            if (i >= kFs) gap += l * l + r * r;
        }
        gap_db = db(gap * 2.0);
        EXPECT_NEAR(s->duck_gain(), 1.0f, 0.02f) << "the duck releases in the gap";
        return db(under);
    };
    double gap_loud = 0.0, gap_quiet = 0.0;
    const double loud = run(0.5, gap_loud), quiet = run(0.0, gap_quiet);
    EXPECT_LT(loud, quiet - 6.0) << "a loud key ducks the space";
    EXPECT_GT(gap_loud, loud + 6.0) << "the space blooms back in the gap";
    EXPECT_NEAR(gap_loud, gap_quiet, 1.0);
}

// The send filters keep lows and top out of the space: a 60 Hz tone barely reaches it, a 1 kHz tone does.
TEST(ControlledSpace, SendFiltersKeepTheLowsOut) {
    const auto run = [](double f) {
        auto s = std::make_unique<ControlledSpace>();
        s->prepare(kFs);
        double e = 0.0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(3 * kFs); ++i) {
            const double x = 0.3 * std::sin(kTwoPi * f * static_cast<double>(i) / kFs);
            double l, r;
            s->process(x, x, 0.0, 0.0, l, r);
            if (i >= kFs) e += l * l + r * r;
        }
        return db(e);
    };
    EXPECT_LT(run(60.0), run(1000.0) - 30.0);
}

// Held (frozen) while closed, then released: the space is gone (< -60 dBFS) within the release decay,
// far inside the engine's tail bound (kTailMaxS = 8 s).
TEST(ControlledSpace, HoldsThenClearsQuicklyAfterRelease) {
    auto s = std::make_unique<ControlledSpace>();
    s->prepare(kFs);
    s->set_beat(24000.0);
    Noise n{7};
    double l, r;
    for (std::size_t i = 0; i < static_cast<std::size_t>(2 * kFs); ++i) {
        const double x = 0.5 * n.next();
        s->process(x, x, 0.0, 0.0, l, r);
    }
    s->set_freeze(true);
    double held = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(4 * kFs); ++i) {
        s->process(0.0, 0.0, 0.0, 0.0, l, r);
        if (i >= 3 * kFs) held += l * l + r * r;
    }
    EXPECT_TRUE(s->held());
    EXPECT_GT(db(held / (2.0 * kFs)), -45.0) << "the frozen space hangs on";
    s->release();
    double peak_late = 0.0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(4 * kFs); ++i) {
        s->process(0.0, 0.0, 0.0, 0.0, l, r);
        if (i >= static_cast<std::size_t>(3 * kFs)) peak_late = std::max({peak_late, std::abs(l), std::abs(r)});
    }
    EXPECT_NEAR(s->t60(), ControlledSpace::kReleaseT60, 1e-9);
    EXPECT_LT(20.0 * std::log10(peak_late + 1e-30), -60.0) << "gone 3 s after release";
}

// --- TapeDubBridge ----------------------------------------------------------------------------------

namespace {

// RMS (dB) of the bridge over `seconds` of gated noise (4 beats on, 1 off: music with gaps).
double bridge_db(TapeDubBridge& d, double seconds, float level, std::uint64_t seed = 1) {
    Noise n{seed};
    std::vector<float> in(128), l(128), r(128);
    double e = 0.0;
    std::size_t count = 0;
    for (std::size_t done = 0; done < static_cast<std::size_t>(seconds * kFs); done += 128) {
        const bool gap = (done / 12000) % 5 == 4;
        for (auto& v : in) v = gap ? 0.0f : level * static_cast<float>(n.next());
        d.process(in.data(), in.data(), l.data(), r.data(), 128);
        for (std::size_t k = 0; k < 128; ++k) {
            EXPECT_TRUE(std::isfinite(l[k]) && std::isfinite(r[k]));
            e += double(l[k]) * l[k] + double(r[k]) * r[k];
        }
        count += 256;
    }
    return db(e / static_cast<double>(count));
}

std::unique_ptr<TapeDubBridge> make_v2(float space) {
    auto d = std::make_unique<TapeDubBridge>();
    d->prepare(kFs);
    d->set_space(space);
    d->reset(); // land the dial
    d->set_tempo_path(24000.0, 26750.0);
    return d;
}

} // namespace

// Both ends of the dial sound at about the same level (the level matcher then holds either to dry - 3 dB),
// and the dial really moves the balance between echo and space.
TEST(TapeDubBridge, DialIsEqualLoudnessAndMovesTheBalance) {
    double level[3];
    double share[3];
    const float dial[3] = {0.0f, 0.3f, 1.0f};
    for (int k = 0; k < 3; ++k) {
        auto d = make_v2(dial[k]);
        d->set_send(true);
        level[k] = bridge_db(*d, 8.0, 0.3f);
        const auto e = d->take_energy();
        share[k] = e.space / (e.echo + e.space);
    }
    EXPECT_NEAR(level[0], level[2], 3.0) << "Time end " << level[0] << " dB, Space end " << level[2] << " dB";
    EXPECT_LT(share[0], 0.01);
    EXPECT_GT(share[2], 0.99);
    EXPECT_GT(share[1], share[0]);
    EXPECT_LT(share[1], 0.5) << "the default leans tape";
}

// The dial swept, slammed end to end every block, and set to garbage: never a step in the output beyond
// what the gains' ramps allow.
TEST(TapeDubBridge, DialSweepsNeverClick) {
    auto d = make_v2(0.0f);
    d->set_send(true);
    std::vector<float> in(128), l(128), r(128);
    const double f = 800.0;
    double prev = 0.0, max_step = 0.0, peak = 0.0;
    for (std::size_t block = 0; block < 2000; ++block) {
        for (std::size_t k = 0; k < 128; ++k)
            in[k] = 0.3f * static_cast<float>(std::sin(kTwoPi * f * static_cast<double>(block * 128 + k) / kFs));
        if (block >= 400) d->set_space(block % 2 ? 1.0f : 0.0f); // worst case: end to end every 2.7 ms
        if (block == 900) d->set_space(std::nanf(""));
        if (block >= 1200) d->set_space(static_cast<float>(block % 97) / 96.0f);
        d->process(in.data(), in.data(), l.data(), r.data(), 128);
        for (std::size_t k = 0; k < 128; ++k) {
            ASSERT_TRUE(std::isfinite(l[k]));
            if (block > 0 || k > 0) max_step = std::max(max_step, std::abs(double(l[k]) - prev));
            peak = std::max(peak, std::abs(double(l[k])));
            prev = l[k];
        }
    }
    // Smooth signal content (a ~5%-shifted 800 Hz tone and its space) plus a gain moving at most 1 per
    // kDialRampMs on each of the two returns.
    const double ramp = 1.0 / (TapeDubBridge::kDialRampMs * 1e-3 * kFs);
    EXPECT_LE(max_step, 1.1 * kTwoPi * 1.05 * f / kFs * peak + 2.0 * ramp * peak);
}

// v2's network clears completely after the throw and release, much sooner than v1's (15 s).
TEST(TapeDubBridge, TailsClearAfterRelease) {
    auto d = make_v2(0.8f);
    d->set_send(true);
    const double fed = bridge_db(*d, 3.0, 0.5f);
    d->set_send(false); // the throw: the space holds
    EXPECT_TRUE(d->space_held());
    bridge_db(*d, 2.0, 0.0f);
    d->release_space();
    EXPECT_FALSE(d->space_held());
    bridge_db(*d, 5.0, 0.0f);
    EXPECT_GT(fed, -36.0);
    EXPECT_LT(bridge_db(*d, 1.0, 0.0f), -60.0);
}

// --- v2 in the engine -------------------------------------------------------------------------------

namespace {

std::vector<float> tone(std::size_t n, float f, float amp) {
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i) x[i] = amp * std::sin(f * static_cast<float>(i)) * ((i % 24000) < 6000 ? 1.0f : 0.3f);
    return x;
}

} // namespace

TEST(DubV2Strategy, DefaultIsV1AndVersionLatchesPerTransition) {
    auto e = std::make_unique<xfade::engine::XfadeEngine>();
    EXPECT_EQ(e->dub_version(), 1);
    e->set_dub_version(7);
    EXPECT_EQ(e->dub_version(), 1);
    e->set_dub_version(2);
    EXPECT_EQ(e->dub_version(), 2);
    EXPECT_FLOAT_EQ(e->dub_space(), TapeDubBridge::kDefaultSpace);
}

// A full v2 transition with the dial swept throughout: safe, the Bridge carries the dub network, the tail
// outlives the fader and then finishes; twice in a row (clean state between).
TEST(DubV2Strategy, TailOutlivesTheFaderThenFinishesAndRepeatsCleanly) {
    const auto a = tone(48000 * 60, 0.02f, 0.5f), b = tone(48000 * 60, 0.09f, 0.4f);
    auto e = std::make_unique<xfade::engine::XfadeEngine>();
    e->set_strategy(xfade::transition::Strategy::T03);
    e->set_dub_version(2);
    e->prepare(48000.0, xfade::engine::AnalysisMode::Offline, 3);
    std::vector<float> l(128), r(128);
    const float ceiling = std::pow(10.0f, -1.0f / 20.0f) * (1.0f + 1e-6f);
    bool heard_during = false, heard_after_rest = false;
    std::size_t off = 0, blocks = 0;
    const auto step = [&](float u) {
        e->set_fader_position(u);
        e->set_dub_space(0.5f + 0.5f * std::sin(static_cast<float>(blocks++) * 0.01f));
        e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
        for (float v : l) {
            ASSERT_TRUE(std::isfinite(v));
            ASSERT_LE(std::abs(v), ceiling);
        }
        off += 128;
    };
    for (int pass = 0; pass < 2; ++pass) {
        const float from = pass == 0 ? 0.0f : 1.0f, to = 1.0f - from;
        for (int i = 0; i < 2000; ++i) step(from);
        for (int i = 0; i <= 3000; ++i) step(from + (to - from) * static_cast<float>(i) / 3000.0f);
        heard_during = heard_during || e->diagnostics().generator == xfade::transition::Generator::Dub;
        EXPECT_EQ(e->active_dub_version(), 2);
        for (int i = 0; i < 100; ++i) step(to);
        heard_after_rest = heard_after_rest || e->mixer().bridge_gain() > 0.0f;
        for (int i = 0; i < 4000 && !e->mixer().bridge_silent(); ++i) step(to);
        ASSERT_TRUE(e->mixer().bridge_silent()) << "tail must finish within the bound, pass " << pass;
    }
    EXPECT_TRUE(heard_during);
    EXPECT_TRUE(heard_after_rest);
    EXPECT_EQ(e->diagnostics().state, xfade::transition::State::Idle);
}

// Kill and abort silence the v2 Bridge within milliseconds at every stage of the transition: while the
// send builds, at the throw (space held) and during the release.
TEST(DubV2Strategy, KillAndAbortWorkAtEveryStage) {
    const auto a = tone(48000 * 30, 0.02f, 0.5f), b = tone(48000 * 30, 0.09f, 0.4f);
    for (const bool use_abort : {false, true})
        for (const float stop_at : {0.2f, 0.55f, 0.95f}) {
            auto e = std::make_unique<xfade::engine::XfadeEngine>();
            e->set_strategy(xfade::transition::Strategy::T03);
            e->set_dub_version(2);
            e->set_dub_space(0.6f);
            e->prepare(48000.0, xfade::engine::AnalysisMode::Offline, 3);
            std::vector<float> l(128), r(128);
            std::size_t off = 0;
            float u = 0.0f;
            for (int i = 0; u < stop_at; ++i, off += 128) {
                u = i < 500 ? 0.0f : std::min(stop_at, static_cast<float>(i - 500) / 3000.0f);
                e->set_fader_position(u);
                e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
            }
            ASSERT_GT(e->mixer().bridge_gain(), 0.05f) << "stage " << stop_at;
            if (use_abort) e->abort();
            else e->kill_bridge();
            e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128); // 2.7 ms
            off += 128;
            EXPECT_EQ(e->mixer().bridge_gain(), 0.0f) << (use_abort ? "abort" : "kill") << " at " << stop_at;
            for (int i = 0; i < 400; ++i, off += 128) {
                e->set_fader_position(std::min(1.0f, u + 0.001f * static_cast<float>(i)));
                e->process(&a[off], &a[off], &b[off], &b[off], l.data(), r.data(), 128);
                ASSERT_EQ(e->mixer().bridge_gain(), 0.0f);
            }
        }
}
