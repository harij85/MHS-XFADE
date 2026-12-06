// Songs made of stems (Sprint 7S): the manifest format, songs from a Live set, stem selection, and the
// in-memory stem sum through the real listener. Synthetic stems only (written to a temp folder).

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>

#include "audio_file.hpp"
#include "set_map.hpp"
#include "set_songs.hpp"
#include "track_analysis.hpp"

namespace fs = std::filesystem;
using namespace xfade;
using namespace xfade::setmap;

namespace {

fs::path temp_dir(const std::string& name) {
    const fs::path dir = fs::temp_directory_path() / ("xfade_set_songs_" + name);
    fs::remove_all(dir);
    fs::create_directories(dir / "stems");
    return dir;
}

void touch(const fs::path& p) { std::ofstream(p) << "x"; }

// 120 BPM clicks (short 2 kHz bursts) or a quiet 110 Hz pad, stereo float.
tools::StereoAudio synth(bool clicks, double seconds, int rate = 48000) {
    tools::StereoAudio a;
    a.sample_rate = rate;
    const auto frames = static_cast<std::size_t>(seconds * rate);
    a.samples.assign(frames * 2, 0.0f);
    const auto beat = static_cast<std::size_t>(0.5 * rate);
    for (std::size_t i = 0; i < frames; ++i) {
        float v = 0.0f;
        if (clicks) {
            const std::size_t k = i % beat;
            v = k < 960 ? 0.8f * std::exp(-static_cast<float>(k) / 150.0f) *
                              static_cast<float>(std::sin(2.0 * M_PI * 2000.0 * static_cast<double>(k) / rate))
                        : 0.0f;
        } else {
            v = 0.1f * static_cast<float>(std::sin(2.0 * M_PI * 110.0 * static_cast<double>(i) / rate));
        }
        a.samples[2 * i] = a.samples[2 * i + 1] = v;
    }
    return a;
}

} // namespace

TEST(SetManifest, SongsWithStemsTempoAndSelection) {
    const fs::path dir = temp_dir("manifest");
    touch(dir / "stems" / "kick.wav");
    touch(dir / "stems" / "pad.wav");
    touch(dir / "solo.wav");
    const std::string text =
        "# a set\n"
        "song\tFIRST SONG\n"
        "tempo\t126.5\n"
        "select\tkick, 2\n"
        "stem\tKICK\tstems/kick.wav\n"
        "stem\tPAD\tstems/pad.wav\t1.5\n"
        "stem\tGONE\tstems/gone.wav\n"
        "\n"
        "solo.wav\n"
        "Named\tsolo.wav\r\n"
        "song\tLAST\ntempo\t170\tscene\nstem\tLAST\tsolo.wav\n";
    const auto songs = parse_manifest(text, dir);
    ASSERT_EQ(songs.size(), 4u);
    EXPECT_EQ(songs[3].tempo_source, "scene"); // the tempo's origin can be named
    const auto& first = songs[0];
    EXPECT_EQ(first.name, "FIRST SONG");
    ASSERT_TRUE(first.set_tempo.has_value());
    EXPECT_DOUBLE_EQ(*first.set_tempo, 126.5);
    EXPECT_EQ(first.tempo_source, "manifest");
    ASSERT_EQ(first.stems.size(), 3u);
    EXPECT_EQ(first.stems[0].name, "KICK");
    EXPECT_TRUE(first.stems[0].exists);
    EXPECT_EQ(first.stems[0].file, (dir / "stems" / "kick.wav").lexically_normal());
    EXPECT_DOUBLE_EQ(first.stems[1].offset_s, 1.5);
    EXPECT_FALSE(first.stems[2].exists);
    ASSERT_TRUE(first.select.has_value());

    // The earlier one-line formats: a one-stem song named after the file, or named explicitly.
    EXPECT_EQ(songs[1].name, "solo");
    ASSERT_EQ(songs[1].stems.size(), 1u);
    EXPECT_TRUE(songs[1].stems[0].exists);
    EXPECT_FALSE(songs[1].set_tempo.has_value());
    EXPECT_EQ(songs[2].name, "Named");
    EXPECT_EQ(songs[2].stems[0].name, "Named");

    // The song's own selection (names case-insensitive, or indexes) wins over the global one.
    std::vector<std::string> unmatched;
    const auto chosen = select_stems(first, "PAD", unmatched);
    ASSERT_EQ(chosen.size(), 2u);
    EXPECT_EQ(chosen[0].name, "KICK");
    EXPECT_EQ(chosen[1].name, "GONE");
    EXPECT_TRUE(unmatched.empty());
    fs::remove_all(dir);
}

TEST(SetManifest, GlobalSelectionDefaultsAndUnmatched) {
    SongSpec song;
    song.name = "s";
    song.stems = {{"KICK", "k.wav", 0.0, true}, {"BASS 1", "b.wav", 0.0, true}, {"PAD", "p.wav", 0.0, true}};
    std::vector<std::string> unmatched;
    EXPECT_EQ(select_stems(song, "", unmatched).size(), 3u); // default: all
    const auto two = select_stems(song, "bass 1,0,nope,7", unmatched);
    ASSERT_EQ(two.size(), 2u);
    EXPECT_EQ(two[0].name, "KICK"); // song order, not selection order
    EXPECT_EQ(two[1].name, "BASS 1");
    EXPECT_EQ(unmatched, (std::vector<std::string>{"nope", "7"}));
    unmatched.clear();
    EXPECT_TRUE(select_stems(song, "VOX", unmatched).empty()); // nothing chosen: never filled in
}

TEST(SetManifest, MalformedLinesAreErrors) {
    EXPECT_THROW(parse_manifest("stem\tA\ta.wav\n", "."), std::runtime_error);        // before any song
    EXPECT_THROW(parse_manifest("song\tA\ntempo\tfast\n", "."), std::runtime_error);   // not a number
    EXPECT_THROW(parse_manifest("song\tA\nstem\tonly-name\n", "."), std::runtime_error);
    EXPECT_THROW(read_manifest("/no/such/manifest.txt"), std::runtime_error);
}

TEST(SetSongsFromAls, ScenesThenLocatorSections) {
    AlsSet set;
    set.set_tempo = 120.0;
    set.scenes = {{"1", "ONE", 130.0}, {"2", "", std::nullopt}};
    const auto clip = [](ClipLocation loc, int track, const std::string& name, int scene, double beats) {
        AlsClip c;
        c.location = loc;
        c.track_index = track;
        c.track_name = name;
        c.scene_index = scene;
        c.time_beats = beats;
        c.file = name + ".wav";
        c.exists = true;
        return c;
    };
    set.clips = {clip(ClipLocation::Session, 2, "PAD", 0, 0), clip(ClipLocation::Session, 0, "KICK", 0, 0),
                 clip(ClipLocation::Session, 1, "BASS", 1, 0), clip(ClipLocation::Arrangement, 0, "KICK", -1, 8),
                 clip(ClipLocation::Arrangement, 1, "BASS", -1, 70), clip(ClipLocation::TakeLane, 0, "KICK", -1, 0)};
    set.locators = {{"INTRO", 0.0}, {"DROP", 64.0}, {"EMPTY", 200.0}};
    set.tempo_automation = {{0.0, 120.0}, {64.0, 140.0}};

    const auto songs = songs_from_als(set);
    ASSERT_EQ(songs.size(), 4u); // two scenes, two locator sections with clips (EMPTY has none)
    EXPECT_EQ(songs[0].name, "ONE");
    EXPECT_EQ(songs[0].tempo_source, "scene");
    ASSERT_EQ(songs[0].stems.size(), 2u);
    EXPECT_EQ(songs[0].stems[0].name, "KICK"); // track order
    EXPECT_EQ(songs[1].name, "Scene 2");
    EXPECT_FALSE(songs[1].set_tempo.has_value());

    EXPECT_EQ(songs[2].name, "INTRO");
    EXPECT_EQ(songs[2].tempo_source, "arrangement");
    EXPECT_DOUBLE_EQ(*songs[2].set_tempo, 120.0);
    ASSERT_EQ(songs[2].stems.size(), 1u); // the take-lane clip is not part of the performance
    EXPECT_DOUBLE_EQ(songs[2].stems[0].offset_s, 8.0 * 60.0 / 120.0);
    EXPECT_EQ(songs[3].name, "DROP");
    EXPECT_DOUBLE_EQ(*songs[3].set_tempo, 140.0);
    EXPECT_DOUBLE_EQ(songs[3].stems[0].offset_s, 6.0 * 60.0 / 140.0);

    // Static tempo (Live's single breakpoint): arrangement sections get no set tempo.
    set.tempo_automation = {{0.0, 120.0}};
    const auto static_songs = songs_from_als(set);
    EXPECT_FALSE(static_songs[2].set_tempo.has_value());
}

TEST(SetStems, MixedInMemoryAtTheirOffsets) {
    const fs::path dir = temp_dir("mix");
    auto a = synth(true, 2.0), b = synth(false, 2.0);
    tools::write_stereo_wav(dir / "stems" / "a.wav", a);
    tools::write_stereo_wav(dir / "stems" / "b.wav", b);
    tools::write_stereo_wav(dir / "stems" / "slow.wav", synth(false, 1.0, 44100));
    std::vector<std::string> warnings;
    const auto mix = mix_stems({{"A", dir / "stems" / "a.wav", 0.0, true},
                                {"B", dir / "stems" / "b.wav", 1.0, true},
                                {"SLOW", dir / "stems" / "slow.wav", 0.0, true},
                                {"GONE", dir / "stems" / "gone.wav", 0.0, false}},
                               warnings);
    EXPECT_EQ(mix.sample_rate, 48000);
    EXPECT_EQ(mix.frames(), static_cast<std::size_t>(3.0 * 48000)); // B starts 1 s in
    EXPECT_EQ(warnings.size(), 2u);                                 // other rate, unreadable
    for (std::size_t i : {std::size_t{100}, std::size_t{30000}}) EXPECT_FLOAT_EQ(mix.left(i), a.left(i)); // before B
    const std::size_t j = 48000 + 1234;
    EXPECT_FLOAT_EQ(mix.left(j), a.left(j) + b.left(1234));
    EXPECT_FLOAT_EQ(mix.right(2 * 48000 + 10), b.right(48000 + 10)); // after A ends
    // Nothing was written: only the three synthetic stems are in the folder.
    std::size_t files = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(dir / "stems")) ++files;
    EXPECT_EQ(files, 3u);
    EXPECT_THROW(mix_stems({{"GONE", dir / "gone.wav", 0.0, false}}, warnings), std::runtime_error);
    fs::remove_all(dir);
}

TEST(SetStems, SongOfStemsThroughTheListener) {
    const fs::path dir = temp_dir("song");
    tools::write_stereo_wav(dir / "stems" / "click.wav", synth(true, 30.0));
    tools::write_stereo_wav(dir / "stems" / "pad.wav", synth(false, 30.0));
    const std::vector<StemSpec> stems = {{"CLICK", dir / "stems" / "click.wav", 0.0, true},
                                         {"PAD", dir / "stems" / "pad.wav", 0.0, true}};
    std::vector<std::string> warnings;
    const SetMapConfig config;
    const auto mix = analyse_audio(mix_stems(stems, warnings), "song");
    auto song = summarise_track(mix, "SONG", config);
    EXPECT_TRUE(warnings.empty());
    EXPECT_TRUE(song.tempo_valid);
    EXPECT_NEAR(song.bpm, 120.0, 2.0);

    std::vector<TrackAnalysis> each;
    for (const auto& s : stems) each.push_back(analyse_audio(mix_stems({s}, warnings), s.file));
    const auto summaries = summarise_stems(each, stems, song, config);
    ASSERT_EQ(summaries.size(), 2u);
    EXPECT_EQ(summaries[0].name, "CLICK");
    EXPECT_NEAR(summaries[0].share + summaries[1].share, 1.0, 1e-9);
    EXPECT_GT(summaries[0].onset_density, summaries[1].onset_density + 1.0); // the clicks carry the beat
    EXPECT_LT(summaries[1].centroid_hz, summaries[0].centroid_hz);         // the pad is darker
    EXPECT_TRUE(summaries[0].tempo_valid);
    EXPECT_GT(summaries[0].intro_rms_db, -60.0);
    fs::remove_all(dir);
}
