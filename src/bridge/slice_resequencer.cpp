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
    pattern_ = {};
    has_pattern_ = false;
    reset_grain();
}

void SliceResequencer::reset_grain() noexcept {
    grain_step_ = std::numeric_limits<std::int64_t>::min();
    neural_mix_ = 0.0f;
}

void SliceResequencer::set_pattern(const rhythm::EuclidPattern& pattern) noexcept {
    pattern_ = pattern;
    has_pattern_ = !pattern.empty();
    reset_grain();
}

void SliceResequencer::clear_pattern() noexcept {
    pattern_ = {};
    has_pattern_ = false;
    reset_grain();
}

void SliceResequencer::set_grain_shape(const GrainShape& shape) noexcept {
    const GrainShape d{};
    const auto pick = [](float v, float fallback, float lo, float hi) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
    };
    shape_.attack_ms = pick(shape.attack_ms, d.attack_ms, GrainShape::kMinAttackMs, GrainShape::kMaxAttackMs);
    shape_.decay_ms = pick(shape.decay_ms, d.decay_ms, 0.0f, GrainShape::kMaxDecayMs);
    shape_.release = pick(shape.release, d.release, 0.0f, GrainShape::kMaxRelease);
    shape_.body = pick(shape.body, d.body, 0.0f, 1.0f);
}

void SliceResequencer::set_grain_neural(float amount) noexcept {
    neural_ = std::isfinite(amount) ? std::clamp(amount, 0.0f, 1.0f) : 0.0f;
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
    reset_grain();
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
                              float* out_right, std::size_t frames, float morph, float gain, int outgoing,
                              const GeneratedBlock& generated) noexcept {
    if (!ready() || gain <= 0.0f) return;
    const float neural_slew = static_cast<float>(1.0 / (kNeuralSlewMs * 1e-3 * sample_rate_));
    for (std::size_t i = 0; i < frames; ++i) {
        const std::uint64_t t = now + i;
        if (t < grid_origin_) continue;
        const double rel = static_cast<double>(t - grid_origin_);
        const auto step = static_cast<std::int64_t>(rel / step_);
        const double in_step = rel - static_cast<double>(step) * step_;
        if (has_pattern_ && !pattern_.pulse_at(step)) continue; // a silent step of the Euclidean pattern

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
        float env = edge < fade_ ? static_cast<float>(std::max(0.0, edge) / fade_) : 1.0f;

        if (has_pattern_) {
            // A new grain latches the controls, so a moving knob never reshapes a sounding grain.
            if (step != grain_step_) {
                grain_step_ = step;
                grain_attack_ = static_cast<double>(shape_.attack_ms) * 1e-3 * sample_rate_;
                // A decay or release is never steeper than the 2 ms edge fade (no clicks at any setting).
                const double decay = static_cast<double>(shape_.decay_ms) * 1e-3 * sample_rate_;
                const double release = static_cast<double>(shape_.release) * played;
                grain_decay_ = decay > 0.0 ? std::max(decay, fade_) : 0.0;
                grain_release_ = release > 0.0 ? std::max(release, fade_) : 0.0;
                grain_body_ = shape_.body;
                grain_neural_ = neural_;
            }
            // Attack: the slower of the edge fade and the attack ramp (a 1 ms attack leaves the edge as is).
            if (in_step < grain_attack_) env = std::min(env, static_cast<float>(in_step / grain_attack_));
            if (grain_decay_ > 0.0) {
                const double d = std::clamp((in_step - grain_attack_) / grain_decay_, 0.0, 1.0);
                env *= static_cast<float>(1.0 - (1.0 - static_cast<double>(grain_body_)) * d);
            }
            if (grain_release_ > 0.0) {
                const double to_end = played - in_step;
                if (to_end < grain_release_) env *= static_cast<float>(std::max(0.0, to_end) / grain_release_);
            }
            // Neural: crossfade towards the source deck's generated audio, if there is any this block.
            const float* gl = generated.left[c.source];
            const float* gr = generated.right[c.source];
            const float target = gl && gr ? grain_neural_ : 0.0f;
            neural_mix_ += std::clamp(target - neural_mix_, -neural_slew, neural_slew);
            if (neural_mix_ > 0.0f) {
                // If generation stopped mid-grain the mix slews out towards silence, never jumps.
                l += neural_mix_ * ((gl && gr ? gl[i] : 0.0f) - l);
                r += neural_mix_ * ((gl && gr ? gr[i] : 0.0f) - r);
            }
        }
        out_left[i] += gain * env * l;
        out_right[i] += gain * env * r;
    }
}

} // namespace xfade::bridge
