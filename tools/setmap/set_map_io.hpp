#pragma once

// SetMap output — the set map as text files, readable without new dependencies (Sprint 7S).
//
//   setmap.json   versioned ("setmap_version": 2, "feature_schema": 1): source, songs in the set's order
//                 (set and heard tempo, energy, key, intro/outro, latent centroid/spread, stems), the
//                 transitions in that order (styles, cost, warnings, alternatives never applied), every
//                 ordered pair, and missing or skipped items. A change of meaning bumps setmap_version
//                 (v2: the set's order is kept; songs are made of stems; set tempos).
//   playlist.txt  the same, for people: plain words, one song after another.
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
    std::size_t songs_listed = 0;
    std::string stem_selection;             // the global selection ("" = all stems)
    std::vector<std::filesystem::path> missing; // stems referenced but not on disk
    std::vector<std::string> skipped;       // songs left out, with the reason
};

std::string format_number(double v);        // deterministic short number ("126.1", "0", "null")
std::string json_escape(const std::string& s);

std::string to_json(const SetMap& map, const SetSource& source, const SetMapConfig& config);
std::string to_playlist_text(const SetMap& map);
std::string clips_tsv(const AlsSet& set);

// Writes `text` to `path` exactly (binary). Throws std::runtime_error on failure.
void write_text(const std::filesystem::path& path, const std::string& text);

} // namespace xfade::setmap
