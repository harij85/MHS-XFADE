#pragma once

// AlsReader — lists the audio clips of an Ableton Live set (.als), for the set map (Sprint 7S).
//
// A .als file is gzipped XML. For each AudioClip the reader reports where it lives (a session clip
// slot, the arrangement, or a take lane), its track, its scene (session clips only: the slot's Id
// matches the Scene's Id, falling back to the slot's position), the scene's tempo when the scene has
// its tempo switched on, its start in beats, and the audio file.
//
// Tempo from the set (the artist's own numbers, preferred over what the listener hears):
//   * a scene's tempo when its tempo is switched on, else a "<number> BPM" in the scene's name (the
//     convention older Live versions used to set tempo from a scene);
//   * the arrangement: locators (cue points: name, time in beats) and the tempo automation on the
//     main/master track (breakpoints in beats; Live ramps linearly between them). tempo_at() reads it.
//     Live always stores one breakpoint for the static tempo; only an envelope with at least two
//     breakpoints counts as the artist automating tempo (has_tempo_automation()).
//
// File paths: Live keeps both a path relative to the set and an absolute one. The relative path is
// resolved against the folder holding the .als and used if that file exists (a set moved with its
// project still works); otherwise the absolute path if it exists; otherwise the clip is reported as
// missing with the best guess. Missing files are information, never an error: a set made on another
// machine is expected to have them.
//
// Host-side and offline only (zlib + filesystem); never used by the engine. Throws std::runtime_error
// only when the file itself cannot be read or is not a Live set.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xfade::setmap {

enum class ClipLocation { Session, Arrangement, TakeLane, Other };
const char* location_name(ClipLocation location) noexcept;

struct AlsScene {
    std::string id;                 // Live's Scene Id (matches ClipSlot Id)
    std::string name;
    std::optional<double> tempo;    // the scene's tempo when enabled, else "<n> BPM" in its name
};

struct AlsLocator {
    std::string name;
    double time_beats = 0.0;
};

struct TempoPoint {
    double time_beats = 0.0;        // Live's "before the song" breakpoint is clamped to 0
    double bpm = 0.0;
};

struct AlsClip {
    ClipLocation location = ClipLocation::Other;
    int track_index = -1;           // position among the set's tracks
    std::string track_name;
    int scene_index = -1;           // session clips only
    std::string scene_name;
    std::optional<double> scene_tempo;
    std::string clip_name;
    double time_beats = 0.0;        // clip start (arrangement position; 0 in a clip slot)
    bool warped = false;
    std::filesystem::path file;     // resolved (or best-guess) path
    std::string relative_path;      // as stored in the set
    std::string absolute_path;      // as stored in the set
    bool exists = false;
};

struct AlsSet {
    std::filesystem::path set_path;
    std::string creator;            // e.g. "Ableton Live 12.4.6"
    std::optional<double> set_tempo; // the main track's tempo
    std::vector<AlsScene> scenes;
    std::vector<AlsLocator> locators;   // sorted by time
    std::vector<TempoPoint> tempo_automation; // sorted by time
    std::vector<AlsClip> clips;     // document order

    bool has_tempo_automation() const { return tempo_automation.size() >= 2; }
    // Tempo at an arrangement position: linear between breakpoints, held outside them; the set tempo
    // when there is no automation; nullopt when neither exists.
    std::optional<double> tempo_at(double beats) const;

    std::size_t count(ClipLocation location) const;
    std::size_t missing_clips() const;
    // Distinct resolved files in first-seen order (a file used by several clips appears once).
    std::vector<std::filesystem::path> unique_files() const;
    std::vector<std::filesystem::path> unique_existing_files() const;
};

// "<number> BPM" anywhere in a name (case-insensitive), e.g. "SPLIT 130 BPM" -> 130.
std::optional<double> bpm_in_name(std::string_view name);

// Reads a gzip file (or a plain file: zlib passes uncompressed data through) into memory.
std::string read_gzip_file(const std::filesystem::path& path);

// Parses a set's XML; `set_folder` resolves relative sample paths.
AlsSet parse_als_xml(std::string_view xml, const std::filesystem::path& set_folder);

// Reads and parses a .als file.
AlsSet read_als(const std::filesystem::path& als_path);

} // namespace xfade::setmap
