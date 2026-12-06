#pragma once

// CueTrack — a song's lighting and visual cues as a few musical curves (Sprint 7S, phase C0).
//
// Each lighting clip launched with a song's scene is sampled at a fixed rate (default 20 Hz) on the
// song's own timeline: song seconds -> beats at the scene's tempo (else the set's tempo) -> clip
// position (start marker, then looping between loop start and end when the loop is on). With the
// artist's role map (cue_roles.hpp) the channels become:
//   intensity   mean of the dimmers (0..1)
//   colour      mean red, green, blue (0..1), hue (0..1, HSV) and warmth (red - blue, -1..1)
//               (or the circular mean of hue channels when only those are mapped)
//   strobe      mean strobe level (0..1) and, when the artist gave `hz`, the rate in Hz
//   movement    mean speed of pan/tilt/movement channels (0..1 per second)
// Always, with or without roles:
//   activity    mean speed of every channel the clip automates (0..1 per second): how much is changing
//   cue_change  a lighting cue: the first frame where at least max(change_min, change_fraction x the
//               clip's moving channels) channels move by more than change_delta, after a frame where
//               they did not (a fade or a running chase is one cue), at most once per refractory_s
// plus the visual scene note (the first note of the song's clip on the visuals track).
//
// These are derived data (git-ignored, local). They are information for later phases (C1 relation
// to the sound, C2 bounded conditioning behind a "Cue follow" control that is off by default); XFADE
// never outputs DMX. Deterministic. Host-side and offline only.

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "cue_roles.hpp"
#include "lighting_score.hpp"

namespace xfade::setmap {

inline constexpr int kCuesVersion = 1;

struct CueConfig {
    double rate_hz = 20.0;
    double change_delta = 0.02;      // per-frame jump that counts as a change (0..1 scale)
    double change_fraction = 0.1;    // share of the clip's moving channels that must jump together
    std::size_t change_min = 3;
    double refractory_s = 0.5;
    double default_bpm = 120.0;      // when neither the scene nor the set has a tempo
};

struct CueFrame {
    double time_s = 0.0;
    double activity = 0.0;
    std::optional<double> intensity, red, green, blue, hue, warmth, strobe, strobe_hz, movement;
    bool cue_change = false;
};

struct CueTrack {
    std::string song;                // the scene's name (or the clip's)
    std::string clip;
    int scene_index = -1;
    double bpm = 0.0;
    std::string tempo_source;        // "scene", "set" or "default"
    double duration_s = 0.0;         // one pass of the clip
    std::size_t channels_automated = 0, channels_moving = 0;
    bool roles_used = false;
    std::vector<CueFrame> frames;
    std::vector<double> cue_changes; // times (s)
    std::optional<VisualNote> visual;
    double mean_activity = 0.0;
};

// One track per session lighting clip that automates at least one parameter, in scene order.
std::vector<CueTrack> build_cue_tracks(const LightingScore& score, const AlsSet& set, const CueRoles& roles,
                                       const CueConfig& config);

// Files: cues.json (versioned summary) and one CSV per song (time_s + every curve; empty = not mapped).
std::string cues_json(const std::vector<CueTrack>& tracks, const LightingScore& score, const CueConfig& config,
                      const std::string& roles_file);
std::string cue_csv(const CueTrack& track);
std::string cue_file_name(std::size_t index, const CueTrack& track); // e.g. "01_SPLIT.csv"

} // namespace xfade::setmap
