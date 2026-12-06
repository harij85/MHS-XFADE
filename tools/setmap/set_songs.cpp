#include "set_songs.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace xfade::setmap {

namespace {

std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (;;) {
        const auto at = s.find(sep, start);
        out.emplace_back(s.substr(start, at == std::string_view::npos ? std::string_view::npos : at - start));
        if (at == std::string_view::npos) return out;
        start = at + 1;
    }
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

StemSpec make_stem(const std::string& name, const std::string& path, const fs::path& base, double offset) {
    StemSpec stem;
    stem.file = fs::path(path).is_absolute() ? fs::path(path) : (base / path).lexically_normal();
    stem.name = name.empty() ? stem.file.stem().string() : name;
    stem.offset_s = offset;
    std::error_code ec;
    stem.exists = fs::is_regular_file(stem.file, ec);
    return stem;
}

double number(const std::string& s, std::size_t line) {
    try {
        std::size_t used = 0;
        const double v = std::stod(s, &used);
        if (used == s.size()) return v;
    } catch (const std::exception&) {
    }
    throw std::runtime_error("manifest line " + std::to_string(line) + ": not a number: " + s);
}

} // namespace

std::vector<SongSpec> parse_manifest(std::string_view text, const fs::path& base_dir) {
    std::vector<SongSpec> songs;
    bool in_song = false; // inside a `song` block (stems/tempo/select attach to it)
    std::size_t line_no = 0;
    std::istringstream in{std::string(text)};
    std::string line;
    while (std::getline(in, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (trim(line).empty() || trim(line)[0] == '#') continue;
        auto fields = split(line, '\t');
        for (auto& f : fields) f = trim(f);
        const std::string key = lower(fields[0]);
        const auto need = [&](std::size_t n) {
            if (fields.size() < n) throw std::runtime_error("manifest line " + std::to_string(line_no) + ": " + key + " needs " + std::to_string(n - 1) + " field(s)");
        };
        const auto current = [&]() -> SongSpec& {
            if (!in_song) throw std::runtime_error("manifest line " + std::to_string(line_no) + ": " + key + " before any song");
            return songs.back();
        };
        if (key == "song") {
            need(2);
            songs.push_back({});
            songs.back().name = fields[1];
            in_song = true;
        } else if (key == "tempo") {
            need(2);
            current().set_tempo = number(fields[1], line_no);
            current().tempo_source = fields.size() > 2 && !fields[2].empty() ? fields[2] : "manifest";
        } else if (key == "select") {
            need(2);
            current().select = fields[1];
        } else if (key == "stem") {
            need(3);
            const double offset = fields.size() > 3 && !fields[3].empty() ? number(fields[3], line_no) : 0.0;
            current().stems.push_back(make_stem(fields[1], fields[2], base_dir, offset));
        } else {
            // The earlier format: "path" or "name<TAB>path" is a one-stem song.
            const bool named = fields.size() >= 2;
            SongSpec song;
            song.stems.push_back(make_stem("", named ? fields[1] : fields[0], base_dir, 0.0));
            song.name = named ? fields[0] : song.stems[0].name;
            song.stems[0].name = song.name;
            songs.push_back(std::move(song));
            in_song = false;
        }
    }
    return songs;
}

std::vector<SongSpec> read_manifest(const fs::path& manifest) {
    std::ifstream in(manifest, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + manifest.string());
    std::ostringstream text;
    text << in.rdbuf();
    return parse_manifest(text.str(), manifest.parent_path());
}

std::vector<SongSpec> songs_from_als(const AlsSet& set) {
    std::vector<SongSpec> songs;
    // Session: one song per scene with audio clips, in scene order; stems in track order.
    std::map<int, std::vector<const AlsClip*>> by_scene;
    for (const auto& c : set.clips)
        if (c.location == ClipLocation::Session && c.scene_index >= 0) by_scene[c.scene_index].push_back(&c);
    for (const auto& [scene, clips] : by_scene) {
        SongSpec song;
        const auto& s = set.scenes[static_cast<std::size_t>(scene)];
        song.name = s.name.empty() ? "Scene " + std::to_string(scene + 1) : s.name;
        if (s.tempo) {
            song.set_tempo = s.tempo;
            song.tempo_source = "scene";
        }
        auto ordered = clips;
        std::stable_sort(ordered.begin(), ordered.end(), [](const AlsClip* a, const AlsClip* b) { return a->track_index < b->track_index; });
        for (const auto* c : ordered) song.stems.push_back({c->track_name, c->file, 0.0, c->exists});
        songs.push_back(std::move(song));
    }
    // Arrangement: one song per locator section holding arrangement clips (take lanes are comping
    // material, not the performance).
    for (std::size_t i = 0; i < set.locators.size(); ++i) {
        const double start = set.locators[i].time_beats;
        const double end = i + 1 < set.locators.size() ? set.locators[i + 1].time_beats : 1e300;
        SongSpec song;
        song.name = set.locators[i].name.empty() ? "Locator " + std::to_string(i + 1) : set.locators[i].name;
        const auto tempo = set.has_tempo_automation() ? set.tempo_at(start) : std::nullopt;
        if (tempo) {
            song.set_tempo = tempo;
            song.tempo_source = "arrangement";
        }
        std::vector<const AlsClip*> clips;
        for (const auto& c : set.clips)
            if (c.location == ClipLocation::Arrangement && c.time_beats >= start && c.time_beats < end) clips.push_back(&c);
        std::stable_sort(clips.begin(), clips.end(), [](const AlsClip* a, const AlsClip* b) { return a->track_index < b->track_index; });
        // Offsets in seconds need a tempo; the set tempo stands in when the section has none of its own.
        const double bpm = tempo.value_or(set.set_tempo.value_or(120.0));
        for (const auto* c : clips) song.stems.push_back({c->track_name, c->file, (c->time_beats - start) * 60.0 / bpm, c->exists});
        if (!song.stems.empty()) songs.push_back(std::move(song));
    }
    return songs;
}

std::vector<StemSpec> select_stems(const SongSpec& song, const std::string& global, std::vector<std::string>& unmatched) {
    const std::string selection = song.select ? *song.select : global;
    if (trim(selection).empty()) return song.stems;
    std::vector<bool> chosen(song.stems.size(), false);
    for (auto token : split(selection, ',')) {
        token = trim(token);
        if (token.empty()) continue;
        bool hit = false;
        const bool numeric = std::all_of(token.begin(), token.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
        if (numeric) {
            const auto i = static_cast<std::size_t>(std::stoul(token));
            if (i < song.stems.size()) chosen[i] = hit = true;
        }
        for (std::size_t i = 0; i < song.stems.size(); ++i)
            if (lower(song.stems[i].name) == lower(token)) chosen[i] = hit = true;
        if (!hit) unmatched.push_back(token);
    }
    std::vector<StemSpec> out;
    for (std::size_t i = 0; i < song.stems.size(); ++i)
        if (chosen[i]) out.push_back(song.stems[i]);
    return out;
}

} // namespace xfade::setmap
