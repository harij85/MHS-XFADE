#pragma once

// SetSongs — a set as the artist plays it: songs, in the set's order, each made of stems (Sprint 7S).
//
// The artist performs from stems spread across Live tracks, so XFADE's unit is a *song* (a session
// scene, or an arrangement section between two locators) and the stems (clips) it contains. The
// artist chooses which stems feed XFADE; the default is all of them. The set's order is never
// changed: it is the performance.
//
// Sources:
//   * a .als (songs_from_als): one song per scene that holds audio clips, in scene order, with the
//     scene tempo; then one song per locator section of the arrangement that holds arrangement clips,
//     with the tempo automation at the locator (only when the artist automates tempo). Arrangement
//     stems keep their offset from the locator, in seconds at that tempo.
//   * a manifest (parse_manifest), so the map works without the .als audio. Tab-separated, one item
//     per line, '#' comments and blank lines ignored, relative paths against the manifest's folder:
//         song<TAB>SPLIT
//         tempo<TAB>130[<TAB>scene]            optional: the set's tempo for this song (and where it came from)
//         select<TAB>KICK,BASS 1               optional: stems for XFADE (names or indexes)
//         stem<TAB>KICK<TAB>stems/kick.wav[<TAB>offset_s]
//     A line that is just a path, or "name<TAB>path", is a song with one stem (the earlier format).
//
// Stem selection (select_stems): a comma-separated list of stem names (case-insensitive, matched
// against the stem's track name) or 0-based stem indexes within the song. A song's own `select` line
// wins over the global selection. A song left with no stems is skipped and reported, never silently
// filled with stems the artist did not choose.
//
// Host-side and offline only.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "als_reader.hpp"

namespace xfade::setmap {

struct StemSpec {
    std::string name;               // the track's name (or the manifest's stem name)
    std::filesystem::path file;
    double offset_s = 0.0;          // where the stem starts within the song
    bool exists = false;
};

struct SongSpec {
    std::string name;
    std::optional<double> set_tempo;
    std::string tempo_source;       // "scene", "arrangement", "manifest" or "" (none)
    std::vector<StemSpec> stems;    // all stems of the song, in track order
    std::optional<std::string> select; // the song's own stem selection (manifest `select`)
};

std::vector<SongSpec> parse_manifest(std::string_view text, const std::filesystem::path& base_dir);
std::vector<SongSpec> read_manifest(const std::filesystem::path& manifest);

std::vector<SongSpec> songs_from_als(const AlsSet& set);

// The stems of `song` chosen by its own selection, else `global` (empty = all), in song order.
// Unknown names/indexes are reported in `unmatched`.
std::vector<StemSpec> select_stems(const SongSpec& song, const std::string& global, std::vector<std::string>& unmatched);

} // namespace xfade::setmap
