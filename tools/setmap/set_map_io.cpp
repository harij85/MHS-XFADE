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

std::string strings_json(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) out += (i ? ", " : "") + q(items[i]);
    return out + "]";
}

std::string optional_num(const std::optional<double>& v) { return v ? num(*v) : "null"; }

std::string style_q(transition::Strategy s) { return q(transition::strategy_name(s)); }

std::string one_decimal(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f", v);
    return b;
}

} // namespace

std::string to_json(const SetMap& map, const SetSource& source, const SetMapConfig& config) {
    const std::size_t k = map.model.k();
    std::ostringstream o;
    o << "{\n";
    o << "  \"setmap_version\": " << kSetMapVersion << ",\n";
    o << "  \"feature_schema\": " << features::kSchemaVersion << ",\n";
    o << "  \"order\": \"set\",\n";
    o << "  \"source\": {\"kind\": " << q(source.kind) << ", \"path\": " << q(source.path.string())
      << ", \"clips\": " << source.clips << ", \"songs_listed\": " << source.songs_listed << ", \"stem_selection\": "
      << q(source.stem_selection) << ", \"missing\": " << paths_json(source.missing) << ", \"skipped\": "
      << strings_json(source.skipped) << "},\n";
    o << "  \"config\": {\"edge_seconds\": " << num(config.edge_seconds) << ", \"audible_db\": " << num(config.audible_db)
      << ", \"variance_share\": " << num(config.variance_share) << ", \"tempo_weight\": " << num(config.tempo_weight)
      << ", \"min_valid_tempo_share\": " << num(config.min_valid_tempo_share) << ", \"tempo_disagreement\": "
      << num(config.tempo_disagreement) << ", \"style_t02_gap\": " << num(kStyleT02Gap) << ", \"predict_live\": "
      << (config.predict_live ? "true" : "false") << "},\n";
    o << "  \"model\": {\"file\": \"set_model.txt\", \"components\": " << k << ", \"frames_per_song\": "
      << map.frames_per_track << ", \"explained\": " << num(map.model.cumulative_explained(k))
      << ", \"median_pair_distance\": " << num(map.median_distance) << "},\n";

    o << "  \"songs\": [\n";
    for (std::size_t i = 0; i < map.tracks.size(); ++i) {
        const auto& t = map.tracks[i];
        o << "    {\"index\": " << i << ", \"name\": " << q(t.name) << ", \"file\": " << q(t.file.string())
          << ", \"sample_rate\": " << num(t.sample_rate) << ", \"duration_s\": " << num(t.duration_s)
          << ", \"audible_start_s\": " << num(t.audible_start_s) << ", \"audible_end_s\": " << num(t.audible_end_s)
          << ",\n     \"tempo\": {\"bpm\": " << tempo_or_null(t.effective_tempo_valid(), t.effective_bpm())
          << ", \"source\": " << q(t.set_bpm ? t.tempo_source : (t.tempo_valid ? "heard" : "none")) << ", \"set\": "
          << optional_num(t.set_bpm) << ", \"heard\": " << tempo_or_null(t.tempo_valid, t.bpm) << ", \"heard_estimate\": "
          << num(t.bpm) << ", \"heard_confidence\": " << num(t.tempo_confidence) << ", \"disagrees\": "
          << (t.tempo_disagrees ? "true" : "false") << ", \"relation\": " << q(t.tempo_relation) << "},\n"
          << "     \"energy_db\": " << num(t.energy_db) << ", \"body_db\": " << num(t.body_db) << ", \"key\": " << q(t.key)
          << ", \"key_strength\": " << num(t.key_strength) << ",\n     \"centroid\": " << vec(t.centroid, k)
          << ", \"spread\": " << vec(t.spread, k) << ", \"spread_rms\": " << num(t.spread_rms) << ",\n     \"intro\": "
          << edge_json(t.intro, k) << ",\n     \"outro\": " << edge_json(t.outro, k) << ",\n     \"stems\": [";
        for (std::size_t s = 0; s < t.stems.size(); ++s) {
            const auto& st = t.stems[s];
            o << (s ? ",\n       " : "\n       ") << "{\"name\": " << q(st.name) << ", \"file\": " << q(st.file.string())
              << ", \"offset_s\": " << num(st.offset_s) << ", \"share\": " << num(st.share) << ", \"energy_db\": "
              << num(st.energy_db) << ", \"intro_rms_db\": " << num(st.intro_rms_db) << ", \"outro_rms_db\": "
              << num(st.outro_rms_db) << ", \"onset_density\": " << num(st.onset_density) << ", \"centroid_hz\": "
              << num(st.centroid_hz) << ", \"bpm\": " << tempo_or_null(st.tempo_valid, st.bpm) << "}";
        }
        o << "],\n     \"notes\": " << strings_json(t.notes) << "}" << (i + 1 < map.tracks.size() ? "," : "") << "\n";
    }
    o << "  ],\n";

    o << "  \"transitions\": [\n";
    for (std::size_t i = 0; i < map.transitions.size(); ++i) {
        const auto& t = map.transitions[i];
        const auto& p = map.pairs[t.pair];
        o << "    {\"from\": " << t.from << ", \"to\": " << t.to << ", \"style\": " << style_q(p.style)
          << ", \"style_heard\": " << style_q(p.style_heard);
        if (p.style_live) o << ", \"style_live\": " << style_q(*p.style_live);
        o << ", \"cost\": " << num(p.cost) << ", \"latent_term\": " << num(p.latent_term) << ", \"tempo_gap\": "
          << (p.tempo_gap < 0.0 ? "null" : num(p.tempo_gap)) << ",\n     \"warnings\": " << strings_json(t.warnings)
          << ",\n     \"alternatives\": [";
        for (std::size_t a = 0; a < t.alternatives.size(); ++a) {
            const auto& alt = map.pairs[t.alternatives[a]];
            o << (a ? ", " : "") << "{\"to\": " << alt.to << ", \"style\": " << style_q(alt.style) << ", \"cost\": " << num(alt.cost)
              << "}";
        }
        o << "]}" << (i + 1 < map.transitions.size() ? "," : "") << "\n";
    }
    o << "  ],\n  \"total_cost\": " << num(map.total_cost) << ",\n";

    o << "  \"pairs\": [\n";
    for (std::size_t i = 0; i < map.pairs.size(); ++i) {
        const auto& p = map.pairs[i];
        o << "    {\"from\": " << p.from << ", \"to\": " << p.to << ", \"latent_distance\": " << num(p.latent_distance)
          << ", \"tempo_gap\": " << (p.tempo_gap < 0.0 ? "null" : num(p.tempo_gap)) << ", \"latent_term\": "
          << num(p.latent_term) << ", \"tempo_term\": " << num(p.tempo_term) << ", \"cost\": " << num(p.cost)
          << ", \"style\": " << style_q(p.style) << ", \"style_heard\": " << style_q(p.style_heard);
        if (p.style_live) o << ", \"style_live\": " << style_q(*p.style_live);
        o << "}" << (i + 1 < map.pairs.size() ? "," : "") << "\n";
    }
    o << "  ]\n}\n";
    return o.str();
}

std::string to_playlist_text(const SetMap& map) {
    std::ostringstream o;
    const auto tempo = [](const TrackSummary& t) {
        std::string s;
        if (t.set_bpm) {
            s = one_decimal(*t.set_bpm) + " BPM (" + t.tempo_source + "; heard " +
                (t.tempo_valid ? one_decimal(t.bpm) : std::string("no steady tempo")) + ")";
        } else {
            s = t.tempo_valid ? one_decimal(t.bpm) + " BPM (heard)" : "no steady tempo";
        }
        return s;
    };
    const auto style = [](transition::Strategy s) {
        return std::string(transition::strategy_name(s)) + " " + style_description(s);
    };
    o << "XFADE set map v" << kSetMapVersion << ": " << map.tracks.size() << " songs in the set's order (nothing is reordered)\n\n";
    for (std::size_t i = 0; i < map.tracks.size(); ++i) {
        const auto& t = map.tracks[i];
        o << i + 1 << ". " << t.name << "  " << tempo(t) << ", intro " << features::section_name(t.intro.dominant)
          << ", outro " << features::section_name(t.outro.dominant) << "\n";
        if (t.stems.size() > 1) {
            o << "   stems:";
            for (std::size_t s = 0; s < t.stems.size(); ++s)
                o << (s ? "," : "") << ' ' << t.stems[s].name << " " << static_cast<int>(std::lround(100.0 * t.stems[s].share)) << "%";
            o << "\n";
        }
        for (const auto& note : t.notes) o << "   note: " << note << "\n";
        if (i < map.transitions.size()) {
            const auto& tr = map.transitions[i];
            const auto& p = map.pairs[tr.pair];
            o << "   -> " << map.tracks[tr.to].name << ": " << style(p.style);
            if (p.style_heard != p.style) o << " (with heard tempos: " << transition::strategy_name(p.style_heard) << ")";
            if (p.style_live) o << " (live Auto at the edges: " << transition::strategy_name(*p.style_live) << ")";
            o << ", smoothness cost " << one_decimal(p.cost) << "\n";
            for (const auto& w : tr.warnings) o << "      ! " << w << "\n";
            if (!tr.alternatives.empty()) {
                o << "      smoother next songs (not applied):";
                for (std::size_t a = 0; a < tr.alternatives.size(); ++a) {
                    const auto& alt = map.pairs[tr.alternatives[a]];
                    o << (a ? ";" : "") << ' ' << map.tracks[alt.to].name << " (" << transition::strategy_name(alt.style)
                      << ", " << one_decimal(alt.cost) << ")";
                }
                o << "\n";
            }
        }
    }
    o << "\nTotal smoothness cost " << one_decimal(map.total_cost) << " (lower is smoother; 1.0 is a typical jump in this set)\n";
    return o.str();
}

std::string clips_tsv(const AlsSet& set) {
    std::ostringstream o;
    o << "location\ttrack_index\ttrack\tscene_index\tscene\tscene_tempo\tclip\ttime_beats\twarped\texists\tfile\n";
    for (const auto& c : set.clips)
        o << location_name(c.location) << '\t' << c.track_index << '\t' << c.track_name << '\t' << c.scene_index << '\t'
          << c.scene_name << '\t' << (c.scene_tempo ? format_number(*c.scene_tempo) : "") << '\t' << c.clip_name << '\t'
          << format_number(c.time_beats) << '\t' << (c.warped ? 1 : 0) << '\t' << (c.exists ? 1 : 0) << '\t' << c.file.string() << '\n';
    return o.str();
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out << text;
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

} // namespace xfade::setmap
