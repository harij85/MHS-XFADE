// Set map (Sprint 7S): style thresholds, pair ranking, playlist search and determinism, all on
// synthetic data. No audio, nothing derived from the artist's music.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>

#include "set_map.hpp"
#include "set_map_io.hpp"

using namespace xfade;
using namespace xfade::setmap;
using transition::Strategy;

namespace {

// A summary whose intro and outro sit at given latent points (first two components).
TrackSummary summary(const std::string& name, double bpm, float intro_x, float intro_y, float outro_x, float outro_y) {
    TrackSummary t;
    t.name = name;
    t.tempo_valid = bpm > 0.0;
    t.bpm = bpm;
    t.intro.centroid[0] = intro_x;
    t.intro.centroid[1] = intro_y;
    t.outro.centroid[0] = outro_x;
    t.outro.centroid[1] = outro_y;
    return t;
}

bool is_permutation_of_n(const std::vector<std::size_t>& p, std::size_t n) {
    std::vector<std::size_t> s = p;
    std::sort(s.begin(), s.end());
    std::vector<std::size_t> want(n);
    std::iota(want.begin(), want.end(), 0);
    return s == want;
}

// A chain 0 -> 1 -> ... -> n-1: track i's outro sits exactly on track i+1's intro; everything else far.
std::vector<TrackSummary> chain(std::size_t n, const std::vector<std::size_t>& shuffle) {
    std::vector<TrackSummary> tracks(n);
    for (std::size_t slot = 0; slot < n; ++slot) {
        const std::size_t i = shuffle[slot]; // position in the chain
        const auto x = static_cast<float>(i);
        tracks[slot] = summary("t" + std::to_string(i), 126.0, x * 10.0f, 0.0f, (x + 1.0f) * 10.0f, 0.0f);
    }
    return tracks;
}

} // namespace

TEST(SetMapStyle, MatchesControllerThresholds) {
    EXPECT_EQ(auto_style(true, 126.0, true, 126.1), Strategy::T01);   // T01 fixture tempos
    EXPECT_EQ(auto_style(true, 70.0, true, 140.0), Strategy::T01);    // double time folds
    EXPECT_EQ(auto_style(true, 120.0, true, 126.0), Strategy::T02);   // 4.8%
    EXPECT_EQ(auto_style(true, 129.3, true, 107.7), Strategy::T03);   // T03 fixture: ~20%
    EXPECT_EQ(auto_style(false, 126.0, true, 126.0), Strategy::T03);  // unreliable tempo: never beatmatch
    EXPECT_EQ(auto_style(true, 126.0, false, 126.0), Strategy::T03);
    // kStyleT02Gap is the controller's T02/T03 boundary.
    EXPECT_EQ(auto_style(true, 100.0 * (1.0 + kStyleT02Gap - 1e-4), true, 100.0), Strategy::T02);
    EXPECT_EQ(auto_style(true, 100.0 * (1.0 + kStyleT02Gap + 1e-4), true, 100.0), Strategy::T03);
}

TEST(SetMapStyle, TempoGapFoldsOctaves) {
    EXPECT_NEAR(tempo_gap(126.0, 126.0), 0.0, 1e-12);
    EXPECT_NEAR(tempo_gap(87.0, 174.0), 0.0, 1e-12);
    EXPECT_NEAR(tempo_gap(174.0, 87.0), 0.0, 1e-12);
    EXPECT_NEAR(tempo_gap(132.0, 120.0), 0.1, 1e-12);
}

TEST(SetMapRanking, FindsTheObviousChainFromAShuffledSet) {
    const std::vector<std::size_t> shuffle = {3, 0, 5, 1, 4, 2};
    SetMap map;
    map.tracks = chain(6, shuffle);
    rank_set(map, 2, SetMapConfig{});
    ASSERT_TRUE(map.playlist_exact);
    ASSERT_EQ(map.playlist.size(), 6u);
    for (std::size_t i = 0; i < 6; ++i) EXPECT_EQ(shuffle[map.playlist[i]], i) << "position " << i;
    EXPECT_NEAR(map.playlist_cost, 0.0, 1e-9);
    EXPECT_GT(map.given_order_cost, map.playlist_cost);
    // Every track's best next is its chain successor (the last one has none at zero cost).
    for (std::size_t a = 0; a < 6; ++a) {
        ASSERT_EQ(map.suggestions[a].size(), 3u);
        const auto& best = map.pairs[map.suggestions[a][0]];
        EXPECT_EQ(best.from, a);
        if (shuffle[a] + 1 < 6) EXPECT_EQ(shuffle[best.to], shuffle[a] + 1);
        // Suggestions come cheapest first.
        for (std::size_t s = 1; s < map.suggestions[a].size(); ++s)
            EXPECT_LE(best.cost, map.pairs[map.suggestions[a][s]].cost);
    }
    EXPECT_EQ(map.pairs.size(), 30u);
    EXPECT_EQ(map.pair(2, 4).from, 2u);
    EXPECT_EQ(map.pair(2, 4).to, 4u);
}

TEST(SetMapRanking, TempoGapRaisesCostAndSetsStyle) {
    // From track 0, tracks 1 and 2 are equally close in latent space; 1 matches the tempo, 2 is 20% off.
    SetMap map;
    map.tracks = {summary("from", 126.0, 0, 0, 0, 0), summary("same tempo", 126.1, 1, 0, 0, 0),
                  summary("far tempo", 105.0, 0, 1, 0, 0)};
    rank_set(map, 2, SetMapConfig{});
    const auto& same = map.pair(0, 1);
    const auto& far = map.pair(0, 2);
    EXPECT_DOUBLE_EQ(same.latent_distance, far.latent_distance);
    EXPECT_LT(same.cost, far.cost);
    EXPECT_EQ(same.style, Strategy::T01);
    EXPECT_EQ(far.style, Strategy::T03);
    EXPECT_NEAR(far.tempo_term, 1.0, 1e-12); // capped at the T02/T03 boundary
    EXPECT_EQ(map.pairs[map.suggestions[0][0]].to, 1u);

    // An unknown tempo costs as much as a dub transition.
    map.tracks[1].tempo_valid = false;
    rank_set(map, 2, SetMapConfig{});
    EXPECT_DOUBLE_EQ(map.pair(0, 1).tempo_term, 1.0);
    EXPECT_LT(map.pair(0, 1).tempo_gap, 0.0);
    EXPECT_EQ(map.pair(0, 1).style, Strategy::T03);
}

TEST(SetMapRanking, HeuristicNeverBeatsExactAndFindsLongChains) {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    for (int trial = 0; trial < 20; ++trial) {
        const std::size_t n = 3 + static_cast<std::size_t>(trial % 6);
        std::vector<double> costs(n * n);
        for (auto& c : costs) c = u(rng);
        bool exact = false, heuristic_exact = true;
        const auto e = best_path(costs, n, 12, exact);
        const auto h = best_path(costs, n, 0, heuristic_exact);
        EXPECT_TRUE(exact);
        EXPECT_FALSE(heuristic_exact);
        ASSERT_TRUE(is_permutation_of_n(e, n));
        ASSERT_TRUE(is_permutation_of_n(h, n));
        EXPECT_LE(path_cost(costs, n, e), path_cost(costs, n, h) + 1e-12);
        // Exact really is the minimum: no single swap improves it.
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = i + 1; j < n; ++j) {
                auto t = e;
                std::swap(t[i], t[j]);
                EXPECT_GE(path_cost(costs, n, t), path_cost(costs, n, e) - 1e-12);
            }
    }
    // Above the exact limit the heuristic still finds a clean chain.
    std::vector<std::size_t> shuffle(16);
    std::iota(shuffle.begin(), shuffle.end(), 0);
    std::shuffle(shuffle.begin(), shuffle.end(), rng);
    SetMap map;
    map.tracks = chain(16, shuffle);
    rank_set(map, 2, SetMapConfig{});
    EXPECT_FALSE(map.playlist_exact);
    for (std::size_t i = 0; i < 16; ++i) EXPECT_EQ(shuffle[map.playlist[i]], i);
}

TEST(SetMapRanking, TiesAreDeterministic) {
    const std::size_t n = 5;
    const std::vector<double> costs(n * n, 1.0);
    bool exact = false;
    const auto a = best_path(costs, n, 12, exact);
    const auto b = best_path(costs, n, 12, exact);
    EXPECT_EQ(a, b);
    EXPECT_TRUE(is_permutation_of_n(a, n));
    const auto h1 = best_path(costs, n, 0, exact);
    EXPECT_EQ(h1, (std::vector<std::size_t>{0, 1, 2, 3, 4})); // greedy from 0, lowest index first
}

TEST(SetMapKey, EstimatesKeyFromChroma) {
    // D natural minor scale with a strong D-F-A triad.
    std::array<double, 12> chroma{};
    for (int pc : {2, 4, 5, 7, 9, 10, 0}) chroma[static_cast<std::size_t>(pc)] = 1.0;
    chroma[2] = chroma[5] = chroma[9] = 3.0;
    double strength = 0.0;
    EXPECT_EQ(estimate_key(chroma, strength), "D minor");
    EXPECT_GT(strength, 0.7);
    // G major triad over the G major scale.
    chroma.fill(0.0);
    for (int pc : {7, 9, 11, 0, 2, 4, 6}) chroma[static_cast<std::size_t>(pc)] = 1.0;
    chroma[7] = chroma[11] = chroma[2] = 3.0;
    EXPECT_EQ(estimate_key(chroma, strength), "G major");
}

namespace {

// Synthetic listener output: three "tracks" with different feature means, a beatless intro, a fading
// outro, and a steady tempo. Deterministic (fixed seed per track).
TrackAnalysis synthetic_track(int id, double bpm, double seconds) {
    TrackAnalysis t;
    t.file = "synthetic_" + std::to_string(id) + ".wav";
    t.sample_rate = 48000.0;
    t.duration_s = seconds;
    std::mt19937 rng(static_cast<unsigned>(100 + id));
    std::normal_distribution<float> noise(0.0f, 1.0f);
    const double hop_s = 512.0 / 48000.0;
    for (double time = 0.0; time < seconds; time += hop_s) {
        FrameRecord f;
        f.time_s = time;
        for (std::size_t d = 0; d < latent::kDims; ++d)
            f.values[d] = static_cast<float>(id * (static_cast<int>(d % 5) - 2)) + noise(rng) + static_cast<float>(time / seconds) * static_cast<float>(d % 3);
        f.values[features::kRmsDb] = time < 1.0 ? -90.0f : static_cast<float>(-14.0 + noise(rng));
        for (std::size_t c = 0; c < 12; ++c) f.values[features::kChroma0 + c] = c == static_cast<std::size_t>(id * 3) ? 0.4f : 0.05f;
        f.section = time < 20.0 ? features::Section::PadIntro : time > seconds - 20.0 ? features::Section::Tail : features::Section::Full;
        f.tempo_valid = time > 25.0; // intro window 1–31 s: 20% valid, under the 25% needed
        f.bpm = bpm;
        t.frames.push_back(f);
    }
    return t;
}

} // namespace

TEST(SetMapBuild, DeterministicVersionedOutput) {
    const std::vector<TrackAnalysis> tracks = {synthetic_track(1, 126.0, 90.0), synthetic_track(2, 126.1, 80.0),
                                               synthetic_track(3, 105.0, 100.0)};
    const std::vector<std::string> names = {"one", "two", "three"};
    SetMapConfig config;
    SetSource source;
    source.kind = "manifest";
    source.path = "synthetic.txt";
    source.missing = {"gone.wav"};
    const SetMap a = build_set_map(tracks, names, config);
    const SetMap b = build_set_map(tracks, names, config);
    const std::string ja = to_json(a, source, config), jb = to_json(b, source, config);
    EXPECT_EQ(ja, jb);
    EXPECT_EQ(to_playlist_text(a), to_playlist_text(b));
    EXPECT_NE(ja.find("\"setmap_version\": 1,"), std::string::npos);
    EXPECT_NE(ja.find("\"feature_schema\": 1,"), std::string::npos);
    EXPECT_NE(ja.find("\"missing\": [\"gone.wav\"]"), std::string::npos);

    EXPECT_GE(a.model.k(), config.min_components);
    EXPECT_LE(a.model.k(), config.max_components);
    EXPECT_FALSE(a.model.uses(features::kChroma0)); // chroma masked, as the per-pair fits
    EXPECT_EQ(a.frames_per_track, a.tracks[1].audible_frames); // the shortest track sets the balance
    ASSERT_EQ(a.tracks.size(), 3u);
    EXPECT_TRUE(a.tracks[0].tempo_valid);
    EXPECT_DOUBLE_EQ(a.tracks[0].bpm, 126.0);
    EXPECT_NEAR(a.tracks[0].audible_start_s, 1.0, 0.02); // the silent first second is skipped
    EXPECT_EQ(a.tracks[0].intro.dominant, features::Section::PadIntro);
    EXPECT_EQ(a.tracks[0].outro.dominant, features::Section::Tail);
    EXPECT_FALSE(a.tracks[0].intro.tempo_valid); // too few valid estimates in the intro window
    EXPECT_TRUE(a.tracks[0].outro.tempo_valid);
    EXPECT_EQ(a.pair(0, 1).style, Strategy::T01);
    EXPECT_EQ(a.pair(0, 2).style, Strategy::T03);
    EXPECT_TRUE(is_permutation_of_n(a.playlist, 3));
    EXPECT_GT(a.tracks[0].spread_rms, 0.0);
}

TEST(SetMapBuild, NeedsTwoAudibleTracks) {
    auto silent = synthetic_track(1, 126.0, 30.0);
    for (auto& f : silent.frames) f.values[features::kRmsDb] = -100.0f;
    EXPECT_THROW(build_set_map({silent, synthetic_track(2, 126.0, 30.0)}, {"a", "b"}, SetMapConfig{}), std::runtime_error);
}

TEST(SetMapIo, NumbersAreStable) {
    EXPECT_EQ(format_number(-0.0), "0");
    EXPECT_EQ(format_number(126.1), "126.1");
    EXPECT_EQ(format_number(std::nan("")), "null");
    EXPECT_EQ(format_number(1.0 / 3.0), "0.333333");
    EXPECT_EQ(json_escape("a\"b\\c\n"), "a\\\"b\\\\c\\n");
}
