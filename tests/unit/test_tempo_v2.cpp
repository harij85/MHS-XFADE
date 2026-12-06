// TempoTrackerV2: metrical level, alternate reading, prior, stability and determinism on synthetic
// click patterns with known answers (through the real Listener, as the live path runs it).

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "xfade/features/listener.hpp"
#include "xfade/ingest/ingest_port.hpp"

using namespace xfade::features;
using xfade::ingest::AudioBlock;

namespace {

constexpr double kFs = 48000.0;

struct Stereo {
    std::vector<float> l, r;
};

// Adds a train of 1 ms decaying clicks (amplitude `amp`) every 60/bpm s from `first_s`.
void add_clicks(Stereo& s, double bpm, double first_s, float amp) {
    const double period = 60.0 / bpm * kFs;
    for (double t = first_s * kFs; t < static_cast<double>(s.l.size()); t += period) {
        const auto start = static_cast<std::size_t>(std::llround(t));
        for (std::size_t k = 0; k < 48 && start + k < s.l.size(); ++k)
            s.l[start + k] += static_cast<float>(amp * std::exp(-static_cast<double>(k) / 12.0) * ((k % 2) ? -1.0 : 1.0));
    }
    s.r = s.l;
}

Stereo silence(double seconds) {
    Stereo s;
    s.l.assign(static_cast<std::size_t>(seconds * kFs), 0.0f);
    s.r = s.l;
    return s;
}

struct Run {
    std::vector<TempoEstimate> estimates; // one per hop
    TempoReading last;
};

Run listen(const Stereo& s, TempoVersion version, double prior_bpm = 0.0) {
    auto listener = std::make_unique<Listener>();
    listener->prepare(kFs, 0, version);
    listener->set_tempo_prior_bpm(prior_bpm);
    Run run;
    AudioBlock block;
    for (std::size_t pos = 0; pos < s.l.size(); pos += 128) {
        const std::size_t n = std::min<std::size_t>(128, s.l.size() - pos);
        block.position = pos;
        block.frames = static_cast<std::uint32_t>(n);
        std::copy_n(s.l.data() + pos, n, block.left);
        std::copy_n(s.r.data() + pos, n, block.right);
        listener->feed(block, [&](const ListenerOutput& o) { run.estimates.push_back(o.tempo); });
    }
    run.last = listener->tempo_reading();
    return run;
}

// Distance in seconds from a beat position to the nearest point of a click grid.
double grid_error_s(std::uint64_t beat, double bpm, double first_s) {
    const double period = 60.0 / bpm * kFs;
    const double rel = std::fmod(static_cast<double>(beat) - first_s * kFs, period);
    return std::min(std::abs(rel), std::abs(period - std::abs(rel))) / kFs;
}

// Strong clicks at 120 BPM and equally strong clicks at 180 BPM: two real pulses in 3:2.
Stereo three_against_two(double seconds) {
    auto s = silence(seconds);
    add_clicks(s, 120.0, 0.25, 0.5f);
    add_clicks(s, 180.0, 0.25, 0.5f);
    return s;
}

} // namespace

TEST(TempoTrackerV2, MetricalRatio) {
    int n = 0, d = 0;
    TempoTrackerV2::metrical_ratio(113.3, 170.0, n, d);
    EXPECT_EQ(n * 10 + d, 32); // 170 = 3/2 x 113.3
    TempoTrackerV2::metrical_ratio(160.0, 80.0, n, d);
    EXPECT_EQ(n * 10 + d, 12);
    TempoTrackerV2::metrical_ratio(125.0, 166.7, n, d);
    EXPECT_EQ(n * 10 + d, 43);
    TempoTrackerV2::metrical_ratio(125.0, 105.0, n, d);
    EXPECT_EQ(n + d, 0);
    TempoTrackerV2::metrical_ratio(0.0, 97.0, n, d);
    EXPECT_EQ(n + d, 0);
}

// Same contract as v1's click test: tempo within +-1 BPM, last beat within 20 ms of a click.
TEST(TempoTrackerV2, ClickTrainsTempoAndPhase) {
    for (double bpm : {90.0, 120.0, 128.0, 174.0}) {
        auto s = silence(14.0);
        add_clicks(s, bpm, 0.25, 0.8f);
        const auto run = listen(s, TempoVersion::V2);
        const auto& t = run.estimates.back();
        ASSERT_TRUE(t.valid) << bpm;
        EXPECT_NEAR(t.bpm, bpm, 1.0) << bpm;
        EXPECT_GT(t.confidence, 0.5) << bpm;
        EXPECT_LT(grid_error_s(t.last_beat, bpm, 0.25), 0.020) << bpm;
    }
}

// Kick on the beat, quieter hats on the eighths: the beat, not 2/3 or 4/3 of it, and not double.
TEST(TempoTrackerV2, DupleSubdivisionPicksTheBeat) {
    for (double bpm : {124.0, 170.0}) {
        auto s = silence(16.0);
        add_clicks(s, bpm, 0.25, 0.8f);
        add_clicks(s, 2.0 * bpm, 0.25 + 30.0 / bpm, 0.3f); // offbeat eighths
        const auto run = listen(s, TempoVersion::V2);
        EXPECT_NEAR(run.estimates.back().bpm, bpm, 1.0) << bpm;
    }
}

// Two real pulses in 3:2: one is reported, and the other is the alternate, marked as 3/2 or 2/3.
TEST(TempoTrackerV2, ThreeAgainstTwoReportsTheAlternate) {
    const auto run = listen(three_against_two(16.0), TempoVersion::V2);
    const auto& r = run.last;
    ASSERT_TRUE(r.estimate.valid);
    const bool primary_120 = std::abs(r.acoustic_bpm - 120.0) < 1.5;
    const bool primary_180 = std::abs(r.acoustic_bpm - 180.0) < 1.5;
    ASSERT_TRUE(primary_120 || primary_180) << r.acoustic_bpm;
    EXPECT_NEAR(r.alt_bpm, primary_120 ? 180.0 : 120.0, 1.5);
    EXPECT_EQ(r.alt_num * 10 + r.alt_den, primary_120 ? 32 : 23);
    EXPECT_GT(r.alt_support, 0.3);
    EXPECT_FALSE(r.prior_applied);
}

// A prior (e.g. the scene tempo) picks the level among the pulses the music has, on its own grid.
TEST(TempoTrackerV2, PriorSelectsTheMetricalLevel) {
    for (double prior : {120.0, 180.0}) {
        const auto run = listen(three_against_two(16.0), TempoVersion::V2, prior);
        const auto& t = run.last.estimate;
        ASSERT_TRUE(t.valid) << prior;
        EXPECT_NEAR(t.bpm, prior, 1.0) << prior;
        EXPECT_LT(grid_error_s(t.last_beat, prior, 0.25), 0.020) << prior;
    }
}

// Regression (T03 fixture, HYBRID with the set's 160): the primary is a pulse unrelated to the prior
// (here 128 against 160, 5:4) while the alternate sits at the prior's level with about the primary's
// support. The prior must report the alternate's level, consistently (bpm, period and beat phase on
// that grid), not the unrelated primary.
TEST(TempoTrackerV2, PriorMatchingTheAlternatePicksItsLevel) {
    auto s = silence(16.0);
    add_clicks(s, 128.0, 0.25, 0.8f);
    add_clicks(s, 160.0, 0.25, 0.7f);
    const auto heard = listen(s, TempoVersion::V2);
    ASSERT_NEAR(heard.last.acoustic_bpm, 128.0, 1.0);
    ASSERT_NEAR(heard.last.alt_bpm, 160.0, 1.0);
    ASSERT_EQ(heard.last.alt_num, 0); // 5:4 is not a metrical relative
    ASSERT_GE(heard.last.alt_support, TempoTrackerV2::kPriorAlternateSupport);
    EXPECT_NEAR(heard.last.estimate.bpm, 128.0, 1.0); // no prior: the primary, as before
    EXPECT_FALSE(heard.last.prior_applied);
    for (double prior : {160.0, 80.0}) { // the alternate itself, and its metrical half
        const auto run = listen(s, TempoVersion::V2, prior);
        const auto& t = run.last.estimate;
        ASSERT_TRUE(t.valid) << prior;
        EXPECT_TRUE(run.last.prior_applied) << prior;
        EXPECT_NEAR(t.bpm, prior, 1.0) << prior;
        EXPECT_NEAR(t.period_samples, 60.0 * kFs / t.bpm, 1e-6) << prior; // one level: period and bpm agree
        EXPECT_LT(grid_error_s(t.last_beat, 160.0, 0.25), 0.020) << prior;  // phase on the 160 grid
        EXPECT_NEAR(run.last.acoustic_bpm, 128.0, 1.0) << prior;            // what was heard is still reported
    }
}

// The alternate may carry the prior only if it is well supported: a faint pulse is never promoted.
TEST(TempoTrackerV2, WeakAlternateDoesNotCarryThePrior) {
    auto s = silence(16.0);
    add_clicks(s, 128.0, 0.25, 0.8f);
    add_clicks(s, 160.0, 0.25, 0.08f);
    const auto run = listen(s, TempoVersion::V2, 160.0);
    if (std::abs(run.last.alt_bpm - 160.0) < 1.0) ASSERT_LT(run.last.alt_support, TempoTrackerV2::kPriorAlternateSupport);
    EXPECT_NEAR(run.last.estimate.bpm, 128.0, 1.0);
    EXPECT_FALSE(run.last.prior_applied);
}

// A prior the music does not support (no metrical relation) is ignored, never forced.
TEST(TempoTrackerV2, UnrelatedPriorIsIgnored) {
    auto s = silence(14.0);
    add_clicks(s, 128.0, 0.25, 0.8f);
    const auto run = listen(s, TempoVersion::V2, 110.0); // 110/128: no metrical relation
    EXPECT_NEAR(run.last.estimate.bpm, 128.0, 1.0);
    EXPECT_FALSE(run.last.prior_applied);
}

// Once locked on a steady pattern the reading does not wander between levels.
TEST(TempoTrackerV2, StableOnceLocked) {
    auto s = silence(24.0);
    add_clicks(s, 128.0, 0.25, 0.8f);
    add_clicks(s, 256.0, 0.25 + 30.0 / 128.0, 0.3f);
    const auto run = listen(s, TempoVersion::V2);
    const auto from = static_cast<std::size_t>(8.0 * kFs / kHopSize);
    for (std::size_t i = from; i < run.estimates.size(); ++i) {
        ASSERT_TRUE(run.estimates[i].valid) << i;
        ASSERT_NEAR(run.estimates[i].bpm, 128.0, 1.0) << i;
    }
}

// The prior follows Live's transport tempo, so it changes mid-stream: the reported level follows
// within a few updates, the heard hypotheses (and their hysteresis) are untouched, and 0 or a
// non-finite value means no prior.
TEST(TempoTrackerV2, PriorChangesMidStream) {
    const auto s = three_against_two(36.0);
    auto listener = std::make_unique<Listener>();
    listener->prepare(kFs, 0, TempoVersion::V2);
    const auto prior_at = [](double t) {
        if (t < 12.0) return 120.0;
        if (t < 24.0) return 180.0;
        if (t < 30.0) return 0.0;
        return std::nan("");
    };
    struct Sample {
        double t, prior, bpm, acoustic;
        std::uint64_t beat;
        bool applied;
    };
    std::vector<Sample> samples;
    AudioBlock block;
    for (std::size_t pos = 0; pos < s.l.size(); pos += 128) {
        const double t = static_cast<double>(pos) / kFs;
        listener->set_tempo_prior_bpm(prior_at(t));
        const std::size_t n = std::min<std::size_t>(128, s.l.size() - pos);
        block.position = pos;
        block.frames = static_cast<std::uint32_t>(n);
        std::copy_n(s.l.data() + pos, n, block.left);
        std::copy_n(s.r.data() + pos, n, block.right);
        listener->feed(block, [&](const ListenerOutput& o) {
            const auto& r = listener->tempo_reading();
            samples.push_back({t, prior_at(t), o.tempo.bpm, r.acoustic_bpm, o.tempo.last_beat, r.prior_applied});
        });
    }
    double acoustic_at_lock = 0.0;
    for (const auto& x : samples) {
        if (x.t < 8.0) continue;
        if (acoustic_at_lock == 0.0) acoustic_at_lock = x.acoustic;
        // Hypotheses do not move when the prior changes.
        ASSERT_NEAR(x.acoustic, acoustic_at_lock, 1.5) << x.t;
        // Allow 0.5 s (three updates) after each change for the next update to land.
        const double since_change = std::min({std::abs(x.t - 12.0), std::abs(x.t - 24.0), std::abs(x.t - 30.0)});
        if (since_change < 0.5) continue;
        if (x.prior > 0.0) {
            ASSERT_NEAR(x.bpm, x.prior, 1.0) << x.t;
            ASSERT_LT(grid_error_s(x.beat, x.prior, 0.25), 0.020) << x.t;
        } else {
            ASSERT_FALSE(x.applied) << x.t;          // 0 and NaN both mean "no prior"
            ASSERT_NEAR(x.bpm, x.acoustic, 1.0) << x.t;
        }
    }
    EXPECT_NE(acoustic_at_lock, 0.0);
}

TEST(TempoTrackerV2, NoiseHasLowConfidence) {
    auto s = silence(12.0);
    std::uint64_t seed = 7;
    for (auto& x : s.l) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        x = static_cast<float>(static_cast<double>(seed >> 11) / 4503599627370496.0 - 1.0) * 0.3f;
    }
    s.r = s.l;
    const auto run = listen(s, TempoVersion::V2);
    EXPECT_FALSE(run.estimates.back().valid);
    EXPECT_LT(run.estimates.back().confidence, TempoTrackerV2::kMinConfidence);
}

TEST(TempoTrackerV2, Deterministic) {
    const auto a = listen(three_against_two(12.0), TempoVersion::V2, 180.0);
    const auto b = listen(three_against_two(12.0), TempoVersion::V2, 180.0);
    ASSERT_EQ(a.estimates.size(), b.estimates.size());
    for (std::size_t i = 0; i < a.estimates.size(); ++i) {
        ASSERT_EQ(a.estimates[i].bpm, b.estimates[i].bpm) << i;
        ASSERT_EQ(a.estimates[i].last_beat, b.estimates[i].last_beat) << i;
        ASSERT_EQ(a.estimates[i].confidence, b.estimates[i].confidence) << i;
    }
}

// The default stays v1, and selecting V1 explicitly is the same thing.
TEST(TempoTrackerV2, ListenerDefaultIsV1) {
    auto s = silence(10.0);
    add_clicks(s, 128.0, 0.25, 0.8f);
    auto listener = std::make_unique<Listener>();
    listener->prepare(kFs, 0);
    EXPECT_EQ(listener->tempo_version(), TempoVersion::V1);
    std::vector<TempoEstimate> by_default;
    AudioBlock block;
    for (std::size_t pos = 0; pos < s.l.size(); pos += 128) {
        const std::size_t n = std::min<std::size_t>(128, s.l.size() - pos);
        block.position = pos;
        block.frames = static_cast<std::uint32_t>(n);
        std::copy_n(s.l.data() + pos, n, block.left);
        std::copy_n(s.r.data() + pos, n, block.right);
        listener->feed(block, [&](const ListenerOutput& o) { by_default.push_back(o.tempo); });
    }
    const auto explicit_v1 = listen(s, TempoVersion::V1);
    ASSERT_EQ(by_default.size(), explicit_v1.estimates.size());
    for (std::size_t i = 0; i < by_default.size(); ++i) {
        ASSERT_EQ(by_default[i].bpm, explicit_v1.estimates[i].bpm);
        ASSERT_EQ(by_default[i].last_beat, explicit_v1.estimates[i].last_beat);
    }
}
