#include "renders.hpp"

#include <algorithm>

#include "xfade/dsp/crossfade.hpp"
#include "xfade/dsp/true_peak_limiter.hpp"
#include "xfade/dsp/virtual_vca.hpp"

namespace xfade::render {

namespace {

// Calls process(first_frame, frame_count) for consecutive blocks covering [0, total).
template <typename Process>
void for_each_block(std::size_t total, std::size_t block_size, Process process) {
    for (std::size_t start = 0; start < total; start += block_size)
        process(start, std::min(block_size, total - start));
}

} // namespace

tools::StereoAudio render_baseline(const Timeline& timeline, const tools::StereoAudio& a,
                                   const tools::StereoAudio& b, std::size_t block_size) {
    tools::StereoAudio out;
    out.sample_rate = timeline.sample_rate;
    out.samples.assign(timeline.frames * 2, 0.0f);

    for_each_block(timeline.frames, block_size, [&](std::size_t start, std::size_t count) {
        for (std::size_t i = start; i < start + count; ++i) {
            // B is silent before the fade starts, as on a channel that has not been faded up.
            const auto g = dsp::equal_power_gains(static_cast<float>(timeline.fader_position(i)));
            out.samples[i * 2] = g.a * a.left(i) + g.b * b.left(i);
            out.samples[i * 2 + 1] = g.a * a.right(i) + g.b * b.right(i);
        }
    });
    return out;
}

ProtectedRender render_protected(const Timeline& timeline, const tools::StereoAudio& a,
                                 const tools::StereoAudio& b, const tools::BenchmarkSpec& spec) {
    // 1. Input trim: gain staging so a single master at ~0 dBTP passes under the limiter ceiling.
    dsp::VirtualVca trim_a, trim_b;
    for (auto* trim : {&trim_a, &trim_b}) {
        trim->prepare(timeline.sample_rate);
        trim->snap_db(static_cast<float>(spec.input_trim_db));
    }

    // 2. Output protection: true-peak limiter with look-ahead.
    dsp::TruePeakLimiter limiter;
    limiter.set_ceiling_db(spec.ceiling_dbtp, true);
    limiter.prepare(timeline.sample_rate);
    const std::size_t latency = limiter.latency_samples();

    ProtectedRender result;
    result.limiter_latency = static_cast<std::uint32_t>(latency);
    result.audio.sample_rate = timeline.sample_rate;
    result.audio.samples.assign(timeline.frames * 2, 0.0f);
    result.limiter_gain.assign(timeline.frames, 1.0);

    // Run `latency` extra frames of silence through the chain so the limiter's look-ahead is flushed,
    // and write each output `latency` frames earlier so it lines up with the input timeline.
    const std::size_t total = timeline.frames + latency;
    for_each_block(total, static_cast<std::size_t>(spec.block_size), [&](std::size_t start, std::size_t count) {
        for (std::size_t i = start; i < start + count; ++i) {
            const bool in_range = i < timeline.frames;
            const float ga = trim_a.next();
            const float gb = trim_b.next();
            const auto fader = dsp::equal_power_gains(static_cast<float>(timeline.fader_position(i)));
            const float mix_l = in_range ? fader.a * ga * a.left(i) + fader.b * gb * b.left(i) : 0.0f;
            const float mix_r = in_range ? fader.a * ga * a.right(i) + fader.b * gb * b.right(i) : 0.0f;

            float out_l = 0.0f, out_r = 0.0f;
            limiter.process(mix_l, mix_r, out_l, out_r);
            const double gain = limiter.take_min_gain();

            if (i < latency) continue; // still filling the look-ahead
            const std::size_t frame = i - latency;
            result.audio.samples[frame * 2] = out_l;
            result.audio.samples[frame * 2 + 1] = out_r;
            result.limiter_gain[frame] = gain;
        }
    });
    return result;
}

} // namespace xfade::render
