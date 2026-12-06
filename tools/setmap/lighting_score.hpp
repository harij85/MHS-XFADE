#pragma once

// LightingScore — the lighting and visual cues written into a Live set (Sprint 7S, phase C0).
//
// Artists drive DMX lighting from Live with a plugin such as DMXIS: each DMX channel is an
// automatable plugin parameter, and the show is written as clip envelopes on the lighting track's
// clips (one clip per song, launched with the song's scene). Visuals are often triggered by a MIDI
// note per song sent to a visuals machine (e.g. Resolume). This module reads both from the set's XML,
// without any audio:
//   * the lighting track is found by its device (a plugin whose name contains "DMX"), with a fallback
//     to a track named like "light"/"dmx" that hosts plugin parameters;
//   * every plugin parameter (name, DMX channel when the name is a number, current value) and every
//     clip envelope that targets one (breakpoints in clip beats);
//   * each lighting clip's timing: start marker, loop start/end, loop on/off;
//   * the visual track (a MIDI track sending to an external MIDI port, fallback "resolume"/"visual"/
//     "vj" in its name) and the first note of each of its session clips.
//
// Envelope values follow Live: linear between breakpoints, a step is two breakpoints at the same time
// (the later one wins from that time on), held before the first and after the last breakpoint.
// Curved segments are read as linear. A set without a lighting track gives found = false, never an
// error. Host-side and offline only; never used by the engine.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "als_reader.hpp"

namespace xfade::setmap {

struct Breakpoint {
    double beats = 0.0;
    double value = 0.0;
};

// An automation envelope (breakpoints sorted by time; equal times keep their document order).
struct Envelope {
    std::vector<Breakpoint> points;
    double value_at(double beats) const;
    bool changes() const;            // more than one distinct value
};

// Where a clip plays from, in clip beats, after it has run for `beats` since launch.
struct ClipTiming {
    double start = 0.0;              // start marker (loop start + StartRelative)
    double loop_start = 0.0;
    double loop_end = 0.0;           // also the end marker when looping is off
    bool loop_on = false;
    double position(double beats_since_launch) const;
    double pass_beats() const;       // one pass: start marker to loop end
};

struct DmxParam {
    std::string name;                // as the plugin names it (DMXIS: the DMX channel number)
    int channel = -1;                // the name as a number, or -1
    int visual_index = -1;
    std::string target_id;           // the AutomationTarget Id envelopes point at
    double manual = 0.0;             // the value when not automated (0..1)
};

struct LightingClip {
    std::string name;
    ClipLocation location = ClipLocation::Other;
    int scene_index = -1;
    double time_beats = 0.0;
    ClipTiming timing;
    std::vector<std::optional<Envelope>> envelopes; // per DmxParam (same index); nullopt = not automated
};

struct VisualNote {
    int scene_index = -1;
    std::string clip_name;
    int key = -1;                    // MIDI note number
    double time_beats = 0.0;         // within the clip
};

struct LightingScore {
    bool found = false;
    std::string track_name;
    std::string device_name;
    int track_index = -1;
    std::vector<DmxParam> params;
    std::vector<LightingClip> clips;     // document order
    std::size_t track_envelopes = 0;     // arrangement automation on the track (reported, not used yet)
    std::string visual_track;            // "" when none
    std::string visual_output;           // e.g. "mioXM (RSV 1) / Ch. 1"
    std::vector<VisualNote> visual_notes;
};

// Note name, e.g. 36 -> "C1" (Live's convention: 60 = C3).
std::string note_name(int key);

LightingScore parse_lighting_xml(std::string_view xml, const AlsSet& set);
LightingScore read_lighting_score(const std::filesystem::path& als_path, const AlsSet& set);

} // namespace xfade::setmap
