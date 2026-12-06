// ALS reader (Sprint 7S): a small synthetic Live set, gzipped into a temp folder. Never the artist's set.

#include <gtest/gtest.h>
#include <zlib.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "als_reader.hpp"
#include "xml_tree.hpp"

namespace fs = std::filesystem;
using namespace xfade::setmap;

namespace {

class TempSet : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / ("xfade_als_test_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
                                            "_" + ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir_);
        fs::create_directories(dir_ / "Set Project" / "Samples");
        fs::create_directories(dir_ / "Elsewhere");
        touch(dir_ / "Set Project" / "Samples" / "kick.wav");
        touch(dir_ / "Elsewhere" / "pad.wav");
    }
    void TearDown() override { fs::remove_all(dir_); }

    static void touch(const fs::path& p) { std::ofstream(p) << "not audio"; }

    fs::path write_gz(const std::string& xml) const {
        const fs::path p = dir_ / "Set Project" / "Test.als";
        gzFile f = gzopen(p.c_str(), "wb");
        gzwrite(f, xml.data(), static_cast<unsigned>(xml.size()));
        gzclose(f);
        return p;
    }

    static std::string clip(const std::string& name, const std::string& rel, const std::string& abs) {
        return "<AudioClip Id=\"0\" Time=\"0\"><Name Value=\"" + name + "\" /><IsWarped Value=\"false\" />"
               "<SampleRef><FileRef><RelativePathType Value=\"1\" /><RelativePath Value=\"" + rel +
               "\" /><Path Value=\"" + abs + "\" /></FileRef></SampleRef></AudioClip>";
    }

    // Two tracks, three scenes listed in a different order from the slots' Ids, clips in session,
    // arrangement and a take lane.
    std::string set_xml() const {
        const std::string pad_abs = (dir_ / "Elsewhere" / "pad.wav").string();
        return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<Ableton MajorVersion=\"5\" Creator=\"Ableton Live 12.0\">\n<LiveSet>\n<Tracks>\n"
               "<AudioTrack Id=\"10\"><Name><EffectiveName Value=\"KICK &amp; SUB\" /></Name>\n"
               "<TakeLanes><TakeLanes><TakeLane Id=\"0\"><ClipAutomation><Events>" +
               clip("take", "Samples/kick.wav", "/nowhere/kick.wav") +
               "</Events></ClipAutomation></TakeLane></TakeLanes></TakeLanes>\n"
               "<DeviceChain><MainSequencer><ClipSlotList>\n"
               "<ClipSlot Id=\"7\"><ClipSlot><Value>" + clip("kick A", "Samples/kick.wav", "/nowhere/kick.wav") +
               "</Value></ClipSlot></ClipSlot>\n"
               "<ClipSlot Id=\"3\"><ClipSlot><Value /></ClipSlot></ClipSlot>\n"
               "</ClipSlotList>\n<Sample><ArrangerAutomation><Events>" +
               clip("arr", "../Missing/gone.wav", "/nowhere/gone.wav") +
               "</Events></ArrangerAutomation></Sample></MainSequencer></DeviceChain></AudioTrack>\n"
               "<AudioTrack Id=\"11\"><Name><EffectiveName Value=\"PAD\" /></Name>\n"
               "<DeviceChain><MainSequencer><ClipSlotList>\n"
               "<ClipSlot Id=\"7\"><ClipSlot><Value /></ClipSlot></ClipSlot>\n"
               "<ClipSlot Id=\"3\"><ClipSlot><Value>" + clip("pad B", "../Gone/pad.wav", pad_abs) +
               "</Value></ClipSlot></ClipSlot>\n"
               "<ClipSlot Id=\"99\"><ClipSlot><Value>" + clip("orphan", "", "") +
               "</Value></ClipSlot></ClipSlot>\n"
               "</ClipSlotList></MainSequencer></DeviceChain></AudioTrack>\n"
               "</Tracks>\n<MainTrack><DeviceChain><Mixer><Tempo><Manual Value=\"124\" /></Tempo></Mixer></DeviceChain></MainTrack>\n"
               "<Scenes>\n"
               "<Scene Id=\"7\"><Name Value=\"SONG ONE\" /><Tempo Value=\"126.5\" /><IsTempoEnabled Value=\"true\" /></Scene>\n"
               "<Scene Id=\"3\"><Name Value=\"SONG TWO\" /><Tempo Value=\"98\" /><IsTempoEnabled Value=\"false\" /></Scene>\n"
               "<Scene Id=\"5\"><Name Value=\"SONG THREE\" /><Tempo Value=\"140\" /><IsTempoEnabled Value=\"true\" /></Scene>\n"
               "</Scenes>\n<!-- a comment with <tags> inside -->\n</LiveSet>\n</Ableton>\n";
    }

    fs::path dir_;
};

} // namespace

TEST_F(TempSet, ListsClipsWithTracksScenesAndLocations) {
    const AlsSet set = read_als(write_gz(set_xml()));
    EXPECT_EQ(set.creator, "Ableton Live 12.0");
    ASSERT_TRUE(set.set_tempo.has_value());
    EXPECT_DOUBLE_EQ(*set.set_tempo, 124.0);
    ASSERT_EQ(set.scenes.size(), 3u);
    ASSERT_EQ(set.clips.size(), 5u);
    EXPECT_EQ(set.count(ClipLocation::Session), 3u);
    EXPECT_EQ(set.count(ClipLocation::Arrangement), 1u);
    EXPECT_EQ(set.count(ClipLocation::TakeLane), 1u);

    // Document order: take lane, session kick, arrangement, session pad, orphan.
    const auto& take = set.clips[0];
    EXPECT_EQ(take.location, ClipLocation::TakeLane);
    EXPECT_EQ(take.track_name, "KICK & SUB"); // entity decoded
    EXPECT_EQ(take.scene_index, -1);

    const auto& kick = set.clips[1];
    EXPECT_EQ(kick.location, ClipLocation::Session);
    EXPECT_EQ(kick.track_index, 0);
    EXPECT_EQ(kick.scene_index, 0); // slot Id 7 -> Scene Id 7 (first scene)
    EXPECT_EQ(kick.scene_name, "SONG ONE");
    ASSERT_TRUE(kick.scene_tempo.has_value());
    EXPECT_DOUBLE_EQ(*kick.scene_tempo, 126.5);
    EXPECT_EQ(kick.clip_name, "kick A");
    EXPECT_FALSE(kick.warped);

    const auto& pad = set.clips[3];
    EXPECT_EQ(pad.track_name, "PAD");
    EXPECT_EQ(pad.track_index, 1);
    EXPECT_EQ(pad.scene_index, 1); // slot Id 3 -> Scene Id 3 (second scene), not slot position
    EXPECT_EQ(pad.scene_name, "SONG TWO");
    EXPECT_FALSE(pad.scene_tempo.has_value()); // tempo stored but switched off

    // No scene with Id 99: falls back to the slot's position (third slot -> SONG THREE).
    EXPECT_EQ(set.clips[4].scene_index, 2);
    EXPECT_EQ(set.clips[4].scene_name, "SONG THREE");
}

TEST_F(TempSet, ResolvesRelativeFirstThenAbsoluteAndReportsMissing) {
    const AlsSet set = read_als(write_gz(set_xml()));
    const auto& kick = set.clips[1];
    EXPECT_TRUE(kick.exists); // relative to the set's folder
    EXPECT_EQ(kick.file, (dir_ / "Set Project" / "Samples" / "kick.wav").lexically_normal());
    EXPECT_EQ(kick.relative_path, "Samples/kick.wav");
    EXPECT_EQ(kick.absolute_path, "/nowhere/kick.wav");

    const auto& pad = set.clips[3];
    EXPECT_TRUE(pad.exists); // relative is gone, absolute exists
    EXPECT_EQ(pad.file, (dir_ / "Elsewhere" / "pad.wav").lexically_normal());

    const auto& arr = set.clips[2];
    EXPECT_FALSE(arr.exists); // both gone: best guess is the relative path
    EXPECT_EQ(arr.file, (dir_ / "Set Project" / ".." / "Missing" / "gone.wav").lexically_normal());

    EXPECT_FALSE(set.clips[4].exists); // no file reference at all
    EXPECT_TRUE(set.clips[4].file.empty());

    EXPECT_EQ(set.missing_clips(), 2u);
    // kick.wav is used twice (take lane + session) but listed once; the orphan has no file.
    ASSERT_EQ(set.unique_files().size(), 3u);
    EXPECT_EQ(set.unique_existing_files().size(), 2u);
}

TEST_F(TempSet, PlainXmlIsReadToo) {
    const fs::path p = dir_ / "Set Project" / "plain.als";
    std::ofstream(p) << set_xml();
    EXPECT_EQ(read_als(p).clips.size(), 5u);
}

TEST_F(TempSet, RejectsMissingFilesAndNonLiveDocuments) {
    EXPECT_THROW(read_als(dir_ / "no_such.als"), std::runtime_error);
    EXPECT_THROW(read_als(write_gz("<?xml version=\"1.0\"?><Other><LiveSet /></Other>")), std::runtime_error);
    EXPECT_THROW(read_als(write_gz("<Ableton><NotALiveSet /></Ableton>")), std::runtime_error);
    EXPECT_THROW(read_als(write_gz("<Ableton><LiveSet></Ableton>")), std::runtime_error);
}

TEST_F(TempSet, CorruptGzipIsAnError) {
    const fs::path p = dir_ / "Set Project" / "broken.als";
    // A gzip header followed by garbage.
    std::ofstream(p, std::ios::binary) << std::string("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03garbage-not-deflate", 30);
    EXPECT_THROW(read_als(p), std::runtime_error);
}

TEST(XmlTree, ParsesAttributesEntitiesAndSkipsMarkup) {
    const auto root = parse_xml("<?xml version=\"1.0\"?><!DOCTYPE x><a k='1 &lt; 2' n=\"&#65;&#x42;\">text<!-- <b/> -->"
                                "<![CDATA[<c/>]]><b Value=\"x\"/><b Value=\"y\"></b></a>");
    EXPECT_EQ(root->name, "a");
    EXPECT_EQ(root->attribute("k"), "1 < 2");
    EXPECT_EQ(root->attribute("n"), "AB");
    ASSERT_EQ(root->children.size(), 2u);
    EXPECT_EQ(root->value_at("b"), "x");
    EXPECT_EQ(root->children[1]->parent, root.get());
    EXPECT_EQ(root->path("b/c"), nullptr);
}

TEST(XmlTree, MalformedInputThrows) {
    EXPECT_THROW(parse_xml("<a><b></a>"), std::runtime_error);
    EXPECT_THROW(parse_xml("<a>"), std::runtime_error);
    EXPECT_THROW(parse_xml("<a k=1/>"), std::runtime_error);
    EXPECT_THROW(parse_xml(""), std::runtime_error);
    EXPECT_THROW(parse_xml("<a/><b/>"), std::runtime_error);
}

TEST_F(TempSet, ReadsLocatorsTempoAutomationAndClipTimes) {
    const std::string xml =
        "<Ableton Creator=\"Ableton Live 12.0\"><LiveSet><Tracks>"
        "<AudioTrack Id=\"1\"><Name><EffectiveName Value=\"KICK\" /></Name><DeviceChain><MainSequencer><Sample>"
        "<ArrangerAutomation><Events><AudioClip Id=\"0\" Time=\"72.5\"><Name Value=\"k\" /></AudioClip></Events>"
        "</ArrangerAutomation></Sample></MainSequencer></DeviceChain></AudioTrack></Tracks>"
        "<MainTrack><AutomationEnvelopes><Envelopes>"
        "<AutomationEnvelope Id=\"0\"><EnvelopeTarget><PointeeId Value=\"10\" /></EnvelopeTarget><Automation><Events>"
        "<EnumEvent Id=\"0\" Time=\"-63072000\" Value=\"201\" /></Events></Automation></AutomationEnvelope>"
        "<AutomationEnvelope Id=\"1\"><EnvelopeTarget><PointeeId Value=\"8\" /></EnvelopeTarget><Automation><Events>"
        "<FloatEvent Id=\"2\" Time=\"64\" Value=\"140\" /><FloatEvent Id=\"1\" Time=\"-63072000\" Value=\"120\" />"
        "</Events></Automation></AutomationEnvelope></Envelopes></AutomationEnvelopes>"
        "<DeviceChain><Mixer><Tempo><Manual Value=\"120\" /><AutomationTarget Id=\"8\" /></Tempo>"
        "<TimeSignature><Manual Value=\"201\" /><AutomationTarget Id=\"10\" /></TimeSignature></Mixer></DeviceChain></MainTrack>"
        "<Scenes><Scene Id=\"0\"><Name Value=\"Old style 98.5 BPM\" /><Tempo Value=\"120\" /><IsTempoEnabled Value=\"false\" /></Scene></Scenes>"
        "<Locators><Locators>"
        "<Locator Id=\"1\"><Time Value=\"64\" /><Name Value=\"DROP\" /></Locator>"
        "<Locator Id=\"0\"><Time Value=\"0\" /><Name Value=\"INTRO\" /></Locator>"
        "</Locators></Locators></LiveSet></Ableton>";
    const AlsSet set = read_als(write_gz(xml));
    ASSERT_EQ(set.locators.size(), 2u);
    EXPECT_EQ(set.locators[0].name, "INTRO"); // sorted by time
    EXPECT_DOUBLE_EQ(set.locators[1].time_beats, 64.0);
    ASSERT_EQ(set.tempo_automation.size(), 2u); // the time-signature envelope is not tempo
    EXPECT_DOUBLE_EQ(set.tempo_automation[0].time_beats, 0.0); // "before the song" clamped to 0
    EXPECT_TRUE(set.has_tempo_automation());
    EXPECT_DOUBLE_EQ(*set.tempo_at(0.0), 120.0);
    EXPECT_DOUBLE_EQ(*set.tempo_at(32.0), 130.0); // Live ramps linearly between breakpoints
    EXPECT_DOUBLE_EQ(*set.tempo_at(500.0), 140.0);
    ASSERT_EQ(set.clips.size(), 1u);
    EXPECT_DOUBLE_EQ(set.clips[0].time_beats, 72.5);
    ASSERT_TRUE(set.scenes[0].tempo.has_value()); // tempo switched off, but the name carries one
    EXPECT_DOUBLE_EQ(*set.scenes[0].tempo, 98.5);
}

TEST(AlsTempo, BpmInNameAndStaticTempo) {
    EXPECT_DOUBLE_EQ(*bpm_in_name("SPLIT 130 BPM"), 130.0);
    EXPECT_DOUBLE_EQ(*bpm_in_name("drop 174bpm"), 174.0);
    EXPECT_FALSE(bpm_in_name("SPLIT").has_value());
    EXPECT_FALSE(bpm_in_name("BPM").has_value());
    AlsSet set;
    EXPECT_FALSE(set.tempo_at(0.0).has_value());
    set.set_tempo = 160.0;
    EXPECT_DOUBLE_EQ(*set.tempo_at(10.0), 160.0);
    set.tempo_automation = {{0.0, 160.0}};
    EXPECT_FALSE(set.has_tempo_automation()); // Live's single static breakpoint
}
