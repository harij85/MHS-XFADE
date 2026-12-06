// Lighting cues (Sprint 7S, phase C0): the artist's role map, the lighting score read from a synthetic
// Live set (DMXIS-like plugin parameters, clip envelopes, a visuals MIDI clip) and the cue tracks.
// Synthetic XML only; never the artist's set.

#include <gtest/gtest.h>

#include <cmath>
#include <string>

#include "cue_roles.hpp"
#include "cue_track.hpp"
#include "lighting_score.hpp"

using namespace xfade::setmap;

namespace {

std::string param(int index, const std::string& name, int target, double manual = 0.0) {
    return "<PluginFloatParameter Id=\"" + std::to_string(index) + "\"><ParameterName Value=\"" + name +
           "\" /><ParameterId Value=\"" + std::to_string(1000 + index) + "\" /><VisualIndex Value=\"" + std::to_string(index) +
           "\" /><ParameterValue><Manual Value=\"" + std::to_string(manual) + "\" /><AutomationTarget Id=\"" +
           std::to_string(target) + "\" /></ParameterValue></PluginFloatParameter>";
}

std::string envelope(int target, const std::string& events) {
    return "<ClipEnvelope Id=\"0\"><EnvelopeTarget><PointeeId Value=\"" + std::to_string(target) +
           "\" /></EnvelopeTarget><Automation><Events>" + events + "</Events></Automation></ClipEnvelope>";
}

std::string ev(double t, double v) {
    return "<FloatEvent Id=\"0\" Time=\"" + std::to_string(t) + "\" Value=\"" + std::to_string(v) + "\" />";
}

// A set with a lighting rig on a track that is NOT named like lighting (found by its device), one song
// at 120 BPM with: ch 1 dimmer ramp 0 -> 1 over beats 0..8; ch 2-4 red until beat 16, then blue (a
// step: two breakpoints at the same time); ch 5 strobe on from beat 16; ch 6 never automated. The loop
// is 0..32 beats with the start marker 4 beats before the loop start. A visuals MIDI track sends one
// note (C1 = 36) at beat 4.
std::string lighting_set(const std::string& device = "DMXIS (fx)", const std::string& track = "FX RIG") {
    const std::string before = "-63072000"; // Live's "before the clip" breakpoint time
    const std::string step16 = ev(0, 1) + ev(16, 1) + ev(16, 0);
    const std::string step16_up = ev(0, 0) + ev(16, 0) + ev(16, 1);
    return "<Ableton Creator=\"Ableton Live 12.0\"><LiveSet><Tracks>"
           "<AudioTrack Id=\"0\"><Name><EffectiveName Value=\"KICK\" /></Name></AudioTrack>"
           "<AudioTrack Id=\"1\"><Name><EffectiveName Value=\"" + track + "\" /></Name><DeviceChain><DeviceChain><Devices>"
           "<AuPluginDevice Id=\"0\"><PluginDesc><AuPluginInfo Id=\"0\"><Name Value=\"" + device +
           "\" /></AuPluginInfo></PluginDesc><ParameterList>" +
           param(0, "1", 101) + param(1, "2", 102) + param(2, "3", 103) + param(3, "4", 104) + param(4, "5", 105) +
           param(5, "6", 106, 0.25) +
           "</ParameterList></AuPluginDevice></Devices></DeviceChain>"
           "<MainSequencer><ClipSlotList><ClipSlot Id=\"9\"><ClipSlot><Value>"
           "<AudioClip Id=\"0\" Time=\"0\"><Name Value=\"LIGHTS ONE\" />"
           "<Loop><LoopStart Value=\"0\" /><LoopEnd Value=\"32\" /><StartRelative Value=\"-4\" /><LoopOn Value=\"true\" /></Loop>"
           "<Envelopes><Envelopes>" +
           envelope(101, "<FloatEvent Id=\"0\" Time=\"" + before + "\" Value=\"0\" />" + ev(0, 0) + ev(8, 1)) +
           envelope(102, step16) + envelope(103, ev(0, 0)) + envelope(104, step16_up) + envelope(105, step16_up) +
           envelope(999, ev(0, 1)) + // targets something else: ignored
           "</Envelopes></Envelopes></AudioClip></Value></ClipSlot></ClipSlot></ClipSlotList></MainSequencer>"
           "</DeviceChain></AudioTrack>"
           "<MidiTrack Id=\"2\"><Name><EffectiveName Value=\"VIS\" /></Name><DeviceChain>"
           "<MidiOutputRouting><Target Value=\"MidiOut/External.Dev:Port 1/0\" /><UpperDisplayString Value=\"Port 1\" />"
           "<LowerDisplayString Value=\"Ch. 1\" /></MidiOutputRouting>"
           "<MainSequencer><ClipSlotList><ClipSlot Id=\"9\"><ClipSlot><Value><MidiClip Id=\"0\" Time=\"0\"><Name Value=\"v\" />"
           "<Notes><KeyTracks><KeyTrack Id=\"0\"><Notes><MidiNoteEvent Time=\"6\" Duration=\"1\" Velocity=\"100\" /></Notes>"
           "<MidiKey Value=\"40\" /></KeyTrack><KeyTrack Id=\"1\"><Notes><MidiNoteEvent Time=\"4\" Duration=\"1\" Velocity=\"100\" />"
           "</Notes><MidiKey Value=\"36\" /></KeyTrack></KeyTracks></Notes></MidiClip></Value></ClipSlot></ClipSlot></ClipSlotList>"
           "</MainSequencer></DeviceChain></MidiTrack>"
           "</Tracks><Scenes><Scene Id=\"9\"><Name Value=\"SONG\" /><Tempo Value=\"120\" /><IsTempoEnabled Value=\"true\" /></Scene>"
           "</Scenes></LiveSet></Ableton>";
}

AlsSet scenes_of(const std::string& xml) { return parse_als_xml(xml, "."); }

const CueFrame& at(const CueTrack& t, double seconds) {
    return t.frames.at(static_cast<std::size_t>(std::lround(seconds * 20.0)));
}

} // namespace

TEST(CueRoles, ParsesChannelsRangesRgbAndNames) {
    const auto roles = parse_cue_roles(
        "# prep session\n"
        "ch 1-2 dimmer \"front wash\"   # two pars\n"
        "ch 3-8 rgb \"back\"\n"
        "ch 9 strobe hz 20\n"
        "ch 10 pan range 0.25 0.75 invert\n"
        "param \"Master\" dimmer\n"
        "\n");
    ASSERT_EQ(roles.by_channel.size(), 10u);
    EXPECT_EQ(roles.by_channel.at(1).role, CueRole::Dimmer);
    EXPECT_EQ(roles.by_channel.at(2).label, "front wash");
    EXPECT_EQ(roles.by_channel.at(3).role, CueRole::Red);
    EXPECT_EQ(roles.by_channel.at(4).role, CueRole::Green);
    EXPECT_EQ(roles.by_channel.at(5).role, CueRole::Blue);
    EXPECT_EQ(roles.by_channel.at(6).role, CueRole::Red);
    EXPECT_EQ(roles.by_channel.at(8).role, CueRole::Blue);
    EXPECT_DOUBLE_EQ(roles.by_channel.at(9).strobe_hz, 20.0);
    const auto& pan = roles.by_channel.at(10);
    EXPECT_TRUE(pan.invert);
    EXPECT_DOUBLE_EQ(pan.apply(0.25), 1.0);
    EXPECT_DOUBLE_EQ(pan.apply(0.5), 0.5);
    EXPECT_DOUBLE_EQ(pan.apply(0.9), 0.0); // clamped, then inverted
    EXPECT_EQ(roles.by_name.at("Master").role, CueRole::Dimmer);

    DmxParam p;
    p.channel = 11;
    p.name = "11";
    EXPECT_EQ(roles.role_of(p).role, CueRole::Other); // unmapped -> other
    p.channel = -1;
    p.name = "Master";
    EXPECT_EQ(roles.role_of(p).role, CueRole::Dimmer);
    EXPECT_TRUE(parse_cue_roles("# nothing yet\n").empty());
}

TEST(CueRoles, ErrorsNameTheLine) {
    const auto message = [](const std::string& text) {
        try {
            parse_cue_roles(text);
        } catch (const std::runtime_error& e) {
            return std::string(e.what());
        }
        return std::string("no error");
    };
    EXPECT_EQ(message("ch 1-4 dimmer\nch 3 strobe\n"), "cues line 2: channel 3 is already mapped on line 1"); // overlap
    EXPECT_NE(message("ch 1 laser\n").find("cues line 1: unknown role"), std::string::npos);
    EXPECT_NE(message("ch 1-4 rgb\n").find("multiple of 3"), std::string::npos);
    EXPECT_NE(message("ch 4-1 dimmer\n").find("bad channel range"), std::string::npos);
    EXPECT_NE(message("ch x dimmer\n").find("not a number"), std::string::npos);
    EXPECT_NE(message("ch 1 dimmer range 0.8 0.2\n").find("range high"), std::string::npos);
    EXPECT_NE(message("ch 1\n").find("expected"), std::string::npos);
    EXPECT_NE(message("fixture 1 dimmer\n").find("start with `ch` or `param`"), std::string::npos);
    EXPECT_NE(message("ch 1 dimmer \"open\n").find("unclosed quote"), std::string::npos);
    EXPECT_NE(message("param \"A\" rgb\n").find("rgb needs a channel range"), std::string::npos);
    EXPECT_NE(message("param \"A\" dimmer\nparam \"A\" strobe\n").find("already mapped"), std::string::npos);
    EXPECT_NE(message("ch 1 dimmer \"a\" \"b\"\n").find("unexpected"), std::string::npos);
}

TEST(CueEnvelope, LinearStepsAndHolds) {
    Envelope e;
    e.points = {{-63072000.0, 0.2}, {0.0, 0.2}, {4.0, 1.0}, {8.0, 1.0}, {8.0, 0.0}};
    EXPECT_DOUBLE_EQ(e.value_at(-10.0), 0.2); // held before (Live's "before the clip" point)
    EXPECT_DOUBLE_EQ(e.value_at(2.0), 0.6);   // linear
    EXPECT_DOUBLE_EQ(e.value_at(7.999), 1.0);
    EXPECT_DOUBLE_EQ(e.value_at(8.0), 0.0);   // a step: the later breakpoint wins at its time
    EXPECT_DOUBLE_EQ(e.value_at(100.0), 0.0); // held after
    EXPECT_TRUE(e.changes());
    Envelope flat;
    flat.points = {{0.0, 0.5}, {4.0, 0.5}};
    EXPECT_FALSE(flat.changes());
}

TEST(CueEnvelope, ClipStartMarkerAndLoop) {
    ClipTiming t;
    t.loop_start = 0.0;
    t.loop_end = 32.0;
    t.start = -4.0; // start marker 4 beats before the loop
    t.loop_on = true;
    EXPECT_DOUBLE_EQ(t.pass_beats(), 36.0);
    EXPECT_DOUBLE_EQ(t.position(0.0), -4.0);
    EXPECT_DOUBLE_EQ(t.position(20.0), 16.0);
    EXPECT_DOUBLE_EQ(t.position(36.0), 0.0); // wraps to the loop start, not the start marker
    EXPECT_DOUBLE_EQ(t.position(41.0), 5.0);
    t.loop_on = false;
    EXPECT_DOUBLE_EQ(t.position(41.0), 37.0); // no wrap; the envelope holds its last value
    t.loop_start = 8.0;
    t.start = 10.0;
    t.loop_on = true;
    EXPECT_DOUBLE_EQ(t.position(30.0), 16.0); // 10 + 30 = 40 -> 8 + (32 mod 24)
}

TEST(CueScore, ReadsTheRigByDeviceAndTheVisualNote) {
    const std::string xml = lighting_set();
    const AlsSet set = scenes_of(xml);
    const auto score = parse_lighting_xml(xml, set);
    ASSERT_TRUE(score.found);
    EXPECT_EQ(score.track_name, "FX RIG"); // not named like lighting: found by its DMX device
    EXPECT_EQ(score.device_name, "DMXIS (fx)");
    EXPECT_EQ(score.track_index, 1);
    ASSERT_EQ(score.params.size(), 6u);
    EXPECT_EQ(score.params[0].channel, 1);
    EXPECT_DOUBLE_EQ(score.params[5].manual, 0.25);
    ASSERT_EQ(score.clips.size(), 1u);
    const auto& clip = score.clips[0];
    EXPECT_EQ(clip.scene_index, 0);
    EXPECT_DOUBLE_EQ(clip.timing.start, -4.0);
    EXPECT_TRUE(clip.timing.loop_on);
    EXPECT_TRUE(clip.envelopes[0].has_value());
    EXPECT_FALSE(clip.envelopes[5].has_value());
    EXPECT_EQ(score.visual_track, "VIS");
    EXPECT_EQ(score.visual_output, "Port 1 / Ch. 1");
    ASSERT_EQ(score.visual_notes.size(), 1u);
    EXPECT_EQ(score.visual_notes[0].key, 36); // the earliest note, not the first key track
    EXPECT_DOUBLE_EQ(score.visual_notes[0].time_beats, 4.0);
    EXPECT_EQ(note_name(36), "C1");
    EXPECT_EQ(note_name(12), "C-1");
    EXPECT_EQ(note_name(42), "F#1");

    // Fallback by track name when the device does not say DMX.
    const std::string renamed = lighting_set("Some Plugin", "LIGHTS");
    EXPECT_TRUE(parse_lighting_xml(renamed, scenes_of(renamed)).found);
    const std::string neither = lighting_set("Some Plugin", "FX RIG");
    EXPECT_FALSE(parse_lighting_xml(neither, scenes_of(neither)).found);
}

TEST(CueTracks, CurvesFromRolesAndCueChanges) {
    const std::string xml = lighting_set();
    const AlsSet set = scenes_of(xml);
    const auto score = parse_lighting_xml(xml, set);
    const auto roles = parse_cue_roles("ch 1 dimmer\nch 2-4 rgb\nch 5 strobe hz 10\n");
    CueConfig config;
    config.change_min = 2;
    const auto tracks = build_cue_tracks(score, set, roles, config);
    ASSERT_EQ(tracks.size(), 1u);
    const auto& t = tracks[0];
    EXPECT_EQ(t.song, "SONG");
    EXPECT_DOUBLE_EQ(t.bpm, 120.0);
    EXPECT_EQ(t.tempo_source, "scene");
    EXPECT_DOUBLE_EQ(t.duration_s, 18.0); // 36 beats at 120 BPM
    EXPECT_EQ(t.frames.size(), 361u);     // 20 Hz, both ends
    EXPECT_EQ(t.channels_automated, 5u);
    EXPECT_EQ(t.channels_moving, 4u);     // ch 3 is flat
    ASSERT_TRUE(t.visual.has_value());
    EXPECT_EQ(t.visual->key, 36);

    // Song time 0 = clip beat -4 (the start marker): dimmer held at 0; 4 s = beat 4: halfway up.
    EXPECT_DOUBLE_EQ(*at(t, 0.0).intensity, 0.0);
    EXPECT_NEAR(*at(t, 4.0).intensity, 0.5, 1e-9);
    EXPECT_NEAR(*at(t, 7.0).intensity, 1.0, 1e-9);
    // Red until beat 16 (song 10 s), then blue; strobe on with it.
    EXPECT_DOUBLE_EQ(*at(t, 9.0).red, 1.0);
    EXPECT_DOUBLE_EQ(*at(t, 9.0).hue, 0.0);
    EXPECT_DOUBLE_EQ(*at(t, 9.0).warmth, 1.0);
    EXPECT_DOUBLE_EQ(*at(t, 9.0).strobe, 0.0);
    EXPECT_DOUBLE_EQ(*at(t, 10.0).blue, 1.0);
    EXPECT_NEAR(*at(t, 10.0).hue, 2.0 / 3.0, 1e-9);
    EXPECT_DOUBLE_EQ(*at(t, 10.0).warmth, -1.0);
    EXPECT_DOUBLE_EQ(*at(t, 10.0).strobe_hz, 10.0);
    EXPECT_FALSE(at(t, 10.0).movement.has_value()); // nothing mapped to movement

    // A cue at the step (red -> blue + strobe on: 3 channels jump in one frame), and another at 18 s
    // where the loop wraps to beat 0 (back to red, strobe off). The dimmer fade is not a cue.
    ASSERT_EQ(t.cue_changes.size(), 2u);
    EXPECT_DOUBLE_EQ(t.cue_changes[0], 10.0);
    EXPECT_DOUBLE_EQ(t.cue_changes[1], 18.0);
    EXPECT_DOUBLE_EQ(*at(t, 18.0).red, 1.0);
    EXPECT_TRUE(at(t, 10.0).cue_change);
    EXPECT_GT(at(t, 4.0).activity, 0.0);   // the dimmer fade moves
    EXPECT_DOUBLE_EQ(at(t, 9.0).activity, 0.0);

    // Without roles: activity and cue changes only.
    const auto plain = build_cue_tracks(score, set, CueRoles{}, config);
    EXPECT_FALSE(plain[0].roles_used);
    EXPECT_FALSE(at(plain[0], 4.0).intensity.has_value());
    EXPECT_EQ(plain[0].cue_changes, t.cue_changes);
}

TEST(CueTracks, DeterministicFilesAndTemplateRoundTrip) {
    const std::string xml = lighting_set();
    const AlsSet set = scenes_of(xml);
    const auto score = parse_lighting_xml(xml, set);
    const auto roles = parse_cue_roles("ch 1 dimmer\n");
    const auto a = build_cue_tracks(score, set, roles, CueConfig{});
    const auto b = build_cue_tracks(score, set, roles, CueConfig{});
    EXPECT_EQ(cues_json(a, score, CueConfig{}, "x.cues.txt"), cues_json(b, score, CueConfig{}, "x.cues.txt"));
    EXPECT_EQ(cue_csv(a[0]), cue_csv(b[0]));
    EXPECT_EQ(cue_file_name(0, a[0]), "01_SONG.csv");
    EXPECT_NE(cues_json(a, score, CueConfig{}, "").find("\"cues_version\": 1"), std::string::npos);
    EXPECT_EQ(cue_csv(a[0]).substr(0, 25), "cues_v1_time_s,activity,i");

    const std::string tmpl = cue_template(score, set, "Test.als");
    EXPECT_NE(tmpl.find("ch 1 other"), std::string::npos);
    EXPECT_NE(tmpl.find("changes in: SONG"), std::string::npos);
    EXPECT_NE(tmpl.find("# ch 6 other"), std::string::npos); // not automated: commented out
    const auto parsed = parse_cue_roles(tmpl);               // the template is a valid roles file
    EXPECT_EQ(parsed.by_channel.size(), 5u);
    EXPECT_EQ(parsed.by_channel.at(2).role, CueRole::Other);
}

TEST(CueTracks, NoLightingTrackMeansNoCues) {
    const std::string xml =
        "<Ableton><LiveSet><Tracks><AudioTrack Id=\"0\"><Name><EffectiveName Value=\"KICK\" /></Name></AudioTrack></Tracks>"
        "<Scenes /></LiveSet></Ableton>";
    const AlsSet set = scenes_of(xml);
    const auto score = parse_lighting_xml(xml, set);
    EXPECT_FALSE(score.found);
    EXPECT_TRUE(score.visual_track.empty());
    EXPECT_TRUE(build_cue_tracks(score, set, CueRoles{}, CueConfig{}).empty());
    EXPECT_NE(cue_template(score, set, "x").find("No lighting track"), std::string::npos);
    EXPECT_NE(cues_json({}, score, CueConfig{}, "").find("\"found\": false"), std::string::npos);
}
