#include "xfade/rhythm/relationship.hpp"

#include <algorithm>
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
           std::isfinite(l.max_drift_fraction) && l.max_drift_fraction >= 0.0 && l.max_drift_fraction <= 0.05 &&
           std::isfinite(l.hold_factor) && l.hold_factor >= 1.0 && l.hold_factor <= 10.0 &&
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

// |p·To − q·Ti| in seconds. Each product is its own statement so the compiler can't fuse one of them
// into the subtraction (arm64 clang contracts a*b - c*d into an FMA by default): that would round the
// two directions differently and break the bit-exact A -> B / B -> A mirror.
double drift_seconds(int p, double To, long long q, double Ti, double sample_rate) noexcept {
    const double outgoing_span = p * To;
    const double incoming_span = static_cast<double>(q) * Ti;
    return std::fabs(outgoing_span - incoming_span) / sample_rate;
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
        const double drift = drift_seconds(p, To, q, Ti, sample_rate);
        const double allowed = std::max(limits.max_drift_s, limits.max_drift_fraction * cycle);
        if (drift <= allowed + kEpsilon) return {true, p, static_cast<int>(q), cycle, drift};
    }
    return {};
}

Relationship track_relationship(const Relationship& previous, double To, double Ti, double sample_rate,
                                const RelationshipLimits& limits) noexcept {
    if (!positive(To) || !positive(Ti) || !positive(sample_rate) || !limits_sane(limits)) return {};
    if (previous.valid && previous.p >= 1 && previous.p <= limits.max_p && previous.q >= 1 && previous.q <= limits.max_q) {
        constexpr double kEpsilon = 1e-9;
        const double cycle = previous.p * To / sample_rate;
        const double drift = drift_seconds(previous.p, To, previous.q, Ti, sample_rate);
        const double allowed = limits.hold_factor * std::max(limits.max_drift_s, limits.max_drift_fraction * cycle);
        if (cycle <= limits.max_cycle_s + kEpsilon && drift <= allowed + kEpsilon)
            return {true, previous.p, previous.q, cycle, drift};
    }
    return find_relationship(To, Ti, sample_rate, limits);
}

bool relationship_in_bounds(const Relationship& rel) noexcept {
    if (!(std::isfinite(rel.cycle) && std::isfinite(rel.drift) && rel.cycle >= 0.0 && rel.drift >= 0.0 &&
          rel.p >= 0 && rel.p <= kMaxRelationshipBeats && rel.q >= 0 && rel.q <= kMaxRelationshipBeats))
        return false;
    if (!rel.valid) return true;  // "not found" carries no claim; its numbers are never used
    return rel.p >= 1 && rel.q >= 1 && rel.cycle > 0.0 && rel.cycle <= kMaxRelationshipCycleS && rel.drift <= rel.cycle;
}

Relationship orient_relationship(const Relationship& a_to_b, int outgoing, double period_a, double period_b,
                                 double sample_rate) noexcept {
    if (!a_to_b.valid || !relationship_in_bounds(a_to_b) || (outgoing != 0 && outgoing != 1) || !positive(period_a) ||
        !positive(period_b) || !positive(sample_rate))
        return {};
    const bool a_out = outgoing == 0;
    const int p = a_out ? a_to_b.p : a_to_b.q;
    const int q = a_out ? a_to_b.q : a_to_b.p;
    const double To = a_out ? period_a : period_b;
    const double Ti = a_out ? period_b : period_a;
    // Same expressions as find_relationship, so outgoing = 0 reproduces the worker's values exactly.
    const Relationship out{true, p, q, p * To / sample_rate, drift_seconds(p, To, q, Ti, sample_rate)};
    return relationship_in_bounds(out) ? out : Relationship{};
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
