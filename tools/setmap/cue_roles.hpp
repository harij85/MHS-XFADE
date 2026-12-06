#pragma once

// CueRoles — the artist's prep-session map of what each lighting channel does (Sprint 7S, phase C0).
//
// A Live set stores DMX channels only as numbered plugin parameters; it cannot say which one is a
// dimmer or a strobe. The artist says so once, in a plain text file kept next to the set
// (`<set>.cues.txt`, or given with --cues). One line per channel or range:
//
//     ch 1-4 dimmer "front wash"
//     ch 5 strobe hz 20                 strobe level 0..1, optionally scaled to a maximum rate in Hz
//     ch 6-8 rgb "back"                 a range of 3n channels: red, green, blue, red, green, blue...
//     ch 9 hue                          one channel holding a hue (0..1)
//     ch 10 pan range 0.1 0.9 invert    use 0.1..0.9 of the value as 0..1, then flip it
//     param "Master" dimmer             a parameter by name, when its name is not a channel number
//
// Roles: dimmer, red, green, blue, rgb, hue, strobe, pan, tilt, movement, other. '#' starts a comment.
// Channels nobody mentions count as `other`. A channel mapped twice is an error (with both line
// numbers), as is an unknown role, a bad range, or an rgb range that is not a multiple of three.
//
// cue_template() writes a starting file for a set: every parameter the set automates, with where it
// changes (per song) and its value range, all set to `other` for the artist to relabel. Adjacent
// channels that change in the same songs are grouped with a hint (often one fixture).
//
// Host-side and offline only.

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "lighting_score.hpp"

namespace xfade::setmap {

enum class CueRole { Other, Dimmer, Red, Green, Blue, Hue, Strobe, Pan, Tilt, Movement };
const char* cue_role_name(CueRole role) noexcept;

struct RoleAssignment {
    CueRole role = CueRole::Other;
    std::string label;
    double lo = 0.0, hi = 1.0;       // input range mapped to 0..1
    bool invert = false;
    double strobe_hz = 0.0;          // strobe: rate at full level (0 = report the level only)
    int line = 0;                    // where it was declared (0 = default)

    double apply(double raw) const;  // range, clamp, invert
};

struct CueRoles {
    std::map<int, RoleAssignment> by_channel;
    std::map<std::string, RoleAssignment> by_name;
    bool empty() const { return by_channel.empty() && by_name.empty(); }
    RoleAssignment role_of(const DmxParam& p) const; // by channel, else by name, else Other
};

// Throws std::runtime_error ("cues line N: ...") on any error.
CueRoles parse_cue_roles(std::string_view text);
CueRoles read_cue_roles(const std::filesystem::path& path);

// A starting roles file for this set (songs named from the set's scenes).
std::string cue_template(const LightingScore& score, const AlsSet& set, const std::string& set_name);

} // namespace xfade::setmap
