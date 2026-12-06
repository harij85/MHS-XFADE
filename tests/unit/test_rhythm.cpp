// xfade::rhythm (rhythmic bridge experiment, Phase 1): Bjorklund patterns and tempo relationships.
// Bjorklund vectors are Rhythmic Bridge's own (engine/rhythm/src/bjorklund.rs, patterns.rs), so E(k, n)
// here is step-for-step the Strudel / Tidal pattern. Relationship expectations are the experiment
// plan's §4 table, in both directions.

#include <gtest/gtest.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <string>
#include <tuple>
#include <utility>

#include "xfade/rhythm/euclid.hpp"
#include "xfade/rhythm/relationship.hpp"

using namespace xfade::rhythm;

namespace {

constexpr double kRate = 48000.0;

double period(double bpm, double rate = kRate) { return 60.0 * rate / bpm; }

std::string ascii(const EuclidPattern& p) {
    std::string s;
    for (int i = 0; i < p.n; ++i) s += p.pulse_at(i) ? 'x' : '.';
    return s;
}

std::string e(int k, int n, int rotation = 0) { return ascii(bjorklund(k, n, rotation)); }

int popcount(std::uint64_t bits) {
    int c = 0;
    for (; bits; bits &= bits - 1) ++c;
    return c;
}

// One row of the plan's table, checked from the outgoing deck's side.
struct Row {
    double bpm_out, bpm_in;
    int p, q;
    double cycle_s, drift_s, drift_tol_s;
    int k, n, d;
    double step_ms, average_hz;
};

void check_row(const Row& r) {
    SCOPED_TRACE(std::to_string(r.bpm_out) + " -> " + std::to_string(r.bpm_in));
    const double To = period(r.bpm_out), Ti = period(r.bpm_in);
    const Relationship rel = find_relationship(To, Ti, kRate);
    ASSERT_TRUE(rel.valid);
    EXPECT_EQ(rel.p, r.p);
    EXPECT_EQ(rel.q, r.q);
    EXPECT_NEAR(rel.cycle, r.cycle_s, 0.0005);
    EXPECT_NEAR(rel.drift, r.drift_s, r.drift_tol_s);
    EXPECT_LE(rel.drift, 0.005);

    const EuclidPattern pat = bridge_pattern(rel);
    EXPECT_EQ(pat.k, r.k);
    EXPECT_EQ(pat.n, r.n);
    EXPECT_EQ(popcount(pat.bits), r.k);
    EXPECT_EQ(bridge_divider(rel), r.d);
    EXPECT_EQ(ascii(pat), e(r.k, r.n));  // rotation 0

    const double step_s = To / 2.0 / kRate;  // the slice re-sequencer's half-beat slice
    EXPECT_NEAR(step_s * 1000.0, r.step_ms, 0.5);
    EXPECT_NEAR(pat.n * step_s, rel.cycle, 1e-9);  // N = n0: the pattern spans exactly one cycle
    EXPECT_NEAR(pat.k / rel.cycle, r.average_hz, 0.005);
}

} // namespace

// --- Bjorklund -------------------------------------------------------------------------------------

TEST(Euclid, CanonicalPatternsMatchRhythmicBridgeAndStrudel) {
    EXPECT_EQ(e(3, 8), "x..x..x.");
    EXPECT_EQ(e(5, 8), "x.xx.xx.");
    EXPECT_EQ(e(7, 12), "x.xx.x.xx.x.");
    EXPECT_EQ(e(5, 16), "x..x..x..x..x...");
    EXPECT_EQ(e(7, 16), "x..x.x.x..x.x.x.");
    EXPECT_EQ(e(12, 16), "x.xxx.xxx.xxx.xx");
    EXPECT_EQ(e(8, 16), "x.x.x.x.x.x.x.x.");
    EXPECT_EQ(e(10, 16), "x.xx.x.xx.xx.x.x");
    EXPECT_EQ(e(2, 5), "x.x..");
    EXPECT_EQ(e(4, 9), "x.x.x.x..");
}

TEST(Euclid, EdgeCases) {
    EXPECT_EQ(e(0, 4), "....");
    EXPECT_EQ(e(4, 4), "xxxx");
    EXPECT_EQ(e(1, 1), "x");
    EXPECT_EQ(e(1, 4), "x...");
    const EuclidPattern full = bjorklund(kMaxSteps, kMaxSteps);
    EXPECT_EQ(full.n, 64);
    EXPECT_EQ(full.bits, ~std::uint64_t{0});
    const EuclidPattern none = bjorklund(0, 4);
    EXPECT_FALSE(none.empty());
    EXPECT_EQ(none.bits, 0u);
}

TEST(Euclid, InvalidInputGivesEmptyPattern) {
    const std::initializer_list<std::pair<int, int>> cases = {{5, 4}, {0, 0}, {1, kMaxSteps + 1}, {-1, 8}, {3, -8}, {INT_MIN, INT_MAX}};
    for (const auto& [k, n] : cases) {
        const EuclidPattern p = bjorklund(k, n);
        EXPECT_TRUE(p.empty()) << "E(" << k << "," << n << ")";
        EXPECT_EQ(p.bits, 0u);
        EXPECT_EQ(p.k, 0);
        EXPECT_FALSE(p.pulse_at(0));
    }
}

TEST(Euclid, PulseCountIsExactAndStartsWithAPulse) {
    for (int n = 1; n <= kMaxSteps; ++n)
        for (int k = 0; k <= n; ++k) {
            const EuclidPattern p = bjorklund(k, n);
            ASSERT_EQ(p.n, n);
            ASSERT_EQ(p.k, k);
            ASSERT_EQ(popcount(p.bits), k) << "E(" << k << "," << n << ")";
            if (n < 64) ASSERT_EQ(p.bits >> n, 0u) << "bits beyond n";
            if (k > 0) ASSERT_TRUE(p.pulse_at(0)) << "E(" << k << "," << n << ")";
        }
}

TEST(Euclid, PulsesAreMaximallyEven) {
    // Gaps between consecutive pulses (wrapping round the cycle) differ by at most one step.
    for (int n = 2; n <= 48; ++n)
        for (int k = 1; k <= n; ++k) {
            const EuclidPattern p = bjorklund(k, n);
            int first = -1, last = -1, lo = INT_MAX, hi = 0;
            for (int i = 0; i < n; ++i) {
                if (!p.pulse_at(i)) continue;
                if (last >= 0) {
                    lo = std::min(lo, i - last);
                    hi = std::max(hi, i - last);
                } else {
                    first = i;
                }
                last = i;
            }
            const int wrap = first + n - last;
            lo = std::min(lo, wrap);
            hi = std::max(hi, wrap);
            ASSERT_LE(hi - lo, 1) << "E(" << k << "," << n << ")";
        }
}

TEST(Euclid, RotationMovesRight) {
    EXPECT_EQ(e(3, 8, 0), "x..x..x.");
    EXPECT_EQ(e(3, 8, 1), ".x..x..x");
    EXPECT_EQ(e(3, 8, 2), "x.x..x..");
    EXPECT_EQ(e(3, 8, -1), "..x..x.x");
    EXPECT_EQ(e(3, 8, 8), "x..x..x.");
    EXPECT_EQ(e(3, 8, 9), e(3, 8, 1));
    const EuclidPattern extreme = bjorklund(3, 8, INT_MIN);
    EXPECT_EQ(extreme.n, 8);
    EXPECT_EQ(popcount(extreme.bits), 3);
    // Rotation keeps the pulse count at the full 64-step width too.
    for (int r = -70; r <= 70; ++r) ASSERT_EQ(popcount(bjorklund(17, 64, r).bits), 17) << r;
}

TEST(Euclid, PulseAtRepeatsEveryCycle) {
    const EuclidPattern p = bjorklund(3, 8);
    for (int s = 0; s < 8; ++s) {
        EXPECT_EQ(p.pulse_at(s), p.pulse_at(s + 8));
        EXPECT_EQ(p.pulse_at(s), p.pulse_at(s - 8));
        EXPECT_EQ(p.pulse_at(s), p.pulse_at(s + 8LL * 1000000007LL));
    }
}

// --- Relationship: the plan's §4 table, both directions -------------------------------------------

TEST(Relationship, Table120To170) {
    check_row({120.0, 170.0, 12, 17, 6.000, 0.0, 1e-9, 17, 24, 2, 250.0, 170.0 / 60.0});  // B's beat
}

TEST(Relationship, Table170To120) {
    check_row({170.0, 120.0, 17, 12, 6.000, 0.0, 1e-9, 24, 34, 1, 176.47, 4.0});  // A's eighths
}

TEST(Relationship, TableT03Fixture129_3To107_7) {
    check_row({129.3, 107.7, 6, 5, 2.784, 0.0013, 0.00005, 10, 12, 1, 232.0, 107.7 * 2.0 / 60.0});  // B's eighths
}

TEST(Relationship, TableT03FixtureReversed107_7To129_3) {
    // Not a row of the plan's table: derived with the same rules (n0 = 10, q·s_i = 12 > 10, so d = 2).
    check_row({107.7, 129.3, 5, 6, 2.786, 0.0013, 0.00005, 6, 10, 2, 278.6, 129.3 / 60.0});  // B's beat
}

TEST(Relationship, DirectionSwapsPAndQ) {
    const std::initializer_list<std::pair<double, double>> pairs = {{120.0, 170.0}, {129.3, 107.7}, {90.0, 135.0}, {100.0, 150.0}};
    for (const auto& [a, b] : pairs) {
        const Relationship ab = find_relationship(period(a), period(b), kRate);
        const Relationship ba = find_relationship(period(b), period(a), kRate);
        ASSERT_TRUE(ab.valid && ba.valid) << a << " / " << b;
        EXPECT_EQ(ab.p, ba.q);
        EXPECT_EQ(ab.q, ba.p);
        EXPECT_NEAR(ab.cycle, ba.cycle, 0.005);
        EXPECT_NEAR(ab.drift, ba.drift, 1e-12);
    }
}

TEST(Relationship, IndependentOfSampleRate) {
    for (double rate : {44100.0, 48000.0, 96000.0}) {
        const Relationship rel = find_relationship(period(120.0, rate), period(170.0, rate), rate);
        ASSERT_TRUE(rel.valid);
        EXPECT_EQ(rel.p, 12);
        EXPECT_EQ(rel.q, 17);
        EXPECT_NEAR(rel.cycle, 6.0, 1e-9);
    }
}

TEST(Relationship, NearEqualTempos) {
    // 128 / 130: the beats drift 7.2 ms apart every beat, so no p <= 24 stays within 5 ms → invalid
    // (Auto never picks T04 for a 1.6 % gap anyway; T01 beat-matches it).
    EXPECT_FALSE(find_relationship(period(128.0), period(130.0), kRate).valid);
    // 128 / 128.5: 1.8 ms per beat → 1:1, a 2-step pattern with every step sounding.
    const Relationship close = find_relationship(period(128.0), period(128.5), kRate);
    ASSERT_TRUE(close.valid);
    EXPECT_EQ(close.p, 1);
    EXPECT_EQ(close.q, 1);
    EXPECT_EQ(ascii(bridge_pattern(close)), "xx");
    // Identical tempos: 1:1, no drift.
    const Relationship same = find_relationship(period(124.0), period(124.0), kRate);
    ASSERT_TRUE(same.valid);
    EXPECT_EQ(same.p, 1);
    EXPECT_EQ(same.drift, 0.0);
}

// The allowance is max(5 ms, 0.1 % of the cycle): long cycles tolerate the tracker's accumulated
// period error, short ones keep the 5 ms floor.
TEST(Relationship, DriftAllowanceGrowsWithTheCycle) {
    // A 6 s cycle (12 beats at 120) against 17 incoming beats that overshoot by 5.5 ms in total:
    // inside 0.1 % (6 ms), outside a flat 5 ms.
    const double To = period(120.0), Ti = (12.0 * To + 0.0055 * kRate) / 17.0;
    const Relationship rel = find_relationship(To, Ti, kRate);
    ASSERT_TRUE(rel.valid);
    EXPECT_EQ(rel.p, 12);
    EXPECT_EQ(rel.q, 17);
    EXPECT_NEAR(rel.drift, 0.0055, 1e-9);
    RelationshipLimits flat;
    flat.max_drift_fraction = 0.0;
    EXPECT_FALSE(find_relationship(To, Ti, kRate, flat).valid);
    // 6.5 ms over the same cycle is beyond 0.1 % too.
    EXPECT_FALSE(find_relationship(To, (12.0 * To + 0.0065 * kRate) / 17.0, kRate).valid);
    // Short cycles keep the 5 ms floor: 2:3 at 90 / 135 (1.33 s) with 4.9 ms drift is found.
    const double T90 = period(90.0);
    EXPECT_TRUE(find_relationship(T90, (2.0 * T90 + 0.0049 * kRate) / 3.0, kRate).valid);
    // A broken fraction is a broken limit set.
    RelationshipLimits broken;
    broken.max_drift_fraction = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(find_relationship(period(120.0), period(170.0), kRate, broken).valid);
    broken.max_drift_fraction = -0.001;
    EXPECT_FALSE(find_relationship(period(120.0), period(170.0), kRate, broken).valid);
}

TEST(Relationship, UnrelatedTemposAreInvalid) {
    // 100 / 151.3: the best candidate, 2:3, drifts 10.3 ms per 1.2 s cycle.
    EXPECT_FALSE(find_relationship(period(100.0), period(151.3), kRate).valid);
    EXPECT_FALSE(find_relationship(period(151.3), period(100.0), kRate).valid);
    EXPECT_TRUE(bridge_pattern(find_relationship(period(100.0), period(151.3), kRate)).empty());
}

TEST(Relationship, EveryTrackerTempoPairIsBoundedOrInvalid) {
    // The tempo tracker's 70–180 BPM range: every result obeys the limits, every pattern fits in 64.
    int valid = 0, patterns = 0;
    for (double a = 70.0; a <= 180.0; a += 0.7)
        for (double b = 70.0; b <= 180.0; b += 0.9) {
            const Relationship rel = find_relationship(period(a), period(b), kRate);
            if (!rel.valid) continue;
            ++valid;
            ASSERT_GE(rel.p, 1);
            ASSERT_LE(rel.p, 24);
            ASSERT_GE(rel.q, 1);
            ASSERT_LE(rel.q, 24);
            ASSERT_LE(rel.cycle, 8.0 + 1e-9);
            ASSERT_LE(rel.drift, std::max(0.005, kDefaultDriftFraction * rel.cycle) + 1e-9);
            const EuclidPattern pat = bridge_pattern(rel);
            if (pat.empty()) continue;
            ++patterns;
            ASSERT_LE(pat.n, kMaxSteps);
            ASSERT_LE(pat.k, pat.n);
            ASSERT_EQ(pat.n, rel.p * 2);  // on the outgoing eighth grid
        }
    EXPECT_GT(valid, 0);
    EXPECT_GT(patterns, 0);
}

TEST(Relationship, InvalidInputIsInvalidNeverACrash) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double good = period(120.0);
    const std::initializer_list<std::tuple<double, double, double>> cases = {
        {0.0, good, kRate}, {good, 0.0, kRate},    {-good, good, kRate},   {good, -good, kRate},  {nan, good, kRate},
        {good, nan, kRate}, {inf, good, kRate},    {good, inf, kRate},     {good, good, 0.0},     {good, good, nan},
        {good, 1e-300, kRate}, {1e-300, good, kRate}, {1e300, good, kRate}};
    for (const auto& [To, Ti, rate] : cases) {
        const Relationship rel = find_relationship(To, Ti, rate);
        EXPECT_FALSE(rel.valid) << To << " " << Ti << " " << rate;
        EXPECT_TRUE(bridge_pattern(rel).empty());
        EXPECT_EQ(bridge_divider(rel), 0);
    }
    RelationshipLimits broken;
    broken.max_p = 0;
    EXPECT_FALSE(find_relationship(good, good, kRate, broken).valid);
}

TEST(BridgePattern, RejectsWhatTheRulesCannotPlace) {
    // Incoming five times denser than outgoing: k = 10, 5 or 2.5 against n0 = 2 → no divider fits.
    EXPECT_TRUE(bridge_pattern({true, 1, 5, 0.5, 0.0}).empty());
    EXPECT_EQ(bridge_divider({true, 1, 5, 0.5, 0.0}), 0);
    // d = 4 when q is even and q / 2 <= n0: 1:4 → k = 2 on n0 = 2.
    EXPECT_EQ(bridge_divider({true, 1, 4, 0.5, 0.0}), 4);
    // An invalid or corrupt relationship never yields a pattern.
    EXPECT_TRUE(bridge_pattern({false, 12, 17, 6.0, 0.0}).empty());
    EXPECT_TRUE(bridge_pattern({true, 0, 17, 6.0, 0.0}).empty());
    EXPECT_TRUE(bridge_pattern({true, 12, -1, 6.0, 0.0}).empty());
    EXPECT_TRUE(bridge_pattern({true, INT_MAX, INT_MAX, 6.0, 0.0}).empty());
}

TEST(BridgePattern, GridOffsetChangesStepsNotPulses) {
    const Relationship rel = find_relationship(period(120.0), period(170.0), kRate);
    RelationshipLimits limits;
    limits.grid_offset = 5;
    const EuclidPattern wider = bridge_pattern(rel, limits);
    EXPECT_EQ(wider.k, 17);
    EXPECT_EQ(wider.n, 29);
    limits.grid_offset = -8;  // N = 16 < k = 17
    EXPECT_TRUE(bridge_pattern(rel, limits).empty());
    limits.grid_offset = 41;  // N = 65 > 64
    EXPECT_TRUE(bridge_pattern(rel, limits).empty());
}

// --- Coincidence point -------------------------------------------------------------------------------

TEST(Coincidence, FindsTheSharedCycleBoundary) {
    // 120 / 170 with both grids on a beat at 0: they next meet 6 s (12 / 17 beats) later. No pair of
    // beats in between comes within 29 ms, so the 10 ms tolerance can't fire early.
    const double To = period(120.0), Ti = period(170.0), tol = 0.010 * kRate, horizon = 2.0 * 6.0 * kRate;
    Coincidence c = next_coincidence(0.0, To, 0.0, Ti, 1000.0, tol, horizon);
    EXPECT_TRUE(c.found);
    EXPECT_NEAR(c.position, 6.0 * kRate, 1e-6);
    // Mirrored (incoming 120 BPM): same meeting point.
    c = next_coincidence(0.0, Ti, 0.0, To, 1000.0, tol, horizon);
    EXPECT_TRUE(c.found);
    EXPECT_NEAR(c.position, 6.0 * kRate, 1e-6);
    // `now` exactly on a coincidence counts.
    c = next_coincidence(0.0, To, 0.0, Ti, 6.0 * kRate, tol, horizon);
    EXPECT_TRUE(c.found);
    EXPECT_NEAR(c.position, 6.0 * kRate, 1e-6);
    // Incoming grid meets the outgoing one on its 3rd beat: next meeting is a cycle after that.
    c = next_coincidence(0.0, To, 3.0 * To, Ti, 4.0 * To, tol, horizon);
    EXPECT_TRUE(c.found);
    EXPECT_NEAR(c.position, 3.0 * To + 6.0 * kRate, 1e-6);
}

TEST(Coincidence, LandsWithinToleranceOnTheT03Fixture) {
    // 129.3 / 107.7: 1.3 ms drift per 2.784 s cycle; the result must be an outgoing beat with an
    // incoming beat inside 10 ms.
    const double To = period(129.3), Ti = period(107.7), tol = 0.010 * kRate;
    const Coincidence c = next_coincidence(1000.0, To, 1100.0, Ti, 50000.0, tol, 2.0 * 2.784 * kRate);
    ASSERT_TRUE(c.found);
    EXPECT_GE(c.position, 50000.0);
    const double beats_out = (c.position - 1000.0) / To;
    EXPECT_NEAR(beats_out, std::round(beats_out), 1e-9);
    const double beats_in = (c.position - 1100.0) / Ti;
    EXPECT_LE(std::fabs(beats_in - std::round(beats_in)) * Ti, tol);
}

TEST(Coincidence, FallsBackToTheFirstOutgoingBeat) {
    // Same tempo, incoming exactly half a beat off: the grids never meet.
    const double To = period(120.0);
    Coincidence c = next_coincidence(0.0, To, To / 2.0, To, 30000.0, 0.010 * kRate, 16.0 * kRate);
    EXPECT_FALSE(c.found);
    EXPECT_DOUBLE_EQ(c.position, 2.0 * To);  // first outgoing beat at or after 30000
    // Invalid incoming data → the same fallback.
    c = next_coincidence(0.0, To, 0.0, std::numeric_limits<double>::quiet_NaN(), 30000.0, 480.0, 1e6);
    EXPECT_FALSE(c.found);
    EXPECT_DOUBLE_EQ(c.position, 2.0 * To);
    c = next_coincidence(0.0, To, 0.0, To, 30000.0, -1.0, 1e6);
    EXPECT_FALSE(c.found);
    // Invalid outgoing period → act now.
    c = next_coincidence(0.0, 0.0, 0.0, To, 30000.0, 480.0, 1e6);
    EXPECT_FALSE(c.found);
    EXPECT_DOUBLE_EQ(c.position, 30000.0);
    // Zero horizon: no beat lies inside the search window.
    c = next_coincidence(0.0, To, 0.0, period(170.0), 1.0, 480.0, 0.0);
    EXPECT_FALSE(c.found);
    EXPECT_DOUBLE_EQ(c.position, To);
}

// --- Related echo target (T03 refinement) ---------------------------------------------------------

TEST(RelatedEcho, PicksTheIncomingSubdivisionNearestTheOutgoingBeat) {
    // 120 → 170: 3/2 × 352.9 ms = 529.4 ms (the plan's 529 ms), not the incoming beat.
    EXPECT_NEAR(related_echo_period(500.0, 60000.0 / 170.0), 529.41, 0.01);
    // In samples too.
    EXPECT_NEAR(related_echo_period(period(120.0), period(170.0)) / kRate * 1000.0, 529.41, 0.01);
    // 170 → 120: 2/3 × 500 ms = 333.3 ms.
    EXPECT_NEAR(related_echo_period(60000.0 / 170.0, 500.0), 333.33, 0.01);
    // T03 fixture 129.3 → 107.7: 3/4 × 557.1 ms = 417.8 ms.
    EXPECT_NEAR(related_echo_period(60000.0 / 129.3, 60000.0 / 107.7), 0.75 * 60000.0 / 107.7, 1e-9);
    // Same tempo: the incoming beat itself.
    EXPECT_DOUBLE_EQ(related_echo_period(500.0, 500.0), 500.0);
}

TEST(RelatedEcho, InvalidInputGivesZero) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(related_echo_period(0.0, 500.0), 0.0);
    EXPECT_EQ(related_echo_period(500.0, -1.0), 0.0);
    EXPECT_EQ(related_echo_period(nan, 500.0), 0.0);
    EXPECT_EQ(related_echo_period(500.0, std::numeric_limits<double>::infinity()), 0.0);
}

// --- Phase 2: snapshot bounds and orientation for the outgoing deck -------------------------------

namespace {

void expect_same(const Relationship& a, const Relationship& b) {
    EXPECT_EQ(a.valid, b.valid);
    EXPECT_EQ(a.p, b.p);
    EXPECT_EQ(a.q, b.q);
    EXPECT_EQ(a.cycle, b.cycle);  // exact: same expressions on the same inputs
    EXPECT_EQ(a.drift, b.drift);
}

} // namespace

TEST(RelationshipBounds, NotFoundAndRealRelationshipsAreInBoundsCorruptOnesAreNot) {
    EXPECT_TRUE(relationship_in_bounds({}));
    EXPECT_TRUE(relationship_in_bounds(find_relationship(period(120.0), period(170.0), kRate)));
    EXPECT_TRUE(relationship_in_bounds(find_relationship(period(100.0), period(151.3), kRate)));  // not found
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const std::initializer_list<Relationship> corrupt = {
        {true, 0, 17, 6.0, 0.0},  {true, 12, 0, 6.0, 0.0},  {true, 65, 17, 6.0, 0.0},  {true, 12, 65, 6.0, 0.0},
        {true, -1, 17, 6.0, 0.0}, {true, 12, 17, 0.0, 0.0}, {true, 12, 17, 61.0, 0.0}, {true, 12, 17, 6.0, 6.5},
        {true, 12, 17, nan, 0.0}, {true, 12, 17, 6.0, nan}, {true, 12, 17, inf, 0.0},  {true, 12, 17, 6.0, -0.001},
        {false, 0, 0, nan, 0.0},  {false, 0, 0, 0.0, -1.0}, {false, -3, 0, 0.0, 0.0},  {false, 0, 99, 0.0, 0.0}};
    for (const Relationship& r : corrupt)
        EXPECT_FALSE(relationship_in_bounds(r)) << r.valid << " " << r.p << ":" << r.q << " " << r.cycle << " " << r.drift;
}

TEST(RelationshipOrientation, AOutgoingIsTheWorkersValueBOutgoingIsTheMirror) {
    const std::initializer_list<std::pair<double, double>> pairs = {{120.0, 170.0}, {129.3, 107.7}, {90.0, 135.0}, {128.0, 128.5}};
    for (const auto& [bpm_a, bpm_b] : pairs) {
        SCOPED_TRACE(std::to_string(bpm_a) + " / " + std::to_string(bpm_b));
        const double Ta = period(bpm_a), Tb = period(bpm_b);
        const Relationship ab = find_relationship(Ta, Tb, kRate);  // what the worker publishes
        ASSERT_TRUE(ab.valid);
        expect_same(orient_relationship(ab, 0, Ta, Tb, kRate), ab);
        // B outgoing: exactly what a search from B's side gives for these tempos.
        expect_same(orient_relationship(ab, 1, Ta, Tb, kRate), find_relationship(Tb, Ta, kRate));
        // The pattern follows the outgoing deck: 120 -> 170 is E(17,24), 170 -> 120 is E(24,34).
        const EuclidPattern from_b = bridge_pattern(orient_relationship(ab, 1, Ta, Tb, kRate));
        const EuclidPattern searched = bridge_pattern(find_relationship(Tb, Ta, kRate));
        EXPECT_EQ(from_b.k, searched.k);
        EXPECT_EQ(from_b.n, searched.n);
    }
}

TEST(RelationshipOrientation, MirrorHoldsAcrossTheTrackerRange) {
    // Whichever deck is outgoing sees the same pair, mirrored, with the same drift.
    int checked = 0;
    for (double a = 70.0; a <= 180.0; a += 1.3)
        for (double b = 70.0; b <= 180.0; b += 1.7) {
            const double Ta = period(a), Tb = period(b);
            const Relationship ab = find_relationship(Ta, Tb, kRate);
            if (!ab.valid) continue;
            ++checked;
            const Relationship from_a = orient_relationship(ab, 0, Ta, Tb, kRate);
            const Relationship from_b = orient_relationship(ab, 1, Ta, Tb, kRate);
            ASSERT_TRUE(from_a.valid && from_b.valid) << a << " " << b;
            ASSERT_EQ(from_a.p, from_b.q);
            ASSERT_EQ(from_a.q, from_b.p);
            ASSERT_EQ(from_a.drift, from_b.drift);
            ASSERT_NEAR(from_a.cycle, from_b.cycle, from_a.drift + 1e-12);
        }
    EXPECT_GT(checked, 0);
}

TEST(RelationshipOrientation, InvalidInputIsNotFound) {
    const double Ta = period(120.0), Tb = period(170.0);
    const Relationship ab = find_relationship(Ta, Tb, kRate);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(orient_relationship({}, 0, Ta, Tb, kRate).valid);
    EXPECT_FALSE(orient_relationship({true, 0, 17, 6.0, 0.0}, 0, Ta, Tb, kRate).valid);
    EXPECT_FALSE(orient_relationship(ab, 2, Ta, Tb, kRate).valid);
    EXPECT_FALSE(orient_relationship(ab, -1, Ta, Tb, kRate).valid);
    EXPECT_FALSE(orient_relationship(ab, 0, nan, Tb, kRate).valid);
    EXPECT_FALSE(orient_relationship(ab, 1, Ta, 0.0, kRate).valid);
    EXPECT_FALSE(orient_relationship(ab, 0, Ta, Tb, 0.0).valid);
    EXPECT_FALSE(orient_relationship(ab, 0, 1e300, Tb, kRate).valid);  // cycle out of bounds
}

// --- Relationship hold (T04 on tempo v2) ------------------------------------------------------------

// The tempo pairs the T03 fixture's live estimates went through (SPLIT ~130, HYBRID ~160 with the set's
// prior, tempo v2): each a period step or two apart. A fresh search flickers between 13:16 and nothing;
// tracking keeps 13:16 throughout.
TEST(RelationshipHold, KeepsThePairThroughEstimateWobble) {
    const std::pair<double, double> wobble[] = {
        {130.012, 160.141}, {130.012, 160.232}, {130.072, 160.232}, {130.072, 160.507}, {129.952, 159.959},
        {129.952, 160.141}, {130.012, 160.141}, {130.072, 159.868}, {130.072, 159.959}, {129.952, 160.05},
        {129.892, 159.868}, {129.892, 160.05},  {130.072, 159.777}, {129.952, 159.868}, {130.132, 159.959}};
    Relationship held{};
    int fresh_found = 0, fresh_missing = 0;
    for (const auto& [a, b] : wobble) {
        const Relationship fresh = find_relationship(period(a), period(b), kRate);
        (fresh.valid ? fresh_found : fresh_missing)++;
        held = track_relationship(held, period(a), period(b), kRate);
        ASSERT_TRUE(held.valid) << a << " / " << b;
        ASSERT_EQ(held.p, 13);
        ASSERT_EQ(held.q, 16);
        // Re-measured from the current periods.
        EXPECT_EQ(held.cycle, 13 * period(a) / kRate);
        EXPECT_LE(held.drift, kDefaultHoldFactor * std::max(0.005, kDefaultDriftFraction * held.cycle));
    }
    EXPECT_GT(fresh_found, 0);
    EXPECT_GT(fresh_missing, 0); // the flicker the hold removes
}

TEST(RelationshipHold, ReleasesBeyondTheHoldAndStartsFromAFreshSearch) {
    const double To = period(120.0);
    const Relationship held = track_relationship({}, To, period(170.0), kRate);
    ASSERT_TRUE(held.valid);
    EXPECT_EQ(held.p, 12);
    // 16 ms over the 6 s cycle: outside the fresh allowance (6 ms), inside the hold (3x = 18 ms).
    const double Ti_in = (12.0 * To + 0.016 * kRate) / 17.0;
    EXPECT_FALSE(find_relationship(To, Ti_in, kRate).valid);
    EXPECT_EQ(track_relationship(held, To, Ti_in, kRate).p, 12);
    // 20 ms: released; nothing else fits, so not found.
    const double Ti_out = (12.0 * To + 0.020 * kRate) / 17.0;
    EXPECT_FALSE(track_relationship(held, To, Ti_out, kRate).valid);
    // A tempo change to an unrelated pair finds the new one (90 / 135 = 2:3).
    const Relationship moved = track_relationship(held, period(90.0), period(135.0), kRate);
    ASSERT_TRUE(moved.valid);
    EXPECT_EQ(moved.p, 2);
    EXPECT_EQ(moved.q, 3);
    // No previous pair: exactly a fresh search.
    const Relationship fresh = track_relationship({}, period(129.3), period(107.7), kRate);
    const Relationship found = find_relationship(period(129.3), period(107.7), kRate);
    EXPECT_EQ(fresh.p, found.p);
    EXPECT_EQ(fresh.q, found.q);
    EXPECT_EQ(fresh.cycle, found.cycle);
    EXPECT_EQ(fresh.drift, found.drift);
}

TEST(RelationshipHold, InvalidInputReleasesTheHold) {
    const Relationship held = track_relationship({}, period(120.0), period(170.0), kRate);
    ASSERT_TRUE(held.valid);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(track_relationship(held, 0.0, period(170.0), kRate).valid);
    EXPECT_FALSE(track_relationship(held, period(120.0), nan, kRate).valid);
    EXPECT_FALSE(track_relationship(held, period(120.0), period(170.0), 0.0).valid);
    RelationshipLimits broken;
    broken.hold_factor = 0.5;
    EXPECT_FALSE(track_relationship(held, period(120.0), period(170.0), kRate, broken).valid);
    // A corrupt previous pair is ignored (fresh search instead).
    EXPECT_EQ(track_relationship({true, 99, 17, 6.0, 0.0}, period(120.0), period(170.0), kRate).p, 12);
}
