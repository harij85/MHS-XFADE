#include "als_reader.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <stdexcept>

#include "xml_tree.hpp"

namespace fs = std::filesystem;

namespace xfade::setmap {

const char* location_name(ClipLocation location) noexcept {
    switch (location) {
    case ClipLocation::Session: return "session";
    case ClipLocation::Arrangement: return "arrangement";
    case ClipLocation::TakeLane: return "take_lane";
    case ClipLocation::Other: return "other";
    }
    return "?";
}

std::size_t AlsSet::count(ClipLocation location) const {
    return static_cast<std::size_t>(
        std::count_if(clips.begin(), clips.end(), [&](const AlsClip& c) { return c.location == location; }));
}

std::size_t AlsSet::missing_clips() const {
    return static_cast<std::size_t>(std::count_if(clips.begin(), clips.end(), [](const AlsClip& c) { return !c.exists; }));
}

std::vector<fs::path> AlsSet::unique_files() const {
    std::vector<fs::path> out;
    std::set<std::string> seen;
    for (const auto& c : clips)
        if (!c.file.empty() && seen.insert(c.file.string()).second) out.push_back(c.file);
    return out;
}

std::vector<fs::path> AlsSet::unique_existing_files() const {
    std::vector<fs::path> out;
    std::set<std::string> seen;
    for (const auto& c : clips)
        if (c.exists && seen.insert(c.file.string()).second) out.push_back(c.file);
    return out;
}

std::optional<double> AlsSet::tempo_at(double beats) const {
    if (tempo_automation.empty()) return set_tempo;
    if (beats <= tempo_automation.front().time_beats) return tempo_automation.front().bpm;
    for (std::size_t i = 1; i < tempo_automation.size(); ++i) {
        const auto& a = tempo_automation[i - 1];
        const auto& b = tempo_automation[i];
        if (beats <= b.time_beats) {
            const double span = b.time_beats - a.time_beats;
            return span > 0.0 ? a.bpm + (b.bpm - a.bpm) * (beats - a.time_beats) / span : b.bpm;
        }
    }
    return tempo_automation.back().bpm;
}

std::optional<double> bpm_in_name(std::string_view name) {
    std::string lower(name);
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (std::size_t at = lower.find("bpm"); at != std::string::npos; at = lower.find("bpm", at + 1)) {
        std::size_t end = at;
        while (end > 0 && lower[end - 1] == ' ') --end;
        std::size_t start = end;
        while (start > 0 && (std::isdigit(static_cast<unsigned char>(lower[start - 1])) || lower[start - 1] == '.')) --start;
        if (start == end) continue;
        try {
            const double v = std::stod(lower.substr(start, end - start));
            if (v >= 20.0 && v <= 999.0) return v;
        } catch (const std::exception&) {
        }
    }
    return std::nullopt;
}

std::string read_gzip_file(const fs::path& path) {
    gzFile f = gzopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open " + path.string());
    std::string out;
    char buffer[1 << 16];
    for (;;) {
        const int n = gzread(f, buffer, sizeof buffer);
        if (n < 0) {
            int code = 0;
            const std::string why = gzerror(f, &code);
            gzclose(f);
            throw std::runtime_error("cannot decompress " + path.string() + ": " + why);
        }
        if (n == 0) break;
        out.append(buffer, static_cast<std::size_t>(n));
    }
    gzclose(f);
    return out;
}

namespace {

std::optional<double> parse_number(const std::string& s) {
    try {
        std::size_t used = 0;
        const double v = std::stod(s, &used);
        if (used == 0) return std::nullopt;
        return v;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool is_track(std::string_view name) {
    return name == "AudioTrack" || name == "MidiTrack" || name == "GroupTrack" || name == "ReturnTrack" ||
           name == "MainTrack" || name == "MasterTrack" || name == "PreHearTrack";
}

const XmlElement* track_of(const XmlElement& e) {
    for (const XmlElement* a = e.parent; a; a = a->parent)
        if (is_track(a->name)) return a;
    return nullptr;
}

std::string track_name(const XmlElement& track) {
    std::string n = track.value_at("Name/EffectiveName");
    if (n.empty()) n = track.value_at("Name/UserName");
    return n;
}

// The outer ClipSlot (the one that is a direct child of ClipSlotList), or nullptr.
const XmlElement* session_slot_of(const XmlElement& e) {
    for (const XmlElement* a = e.parent; a; a = a->parent)
        if (a->name == "ClipSlot" && a->parent && a->parent->name == "ClipSlotList") return a;
    return nullptr;
}

ClipLocation location_of(const XmlElement& clip) {
    if (session_slot_of(clip)) return ClipLocation::Session;
    if (clip.ancestor("TakeLanes")) return ClipLocation::TakeLane;
    if (clip.ancestor("ArrangerAutomation")) return ClipLocation::Arrangement;
    return ClipLocation::Other;
}

int index_in_parent(const XmlElement& e) {
    if (!e.parent) return -1;
    int i = 0;
    for (const auto& c : e.parent->children) {
        if (c.get() == &e) return i;
        if (c->name == e.name) ++i;
    }
    return -1;
}

void resolve_file(const XmlElement& clip, const fs::path& set_folder, AlsClip& out) {
    const XmlElement* ref = clip.path("SampleRef/FileRef");
    if (!ref) return;
    out.relative_path = ref->value_at("RelativePath");
    out.absolute_path = ref->value_at("Path");
    std::error_code ec;
    if (!out.relative_path.empty()) {
        const fs::path rel = (set_folder / out.relative_path).lexically_normal();
        if (fs::is_regular_file(rel, ec)) {
            out.file = rel;
            out.exists = true;
            return;
        }
        out.file = rel;
    }
    if (!out.absolute_path.empty()) {
        const fs::path abs = fs::path(out.absolute_path).lexically_normal();
        if (fs::is_regular_file(abs, ec)) {
            out.file = abs;
            out.exists = true;
            return;
        }
        if (out.file.empty()) out.file = abs;
    }
}

} // namespace

AlsSet parse_als_xml(std::string_view xml, const fs::path& set_folder) {
    const auto root = parse_xml(xml);
    if (root->name != "Ableton") throw std::runtime_error("not an Ableton Live set (root <" + root->name + ">)");
    const XmlElement* live_set = root->child("LiveSet");
    if (!live_set) throw std::runtime_error("not an Ableton Live set (no <LiveSet>)");

    AlsSet set;
    set.creator = root->attribute("Creator");

    // Scenes, in order. A scene's tempo counts only when the performer switched it on.
    std::map<std::string, int> scene_by_id;
    if (const XmlElement* scenes = live_set->child("Scenes")) {
        for (const auto& s : scenes->children) {
            if (s->name != "Scene") continue;
            AlsScene scene;
            scene.id = s->attribute("Id");
            scene.name = s->value_at("Name");
            if (s->value_at("IsTempoEnabled") == "true") scene.tempo = parse_number(s->value_at("Tempo"));
            if (!scene.tempo) scene.tempo = bpm_in_name(scene.name);
            scene_by_id.emplace(scene.id, static_cast<int>(set.scenes.size()));
            set.scenes.push_back(std::move(scene));
        }
    }

    // The set's own tempo: the main (Live 12) or master (earlier) track's Tempo/Manual, and its
    // automation: the envelope whose PointeeId is the Tempo's AutomationTarget Id.
    for (const char* main_name : {"MainTrack", "MasterTrack"}) {
        const XmlElement* main = live_set->child(main_name);
        if (!main || set.set_tempo) continue;
        std::string tempo_target;
        for_each_element(*main, [&](const XmlElement& e) {
            if (!set.set_tempo && e.name == "Tempo" && e.child("Manual")) {
                set.set_tempo = parse_number(e.value_at("Manual"));
                if (const XmlElement* t = e.child("AutomationTarget")) tempo_target = t->attribute("Id");
            }
        });
        const XmlElement* envelopes = main->path("AutomationEnvelopes/Envelopes");
        if (!envelopes || tempo_target.empty()) continue;
        for (const auto& env : envelopes->children) {
            if (env->value_at("EnvelopeTarget/PointeeId") != tempo_target) continue;
            if (const XmlElement* events = env->path("Automation/Events"))
                for (const auto& ev : events->children) {
                    const auto time = parse_number(ev->attribute("Time"));
                    const auto bpm = parse_number(ev->attribute("Value"));
                    if (ev->name == "FloatEvent" && time && bpm) set.tempo_automation.push_back({std::max(0.0, *time), *bpm});
                }
        }
        std::stable_sort(set.tempo_automation.begin(), set.tempo_automation.end(),
                         [](const TempoPoint& a, const TempoPoint& b) { return a.time_beats < b.time_beats; });
    }

    // Locators (arrangement cue points).
    if (const XmlElement* locators = live_set->path("Locators/Locators")) {
        for (const auto& l : locators->children) {
            if (l->name != "Locator" && l->name != "CuePoint") continue;
            const auto time = parse_number(l->value_at("Time"));
            if (time) set.locators.push_back({l->value_at("Name"), *time});
        }
        std::stable_sort(set.locators.begin(), set.locators.end(),
                         [](const AlsLocator& a, const AlsLocator& b) { return a.time_beats < b.time_beats; });
    }

    // Track order, for a stable track index.
    std::map<const XmlElement*, int> track_index;
    if (const XmlElement* tracks = live_set->child("Tracks"))
        for (const auto& t : tracks->children) track_index.emplace(t.get(), static_cast<int>(track_index.size()));

    for_each_element(*live_set, [&](const XmlElement& e) {
        if (e.name != "AudioClip") return;
        AlsClip clip;
        clip.location = location_of(e);
        if (const XmlElement* track = track_of(e)) {
            clip.track_name = track_name(*track);
            const auto it = track_index.find(track);
            clip.track_index = it != track_index.end() ? it->second : -1;
        }
        if (const XmlElement* slot = session_slot_of(e)) {
            const auto it = scene_by_id.find(slot->attribute("Id"));
            clip.scene_index = it != scene_by_id.end() ? it->second : index_in_parent(*slot);
            if (clip.scene_index >= 0 && clip.scene_index < static_cast<int>(set.scenes.size())) {
                clip.scene_name = set.scenes[static_cast<std::size_t>(clip.scene_index)].name;
                clip.scene_tempo = set.scenes[static_cast<std::size_t>(clip.scene_index)].tempo;
            }
        }
        clip.clip_name = e.value_at("Name");
        clip.time_beats = parse_number(e.attribute("Time", "0")).value_or(0.0);
        clip.warped = e.value_at("IsWarped") == "true";
        resolve_file(e, set_folder, clip);
        set.clips.push_back(std::move(clip));
    });
    return set;
}

AlsSet read_als(const fs::path& als_path) {
    AlsSet set = parse_als_xml(read_gzip_file(als_path), als_path.parent_path());
    set.set_path = als_path;
    return set;
}

} // namespace xfade::setmap
