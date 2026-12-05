#include "xfade/bridge/slice_resequencer.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::bridge {

namespace {

// SplitMix64: a well-mixed hash of (seed, step) for reproducible choices.
std::uint64_t mix(std::uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

} // namespace

void SliceResequencer::prepare(double sample_rate) noexcept {
    sample_rate_ = sample_rate;
    fade_ = kFadeMs * 1e-3 * sample_rate;
    pools_ = {};
    grid_valid_ = false;
}

bool SliceResequencer::set_pool(int source, const CaptureRing& ring, std::uint64_t last_beat, double period) noexcept {
    Pool& pool = pools_[static_cast<std::size_t>(source)];
    pool.valid = false;
    if (!(period > 0.0) || !std::isfinite(period)) return false;
    const auto span = static_cast<std::uint64_t>(std::llround(period * kBeats));
    if (last_beat < span) return false;
    const Fragment whole{last_beat - span, span};
    if (!ring.contains(whole)) return false;
    pool = {true, whole.start, period};
    return true;
}

void SliceResequencer::set_grid(std::uint64_t beat_position, double period, std::uint64_t seed) noexcept {
    grid_valid_ = period > 0.0 && std::isfinite(period);
    grid_origin_ = beat_position;
    step_ = 0.5 * period;
    seed_ = seed;
}

SliceResequencer::Choice SliceResequencer::choose(std::int64_t step, float morph, int outgoing) const noexcept {
    const std::uint64_t h = mix(seed_ ^ mix(static_cast<std::uint64_t>(step)));
    const double u = static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0); // [0, 1)
    const int incoming = 1 - outgoing;
    int source = u < std::clamp(static_cast<double>(morph), 0.0, 1.0) ? incoming : outgoing;
    if (!pools_[static_cast<std::size_t>(source)].valid) source = 1 - source; // fall back to what we have
    const int beat = static_cast<int>((h >> 3) % kBeats);
    return {source, beat};
}

void SliceResequencer::render(const CaptureRing& a, const CaptureRing& b, std::uint64_t now, float* out_left,
                              float* out_right, std::size_t frames, float morph, float gain, int outgoing) noexcept {
    if (!ready() || gain <= 0.0f) return;
    for (std::size_t i = 0; i < frames; ++i) {
        const std::uint64_t t = now + i;
        if (t < grid_origin_) continue;
        const double rel = static_cast<double>(t - grid_origin_);
        const auto step = static_cast<std::int64_t>(rel / step_);
        const double in_step = rel - static_cast<double>(step) * step_;

        const Choice c = choose(step, morph, outgoing);
        const Pool& pool = pools_[static_cast<std::size_t>(c.source)];
        if (!pool.valid) continue;
        const double half = 0.5 * pool.period;
        if (in_step >= half) continue; // slice shorter than the step: a short gap

        // The slice: same half of its beat as this step is of the grid's beat.
        const double slice_start = static_cast<double>(pool.first_beat) + c.beat * pool.period + (step % 2) * half;
        const auto pos = static_cast<std::uint64_t>(slice_start + in_step);
        float l, r;
        (c.source == 0 ? a : b).frame(pos, l, r);

        // 2 ms fades at both ends of what is actually played.
        const double played = std::min(step_, half);
        const double edge = std::min(in_step, played - in_step);
        const float env = edge < fade_ ? static_cast<float>(std::max(0.0, edge) / fade_) : 1.0f;
        out_left[i] += gain * env * l;
        out_right[i] += gain * env * r;
    }
}

} // namespace xfade::bridge
