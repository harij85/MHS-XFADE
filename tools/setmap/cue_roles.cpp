#include "cue_roles.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace xfade::setmap {

const char* cue_role_name(CueRole role) noexcept {
    switch (role) {
    case CueRole::Other: return "other";
    case CueRole::Dimmer: return "dimmer";
    case CueRole::Red: return "red";
    case CueRole::Green: return "green";
    case CueRole::Blue: return "blue";
    case CueRole::Hue: return "hue";
    case CueRole::Strobe: return "strobe";
    case CueRole::Pan: return "pan";
    case CueRole::Tilt: return "tilt";
    case CueRole::Movement: return "movement";
    }
    return "?";
}

double RoleAssignment::apply(double raw) const {
    const double span = hi - lo;
    double v = span > 0.0 ? (raw - lo) / span : raw;
    v = std::clamp(v, 0.0, 1.0);
    return invert ? 1.0 - v : v;
}

RoleAssignment CueRoles::role_of(const DmxParam& p) const {
    if (p.channel >= 0) {
        const auto it = by_channel.find(p.channel);
        if (it != by_channel.end()) return it->second;
    }
    const auto it = by_name.find(p.name);
    return it != by_name.end() ? it->second : RoleAssignment{};
}

namespace {

// Splits a line into words; "quoted text" is one word (without the quotes). '#' outside quotes ends it.
std::vector<std::string> words(const std::string& line, int line_no) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false, had = false;
    for (char c : line) {
        if (quoted) {
            if (c == '"') quoted = false;
            else cur += c;
            continue;
        }
        if (c == '#') break;
        if (c == '"') {
            quoted = had = true;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (had || !cur.empty()) out.push_back(cur);
            cur.clear();
            had = false;
        } else {
            cur += c;
            had = true;
        }
    }
    if (quoted) throw std::runtime_error("cues line " + std::to_string(line_no) + ": unclosed quote");
    if (had || !cur.empty()) out.push_back(cur);
    return out;
}

double num(const std::string& s, int line_no) {
    try {
        std::size_t used = 0;
        const double v = std::stod(s, &used);
        if (used == s.size()) return v;
    } catch (const std::exception&) {
    }
    throw std::runtime_error("cues line " + std::to_string(line_no) + ": not a number: " + s);
}

bool parse_role(std::string r, CueRole& role, bool& rgb) {
    for (auto& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    rgb = r == "rgb";
    if (rgb) return true;
    for (CueRole x : {CueRole::Other, CueRole::Dimmer, CueRole::Red, CueRole::Green, CueRole::Blue, CueRole::Hue,
                      CueRole::Strobe, CueRole::Pan, CueRole::Tilt, CueRole::Movement})
        if (r == cue_role_name(x)) {
            role = x;
            return true;
        }
    return false;
}

} // namespace

CueRoles parse_cue_roles(std::string_view text) {
    CueRoles roles;
    std::istringstream in{std::string(text)};
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        const auto w = words(line, line_no);
        if (w.empty()) continue;
        const auto fail = [&](const std::string& why) { throw std::runtime_error("cues line " + std::to_string(line_no) + ": " + why); };
        if (w.size() < 3) fail("expected `ch <n>[-<m>] <role>` or `param \"<name>\" <role>`");
        const bool by_channel = w[0] == "ch";
        if (!by_channel && w[0] != "param") fail("lines start with `ch` or `param`, not `" + w[0] + "`");

        int first = 0, last = 0;
        if (by_channel) {
            const auto dash = w[1].find('-');
            first = static_cast<int>(num(w[1].substr(0, dash), line_no));
            last = dash == std::string::npos ? first : static_cast<int>(num(w[1].substr(dash + 1), line_no));
            if (first < 0 || last < first) fail("bad channel range " + w[1]);
        }
        RoleAssignment a;
        a.line = line_no;
        bool rgb = false;
        if (!parse_role(w[2], a.role, rgb)) fail("unknown role `" + w[2] + "`");
        for (std::size_t i = 3; i < w.size(); ++i) {
            if (w[i] == "range") {
                if (i + 2 >= w.size()) fail("range needs two numbers");
                a.lo = num(w[i + 1], line_no);
                a.hi = num(w[i + 2], line_no);
                if (!(a.hi > a.lo)) fail("range high must be above low");
                i += 2;
            } else if (w[i] == "invert") {
                a.invert = true;
            } else if (w[i] == "hz") {
                if (i + 1 >= w.size()) fail("hz needs a number");
                a.strobe_hz = num(w[++i], line_no);
                if (a.strobe_hz < 0.0) fail("hz must be positive");
            } else if (a.label.empty()) {
                a.label = w[i];
            } else {
                fail("unexpected `" + w[i] + "`");
            }
        }
        if (!by_channel) {
            if (rgb) fail("rgb needs a channel range");
            if (!roles.by_name.emplace(w[1], a).second) fail("parameter \"" + w[1] + "\" is already mapped");
            continue;
        }
        if (rgb && (last - first + 1) % 3 != 0) fail("rgb needs a multiple of 3 channels");
        for (int ch = first; ch <= last; ++ch) {
            RoleAssignment c = a;
            if (rgb) c.role = (ch - first) % 3 == 0 ? CueRole::Red : (ch - first) % 3 == 1 ? CueRole::Green : CueRole::Blue;
            const auto [it, added] = roles.by_channel.emplace(ch, c);
            if (!added) fail("channel " + std::to_string(ch) + " is already mapped on line " + std::to_string(it->second.line));
        }
    }
    return roles;
}

CueRoles read_cue_roles(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    std::ostringstream text;
    text << in.rdbuf();
    return parse_cue_roles(text.str());
}

std::string cue_template(const LightingScore& score, const AlsSet& set, const std::string& set_name) {
    std::ostringstream o;
    o << "# XFADE lighting roles for " << set_name << "\n"
      << "# Fill this in once, in your prep session: say what each DMX channel does.\n"
      << "#   ch <n>[-<m>] <role> [\"name\"] [range <lo> <hi>] [invert] [hz <max strobe rate>]\n"
      << "#   roles: dimmer  red green blue  rgb (3 channels: r g b)  hue  strobe  pan tilt movement  other\n"
      << "# Channels left as `other` (or not listed) only count towards overall lighting activity.\n"
      << "# XFADE reads this file; it never sends DMX.\n#\n";
    if (!score.found) {
        o << "# No lighting track found in this set (no DMX plugin, no track named like LIGHT or DMX).\n";
        return o.str();
    }
    o << "# Lighting track: " << score.track_name << " (" << score.device_name << "), " << score.params.size()
      << " parameters.\n";
    const auto song_of = [&](const LightingClip& c) {
        if (c.scene_index >= 0 && c.scene_index < static_cast<int>(set.scenes.size()) &&
            !set.scenes[static_cast<std::size_t>(c.scene_index)].name.empty())
            return set.scenes[static_cast<std::size_t>(c.scene_index)].name;
        return c.name.empty() ? std::string("(unnamed clip)") : c.name;
    };
    // Per parameter: songs where it changes, breakpoints, value range.
    struct Info {
        std::vector<std::string> songs;
        std::size_t points = 0;
        double lo = 1e9, hi = -1e9;
    };
    std::vector<Info> info(score.params.size());
    for (const auto& c : score.clips)
        for (std::size_t p = 0; p < c.envelopes.size(); ++p) {
            if (!c.envelopes[p] || c.envelopes[p]->points.empty()) continue;
            auto& in = info[p];
            in.points += c.envelopes[p]->points.size();
            for (const auto& b : c.envelopes[p]->points) {
                in.lo = std::min(in.lo, b.value);
                in.hi = std::max(in.hi, b.value);
            }
            if (c.envelopes[p]->changes()) in.songs.push_back(song_of(c));
        }
    std::vector<std::size_t> order(score.params.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto& pa = score.params[a];
        const auto& pb = score.params[b];
        if ((pa.channel >= 0) != (pb.channel >= 0)) return pa.channel >= 0;
        if (pa.channel != pb.channel) return pa.channel < pb.channel;
        return pa.visual_index < pb.visual_index;
    });
    std::size_t automated = 0;
    for (const auto& in : info) automated += in.points > 0;
    o << "# " << automated << " of them are automated in clips; the rest are listed at the end, commented out.\n\n";

    const auto line_for = [&](std::size_t p) {
        const auto& prm = score.params[p];
        const auto& in = info[p];
        std::ostringstream l;
        if (prm.channel >= 0) l << "ch " << prm.channel << " other";
        else l << "param \"" << prm.name << "\" other";
        std::string pad = l.str();
        pad.resize(std::max<std::size_t>(pad.size() + 1, 18), ' ');
        char range[64];
        std::snprintf(range, sizeof range, "%.2f-%.2f", in.lo, in.hi);
        std::ostringstream c;
        c << pad << "# changes in: ";
        if (in.songs.empty()) c << "(none)";
        for (std::size_t s = 0; s < in.songs.size(); ++s) c << (s ? ", " : "") << in.songs[s];
        c << " | " << in.points << " points | values " << range;
        return c.str();
    };
    // Automated parameters, grouped into runs of adjacent channels that change in the same songs.
    std::vector<std::size_t> run;
    bool after_blank = true; // the header ends with a blank line
    const auto flush = [&] {
        if (run.empty()) return;
        const bool group = run.size() > 1 && score.params[run.front()].channel >= 0;
        if (group)
            o << (after_blank ? "" : "\n") << "# channels " << score.params[run.front()].channel << "-"
              << score.params[run.back()].channel << " change in the same songs: maybe one fixture\n";
        for (std::size_t p : run) o << line_for(p) << "\n";
        if (group) o << "\n";
        after_blank = group;
        run.clear();
    };
    for (std::size_t p : order) {
        if (info[p].points == 0) continue;
        const auto& prm = score.params[p];
        const bool joins = !run.empty() && prm.channel >= 0 && score.params[run.back()].channel == prm.channel - 1 &&
                           info[run.back()].songs == info[p].songs;
        if (!joins) flush();
        run.push_back(p);
    }
    flush();
    bool header = false;
    for (std::size_t p : order) {
        if (info[p].points != 0) continue;
        if (!header) o << "\n# Not automated in any clip:\n";
        header = true;
        const auto& prm = score.params[p];
        if (prm.channel >= 0) o << "# ch " << prm.channel << " other\n";
        else o << "# param \"" << prm.name << "\" other\n";
    }
    return o.str();
}

} // namespace xfade::setmap
