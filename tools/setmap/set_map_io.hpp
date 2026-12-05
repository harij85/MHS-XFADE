#pragma once

// SetMap output — the set map as text files, readable without new dependencies (Sprint 7S).
//
//   setmap.json   versioned ("setmap_version": 1, "feature_schema": 1): source, tracks (tempo,
//                 energy, key, intro/outro, latent centroid/spread), every ordered pair (latent
//                 distance, tempo gap, cost, style), the playlist and next-track suggestions, and any
//                 missing files. A change of meaning bumps setmap_version, never an in-place edit.
//   playlist.txt  the same playlist and suggestions for people.
//   clips.tsv     (ALS input) one row per audio clip: location, track, scene, scene tempo, file, exists.
//
// Deterministic: fixed field order, fixed number formatting ("%.6g" style, -0 printed as 0), no
// clocks or host names, so the same input gives byte-identical files.
// Host-side and offline only.

#include <filesystem>
#include <string>
#include <vector>

#include "als_reader.hpp"
#include "set_map.hpp"

namespace xfade::setmap {

// Where the set came from, for the record.
struct SetSource {
    std::string kind;                       // "als" or "manifest"
    std::filesystem::path path;
    std::size_t clips = 0;                  // ALS: audio clips listed
    std::size_t files_listed = 0;           // distinct files referenced
    std::vector<std::filesystem::path> missing; // referenced but not on disk
    std::vector<std::filesystem::path> failed;  // on disk but could not be analysed
};

std::string format_number(double v);        // deterministic short number ("126.1", "0", "null")
std::string json_escape(const std::string& s);

std::string to_json(const SetMap& map, const SetSource& source, const SetMapConfig& config);
std::string to_playlist_text(const SetMap& map);
std::string clips_tsv(const AlsSet& set);

// Writes `text` to `path` exactly (binary). Throws std::runtime_error on failure.
void write_text(const std::filesystem::path& path, const std::string& text);

} // namespace xfade::setmap
