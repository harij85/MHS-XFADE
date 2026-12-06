// Direction symmetry: a transition from A to B must behave exactly like the same transition from B
// to A. Swap the tracks between the decks and mirror the fader (u -> 1 - u): the output must match.
// Not bit for bit: 1 - u is not always exactly representable in float, so curve gains differ in the
// last bit (about -120 dB). Anything above kTolerance is a real asymmetry.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "xfade/engine/xfade_engine.hpp"
#include "xfade/latent/pca_model.hpp"
#include <iostream>

namespace {

constexpr double kFs = 48000.0;
std::uint64_t g_latent_blocks = 0;   // blocks with the latent layer applied in the last run()

// Two different "tracks": X is a 120 BPM kick/bass/hat pattern, Y a 126 BPM pad with a pulse.
float track_x(std::uint64_t n, int ch) {
    const std::uint64_t beat = 24000, in_beat = n % beat;
    const double t = static_cast<double>(in_beat) / kFs;
    const double notes[4] = {110.0, 130.8, 146.8, 98.0};
    const double kick = 0.5 * std::exp(-t * 18.0) * std::sin(2.0 * M_PI * 55.0 * t);
    const double bass = 0.15 * std::sin(2.0 * M_PI * notes[(n / beat) % 4] * static_cast<double>(n) / kFs);
    std::uint64_t h = (n + 7919u * static_cast<std::uint64_t>(ch)) * 2654435761u;
    h ^= h >> 13;
    const double off = static_cast<double>((n + beat / 2) % beat) / kFs;
    const double hat = 0.1 * std::exp(-off * 60.0) * (static_cast<double>(h % 2001) / 1000.0 - 1.0);
    return static_cast<float>(kick + bass + hat);
}
float track_y(std::uint64_t n, int ch) {
    const double s = static_cast<double>(n) / kFs;
    const std::uint64_t beat = 22857, in_beat = n % beat;
    const double pulse = 0.25 * std::exp(-static_cast<double>(in_beat) / kFs * 9.0) * std::sin(2.0 * M_PI * 220.0 * s);
    const double pad = 0.2 * std::sin(2.0 * M_PI * (330.0 + (ch ? 0.7 : 0.0)) * s) * (0.6 + 0.4 * std::sin(2.0 * M_PI * 0.25 * s));
    return static_cast<float>(pulse + pad);
}

// A 160 BPM track for the large-gap style T04: kick and a bright pulse on an 18000-sample beat. Against
// X's 120 BPM that is 3 : 4 beats every 1.5 s. (The plan's 120 / 170 pair is not used here: tempo
// tracker v1 reads these synthetic tracks within +-0.4 BPM, a 13-19 ms drift over the 6 s cycle, so the
// relationship is never found and T04 would only ever play its T03 fallback. Re-check with tracker v2.)
float track_z(std::uint64_t n, int ch) {
    const std::uint64_t beat = 18000, in_beat = n % beat;
    const double t = static_cast<double>(in_beat) / kFs;
    const double s = static_cast<double>(n) / kFs;
    const double kick = 0.45 * std::exp(-t * 20.0) * std::sin(2.0 * M_PI * 62.0 * t);
    const double pulse = 0.2 * std::exp(-t * 12.0) * std::sin(2.0 * M_PI * (440.0 + (ch ? 0.9 : 0.0)) * s);
    const double pad = 0.1 * std::sin(2.0 * M_PI * 196.0 * s);
    return static_cast<float>(kick + pulse + pad);
}

std::uint32_t g_strategies_seen = 0; // bit per transition::Strategy that was active in the last run()
std::uint64_t g_generating_blocks = 0; // blocks with a deck's continuation generating in the last run()

struct Scenario {
    xfade::transition::Strategy strategy = xfade::transition::Strategy::None;
    bool y_related = false;  // Y is the 160 BPM track_z (a large gap with a shared cycle, for T04)
    bool t04_in_auto = false;
    bool grains = false;     // T04's Euclidean grains shaped (soft ADR) and fully neural
    bool continuation = false;
    bool x_ends = false; // the outgoing track (X) finishes mid-way (continuation)
    bool adaptive = false;
    const xfade::latent::PcaModel* latent = nullptr;
    const xfade::latent::Sensitivity* sensitivity = nullptr;   // null: deterministic mapping
    const xfade::latent::Sensitivity* sensitivity_mirrored = nullptr; // the same J, deck columns swapped
    xfade::latent::Trajectory trajectory = xfade::latent::Trajectory::Linear;
    float excursion = 0.0f;   // POC excursion amount (latent/trajectory.hpp)
    int dub_version = 1;
    float dub_space = 0.3f;
    bool dub_sweep = false; // move the Space <-> Time dial all through the transition
};

// One transition. forward: X on A, Y on B, fader 0 -> 1. mirrored: Y on A, X on B, fader 1 -> 0.
std::vector<float> run(const Scenario& s, bool mirrored) {
    auto e = std::make_unique<xfade::engine::XfadeEngine>();
    e->set_strategy(s.strategy);
    e->set_t04_in_auto(s.t04_in_auto);
    e->prepare(kFs, xfade::engine::AnalysisMode::Offline, 7);
    e->set_adaptive(s.adaptive);
    e->set_continuation(s.continuation);
    e->set_dub_version(s.dub_version);
    e->set_dub_space(s.dub_space);
    if (s.grains) {
        e->set_grain_adr(25.0f, 120.0f, 0.4f, 0.4f);
        e->set_grain_neural(1.0f);
    }
    if (s.latent) {
        e->load_latent(*s.latent, mirrored && s.sensitivity_mirrored ? s.sensitivity_mirrored : s.sensitivity);
        e->set_latent_enabled(true);
        e->set_latent_depth(1.0f);
        e->set_latent_trajectory(s.trajectory);
        if (s.excursion > 0.0f) e->set_latent_excursion(s.excursion);
    }
    std::vector<float> xl(128), xr(128), yl(128), yr(128), l(128), r(128), out;
    g_latent_blocks = 0;
    g_strategies_seen = 0;
    g_generating_blocks = 0;
    const auto y = s.y_related ? track_z : track_y;
    const std::uint64_t total = 40 * 48000, x_end = 18 * 48000;
    for (std::uint64_t now = 0; now < total; now += 128) {
        for (std::size_t i = 0; i < 128; ++i) {
            const std::uint64_t n = now + i;
            const bool x_on = !(s.x_ends && n >= x_end);
            xl[i] = x_on ? track_x(n, 0) : 0.0f;
            xr[i] = x_on ? track_x(n, 1) : 0.0f;
            yl[i] = y(n, 0);
            yr[i] = y(n, 1);
        }
        // Rest on the outgoing side for 10 s, fade over 20 s (with a pause and a pull-back), rest.
        const double t = static_cast<double>(now) / kFs;
        double u = t < 10.0 ? 0.0 : t < 20.0 ? (t - 10.0) / 20.0 : t < 24.0 ? 0.5 - (t - 20.0) / 40.0 : t < 34.0 ? 0.4 + 0.6 * (t - 24.0) / 10.0 : 1.0;
        u = std::clamp(u, 0.0, 1.0);
        e->set_fader_position(static_cast<float>(mirrored ? 1.0 - u : u));
        if (s.dub_sweep) e->set_dub_space(static_cast<float>(0.5 + 0.5 * std::sin(0.7 * t)));
        if (!mirrored) e->process(xl.data(), xr.data(), yl.data(), yr.data(), l.data(), r.data(), 128);
        else e->process(yl.data(), yr.data(), xl.data(), xr.data(), l.data(), r.data(), 128);
        if (e->diagnostics().latent_active) ++g_latent_blocks;
        g_strategies_seen |= 1u << static_cast<unsigned>(e->diagnostics().strategy);
        for (const auto c : e->diagnostics().continuation)
            if (c == xfade::generate::Continuation::State::Generating) ++g_generating_blocks;
        for (std::size_t i = 0; i < 128; ++i) {
            out.push_back(l[i]);
            out.push_back(r[i]);
        }
    }
    return out;
}

struct Difference {
    double max_abs = 0.0;
    double error_db = -300.0;   // difference energy relative to the signal, dB
    std::size_t first = 0;      // first differing sample frame
};

Difference compare(const std::vector<float>& a, const std::vector<float>& b, std::size_t from_frame) {
    Difference d;
    double e = 0.0, s = 0.0;
    bool found = false;
    for (std::size_t i = 2 * from_frame; i < a.size(); ++i) {
        const double diff = static_cast<double>(a[i]) - b[i];
        if (diff != 0.0 && !found) {
            d.first = i / 2;
            found = true;
        }
        d.max_abs = std::max(d.max_abs, std::abs(diff));
        e += diff * diff;
        s += static_cast<double>(a[i]) * a[i];
    }
    if (e > 0.0) d.error_db = 10.0 * std::log10(e / (s + 1e-30));
    std::cout << "  mirror difference: " << (e > 0.0 ? std::to_string(d.error_db) + " dB re signal" : std::string("none (bit-identical)"))
              << ", max |diff| " << d.max_abs << "\n";
    return d;
}

std::string describe(const Difference& d) {
    return "max |diff| " + std::to_string(d.max_abs) + ", difference " + std::to_string(d.error_db) +
           " dB re signal, first at " + std::to_string(static_cast<double>(d.first) / kFs) + " s";
}

// The fader at rest on the outgoing side for the first 10 s: the very first block ramps from the
// engine's start state (A up) to the mirrored rest position (B up), so compare from 1 s on.
constexpr std::size_t kFrom = 48000;
constexpr double kToleranceDb = -100.0;
// The latent layer is a closed loop (it listens to the output it shapes, and the calibrated map solves
// a small linear system each tick), so last-bit rounding is carried forward: allow -90 dB. Real
// asymmetries measured here were -47 dB (trajectory timing tied to deck A) and -17 dB.
constexpr double kLatentToleranceDb = -90.0;

} // namespace

TEST(Symmetry, MixerOnly) {
    const Scenario s{xfade::transition::Strategy::None};
    const auto d = compare(run(s, false), run(s, true), kFrom);
    EXPECT_LT(d.error_db, kToleranceDb) << describe(d);
}

TEST(Symmetry, AdaptiveFadeLaw) {
    Scenario s{xfade::transition::Strategy::None};
    s.adaptive = true;
    const auto d = compare(run(s, false), run(s, true), kFrom);
    EXPECT_LT(d.error_db, kToleranceDb) << describe(d);
}

TEST(Symmetry, EachTransitionStyle) {
    using xfade::transition::Strategy;
    for (Strategy st : {Strategy::T01, Strategy::T02, Strategy::T03, Strategy::Auto}) {
        const Scenario s{st};
        const auto d = compare(run(s, false), run(s, true), kFrom);
        EXPECT_LT(d.error_db, kToleranceDb) << xfade::transition::strategy_name(st) << ": " << describe(d);
    }
    // T04 (rhythmic bridge) on a synthetic 120 / 160 pair (3:4), selected explicitly and by Auto with
    // the opt-in flag. Both runs must really play T04 (not its T03 fallback).
    for (bool via_auto : {false, true}) {
        Scenario s{via_auto ? Strategy::Auto : Strategy::T04};
        s.y_related = true;
        s.t04_in_auto = via_auto;
        const auto forward = run(s, false);
        const std::uint32_t seen_forward = g_strategies_seen;
        const auto mirrored = run(s, true);
        const std::uint32_t t04 = 1u << static_cast<unsigned>(Strategy::T04);
        EXPECT_TRUE(seen_forward & t04) << (via_auto ? "Auto" : "T04") << " forward did not play T04";
        EXPECT_TRUE(g_strategies_seen & t04) << (via_auto ? "Auto" : "T04") << " mirrored did not play T04";
        EXPECT_EQ(seen_forward, g_strategies_seen);
        const auto d = compare(forward, mirrored, kFrom);
        EXPECT_LT(d.error_db, kToleranceDb) << (via_auto ? "Auto (t04_in_auto)" : "T04") << ": " << describe(d);
    }
}

// Dub v2 (tape echo + controlled space) at three Space <-> Time settings, and the dial moved mid-way.
TEST(Symmetry, DubV2) {
    using xfade::transition::Strategy;
    for (Strategy st : {Strategy::T03, Strategy::Auto})
        for (float space : {0.0f, 0.3f, 1.0f}) {
            Scenario s{st};
            s.dub_version = 2;
            s.dub_space = space;
            const auto d = compare(run(s, false), run(s, true), kFrom);
            EXPECT_LT(d.error_db, kToleranceDb) << xfade::transition::strategy_name(st) << " space " << space << ": " << describe(d);
        }
    Scenario s{Strategy::T03};
    s.dub_version = 2;
    s.dub_sweep = true;
    const auto d = compare(run(s, false), run(s, true), kFrom);
    EXPECT_LT(d.error_db, kToleranceDb) << "dial swept: " << describe(d);
}

// Rhythmic bridge Phase 4: T04's Euclidean grains with a soft ADR and Neural 1, on 120 / 160. The
// outgoing track ends mid-fade with Continue on, so the grains really carry generated material.
TEST(Symmetry, T04EuclideanGrainsAdrAndNeural) {
    using xfade::transition::Strategy;
    Scenario plain{Strategy::T04};
    plain.y_related = true;
    plain.continuation = true;
    plain.x_ends = true;
    Scenario s = plain;
    s.grains = true;
    const auto forward = run(s, false);
    const std::uint32_t seen = g_strategies_seen;
    const std::uint64_t generating = g_generating_blocks;
    const auto mirrored = run(s, true);
    EXPECT_TRUE(seen & (1u << static_cast<unsigned>(Strategy::T04)));
    EXPECT_GT(generating, 100u) << "the continuation must be generating for Neural to matter";
    EXPECT_EQ(generating, g_generating_blocks);
    const auto d = compare(forward, mirrored, kFrom);
    EXPECT_LT(d.error_db, kToleranceDb) << describe(d);
    // The grain controls are audible (not a no-op on this scenario).
    EXPECT_NE(forward, run(plain, false));
}

// The outgoing track finishes mid-fade and is continued (neural, then a pull-back, then fully across).
TEST(Symmetry, ContinuationOfTheOutgoingTrack) {
    for (auto st : {xfade::transition::Strategy::None, xfade::transition::Strategy::Auto}) {
        Scenario s{st};
        s.continuation = true;
        s.x_ends = true;
        const auto d = compare(run(s, false), run(s, true), kFrom);
        EXPECT_LT(d.error_db, kToleranceDb) << xfade::transition::strategy_name(st) << ": " << describe(d);
    }
}


// The latent (morph) layer, both trajectories, at full depth.
void latent_layer_symmetry(float excursion) {
    std::vector<xfade::latent::FeatureVector> rows;
    std::uint64_t seed = 11;
    for (int i = 0; i < 400; ++i) {
        xfade::latent::FeatureVector r{};
        for (auto& v : r) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            v = static_cast<float>(static_cast<double>(seed >> 11) / 9007199254740992.0);
        }
        rows.push_back(r);
    }
    const auto model = xfade::latent::PcaModel::fit(rows, 4);
    // A sensitivity matrix describes which track is on which deck: measured with X on A it maps deck
    // A's actuators to X. In the mirrored run X is on B, so its deck columns swap accordingly.
    xfade::latent::Sensitivity j{}, j_mirrored{};
    for (std::size_t c = 0; c < 4; ++c)
        for (std::size_t p = 0; p < xfade::latent::kActuators; ++p)
            j[c][p] = 0.05 * std::sin(1.3 * static_cast<double>(c + 1) * static_cast<double>(p + 1));
    for (std::size_t c = 0; c < 4; ++c)
        for (int deck = 0; deck < 2; ++deck)
            for (int k = 0; k < 5; ++k) j_mirrored[c][static_cast<std::size_t>(deck * 5 + k)] = j[c][static_cast<std::size_t>((1 - deck) * 5 + k)];
    for (const xfade::latent::Sensitivity* sens : {static_cast<const xfade::latent::Sensitivity*>(nullptr), static_cast<const xfade::latent::Sensitivity*>(&j)})
    for (auto trajectory : {xfade::latent::Trajectory::Linear, xfade::latent::Trajectory::DJInformed}) {
        Scenario s{xfade::transition::Strategy::Auto};
        s.latent = &model;
        s.sensitivity = sens;
        s.sensitivity_mirrored = sens ? &j_mirrored : nullptr;
        s.trajectory = trajectory;
        s.excursion = excursion;
        const auto forward = run(s, false);
        const std::uint64_t active_forward = g_latent_blocks;
        const auto mirrored = run(s, true);
        std::cout << "  latent applied in " << active_forward << " / " << g_latent_blocks << " blocks\n";
        EXPECT_GT(active_forward, 1000u) << "the layer must actually be acting";
        EXPECT_EQ(active_forward, g_latent_blocks);
        const auto d = compare(forward, mirrored, kFrom);
        EXPECT_LT(d.error_db, kLatentToleranceDb) << "trajectory " << static_cast<int>(trajectory) << ": " << describe(d);
    }
}

TEST(Symmetry, LatentLayer) { latent_layer_symmetry(0.0f); }

// The POC's excursion (bass/brightness dip mid-transition) is measured from the outgoing deck too.
TEST(Symmetry, LatentLayerWithExcursion) { latent_layer_symmetry(1.0f); }
