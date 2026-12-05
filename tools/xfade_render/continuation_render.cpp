#include "continuation_render.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "xfade/engine/xfade_engine.hpp"

namespace xfade::render {

namespace {

constexpr double kLead = 30.0, kAfter = 60.0;

// Fader position at t seconds after A ends (negative: before).
float fader_after_end(double t) {
    if (t < 30.0) return 0.0f;
    if (t < 40.0) return static_cast<float>(0.5 * (t - 30.0) / 10.0);
    if (t < 45.0) return static_cast<float>(0.5 - 0.35 * (t - 40.0) / 5.0);
    if (t < 55.0) return static_cast<float>(0.15 + 0.85 * (t - 45.0) / 10.0);
    return 1.0f;
}

double rms_db(const tools::StereoAudio& x, double from_s, double to_s) {
    const auto from = static_cast<std::size_t>(from_s * x.sample_rate), to = static_cast<std::size_t>(to_s * x.sample_rate);
    double e = 0.0;
    for (std::size_t i = from; i < to && i < x.frames(); ++i)
        e += 0.5 * (double(x.left(i)) * x.left(i) + double(x.right(i)) * x.right(i));
    return 10.0 * std::log10(e / static_cast<double>(std::max<std::size_t>(to - from, 1)) + 1e-20);
}

} // namespace

ContinuationRender render_continuation(const tools::BenchmarkSpec& spec, generate::Continuation::Mode mode,
                                       generate::Continuation::Memory memory, std::uint64_t seed) {
    const auto a = tools::read_stereo_clip(spec.a_file, spec.a_out_s - kLead, kLead);
    const auto b = tools::read_stereo_clip(spec.b_file, spec.b_in_s - kLead, kLead + kAfter);
    const int rate = a.sample_rate;
    const auto total = static_cast<std::size_t>((kLead + kAfter) * rate);
    const auto end = static_cast<std::size_t>(kLead * rate);

    using transition::Strategy;
    auto engine = std::make_unique<engine::XfadeEngine>();
    engine->set_strategy(spec.expected_strategy == "T01"   ? Strategy::T01
                         : spec.expected_strategy == "T02" ? Strategy::T02
                         : spec.expected_strategy == "T03" ? Strategy::T03
                                                           : Strategy::Auto);
    engine->prepare(rate, engine::AnalysisMode::Offline, seed);
    engine->set_input_trim_db(static_cast<float>(spec.input_trim_db));
    engine->set_output_ceiling_db(spec.ceiling_dbtp);
    engine->set_continuation(true);
    engine->set_continuation_mode(mode);
    engine->set_continuation_memory(memory);

    ContinuationRender result;
    result.track_end_s = kLead;
    result.audio.sample_rate = rate;
    result.audio.samples.assign(total * 2, 0.0f);
    const auto block = static_cast<std::size_t>(spec.block_size);
    std::vector<float> al(block), ar(block), bl(block), br(block), ol(block), orr(block);
    for (std::size_t start = 0; start < total; start += block) {
        const std::size_t n = std::min(block, total - start);
        for (std::size_t k = 0; k < n; ++k) {
            const std::size_t i = start + k;
            al[k] = i < end && i < a.frames() ? a.left(i) : 0.0f;   // A has finished after `end`
            ar[k] = i < end && i < a.frames() ? a.right(i) : 0.0f;
            bl[k] = i < b.frames() ? b.left(i) : 0.0f;
            br[k] = i < b.frames() ? b.right(i) : 0.0f;
        }
        const double t = static_cast<double>(start) / rate - kLead;
        engine->set_fader_position(fader_after_end(t));
        engine->process(al.data(), ar.data(), bl.data(), br.data(), ol.data(), orr.data(), n);
        for (std::size_t k = 0; k < n; ++k) {
            result.audio.samples[2 * (start + k)] = ol[k];
            result.audio.samples[2 * (start + k) + 1] = orr[k];
        }
        const auto state = engine->diagnostics().continuation[0];
        const double now_s = static_cast<double>(start) / rate;
        if (result.started_s < 0 && state == generate::Continuation::State::Generating) result.started_s = now_s;
        if (result.started_s >= 0 && result.stopped_s < 0 && state == generate::Continuation::State::Clearing)
            result.stopped_s = now_s;
        if (start + n >= total) result.cleared = state == generate::Continuation::State::Listening && result.stopped_s >= 0;
        // Model scores and choices just before the stop (a stop resets the model).
        if (result.stopped_s < 0) {
            result.scores = engine->continuation_model().scores(0);
            result.predictor = engine->continuation_model().active_predictor(0);
            result.slices = engine->continuation(0).slices_generated();
            result.fallbacks = engine->continuation(0).fallbacks();
            const auto replies = engine->continuation_model().replies_sent();
            result.continued = replies ? static_cast<double>(engine->continuation_model().continued()) / replies : 0.0;
        }
    }
    result.source_rms_db = rms_db(result.audio, kLead - 9.0, kLead);
    result.continuation_rms_db = rms_db(result.audio, kLead + 5.0, kLead + 25.0);
    result.late_rms_db = rms_db(result.audio, kLead + 20.0, kLead + 28.0);
    return result;
}

} // namespace xfade::render
