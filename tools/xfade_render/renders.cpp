#include "renders.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "xfade/dsp/fader_curves.hpp"
#include "xfade/engine/xfade_engine.hpp"
#include "xfade/mixer/mixer_core.hpp"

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

    // Deliberately *not* MixerCore: the baseline is the frozen reference — an ideal per-sample
    // equal-power crossfade with no trim, ramps or protection. Its hash must never change.
    for_each_block(timeline.frames, block_size, [&](std::size_t start, std::size_t count) {
        for (std::size_t i = start; i < start + count; ++i) {
            // B is silent before the fade starts, as on a channel that has not been faded up.
            const auto g = dsp::evaluate_curve(static_cast<float>(timeline.fader_position(i)),
                                               dsp::FaderCurve::EqualPower);
            out.samples[i * 2] = g.a * a.left(i) + g.b * b.left(i);
            out.samples[i * 2 + 1] = g.a * a.right(i) + g.b * b.right(i);
        }
    });
    return out;
}

ProtectedRender render_protected(const Timeline& timeline, const tools::StereoAudio& a,
                                 const tools::StereoAudio& b, const tools::BenchmarkSpec& spec) {
    // The real-time mixer, driven exactly as a host would drive it: one fader position per block.
    mixer::MixerCore mixer;
    mixer.prepare(timeline.sample_rate);
    mixer.set_input_trim_db(static_cast<float>(spec.input_trim_db));
    mixer.set_output_ceiling_db(spec.ceiling_dbtp);
    mixer.set_curve(dsp::FaderCurve::EqualPower);

    const std::size_t latency = mixer.latency_samples();
    const auto block = static_cast<std::size_t>(spec.block_size);

    ProtectedRender result;
    result.limiter_latency = static_cast<std::uint32_t>(latency);
    result.audio.sample_rate = timeline.sample_rate;
    result.audio.samples.assign(timeline.frames * 2, 0.0f);
    result.limiter_gain.assign(timeline.frames, 1.0);

    // Host-style de-interleaved block buffers, allocated once up front.
    std::vector<float> a_l(block), a_r(block), b_l(block), b_r(block), out_l(block), out_r(block);

    // Run `latency` extra frames of silence so the limiter's look-ahead is flushed, and write each
    // output `latency` frames earlier so it lines up with the input timeline.
    const std::size_t total = timeline.frames + latency;
    for_each_block(total, block, [&](std::size_t start, std::size_t count) {
        for (std::size_t k = 0; k < count; ++k) {
            const std::size_t i = start + k;
            const bool in_range = i < timeline.frames;
            a_l[k] = in_range ? a.left(i) : 0.0f;
            a_r[k] = in_range ? a.right(i) : 0.0f;
            b_l[k] = in_range ? b.left(i) : 0.0f;
            b_r[k] = in_range ? b.right(i) : 0.0f;
        }
        mixer.set_fader_position(static_cast<float>(timeline.fader_position(std::min(start, timeline.frames))));
        mixer.process(a_l.data(), a_r.data(), b_l.data(), b_r.data(), out_l.data(), out_r.data(), count);
        // Limiter activity is metered per block, so the gain trace has block resolution.
        const double block_gain = mixer.take_meters().min_limiter_gain;

        for (std::size_t k = 0; k < count; ++k) {
            const std::size_t i = start + k;
            if (i < latency) continue; // still filling the look-ahead
            const std::size_t frame = i - latency;
            result.audio.samples[frame * 2] = out_l[k];
            result.audio.samples[frame * 2 + 1] = out_r[k];
            result.limiter_gain[frame] = block_gain;
        }
    });
    return result;
}

namespace {
EngineExtras g_extras;
} // namespace

void set_engine_extras(const EngineExtras& extras) { g_extras = extras; }

EngineRender render_engine(const Timeline& timeline, const tools::StereoAudio& a, const tools::StereoAudio& b,
                           const tools::BenchmarkSpec& spec, std::uint64_t seed, const LatentOptions& latent_options,
                           bool mirrored, const EngineOptions& options) {
    using transition::Strategy;
    const std::string& name = options.strategy.empty() ? spec.expected_strategy : options.strategy;
    const Strategy strategy = name == "T01"   ? Strategy::T01
                              : name == "T02" ? Strategy::T02
                              : name == "T03" ? Strategy::T03
                              : name == "T04" ? Strategy::T04
                                              : Strategy::Auto;
    const EngineOptions& dub = options; // Dub version and Space <-> Time

    auto engine = std::make_unique<engine::XfadeEngine>();
    engine->set_strategy(strategy);
    engine->set_tempo_version(g_extras.tempo);
    engine->set_dub_version(dub.version);
    engine->set_dub_space(dub.space);
    engine->prepare(timeline.sample_rate, engine::AnalysisMode::Offline, seed);
    for (int deck = 0; deck < 2; ++deck)
        engine->set_tempo_prior(deck, g_extras.prior_bpm[mirrored ? 1 - deck : deck]);
    engine->set_input_trim_db(static_cast<float>(spec.input_trim_db));
    engine->set_output_ceiling_db(spec.ceiling_dbtp);
    if (options.grain_adr_set)
        engine->set_grain_adr(options.grain_attack_ms, options.grain_decay_ms, options.grain_release, options.grain_body);
    if (options.grain_neural != 0.0f) engine->set_grain_neural(options.grain_neural);
    if (options.a_ends_s >= 0.0) engine->set_continuation(true); // the device's default; generates once A ends
    if (latent_options.model) {
        engine->load_latent(*latent_options.model, latent_options.sensitivity);
        engine->set_latent_enabled(true);
        engine->set_latent_depth(latent_options.depth);
        engine->set_latent_trajectory(latent_options.trajectory);
        engine->set_latent_mapping(latent_options.mapping);
        if (g_extras.excursion > 0.0f) engine->set_latent_excursion(g_extras.excursion);
    }

    const std::size_t latency = engine->mixer().latency_samples();
    const auto block = static_cast<std::size_t>(spec.block_size);
    EngineRender result;
    result.latency = static_cast<std::uint32_t>(latency);
    result.seed = seed;
    result.strategy = transition::strategy_name(strategy);
    for (auto* out : {&result.audio, &result.bridge}) {
        out->sample_rate = timeline.sample_rate;
        out->samples.assign(timeline.frames * 2, 0.0f);
    }
    result.limiter_gain.assign(timeline.frames, 1.0);

    std::vector<float> a_l(block), a_r(block), b_l(block), b_r(block), out_l(block), out_r(block);
    const std::size_t total = timeline.frames + latency;
    for_each_block(total, block, [&](std::size_t start, std::size_t count) {
        for (std::size_t k = 0; k < count; ++k) {
            const std::size_t i = start + k;
            const bool in_range = i < timeline.frames;
            const auto& deck_a = mirrored ? b : a;   // mirrored: the tracks swap decks
            const auto& deck_b = mirrored ? a : b;
            // Listening renders may end track A early (as when the outgoing track runs out in a set).
            const bool a_on = options.a_ends_s < 0.0 || static_cast<double>(i) < options.a_ends_s * timeline.sample_rate;
            a_l[k] = in_range && a_on ? deck_a.left(i) : 0.0f;
            a_r[k] = in_range && a_on ? deck_a.right(i) : 0.0f;
            b_l[k] = in_range ? deck_b.left(i) : 0.0f;
            b_r[k] = in_range ? deck_b.right(i) : 0.0f;
        }
        const double u = timeline.fader_position(std::min(start, timeline.frames));
        engine->set_fader_position(static_cast<float>(mirrored ? 1.0 - u : u));
        engine->process(a_l.data(), a_r.data(), b_l.data(), b_r.data(), out_l.data(), out_r.data(), count);
        const double block_gain = engine->mixer().take_meters().min_limiter_gain;
        const float bridge_gain = engine->mixer().bridge_effective_gain(); // as actually mixed
        const auto v1 = engine->dub_v1().take_energy();
        const auto v2 = engine->dub_v2().take_energy();
        result.dub_echo_energy += v1.echo + v2.echo;
        result.dub_space_energy += v1.space + v2.space;
        if (!result.bass_swapped && engine->diagnostics().bass_swapped) {
            result.bass_swapped = true;
            result.bass_swap_frame = start; // the swap lands within this block (block resolution)
        }
        {
            const std::string now_playing = transition::strategy_name(engine->diagnostics().strategy);
            if (result.strategy_changes.empty() || result.strategy_changes.back().second != now_playing)
                result.strategy_changes.emplace_back(start, now_playing);
        }
        {
            const auto& pol = engine->latest_policy();
            const auto& rel = pol.relationship;
            const auto& log = result.relationship_changes;
            if (log.empty() || log.back().valid != rel.valid || log.back().p != rel.p || log.back().q != rel.q ||
                log.back().valid_a != pol.deck[0].tempo_valid || log.back().valid_b != pol.deck[1].tempo_valid ||
                std::abs(log.back().bpm_a - pol.deck[0].bpm) > 1.0 || std::abs(log.back().bpm_b - pol.deck[1].bpm) > 1.0)
                result.relationship_changes.push_back({start, rel.valid, rel.p, rel.q, pol.deck[0].tempo_valid,
                                                       pol.deck[1].tempo_valid, pol.deck[0].bpm, pol.deck[1].bpm});
        }
        // The strategy settles when the controller leaves Idle (it re-chooses every block until then).
        if (result.active_strategy.empty() && engine->diagnostics().state == transition::State::Transition) {
            result.active_strategy = transition::strategy_name(engine->diagnostics().strategy);
            result.snapshot_relationship = engine->latest_policy().relationship;
            for (int d = 0; d < 2; ++d) {
                result.tracked_bpm[d] = engine->latest_policy().deck[d].bpm;
                result.tracked_valid[d] = engine->latest_policy().deck[d].tempo_valid;
                result.tracked_period[d] = engine->latest_policy().deck[d].period;
            }
        }
        if (result.pattern_n == 0 && engine->slices().has_pattern()) {
            result.pattern_k = engine->slices().pattern().k;
            result.pattern_n = engine->slices().pattern().n;
            result.grid_origin = engine->slices().grid_origin();
            result.grid_step = engine->slices().step_length();
            result.relationship_p = engine->relationship().p;
            result.relationship_q = engine->relationship().q;
        }
        if (engine->diagnostics().latent_active) {
            ++result.latent_blocks;
            result.latent_mean_weight += engine->diagnostics().latent_weight;
            for (float db : engine->latest_latent().db) result.latent_mean_total_cut_db += db;
        }
        for (std::size_t k = 0; k < count; ++k) {
            const std::size_t i = start + k;
            if (i < timeline.frames) { // the Bridge enters the mix before the limiter's look-ahead delay
                result.bridge.samples[i * 2] = bridge_gain * engine->last_bridge_left()[k];
                result.bridge.samples[i * 2 + 1] = bridge_gain * engine->last_bridge_right()[k];
            }
            if (i < latency) continue;
            const std::size_t frame = i - latency;
            result.audio.samples[frame * 2] = out_l[k];
            result.audio.samples[frame * 2 + 1] = out_r[k];
            result.limiter_gain[frame] = block_gain;
        }
    });
    if (result.latent_blocks) {
        result.latent_mean_weight /= static_cast<double>(result.latent_blocks);
        result.latent_mean_total_cut_db /= static_cast<double>(result.latent_blocks);
    }
    return result;
}

} // namespace xfade::render
