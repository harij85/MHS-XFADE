#include "set_map_io.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "xfade/features/feature_schema.hpp"

namespace xfade::setmap {

std::string format_number(double v) {
    if (!std::isfinite(v)) return "null";
    if (v == 0.0) return "0"; // also folds -0
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.6g", v);
    return buffer;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                out += b;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

namespace {

std::string q(const std::string& s) { return "\"" + json_escape(s) + "\""; }
std::string num(double v) { return format_number(v); }

std::string vec(const latent::LatentVector& v, std::size_t k) {
    std::string out = "[";
    for (std::size_t c = 0; c < k; ++c) out += (c ? ", " : "") + num(v[c]);
    return out + "]";
}

std::string tempo_or_null(bool valid, double bpm) { return valid ? num(bpm) : "null"; }

std::string edge_json(const EdgeProfile& e, std::size_t k) {
    std::ostringstream o;
    o << "{\"start_s\": " << num(e.start_s) << ", \"end_s\": " << num(e.end_s) << ", \"section\": "
      << q(features::section_name(e.dominant)) << ", \"mean_rms_db\": " << num(e.mean_rms_db)
      << ", \"bpm\": " << tempo_or_null(e.tempo_valid, e.bpm) << ", \"centroid\": " << vec(e.centroid, k) << "}";
    return o.str();
}

std::string paths_json(const std::vector<std::filesystem::path>& paths) {
    std::string out = "[";
    for (std::size_t i = 0; i < paths.size(); ++i) out += (i ? ", " : "") + q(paths[i].string());
    return out + "]";
}

} // namespace

std::string to_json(const SetMap& map, const SetSource& source, const SetMapConfig& config) {
    const std::size_t k = map.model.k();
    std::ostringstream o;
    o << "{\n";
    o << "  \"setmap_version\": " << kSetMapVersion << ",\n";
    o << "  \"feature_schema\": " << features::kSchemaVersion << ",\n";
    o << "  \"source\": {\"kind\": " << q(source.kind) << ", \"path\": " << q(source.path.string())
      << ", \"clips\": " << source.clips << ", \"files_listed\": " << source.files_listed
      << ", \"missing\": " << paths_json(source.missing) << ", \"failed\": " << paths_json(source.failed) << "},\n";
    o << "  \"config\": {\"edge_seconds\": " << num(config.edge_seconds) << ", \"audible_db\": " << num(config.audible_db)
      << ", \"variance_share\": " << num(config.variance_share) << ", \"tempo_weight\": " << num(config.tempo_weight)
      << ", \"min_valid_tempo_share\": " << num(config.min_valid_tempo_share) << ", \"style_t02_gap\": "
      << num(kStyleT02Gap) << "},\n";
    o << "  \"model\": {\"file\": \"set_model.txt\", \"components\": " << k << ", \"frames_per_track\": "
      << map.frames_per_track << ", \"explained\": " << num(map.model.cumulative_explained(k))
      << ", \"median_pair_distance\": " << num(map.median_distance) << "},\n";

    o << "  \"tracks\": [\n";
    for (std::size_t i = 0; i < map.tracks.size(); ++i) {
        const auto& t = map.tracks[i];
        o << "    {\"index\": " << i << ", \"name\": " << q(t.name) << ", \"file\": " << q(t.file.string())
          << ", \"sample_rate\": " << num(t.sample_rate) << ", \"duration_s\": " << num(t.duration_s)
          << ", \"audible_start_s\": " << num(t.audible_start_s) << ", \"audible_end_s\": " << num(t.audible_end_s)
          << ",\n     \"bpm\": " << tempo_or_null(t.tempo_valid, t.bpm) << ", \"bpm_estimate\": " << num(t.bpm)
          << ", \"tempo_confidence\": " << num(t.tempo_confidence) << ", \"energy_db\": " << num(t.energy_db)
          << ", \"body_db\": " << num(t.body_db) << ", \"key\": " << q(t.key) << ", \"key_strength\": "
          << num(t.key_strength) << ",\n     \"centroid\": " << vec(t.centroid, k) << ", \"spread\": "
          << vec(t.spread, k) << ", \"spread_rms\": " << num(t.spread_rms) << ",\n     \"intro\": "
          << edge_json(t.intro, k) << ",\n     \"outro\": " << edge_json(t.outro, k) << "}"
          << (i + 1 < map.tracks.size() ? "," : "") << "\n";
    }
    o << "  ],\n";

    o << "  \"pairs\": [\n";
    for (std::size_t i = 0; i < map.pairs.size(); ++i) {
        const auto& p = map.pairs[i];
        o << "    {\"from\": " << p.from << ", \"to\": " << p.to << ", \"latent_distance\": " << num(p.latent_distance)
          << ", \"tempo_gap\": " << (p.tempo_gap < 0.0 ? "null" : num(p.tempo_gap)) << ", \"latent_term\": "
          << num(p.latent_term) << ", \"tempo_term\": " << num(p.tempo_term) << ", \"cost\": " << num(p.cost)
          << ", \"style\": " << q(transition::strategy_name(p.style)) << "}" << (i + 1 < map.pairs.size() ? "," : "")
          << "\n";
    }
    o << "  ],\n";

    o << "  \"playlist\": {\"order\": [";
    for (std::size_t i = 0; i < map.playlist.size(); ++i) o << (i ? ", " : "") << map.playlist[i];
    o << "], \"cost\": " << num(map.playlist_cost) << ", \"exact\": " << (map.playlist_exact ? "true" : "false")
      << ", \"given_order_cost\": " << num(map.given_order_cost) << "},\n";

    o << "  \"suggestions\": [\n";
    for (std::size_t a = 0; a < map.suggestions.size(); ++a) {
        o << "    {\"from\": " << a << ", \"next\": [";
        for (std::size_t s = 0; s < map.suggestions[a].size(); ++s) {
            const auto& p = map.pairs[map.suggestions[a][s]];
            o << (s ? ", " : "") << "{\"to\": " << p.to << ", \"cost\": " << num(p.cost) << ", \"style\": "
              << q(transition::strategy_name(p.style)) << "}";
        }
        o << "]}" << (a + 1 < map.suggestions.size() ? "," : "") << "\n";
    }
    o << "  ]\n}\n";
    return o.str();
}

std::string to_playlist_text(const SetMap& map) {
    std::ostringstream o;
    const auto bpm = [](const TrackSummary& t) { return t.tempo_valid ? format_number(t.bpm) + " BPM" : "no steady tempo"; };
    o << "XFADE set map v" << kSetMapVersion << " (FeatureSchema v" << features::kSchemaVersion << "), "
      << map.tracks.size() << " tracks, " << map.model.k() << " latent components\n\n";
    o << "Playlist (cost " << format_number(map.playlist_cost) << (map.playlist_exact ? ", exact" : ", heuristic")
      << "; input order costs " << format_number(map.given_order_cost) << "):\n";
    for (std::size_t i = 0; i < map.playlist.size(); ++i) {
        const auto& t = map.tracks[map.playlist[i]];
        o << "  " << i + 1 << ". " << t.name << "  (" << bpm(t) << ", " << t.key << ", intro "
          << features::section_name(t.intro.dominant) << ", outro " << features::section_name(t.outro.dominant) << ")\n";
        if (i + 1 < map.playlist.size()) {
            const auto& p = map.pair(map.playlist[i], map.playlist[i + 1]);
            o << "       -> " << transition::strategy_name(p.style) << ", cost " << format_number(p.cost)
              << " (latent " << format_number(p.latent_term) << ", tempo " << format_number(p.tempo_term) << ")\n";
        }
    }
    o << "\nNext-track suggestions:\n";
    for (std::size_t a = 0; a < map.suggestions.size(); ++a) {
        o << "  " << map.tracks[a].name << ":";
        for (std::size_t s = 0; s < map.suggestions[a].size(); ++s) {
            const auto& p = map.pairs[map.suggestions[a][s]];
            o << (s ? ";" : "") << ' ' << map.tracks[p.to].name << " (" << transition::strategy_name(p.style) << ", "
              << format_number(p.cost) << ")";
        }
        o << '\n';
    }
    return o.str();
}

std::string clips_tsv(const AlsSet& set) {
    std::ostringstream o;
    o << "location\ttrack_index\ttrack\tscene_index\tscene\tscene_tempo\tclip\twarped\texists\tfile\n";
    for (const auto& c : set.clips)
        o << location_name(c.location) << '\t' << c.track_index << '\t' << c.track_name << '\t' << c.scene_index << '\t'
          << c.scene_name << '\t' << (c.scene_tempo ? format_number(*c.scene_tempo) : "") << '\t' << c.clip_name << '\t'
          << (c.warped ? 1 : 0) << '\t' << (c.exists ? 1 : 0) << '\t' << c.file.string() << '\n';
    return o.str();
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out << text;
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

} // namespace xfade::setmap
