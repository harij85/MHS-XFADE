#include "xfade/rhythm/relationship.hpp"

#include <cmath>
#include <initializer_list>

namespace xfade::rhythm {
namespace {

bool positive(double x) noexcept { return std::isfinite(x) && x > 0.0; }

// Keep the integer maths small: a corrupt snapshot can't make p·s_o overflow.
constexpr int kMaxBeatsPerCycle = 64;
constexpr int kMaxSubdivision = 8;

bool limits_sane(const RelationshipLimits& l) noexcept {
    return l.max_p >= 1 && l.max_p <= kMaxBeatsPerCycle && l.max_q >= 1 && l.max_q <= kMaxBeatsPerCycle &&
           positive(l.max_cycle_s) && std::isfinite(l.max_drift_s) && l.max_drift_s >= 0.0 &&
           l.outgoing_subdivision >= 1 && l.outgoing_subdivision <= kMaxSubdivision &&
           l.incoming_subdivision >= 1 && l.incoming_subdivision <= kMaxSubdivision &&
           l.grid_offset >= -kMaxSteps && l.grid_offset <= kMaxSteps;
}

// Pulses per cycle and the divider used; {0, 0} when no divider fits.
struct Density {
    int k = 0;
    int d = 0;
};

Density bridge_density(const Relationship& rel, const RelationshipLimits& l) noexcept {
    if (!rel.valid || !limits_sane(l) || rel.p < 1 || rel.p > kMaxBeatsPerCycle || rel.q < 1 ||
        rel.q > kMaxBeatsPerCycle)
        return {};
    const int n0 = rel.p * l.outgoing_subdivision;
    const int incoming_steps = rel.q * l.incoming_subdivision;
    for (int d : {1, 2, 4})
        if (incoming_steps % d == 0 && incoming_steps / d <= n0) return {incoming_steps / d, d};
    return {};
}

} // namespace

Relationship find_relationship(double To, double Ti, double sample_rate, const RelationshipLimits& limits) noexcept {
    if (!positive(To) || !positive(Ti) || !positive(sample_rate) || !limits_sane(limits)) return {};
    // A tiny allowance so an exactly representable limit (6 s, 5 ms) isn't lost to rounding.
    constexpr double kEpsilon = 1e-9;
    for (int p = 1; p <= limits.max_p; ++p) {
        const double cycle = p * To / sample_rate;
        if (!(cycle <= limits.max_cycle_s + kEpsilon)) break;  // cycles only grow with p
        const double beats_in = p * To / Ti;
        if (!(beats_in < limits.max_q + 1.0)) break;  // q only grows with p (also catches inf / NaN)
        const long long q = std::llround(beats_in);
        if (q < 1 || q > limits.max_q) continue;
        const double drift = std::fabs(p * To - static_cast<double>(q) * Ti) / sample_rate;
        if (drift <= limits.max_drift_s + kEpsilon) return {true, p, static_cast<int>(q), cycle, drift};
    }
    return {};
}

EuclidPattern bridge_pattern(const Relationship& rel, const RelationshipLimits& limits) noexcept {
    const Density density = bridge_density(rel, limits);
    if (density.d == 0) return {};
    const int steps = rel.p * limits.outgoing_subdivision + limits.grid_offset;
    if (steps < density.k || steps < 1 || steps > kMaxSteps) return {};
    return bjorklund(density.k, steps, 0);
}

int bridge_divider(const Relationship& rel, const RelationshipLimits& limits) noexcept {
    return bridge_pattern(rel, limits).empty() ? 0 : bridge_density(rel, limits).d;
}

Coincidence next_coincidence(double o_last_beat, double To, double i_last_beat, double Ti, double now,
                             double tolerance, double horizon) noexcept {
    if (!std::isfinite(now)) return {0.0, false};
    if (!positive(To) || !std::isfinite(o_last_beat)) return {now, false};

    // First outgoing beat at or after now.
    const double first = o_last_beat + std::ceil((now - o_last_beat) / To) * To;
    if (!std::isfinite(first)) return {now, false};
    const Coincidence fallback{first, false};
    if (!positive(Ti) || !std::isfinite(i_last_beat) || !std::isfinite(tolerance) || tolerance < 0.0 ||
        !std::isfinite(horizon) || horizon < 0.0)
        return fallback;

    const double end = now + horizon;
    for (int m = 0; m < kMaxCoincidenceBeats; ++m) {
        const double beat = first + m * To;
        if (beat > end) break;
        const double nearest_in = i_last_beat + std::round((beat - i_last_beat) / Ti) * Ti;
        if (std::fabs(beat - nearest_in) <= tolerance) return {beat, true};
    }
    return fallback;
}

double related_echo_period(double To, double Ti) noexcept {
    if (!positive(To) || !positive(Ti)) return 0.0;
    constexpr double kRatios[] = {1.0 / 4.0, 1.0 / 3.0, 1.0 / 2.0, 2.0 / 3.0, 3.0 / 4.0, 1.0, 3.0 / 2.0, 2.0};
    double best = Ti * kRatios[0];
    for (double r : kRatios) {
        const double candidate = Ti * r;
        if (std::fabs(candidate - To) < std::fabs(best - To)) best = candidate;
    }
    return std::isfinite(best) ? best : 0.0;
}

} // namespace xfade::rhythm
