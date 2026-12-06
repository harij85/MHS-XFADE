#include "lighting_score.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>

#include "xml_tree.hpp"

namespace xfade::setmap {

double Envelope::value_at(double beats) const {
    if (points.empty()) return 0.0;
    // Last breakpoint at or before `beats` (so at a step's time the later value applies).
    const auto after = std::upper_bound(points.begin(), points.end(), beats,
                                        [](double b, const Breakpoint& p) { return b < p.beats; });
    if (after == points.begin()) return points.front().value;
    const auto at = std::prev(after);
    if (after == points.end()) return at->value;
    const double span = after->beats - at->beats;
    return span > 0.0 ? at->value + (after->value - at->value) * (beats - at->beats) / span : after->value;
}

bool Envelope::changes() const {
    for (const auto& p : points)
        if (p.value != points.front().value) return true;
    return false;
}

double ClipTiming::position(double beats) const {
    double p = start + beats;
    const double loop = loop_end - loop_start;
    if (loop_on && loop > 0.0 && p >= loop_end) p = loop_start + std::fmod(p - loop_start, loop);
    return p;
}

double ClipTiming::pass_beats() const { return std::max(0.0, loop_end - start); }

std::string note_name(int key) {
    static constexpr const char* kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (key < 0 || key > 127) return "?";
    return std::string(kNames[key % 12]) + std::to_string(key / 12 - 2);
}

namespace {

std::optional<double> number(const std::string& s) {
    try {
        std::size_t used = 0;
        const double v = std::stod(s, &used);
        return used ? std::optional<double>(v) : std::nullopt;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool is_track(std::string_view n) {
    return n == "AudioTrack" || n == "MidiTrack" || n == "GroupTrack" || n == "ReturnTrack";
}

bool is_plugin_device(std::string_view n) {
    return n == "AuPluginDevice" || n == "PluginDevice" || n == "Vst3PluginDevice" || n == "VstPluginDevice";
}

std::string track_name(const XmlElement& t) {
    std::string n = t.value_at("Name/EffectiveName");
    return n.empty() ? t.value_at("Name/UserName") : n;
}

std::string plugin_name(const XmlElement& device) {
    std::string name;
    for_each_element(device, [&](const XmlElement& e) {
        if (!name.empty()) return;
        if ((e.name == "AuPluginInfo" || e.name == "VstPluginInfo" || e.name == "Vst3PluginInfo") && e.child("Name"))
            name = e.value_at("Name");
        else if (e.name == "PlugName")
            name = e.attribute("Value");
    });
    return name;
}

// The outer ClipSlot of a session clip -> scene index (Scene Id match, else slot position).
int scene_of(const XmlElement& clip, const AlsSet& set) {
    for (const XmlElement* a = clip.parent; a; a = a->parent) {
        if (a->name != "ClipSlot" || !a->parent || a->parent->name != "ClipSlotList") continue;
        const std::string id = a->attribute("Id");
        for (std::size_t i = 0; i < set.scenes.size(); ++i)
            if (set.scenes[i].id == id) return static_cast<int>(i);
        int i = 0;
        for (const auto& c : a->parent->children) {
            if (c.get() == a) return i;
            ++i;
        }
    }
    return -1;
}

ClipLocation location_of(const XmlElement& clip) {
    for (const XmlElement* a = clip.parent; a; a = a->parent)
        if (a->name == "ClipSlot" && a->parent && a->parent->name == "ClipSlotList") return ClipLocation::Session;
    if (clip.ancestor("TakeLanes")) return ClipLocation::TakeLane;
    if (clip.ancestor("ArrangerAutomation")) return ClipLocation::Arrangement;
    return ClipLocation::Other;
}

Envelope read_events(const XmlElement* events) {
    Envelope env;
    if (!events) return env;
    for (const auto& ev : events->children) {
        if (ev->name != "FloatEvent") continue;
        const auto t = number(ev->attribute("Time"));
        const auto v = number(ev->attribute("Value"));
        if (t && v) env.points.push_back({std::max(*t, -1e6), *v}); // Live's "before the clip" point
    }
    std::stable_sort(env.points.begin(), env.points.end(), [](const Breakpoint& a, const Breakpoint& b) { return a.beats < b.beats; });
    return env;
}

struct Candidate {
    const XmlElement* track = nullptr;
    const XmlElement* device = nullptr;
};

} // namespace

LightingScore parse_lighting_xml(std::string_view xml, const AlsSet& set) {
    LightingScore score;
    const auto root = parse_xml(xml);
    const XmlElement* tracks = root->path("LiveSet/Tracks");
    if (!tracks) return score;

    // 1. The lighting track: by device first, then by name.
    Candidate pick;
    for (const auto& t : tracks->children) {
        if (!is_track(t->name) || pick.track) continue;
        for_each_element(*t, [&](const XmlElement& e) {
            if (!pick.track && is_plugin_device(e.name) && lower(plugin_name(e)).find("dmx") != std::string::npos) pick = {t.get(), &e};
        });
    }
    if (!pick.track) {
        for (const auto& t : tracks->children) {
            if (!is_track(t->name) || pick.track) continue;
            const std::string n = lower(track_name(*t));
            if (n.find("light") == std::string::npos && n.find("dmx") == std::string::npos) continue;
            for_each_element(*t, [&](const XmlElement& e) {
                if (!pick.track && is_plugin_device(e.name)) pick = {t.get(), &e};
            });
        }
    }

    if (pick.track) {
        score.found = true;
        score.track_name = track_name(*pick.track);
        score.device_name = plugin_name(*pick.device);
        int index = 0;
        for (const auto& t : tracks->children) {
            if (t.get() == pick.track) score.track_index = index;
            ++index;
        }
        std::map<std::string, std::size_t> by_target;
        for_each_element(*pick.device, [&](const XmlElement& e) {
            if (e.name != "PluginFloatParameter") return;
            DmxParam p;
            p.name = e.value_at("ParameterName");
            const auto ch = number(p.name);
            if (ch && std::all_of(p.name.begin(), p.name.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
                p.channel = static_cast<int>(*ch);
            p.visual_index = static_cast<int>(number(e.value_at("VisualIndex", "-1")).value_or(-1));
            if (const XmlElement* v = e.child("ParameterValue")) {
                p.manual = number(v->value_at("Manual", "0")).value_or(0.0);
                if (const XmlElement* at = v->child("AutomationTarget")) p.target_id = at->attribute("Id");
            }
            if (p.target_id.empty()) return;
            by_target.emplace(p.target_id, score.params.size());
            score.params.push_back(std::move(p));
        });
        if (const XmlElement* envs = pick.track->path("AutomationEnvelopes/Envelopes"))
            for (const auto& env : envs->children)
                if (by_target.count(env->value_at("EnvelopeTarget/PointeeId"))) ++score.track_envelopes;

        for_each_element(*pick.track, [&](const XmlElement& e) {
            if (e.name != "AudioClip" && e.name != "MidiClip") return;
            LightingClip clip;
            clip.name = e.value_at("Name");
            clip.location = location_of(e);
            clip.scene_index = clip.location == ClipLocation::Session ? scene_of(e, set) : -1;
            clip.time_beats = number(e.attribute("Time", "0")).value_or(0.0);
            clip.timing.loop_start = number(e.value_at("Loop/LoopStart", "0")).value_or(0.0);
            clip.timing.loop_end = number(e.value_at("Loop/LoopEnd", "0")).value_or(0.0);
            clip.timing.start = clip.timing.loop_start + number(e.value_at("Loop/StartRelative", "0")).value_or(0.0);
            clip.timing.loop_on = e.value_at("Loop/LoopOn") == "true";
            clip.envelopes.assign(score.params.size(), std::nullopt);
            if (const XmlElement* envs = e.path("Envelopes/Envelopes"))
                for (const auto& env : envs->children) {
                    const auto it = by_target.find(env->value_at("EnvelopeTarget/PointeeId"));
                    if (it == by_target.end()) continue;
                    clip.envelopes[it->second] = read_events(env->path("Automation/Events"));
                }
            score.clips.push_back(std::move(clip));
        });
    }

    // 2. The visual track: a MIDI track sending to an external port, else one named like visuals.
    const XmlElement* visual = nullptr;
    for (const auto& t : tracks->children)
        if (!visual && t->name == "MidiTrack" && t->value_at("DeviceChain/MidiOutputRouting/Target").rfind("MidiOut/External", 0) == 0)
            visual = t.get();
    for (const auto& t : tracks->children) {
        if (visual || t->name != "MidiTrack") continue;
        const std::string n = lower(track_name(*t));
        if (n.find("resolume") != std::string::npos || n.find("visual") != std::string::npos || n.find("vj") != std::string::npos)
            visual = t.get();
    }
    if (visual) {
        score.visual_track = track_name(*visual);
        const std::string upper = visual->value_at("DeviceChain/MidiOutputRouting/UpperDisplayString");
        const std::string lower_s = visual->value_at("DeviceChain/MidiOutputRouting/LowerDisplayString");
        score.visual_output = upper + (lower_s.empty() ? "" : " / " + lower_s);
        for_each_element(*visual, [&](const XmlElement& e) {
            if (e.name != "MidiClip" || location_of(e) != ClipLocation::Session) return;
            VisualNote first;
            first.scene_index = scene_of(e, set);
            first.clip_name = e.value_at("Name");
            bool any = false;
            for_each_element(e, [&](const XmlElement& kt) {
                if (kt.name != "KeyTrack") return;
                const int key = static_cast<int>(number(kt.value_at("MidiKey", "-1")).value_or(-1));
                if (const XmlElement* notes = kt.child("Notes"))
                    for (const auto& n : notes->children) {
                        const double t = number(n->attribute("Time", "0")).value_or(0.0);
                        if (!any || t < first.time_beats || (t == first.time_beats && key < first.key)) {
                            first.time_beats = t;
                            first.key = key;
                            any = true;
                        }
                    }
            });
            if (any) score.visual_notes.push_back(first);
        });
    }
    return score;
}

LightingScore read_lighting_score(const std::filesystem::path& als_path, const AlsSet& set) {
    return parse_lighting_xml(read_gzip_file(als_path), set);
}

} // namespace xfade::setmap
