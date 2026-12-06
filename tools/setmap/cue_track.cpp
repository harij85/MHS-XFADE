#include "cue_track.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>

#include "set_map_io.hpp"

namespace xfade::setmap {

namespace {

std::optional<double> mean(double sum, std::size_t n) {
    return n ? std::optional<double>(sum / static_cast<double>(n)) : std::nullopt;
}

double hue_of(double r, double g, double b) {
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    if (d <= 0.0) return 0.0;
    double h = mx == r ? std::fmod((g - b) / d, 6.0) : mx == g ? (b - r) / d + 2.0 : (r - g) / d + 4.0;
    h /= 6.0;
    return h < 0.0 ? h + 1.0 : h;
}

constexpr double kTwoPi = 6.283185307179586;

} // namespace

std::vector<CueTrack> build_cue_tracks(const LightingScore& score, const AlsSet& set, const CueRoles& roles,
                                       const CueConfig& config) {
    std::vector<CueTrack> tracks;
    if (!score.found) return tracks;
    std::vector<RoleAssignment> role(score.params.size());
    for (std::size_t p = 0; p < score.params.size(); ++p) role[p] = roles.role_of(score.params[p]);

    std::vector<const LightingClip*> clips;
    for (const auto& c : score.clips)
        if (c.location == ClipLocation::Session && c.scene_index >= 0 &&
            std::any_of(c.envelopes.begin(), c.envelopes.end(), [](const auto& e) { return e && !e->points.empty(); }))
            clips.push_back(&c);
    std::stable_sort(clips.begin(), clips.end(), [](const LightingClip* a, const LightingClip* b) { return a->scene_index < b->scene_index; });

    const double dt = 1.0 / config.rate_hz;
    for (const auto* clip : clips) {
        CueTrack t;
        t.clip = clip->name;
        t.scene_index = clip->scene_index;
        const auto& scene = set.scenes.size() > static_cast<std::size_t>(clip->scene_index)
                                ? set.scenes[static_cast<std::size_t>(clip->scene_index)]
                                : AlsScene{};
        t.song = scene.name.empty() ? (clip->name.empty() ? "Scene " + std::to_string(clip->scene_index + 1) : clip->name) : scene.name;
        if (scene.tempo) {
            t.bpm = *scene.tempo;
            t.tempo_source = "scene";
        } else if (set.set_tempo) {
            t.bpm = *set.set_tempo;
            t.tempo_source = "set";
        } else {
            t.bpm = config.default_bpm;
            t.tempo_source = "default";
        }
        t.duration_s = clip->timing.pass_beats() * 60.0 / t.bpm;
        t.roles_used = !roles.empty();
        for (const auto& v : score.visual_notes)
            if (v.scene_index == clip->scene_index && !t.visual) t.visual = v;

        // The channels this clip moves.
        std::vector<std::size_t> moving;
        for (std::size_t p = 0; p < clip->envelopes.size(); ++p) {
            if (!clip->envelopes[p] || clip->envelopes[p]->points.empty()) continue;
            ++t.channels_automated;
            if (clip->envelopes[p]->changes()) moving.push_back(p);
        }
        t.channels_moving = moving.size();
        const std::size_t needed = std::max(config.change_min,
                                            static_cast<std::size_t>(std::ceil(config.change_fraction * static_cast<double>(moving.size()))));

        const auto raw = [&](std::size_t p, double pos) {
            return clip->envelopes[p] && !clip->envelopes[p]->points.empty() ? clip->envelopes[p]->value_at(pos) : score.params[p].manual;
        };
        const auto frames = static_cast<std::size_t>(std::floor(t.duration_s * config.rate_hz)) + 1;
        std::vector<double> previous(score.params.size(), 0.0), current(score.params.size(), 0.0);
        double last_change = -1e9, activity_sum = 0.0;
        bool was_busy = false;
        for (std::size_t k = 0; k < frames; ++k) {
            CueFrame f;
            f.time_s = static_cast<double>(k) * dt;
            const double pos = clip->timing.position(f.time_s * t.bpm / 60.0);
            for (std::size_t p = 0; p < score.params.size(); ++p) current[p] = raw(p, pos);

            if (k > 0) {
                double speed = 0.0;
                std::size_t jumps = 0;
                for (std::size_t p : moving) {
                    const double d = std::abs(current[p] - previous[p]);
                    speed += d;
                    jumps += d > config.change_delta;
                }
                f.activity = moving.empty() ? 0.0 : speed / static_cast<double>(moving.size()) * config.rate_hz;
                // A cue is where many channels start changing together: the first busy frame after a
                // calm one (a long fade or a running chase is one cue, not one per frame).
                const bool busy = !moving.empty() && jumps >= needed;
                if (busy && !was_busy && f.time_s - last_change >= config.refractory_s) {
                    f.cue_change = true;
                    last_change = f.time_s;
                    t.cue_changes.push_back(f.time_s);
                }
                was_busy = busy;
            }
            activity_sum += f.activity;

            if (!roles.empty()) {
                double dim = 0.0, r = 0.0, g = 0.0, b = 0.0, strobe = 0.0, strobe_hz = 0.0, move = 0.0, hx = 0.0, hy = 0.0;
                std::size_t nd = 0, nr = 0, ng = 0, nb = 0, ns = 0, nhz = 0, nm = 0, nh = 0;
                for (std::size_t p = 0; p < score.params.size(); ++p) {
                    const auto& a = role[p];
                    if (a.role == CueRole::Other) continue;
                    const double v = a.apply(current[p]);
                    switch (a.role) {
                    case CueRole::Dimmer: dim += v; ++nd; break;
                    case CueRole::Red: r += v; ++nr; break;
                    case CueRole::Green: g += v; ++ng; break;
                    case CueRole::Blue: b += v; ++nb; break;
                    case CueRole::Hue: hx += std::cos(kTwoPi * v); hy += std::sin(kTwoPi * v); ++nh; break;
                    case CueRole::Strobe:
                        strobe += v;
                        ++ns;
                        if (a.strobe_hz > 0.0) { strobe_hz += v * a.strobe_hz; ++nhz; }
                        break;
                    case CueRole::Pan: case CueRole::Tilt: case CueRole::Movement:
                        if (k > 0) move += std::abs(v - a.apply(previous[p])) * config.rate_hz;
                        ++nm;
                        break;
                    default: break;
                    }
                }
                f.intensity = mean(dim, nd);
                f.red = mean(r, nr);
                f.green = mean(g, ng);
                f.blue = mean(b, nb);
                if (f.red && f.green && f.blue) {
                    if (std::max({*f.red, *f.green, *f.blue}) > 1e-6) f.hue = hue_of(*f.red, *f.green, *f.blue);
                    f.warmth = *f.red - *f.blue;
                } else if (nh) {
                    double h = std::atan2(hy, hx) / kTwoPi;
                    f.hue = h < 0.0 ? h + 1.0 : h;
                }
                f.strobe = mean(strobe, ns);
                f.strobe_hz = mean(strobe_hz, nhz);
                f.movement = mean(move, nm);
            }
            t.frames.push_back(f);
            previous.swap(current);
        }
        t.mean_activity = frames ? activity_sum / static_cast<double>(frames) : 0.0;
        tracks.push_back(std::move(t));
    }
    return tracks;
}

namespace {

std::string q(const std::string& s) { return "\"" + json_escape(s) + "\""; }
std::string opt(const std::optional<double>& v) { return v ? format_number(*v) : ""; }

} // namespace

std::string cues_json(const std::vector<CueTrack>& tracks, const LightingScore& score, const CueConfig& config,
                      const std::string& roles_file) {
    std::ostringstream o;
    o << "{\n  \"cues_version\": " << kCuesVersion << ",\n";
    o << "  \"lighting\": {\"found\": " << (score.found ? "true" : "false") << ", \"track\": " << q(score.track_name)
      << ", \"device\": " << q(score.device_name) << ", \"parameters\": " << score.params.size()
      << ", \"arrangement_envelopes\": " << score.track_envelopes << "},\n";
    o << "  \"visuals\": {\"track\": " << q(score.visual_track) << ", \"output\": " << q(score.visual_output) << "},\n";
    o << "  \"roles\": " << q(roles_file) << ",\n";
    o << "  \"config\": {\"rate_hz\": " << format_number(config.rate_hz) << ", \"change_delta\": " << format_number(config.change_delta)
      << ", \"change_fraction\": " << format_number(config.change_fraction) << ", \"change_min\": " << config.change_min
      << ", \"refractory_s\": " << format_number(config.refractory_s) << "},\n";
    o << "  \"songs\": [\n";
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        const auto& t = tracks[i];
        o << "    {\"song\": " << q(t.song) << ", \"clip\": " << q(t.clip) << ", \"scene_index\": " << t.scene_index
          << ", \"file\": " << q(cue_file_name(i, t)) << ", \"bpm\": " << format_number(t.bpm) << ", \"tempo_source\": "
          << q(t.tempo_source) << ", \"duration_s\": " << format_number(t.duration_s) << ", \"channels_automated\": "
          << t.channels_automated << ", \"channels_moving\": " << t.channels_moving << ", \"roles_used\": "
          << (t.roles_used ? "true" : "false") << ", \"mean_activity\": " << format_number(t.mean_activity)
          << ",\n     \"visual\": ";
        if (t.visual)
            o << "{\"note\": " << t.visual->key << ", \"name\": " << q(note_name(t.visual->key)) << ", \"clip\": "
              << q(t.visual->clip_name) << ", \"time_s\": " << format_number(t.visual->time_beats * 60.0 / t.bpm) << "}";
        else
            o << "null";
        o << ",\n     \"cue_changes\": " << t.cue_changes.size() << ", \"cue_change_times_s\": [";
        for (std::size_t c = 0; c < t.cue_changes.size(); ++c) o << (c ? ", " : "") << format_number(t.cue_changes[c]);
        o << "]}" << (i + 1 < tracks.size() ? "," : "") << "\n";
    }
    o << "  ]\n}\n";
    return o.str();
}

std::string cue_csv(const CueTrack& t) {
    std::ostringstream o;
    o << "cues_v" << kCuesVersion << "_time_s,activity,intensity,red,green,blue,hue,warmth,strobe,strobe_hz,movement,cue_change\n";
    for (const auto& f : t.frames)
        o << format_number(f.time_s) << ',' << format_number(f.activity) << ',' << opt(f.intensity) << ',' << opt(f.red) << ','
          << opt(f.green) << ',' << opt(f.blue) << ',' << opt(f.hue) << ',' << opt(f.warmth) << ',' << opt(f.strobe) << ','
          << opt(f.strobe_hz) << ',' << opt(f.movement) << ',' << (f.cue_change ? 1 : 0) << '\n';
    return o.str();
}

std::string cue_file_name(std::size_t index, const CueTrack& t) {
    char prefix[16];
    std::snprintf(prefix, sizeof prefix, "%02zu_", index + 1);
    std::string name;
    for (char c : t.song) name += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' ? c : '_';
    return prefix + name + ".csv";
}

} // namespace xfade::setmap
