// Set map (Sprint 7S): style thresholds, the set's order, warnings and alternatives, set tempos, live
// prediction and determinism, all on synthetic data. No audio, nothing derived from the artist's music.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numeric>
#include <optional>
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

TEST(SetMapOrder, KeepsTheSetsOrderEvenWhenAnotherIsSmoother) {
    // The smooth chain is t0 -> t1 -> ... but the set lists them shuffled: the map must not reorder.
    const std::vector<std::size_t> shuffle = {3, 0, 5, 1, 4, 2};
    SetMap map;
    map.tracks = chain(6, shuffle);
    rank_set(map, 2, SetMapConfig{});
    ASSERT_EQ(map.transitions.size(), 5u);
    for (std::size_t i = 0; i < 5; ++i) {
        EXPECT_EQ(map.transitions[i].from, i);
        EXPECT_EQ(map.transitions[i].to, i + 1);
        EXPECT_EQ(map.transitions[i].pair, map.pair_index(i, i + 1));
    }
    double total = 0.0;
    for (const auto& t : map.transitions) total += map.pairs[t.pair].cost;
    EXPECT_DOUBLE_EQ(map.total_cost, total);
    EXPECT_EQ(map.pairs.size(), 30u);
    EXPECT_EQ(map.pair(2, 4).from, 2u);
    EXPECT_EQ(map.pair(2, 4).to, 4u);
}

TEST(SetMapOrder, AlternativesAreOnlyCheaperSongsAndNeverApplied) {
    const std::vector<std::size_t> shuffle = {3, 0, 5, 1, 4, 2};
    SetMap map;
    map.tracks = chain(6, shuffle);
    SetMapConfig config;
    config.alternatives = 2;
    rank_set(map, 2, config);
    for (const auto& t : map.transitions) {
        const double here = map.pairs[t.pair].cost;
        EXPECT_LE(t.alternatives.size(), 2u);
        for (std::size_t a = 0; a < t.alternatives.size(); ++a) {
            const auto& alt = map.pairs[t.alternatives[a]];
            EXPECT_EQ(alt.from, t.from);
            EXPECT_NE(alt.to, t.to);
            EXPECT_LT(alt.cost, here);
            if (a > 0) EXPECT_LE(map.pairs[t.alternatives[a - 1]].cost, alt.cost);
        }
        // The chain successor of t.from is the best alternative whenever it isn't already next.
        const std::size_t want = shuffle[t.from] + 1;
        if (want < 6 && shuffle[t.to] != want) {
            ASSERT_FALSE(t.alternatives.empty());
            EXPECT_EQ(shuffle[map.pairs[t.alternatives[0]].to], want);
        }
        if (shuffle[t.to] == want) EXPECT_TRUE(t.alternatives.empty()); // already the smoothest
    }
    config.alternatives = 0;
    rank_set(map, 2, config);
    for (const auto& t : map.transitions) EXPECT_TRUE(t.alternatives.empty());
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
    ASSERT_EQ(map.transitions.size(), 2u);
    // "same tempo" -> "far tempo" is the set's second transition: a large gap is flagged.
    ASSERT_FALSE(map.transitions[1].warnings.empty());
    EXPECT_NE(map.transitions[1].warnings[0].find("tempo gap"), std::string::npos);

    // An unknown tempo costs as much as a dub transition, and is flagged.
    map.tracks[1].tempo_valid = false;
    rank_set(map, 2, SetMapConfig{});
    EXPECT_DOUBLE_EQ(map.pair(0, 1).tempo_term, 1.0);
    EXPECT_LT(map.pair(0, 1).tempo_gap, 0.0);
    EXPECT_EQ(map.pair(0, 1).style, Strategy::T03);
    EXPECT_NE(map.transitions[0].warnings[0].find("no steady tempo on same tempo"), std::string::npos);
}

TEST(SetMapTempo, SetTempoWinsAndDisagreementIsFlagged) {
    // MOMENTUM-like: the listener locks to 2/3 of the set's tempo.
    SetMap map;
    map.tracks = {summary("A", 160.0, 0, 0, 0, 0), summary("B", 113.3, 0, 0, 0, 0)};
    SetMapConfig config;
    apply_set_tempo(map.tracks[0], 160.0, "scene", config);
    apply_set_tempo(map.tracks[1], 170.0, "scene", config);
    EXPECT_FALSE(map.tracks[0].tempo_disagrees);
    EXPECT_EQ(map.tracks[0].tempo_relation, "1/1");
    EXPECT_TRUE(map.tracks[1].tempo_disagrees);
    EXPECT_EQ(map.tracks[1].tempo_relation, "2/3");
    EXPECT_DOUBLE_EQ(map.tracks[1].effective_bpm(), 170.0);
    rank_set(map, 2, config);
    const auto& p = map.pair(0, 1);
    EXPECT_EQ(p.style, Strategy::T02);        // 160 vs 170: 5.9%
    EXPECT_EQ(p.style_heard, Strategy::T03);  // 160 vs 113.3: no relation
    EXPECT_FALSE(p.style_live.has_value());   // live prediction is off by default
    bool flagged = false;
    for (const auto& w : map.transitions[0].warnings) flagged |= w.find("B: set tempo 170.0 BPM, heard 113.3 (2/3)") != std::string::npos;
    EXPECT_TRUE(flagged);

    // A set tempo gives a tempo even when the listener found none.
    map.tracks[1].tempo_valid = false;
    apply_set_tempo(map.tracks[1], 170.0, "scene", config);
    EXPECT_TRUE(map.tracks[1].effective_tempo_valid());
    EXPECT_FALSE(map.tracks[1].tempo_disagrees);
    // No set tempo: the heard one is used.
    apply_set_tempo(map.tracks[0], std::nullopt, "", config);
    EXPECT_DOUBLE_EQ(map.tracks[0].effective_bpm(), 160.0);
    EXPECT_TRUE(map.tracks[0].tempo_source.empty());
}

TEST(SetMapTempo, RatioNames) {
    EXPECT_EQ(tempo_ratio_name(170.0, 113.333), "2/3");
    EXPECT_EQ(tempo_ratio_name(120.0, 240.0), "2/1");
    EXPECT_EQ(tempo_ratio_name(120.0, 60.0), "1/2");
    EXPECT_EQ(tempo_ratio_name(120.0, 180.0), "3/2");
    EXPECT_EQ(tempo_ratio_name(120.0, 160.0), "4/3");
    EXPECT_EQ(tempo_ratio_name(120.0, 90.0), "3/4");
    EXPECT_EQ(tempo_ratio_name(120.0, 121.0), "1/1");
    EXPECT_EQ(tempo_ratio_name(120.0, 101.0), "unrelated");
    EXPECT_EQ(tempo_ratio_name(0.0, 101.0), "unrelated");
}

TEST(SetMapLive, PredictsFromTheEdgesOnlyWhenAsked) {
    SetMap map;
    map.tracks = {summary("A", 126.0, 0, 0, 0, 0), summary("B", 126.0, 0, 0, 0, 0)};
    for (auto& t : map.tracks) {
        t.intro.tempo_valid = t.outro.tempo_valid = true;
        t.intro.bpm = t.outro.bpm = 126.0;
        t.intro.dominant = t.outro.dominant = features::Section::Full;
    }
    SetMapConfig config;
    config.predict_live = true;
    rank_set(map, 2, config);
    ASSERT_TRUE(map.pair(0, 1).style_live.has_value());
    EXPECT_EQ(*map.pair(0, 1).style_live, Strategy::T01);
    EXPECT_TRUE(map.transitions[0].warnings.empty());

    // B starts with a beatless pad: the whole-track style stays T01, live Auto would choose T03.
    map.tracks[1].intro.dominant = features::Section::PadIntro;
    rank_set(map, 2, config);
    EXPECT_EQ(map.pair(0, 1).style, Strategy::T01);
    EXPECT_EQ(*map.pair(0, 1).style_live, Strategy::T03);
    ASSERT_EQ(map.transitions[0].warnings.size(), 1u);
    EXPECT_NE(map.transitions[0].warnings[0].find("B starts beatless (pad_intro)"), std::string::npos);

    // The edge's heard tempo, not the set's: A's outro heard at 2/3 gives T03 live.
    map.tracks[1].intro.dominant = features::Section::Full;
    map.tracks[0].outro.bpm = 84.0;
    rank_set(map, 2, config);
    EXPECT_EQ(*map.pair(0, 1).style_live, Strategy::T03);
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
    EXPECT_NE(ja.find("\"setmap_version\": 2,"), std::string::npos);
    EXPECT_NE(ja.find("\"order\": \"set\","), std::string::npos);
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
    ASSERT_EQ(a.transitions.size(), 2u);
    EXPECT_EQ(a.transitions[1].from, 1u);
    // A tail into a pad intro: both edges are flagged as beatless.
    EXPECT_GE(a.transitions[0].warnings.size(), 2u);
    EXPECT_GT(a.tracks[0].spread_rms, 0.0);
}

TEST(SetMapBuild, NeedsTwoAudibleTracks) {
    auto silent = synthetic_track(1, 126.0, 30.0);
    for (auto& f : silent.frames) f.values[features::kRmsDb] = -100.0f;
    EXPECT_THROW(build_set_map({silent, synthetic_track(2, 126.0, 30.0)}, {"a", "b"}, SetMapConfig{}), std::runtime_error);
}

TEST(SetMapModels, OnePerTransitionInTheSetsOrder) {
    const std::vector<TrackAnalysis> tracks = {synthetic_track(1, 126.0, 90.0), synthetic_track(2, 126.1, 80.0),
                                               synthetic_track(3, 105.0, 100.0)};
    const SetMapConfig config;
    const auto models = fit_transition_models(tracks, {"one", "two/2", "three"}, config);
    ASSERT_EQ(models.size(), 2u);
    EXPECT_EQ(models[0].folder, "01 one -> two-2");
    EXPECT_EQ(models[1].folder, "02 two-2 -> three");
    EXPECT_EQ(models[1].from, 1u);
    EXPECT_EQ(models[1].to, 2u);
    for (const auto& m : models) {
        EXPECT_TRUE(m.error.empty());
        EXPECT_GE(m.model.k(), config.min_components);
        EXPECT_FALSE(m.model.uses(features::kChroma0));
    }
    // Same as fitting that pair on its own, and loadable by the device's loader.
    std::size_t frames = 0;
    const auto alone = fit_set_model({tracks[0], tracks[1]}, config, frames);
    EXPECT_EQ(frames, models[0].frames_per_track);
    const auto path = std::filesystem::temp_directory_path() / "xfade_setmap_model_test.txt";
    models[0].model.save(path, "test");
    const auto loaded = latent::PcaModel::load(path);
    std::filesystem::remove(path);
    EXPECT_EQ(loaded.k(), alone.k());
    EXPECT_EQ(model_folder_name(9, "a", "b"), "10 a -> b");
}

TEST(SetMapModels, ASilentSongGivesNoModelForEitherOfItsTransitions) {
    auto silent = synthetic_track(2, 126.0, 30.0);
    for (auto& f : silent.frames) f.values[features::kRmsDb] = -100.0f;
    const auto models = fit_transition_models({synthetic_track(1, 126.0, 30.0), silent, synthetic_track(3, 126.0, 30.0)},
                                              {"a", "b", "c"}, SetMapConfig{});
    ASSERT_EQ(models.size(), 2u);
    EXPECT_FALSE(models[0].error.empty());
    EXPECT_FALSE(models[1].error.empty());
    const auto ok = fit_transition_models({synthetic_track(1, 126.0, 30.0), synthetic_track(3, 126.0, 30.0)}, {"a", "c"},
                                          SetMapConfig{});
    EXPECT_TRUE(ok[0].error.empty());
}

TEST(SetMapIo, NumbersAreStable) {
    EXPECT_EQ(format_number(-0.0), "0");
    EXPECT_EQ(format_number(126.1), "126.1");
    EXPECT_EQ(format_number(std::nan("")), "null");
    EXPECT_EQ(format_number(1.0 / 3.0), "0.333333");
    EXPECT_EQ(json_escape("a\"b\\c\n"), "a\\\"b\\\\c\\n");
}
