// xfade_render — offline, deterministic benchmark renderer.
//
// Renders a frozen benchmark spec (benchmarks/<id>/spec.ini) in host-sized blocks and writes:
//   <out>/baseline.wav   conventional equal-power crossfade (reference; its hash is frozen)
//   <out>/protected.wav  input trim -> equal-power crossfade -> true-peak limiter
//   <out>/xfade.wav      the complete XfadeEngine (strategy from the spec, seed 1) — the instrument itself
//   <out>/bridge.wav     the generated Bridge material alone, as heard
//   <out>/metrics.json   peak, true peak, clipping and limiter activity, per timeline region
//   <out>/latent_V*.wav, latent.json   if benchmarks/<id>/latent/model.txt exists: latent variants
//   --mirror: direction check only. Renders each engine variant normally and mirrored (tracks swapped
//            between the decks, fader u -> 1 - u) and reports the difference (B -> A vs A -> B).
//   <out>/continuation_{neural,neural_recycle,granular}.wav, continuation.json   with --continuation: A ends, the
//                                       deck continues (Sprint 6N); fader script in continuation_render.hpp
//                        (--latent-depth D, default 0.75)
//                        V1 (linear path, deterministic mapping), V2 (DJ-informed path, deterministic),
//                        V4 (DJ-informed path, calibrated J) at depth 0.75, plus the L0 null test
//
//   --dub v1|v2, --dub-space S: the Dub (T03) generator version and v2's Space <-> Time dial (0 = tape
//            echo .. 1 = reverb, default 0.3) for every engine render; also writes <out>/dub.json (echo vs
//            space energy, Bridge share, tail decay). Without --dub the renders are exactly as frozen.
//   --strategy T01|T02|T03|Auto: override the spec's strategy (e.g. to see what Auto picks); also dub.json.
//
//   --strategy <T01|T02|T03|T04|auto> without --dub [--grain-adr <a ms> <d ms> <r> [body]] [--grain-neural <0..1>]
//            [--b-in-offset <s>] (cue B later, so its tempo is known before the fade; spec file untouched)
//            [--a-ends <s>] (A falls silent at that timeline time, Continue on: Neural grains get material):
//            a listening render (read-only use of the spec): only the engine, with that strategy and T04's
//            Euclidean grain settings -> <out>/xfade.wav, bridge.wav, listening.json (true peak, fade GR,
//            Bridge level, Bridge onset times, the bass swap frame, grid, pattern and relationship).
//
// Usage: xfade_render <spec.ini> <out_dir> [--root <repo_root>] [options above]

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "audio_file.hpp"
#include "bridge_metrics.hpp"
#include "latent_metrics.hpp"
#include "continuation_render.hpp"
#include "xfade/latent/sensitivity_io.hpp"
#include "benchmark_spec.hpp"
#include "render_report.hpp"
#include "renders.hpp"
#include "timeline.hpp"

namespace fs = std::filesystem;
using namespace xfade;

namespace {

int run_continuation(const tools::BenchmarkSpec& spec, const fs::path& out_dir) {
    fs::create_directories(out_dir);
    std::ofstream cj(out_dir / "continuation.json");
    cj << "{\n  \"benchmark\": \"" << spec.name << "\"";
    using C = generate::Continuation;
    struct Variant { C::Mode mode; C::Memory memory; const char* name; };
    for (const Variant v : {Variant{C::Mode::Neural, C::Memory::Keep, "neural"},
                            Variant{C::Mode::Neural, C::Memory::Recycle, "neural_recycle"},
                            Variant{C::Mode::Granular, C::Memory::Keep, "granular"}}) {
        const auto mode = v.mode;
        const char* name = v.name;
        const auto r = render::render_continuation(spec, v.mode, v.memory, 1);
        tools::write_stereo_wav(out_dir / (std::string("continuation_") + name + ".wav"), r.audio);
        render::Timeline whole{r.audio.sample_rate, r.audio.frames(), r.audio.frames(), 1};
        const auto rep = render::measure(r.audio, whole);
        cj << ",\n  \"" << name << "\": {\"started_s\": " << r.started_s << ", \"stopped_s\": " << r.stopped_s
           << ", \"cleared\": " << (r.cleared ? "true" : "false") << ", \"source_rms_db\": " << r.source_rms_db
           << ", \"continuation_rms_db\": " << r.continuation_rms_db << ", \"late_rms_db\": " << r.late_rms_db
           << ", \"slices\": " << r.slices << ", \"fallbacks\": " << r.fallbacks << ", \"continued\": " << r.continued
           << ", \"true_peak_dbtp\": " << rep.true_peak_dbtp[render::kWhole]
           << ", \"clipped\": " << rep.stats[render::kWhole].clipped() << ", \"non_finite\": " << rep.stats[render::kWhole].non_finite()
           << ", \"scores\": {\"observations\": " << r.scores.observations << ", \"esn\": " << r.scores.esn
           << ", \"mlp\": " << r.scores.mlp << ", \"mlp_trainings\": " << r.scores.mlp_trainings
           << ", \"linear\": " << r.scores.linear << ", \"persistence\": " << r.scores.persistence
           << "}, \"predictor\": \"" << generate::predictor_name(r.predictor) << "\"}";
        std::cout << spec.name << " continuation " << name << ": started " << r.started_s << " s (track ended 30 s), stopped "
                  << r.stopped_s << " s, cleared " << r.cleared << "; level " << r.continuation_rms_db << " dB vs source "
                  << r.source_rms_db << " dB (late " << r.late_rms_db << "); " << rep.true_peak_dbtp[render::kWhole] << " dBTP, "
                  << rep.stats[render::kWhole].clipped() << " clipped; slices " << r.slices << ", fallbacks " << r.fallbacks
                  << ", ran on " << 100.0 * r.continued << "% of choices";
        if (mode == generate::Continuation::Mode::Neural)
            std::cout << "; next-slice error ESN " << r.scores.esn << " MLP " << r.scores.mlp << " (" << r.scores.mlp_trainings
                      << " trainings) linear " << r.scores.linear << " persistence " << r.scores.persistence << " -> "
                      << generate::predictor_name(r.predictor);
        std::cout << "\n";
    }
    cj << "\n}\n";
    return 0;
}

double mirror_difference_db(const tools::StereoAudio& x, const tools::StereoAudio& y, std::size_t from) {
    double e = 0.0, s = 0.0;
    for (std::size_t i = 2 * from; i < x.samples.size(); ++i) {
        const double d = static_cast<double>(x.samples[i]) - y.samples[i];
        e += d * d;
        s += static_cast<double>(x.samples[i]) * x.samples[i];
    }
    return e > 0.0 ? 10.0 * std::log10(e / (s + 1e-30)) : -300.0;
}

// Decay of the Bridge (as mixed) after the fader comes to rest: Schroeder backward integration of its
// energy from the end of the fade, RT60 extrapolated from the -5 .. -25 dB span (T20 x 3), and the time
// the integrated tail takes to fall 60 dB (negative if it never does within the render).
struct TailDecay {
    double rt60_s = -1.0, to_minus60_s = -1.0, level_at_rest_db = -300.0;
};

TailDecay measure_tail(const tools::StereoAudio& bridge, const render::Timeline& t) {
    TailDecay d;
    const std::size_t start = std::min(t.fade_start + t.fade_length, t.frames);
    const std::size_t n = t.frames - start;
    if (n < 2) return d;
    std::vector<double> edc(n + 1, 0.0);
    for (std::size_t i = n; i-- > 0;) {
        const double l = bridge.left(start + i), r = bridge.right(start + i);
        edc[i] = edc[i + 1] + l * l + r * r;
    }
    if (edc[0] <= 0.0) return d;
    const double fs = static_cast<double>(t.sample_rate);
    // The level just after rest (first 100 ms), for reference.
    const std::size_t w = std::min<std::size_t>(n, static_cast<std::size_t>(0.1 * fs));
    d.level_at_rest_db = 10.0 * std::log10((edc[0] - edc[w]) / (2.0 * static_cast<double>(w)) + 1e-30);
    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0, count = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double db = 10.0 * std::log10(edc[i] / edc[0] + 1e-300);
        if (d.to_minus60_s < 0.0 && db <= -60.0) d.to_minus60_s = static_cast<double>(i) / fs;
        if (db <= -5.0 && db >= -25.0 && i % 64 == 0) {
            const double x = static_cast<double>(i) / fs;
            sx += x; sy += db; sxx += x * x; sxy += x * db; count += 1.0;
        }
    }
    if (count > 2.0) {
        const double slope = (count * sxy - sx * sy) / (count * sxx - sx * sx);
        if (slope < 0.0) d.rt60_s = -60.0 / slope;
    }
    return d;
}

int run_mirror(const tools::BenchmarkSpec& spec, const fs::path& spec_path, const render::EngineOptions& dub) {
    const double length_s = spec.pre_roll_s + spec.fade_s + spec.post_roll_s;
    const auto a = tools::read_stereo_clip(spec.a_file, spec.a_out_s - spec.pre_roll_s, length_s);
    const auto b = tools::read_stereo_clip(spec.b_file, spec.b_in_s - spec.pre_roll_s, length_s);
    const auto timeline = render::Timeline::from_spec(spec, a.sample_rate, a.frames());
    const std::size_t from = static_cast<std::size_t>(a.sample_rate); // after the first second (start-up ramp)
    std::cout << spec.name << " direction check (B->A mirrored vs A->B), difference re signal:";
    const auto report = [&](const char* name, const render::LatentOptions& o, const render::LatentOptions& o_mirrored) {
        const auto fwd = render::render_engine(timeline, a, b, spec, 1, o, false, dub);
        const auto mir = render::render_engine(timeline, a, b, spec, 1, o_mirrored, true, dub);
        std::cout << "  " << name << " " << mirror_difference_db(fwd.audio, mir.audio, from) << " dB";
    };
    report("xfade", {}, {});
    const fs::path latent_dir = spec_path.parent_path() / "latent";
    if (fs::exists(latent_dir / "model.txt")) {
        const auto model = latent::PcaModel::load(latent_dir / "model.txt");
        render::LatentOptions v2;
        v2.model = &model;
        v2.trajectory = latent::Trajectory::DJInformed;
        v2.mapping = latent::Mapping::Deterministic;
        report("latent-V2", v2, v2);
        if (fs::exists(latent_dir / "sensitivity.txt")) {
            const auto sens = latent::load_sensitivity(latent_dir / "sensitivity.txt");
            // The calibration maps each deck's actuators to that deck's track: swap columns with the tracks.
            latent::Sensitivity swapped{};
            for (std::size_t c = 0; c < swapped.size(); ++c)
                for (int deck = 0; deck < 2; ++deck)
                    for (int k = 0; k < 5; ++k)
                        swapped[c][static_cast<std::size_t>(deck * 5 + k)] = sens.j[c][static_cast<std::size_t>((1 - deck) * 5 + k)];
            render::LatentOptions v4 = v2, v4m = v2;
            v4.mapping = v4m.mapping = latent::Mapping::Calibrated;
            v4.sensitivity = &sens.j;
            v4m.sensitivity = &swapped;
            report("latent-V4", v4, v4m);
        }
    }
    std::cout << "\n";
    return 0;
}

// Bridge onsets: 2.5 ms RMS hops of the mono Bridge; an onset where a hop is 4x (12 dB) louder than the
// one before and above -45 dBFS, at most one per 40 ms. Frames on the timeline.
std::vector<std::uint64_t> bridge_onsets(const tools::StereoAudio& bridge) {
    const std::size_t hop = static_cast<std::size_t>(bridge.sample_rate * 0.0025);
    const std::size_t refractory = static_cast<std::size_t>(bridge.sample_rate * 0.040);
    const double floor = std::pow(10.0, -45.0 / 20.0);
    std::vector<std::uint64_t> onsets;
    double previous = 0.0;
    std::size_t last = 0;
    bool any = false;
    for (std::size_t start = 0; start + hop <= bridge.frames(); start += hop) {
        double e = 0.0;
        for (std::size_t i = start; i < start + hop; ++i) {
            const double m = 0.5 * (static_cast<double>(bridge.left(i)) + bridge.right(i));
            e += m * m;
        }
        const double rms = std::sqrt(e / static_cast<double>(hop));
        if (rms > floor && rms > 4.0 * previous && (!any || start - last >= refractory)) {
            onsets.push_back(start);
            last = start;
            any = true;
        }
        previous = rms;
    }
    return onsets;
}

int run_listening(const tools::BenchmarkSpec& frozen, const fs::path& out_dir, const render::EngineOptions& options) {
    // A copy: --b-in-offset moves B's cue point for this render only; the frozen spec is never written.
    tools::BenchmarkSpec spec = frozen;
    spec.b_in_s += options.b_in_offset_s;
    const double length_s = spec.pre_roll_s + spec.fade_s + spec.post_roll_s;
    const auto a = tools::read_stereo_clip(spec.a_file, spec.a_out_s - spec.pre_roll_s, length_s);
    const auto b = tools::read_stereo_clip(spec.b_file, spec.b_in_s - spec.pre_roll_s, length_s);
    if (a.sample_rate != b.sample_rate) throw std::runtime_error("sample rates differ; convert benchmark audio first");
    const auto timeline = render::Timeline::from_spec(spec, a.sample_rate, a.frames());
    const auto r = render::render_engine(timeline, a, b, spec, 1, {}, false, options);
    const auto report = render::measure(r.audio, timeline, &r.limiter_gain);
    const auto bridge = render::measure_bridge(a, b, r.bridge, r.audio, timeline);
    const auto onsets = bridge_onsets(r.bridge);

    fs::create_directories(out_dir);
    tools::write_stereo_wav(out_dir / "xfade.wav", r.audio);
    tools::write_stereo_wav(out_dir / "bridge.wav", r.bridge);
    std::ofstream json(out_dir / "listening.json");
    json << "{\n  \"benchmark\": \"" << spec.name << "\",\n  \"strategy\": \"" << r.strategy << "\",\n"
         << "  \"active_strategy\": \"" << r.active_strategy << "\",\n"
         << "  \"tracked_bpm\": [" << r.tracked_bpm[0] << ", " << r.tracked_bpm[1] << "], \"tracked_valid\": ["
         << r.tracked_valid[0] << ", " << r.tracked_valid[1] << "],\n"
         << "  \"tracked_period\": [" << r.tracked_period[0] << ", " << r.tracked_period[1] << "],\n"
         << "  \"snapshot_relationship\": {\"valid\": " << r.snapshot_relationship.valid << ", \"p\": "
         << r.snapshot_relationship.p << ", \"q\": " << r.snapshot_relationship.q << ", \"cycle\": "
         << r.snapshot_relationship.cycle << ", \"drift\": " << r.snapshot_relationship.drift << "},\n"
         << "  \"grain\": {\"attack_ms\": " << options.grain_attack_ms << ", \"decay_ms\": " << options.grain_decay_ms
         << ", \"release\": " << options.grain_release << ", \"body\": " << options.grain_body
         << ", \"neural\": " << options.grain_neural << "},\n"
         << "  \"b_in_offset_s\": " << options.b_in_offset_s << ", \"a_ends_s\": " << options.a_ends_s << ",\n"
         << "  \"sample_rate\": " << timeline.sample_rate << ",\n"
         << "  \"a_file_offset_s\": " << spec.a_out_s - spec.pre_roll_s << ", \"b_file_offset_s\": " << spec.b_in_s - spec.pre_roll_s << ",\n"
         << "  \"fade_start_frame\": " << static_cast<std::uint64_t>(spec.pre_roll_s * timeline.sample_rate)
         << ", \"fade_end_frame\": " << static_cast<std::uint64_t>((spec.pre_roll_s + spec.fade_s) * timeline.sample_rate) << ",\n"
         << "  \"true_peak_dbtp\": " << report.true_peak_dbtp[render::kWhole] << ",\n"
         << "  \"fade_gain_reduction_db\": " << report.max_gain_reduction_db[render::kFade] << ",\n"
         << "  \"clipped\": " << report.stats[render::kWhole].clipped() << ",\n"
         << "  \"bridge_contribution\": " << bridge.contribution << ", \"bridge_novelty\": " << bridge.novelty << ",\n"
         << "  \"bass_swapped\": " << (r.bass_swapped ? "true" : "false") << ", \"bass_swap_frame\": " << r.bass_swap_frame << ",\n"
         << "  \"relationship\": [" << r.relationship_p << ", " << r.relationship_q << "], \"pattern\": [" << r.pattern_k
         << ", " << r.pattern_n << "],\n"
         << "  \"grid_origin_frame\": " << r.grid_origin << ", \"grid_step_frames\": " << r.grid_step << ",\n"
         << "  \"relationship_changes\": [";
    for (std::size_t i = 0; i < r.relationship_changes.size(); ++i) {
        const auto& c = r.relationship_changes[i];
        json << (i ? ", " : "") << "[" << c.frame << ", " << c.valid << ", " << c.p << ", " << c.q << ", " << c.valid_a
             << ", " << c.valid_b << ", " << c.bpm_a << ", " << c.bpm_b << "]";
    }
    json << "],\n"
         << "  \"strategy_changes\": [";
    for (std::size_t i = 0; i < r.strategy_changes.size(); ++i)
        json << (i ? ", " : "") << "[" << r.strategy_changes[i].first << ", \"" << r.strategy_changes[i].second << "\"]";
    json << "],\n"
         << "  \"bridge_onset_frames\": [";
    for (std::size_t i = 0; i < onsets.size(); ++i) json << (i ? ", " : "") << onsets[i];
    json << "]\n}\n";
    std::cout << spec.name << " as " << r.strategy << " (played " << r.active_strategy << ", tracked " << r.tracked_bpm[0]
              << (r.tracked_valid[0] ? "" : "?") << " / " << r.tracked_bpm[1] << (r.tracked_valid[1] ? "" : "?") << " BPM): " << report.true_peak_dbtp[render::kWhole] << " dBTP, fade GR "
              << report.max_gain_reduction_db[render::kFade] << " dB, Bridge " << 100.0 * bridge.contribution
              << "% of fade energy, pattern E(" << r.pattern_k << "," << r.pattern_n << "), " << onsets.size()
              << " Bridge onsets -> " << out_dir << "\n";
    return 0;
}

int run(const fs::path& spec_path, const fs::path& out_dir, const fs::path& root, float latent_depth,
        bool continuation, bool mirror, const render::EngineOptions& listening, bool dub_report) {
    const render::EngineOptions& dub = listening; // --dub / --dub-space / --strategy for the full renders
    const tools::BenchmarkSpec spec = tools::load_benchmark_spec(spec_path, root);
    if (mirror) return run_mirror(spec, spec_path, dub);
    if (continuation) return run_continuation(spec, out_dir);
    // --strategy alone: a listening render (engine only); with --dub it overrides the full renders' strategy.
    if (!listening.strategy.empty() && !dub_report) return run_listening(spec, out_dir, listening);

    // Load exactly the stretch of each track the benchmark timeline covers.
    const double length_s = spec.pre_roll_s + spec.fade_s + spec.post_roll_s;
    const auto a = tools::read_stereo_clip(spec.a_file, spec.a_out_s - spec.pre_roll_s, length_s);
    const auto b = tools::read_stereo_clip(spec.b_file, spec.b_in_s - spec.pre_roll_s, length_s);
    if (a.sample_rate != b.sample_rate)
        throw std::runtime_error("sample rates differ (" + std::to_string(a.sample_rate) + " vs " +
                                 std::to_string(b.sample_rate) + "); convert benchmark audio first");
    const auto timeline = render::Timeline::from_spec(spec, a.sample_rate, a.frames());

    // Render both chains and measure them.
    const auto baseline = render::render_baseline(timeline, a, b, static_cast<std::size_t>(spec.block_size));
    const auto protect = render::render_protected(timeline, a, b, spec);
    const auto baseline_report = render::measure(baseline, timeline);
    const auto protected_report = render::measure(protect.audio, timeline, &protect.limiter_gain);
    const std::uint64_t seed = 1;
    const auto xfade_render = render::render_engine(timeline, a, b, spec, seed, {}, false, dub);
    const auto xfade_report = render::measure(xfade_render.audio, timeline, &xfade_render.limiter_gain);
    const auto bridge = render::measure_bridge(a, b, xfade_render.bridge, xfade_render.audio, timeline);

    fs::create_directories(out_dir);
    tools::write_stereo_wav(out_dir / "baseline.wav", baseline);
    tools::write_stereo_wav(out_dir / "protected.wav", protect.audio);
    tools::write_stereo_wav(out_dir / "xfade.wav", xfade_render.audio);
    tools::write_stereo_wav(out_dir / "bridge.wav", xfade_render.bridge);

    std::ofstream json(out_dir / "metrics.json");
    json << "{\n"
         << "  \"benchmark\": \"" << spec.name << "\",\n"
         << "  \"sample_rate\": " << timeline.sample_rate << ",\n"
         << "  \"block_size\": " << spec.block_size << ",\n"
         << "  \"frames\": " << timeline.frames << ",\n"
         << "  \"input_trim_db\": " << spec.input_trim_db << ",\n"
         << "  \"ceiling_dbtp\": " << spec.ceiling_dbtp << ",\n"
         << "  \"limiter_latency_samples\": " << protect.limiter_latency << ",\n";
    render::write_report_json(json, "baseline_equal_power", baseline_report);
    json << ",\n";
    render::write_report_json(json, "protected_true_peak", protected_report);
    json << ",\n";
    render::write_report_json(json, "xfade_engine", xfade_report);
    json << ",\n  \"xfade_strategy\": \"" << xfade_render.strategy << "\",\n"
         << "  \"xfade_seed\": " << xfade_render.seed << ",\n"
         << "  \"bridge\": {\"contribution\": " << bridge.contribution << ", \"novelty\": " << bridge.novelty
         << ", \"mfcc_distance_bridge_a\": " << bridge.distance_bridge_a << ", \"mfcc_distance_bridge_b\": "
         << bridge.distance_bridge_b << ", \"mfcc_distance_a_b\": " << bridge.distance_a_b << "}\n}\n";

    // --- Latent variants (Sprint 3L), when the pair has a fitted model ---
    const fs::path latent_dir = spec_path.parent_path() / "latent";
    if (fs::exists(latent_dir / "model.txt")) {
        const auto model = latent::PcaModel::load(latent_dir / "model.txt");
        const bool has_j = fs::exists(latent_dir / "sensitivity.txt");
        latent::SensitivityFile sens;
        if (has_j) sens = latent::load_sensitivity(latent_dir / "sensitivity.txt");

        // L0: latent loaded and enabled at depth 0 must be bit-identical to V0.
        render::LatentOptions l0;
        l0.model = &model;
        l0.depth = 0.0f;
        const auto null_render = render::render_engine(timeline, a, b, spec, seed, l0, false, dub);
        const bool l0_pass = null_render.audio.samples == xfade_render.audio.samples;

        std::ofstream lj(out_dir / "latent.json");
        lj << "{\n  \"benchmark\": \"" << spec.name << "\",\n  \"components\": " << model.k()
           << ",\n  \"explained_variance\": " << model.cumulative_explained(model.k()) << ",\n  \"depth\": " << latent_depth << ",\n"
           << "  \"l0_null_test\": \"" << (l0_pass ? "PASS" : "FAIL") << "\",\n  \"variants\": {\n";
        const auto v0_lin = render::measure_tracking(a, b, xfade_render.audio, timeline, model, latent::Trajectory::Linear);
        const auto v0_dj = render::measure_tracking(a, b, xfade_render.audio, timeline, model, latent::Trajectory::DJInformed);
        lj << "    \"V0\": {\"tracking_linear\": " << v0_lin.mean_error << ", \"tracking_dj\": " << v0_dj.mean_error
           << ", \"fade_gr_db\": " << xfade_report.max_gain_reduction_db[render::kFade] << "}";
        std::cout << "  latent: L0 null test " << (l0_pass ? "PASS" : "FAIL") << "; V0 tracking lin "
                  << v0_lin.mean_error << " / dj " << v0_dj.mean_error << "; share of error a cut can reduce "
                  << v0_lin.reachable_share << "; mean signed error per PC:";
        for (std::size_t c = 0; c < model.k(); ++c) std::cout << ' ' << v0_lin.mean_signed[c];
        std::cout << "\n";

        struct Variant { const char* name; latent::Trajectory t; latent::Mapping m; };
        for (const Variant v : {Variant{"V1", latent::Trajectory::Linear, latent::Mapping::Deterministic},
                                Variant{"V2", latent::Trajectory::DJInformed, latent::Mapping::Deterministic},
                                Variant{"V4", latent::Trajectory::DJInformed, latent::Mapping::Calibrated}}) {
            if (v.m == latent::Mapping::Calibrated && !has_j) continue;
            render::LatentOptions o;
            o.model = &model;
            o.depth = latent_depth;
            o.sensitivity = has_j ? &sens.j : nullptr;
            o.trajectory = v.t;
            o.mapping = v.m;
            const auto r = render::render_engine(timeline, a, b, spec, seed, o, false, dub);
            const auto rep = render::measure(r.audio, timeline, &r.limiter_gain);
            const auto tr = render::measure_tracking(a, b, r.audio, timeline, model, v.t);
            const auto& v0_ref = v.t == latent::Trajectory::Linear ? v0_lin : v0_dj;
            tools::write_stereo_wav(out_dir / (std::string("latent_") + v.name + ".wav"), r.audio);
            lj << ",\n    \"" << v.name << "\": {\"trajectory\": \"" << (v.t == latent::Trajectory::Linear ? "linear" : "dj_informed")
               << "\", \"mapping\": \"" << (v.m == latent::Mapping::Calibrated ? "calibrated" : "deterministic")
               << "\", \"tracking\": " << tr.mean_error << ", \"tracking_v0_same_target\": " << v0_ref.mean_error
               << ", \"true_peak_dbtp\": " << rep.true_peak_dbtp[render::kWhole] << ", \"clipped\": "
               << rep.stats[render::kWhole].clipped() << ", \"non_finite\": " << rep.stats[render::kWhole].non_finite()
               << ", \"fade_gr_db\": " << rep.max_gain_reduction_db[render::kFade] << "}";
            std::cout << "  latent " << v.name << ": tracking " << tr.mean_error << " (V0 " << v0_ref.mean_error << "), "
                      << rep.true_peak_dbtp[render::kWhole] << " dBTP, " << rep.stats[render::kWhole].clipped()
                      << " clipped, fade GR " << rep.max_gain_reduction_db[render::kFade] << " dB; active "
                      << r.latent_blocks << " blocks, mean weight " << r.latent_mean_weight << ", mean total cut "
                      << r.latent_mean_total_cut_db << " dB\n";
        }
        lj << "\n  }\n}\n";
    }

    if (dub_report) {
        const auto tail = measure_tail(xfade_render.bridge, timeline);
        const double total = xfade_render.dub_echo_energy + xfade_render.dub_space_energy;
        const double echo_share = total > 0.0 ? xfade_render.dub_echo_energy / total : 0.0;
        std::ofstream dj(out_dir / "dub.json");
        dj << "{\n  \"benchmark\": \"" << spec.name << "\",\n  \"strategy\": \"" << xfade_render.strategy
           << "\",\n  \"active_strategy\": \"" << xfade_render.active_strategy << "\",\n  \"dub_version\": " << dub.version << ",\n  \"dub_space\": " << dub.space
           << ",\n  \"true_peak_dbtp\": " << xfade_report.true_peak_dbtp[render::kWhole]
           << ",\n  \"clipped\": " << xfade_report.stats[render::kWhole].clipped()
           << ",\n  \"fade_gr_db\": " << xfade_report.max_gain_reduction_db[render::kFade]
           << ",\n  \"post_roll_gr_db\": " << xfade_report.max_gain_reduction_db[render::kPostRoll]
           << ",\n  \"bridge_share_of_fade\": " << bridge.contribution
           << ",\n  \"echo_energy_share\": " << echo_share << ",\n  \"space_energy_share\": " << (total > 0.0 ? 1.0 - echo_share : 0.0)
           << ",\n  \"tail_rt60_s\": " << tail.rt60_s << ",\n  \"tail_to_minus60_s\": " << tail.to_minus60_s
           << ",\n  \"tail_level_at_rest_db\": " << tail.level_at_rest_db << "\n}\n";
        std::cout << spec.name << " (" << xfade_render.strategy << " -> " << xfade_render.active_strategy << ") dub v"
                  << dub.version << " space " << dub.space << ": " << xfade_report.true_peak_dbtp[render::kWhole]
                  << " dBTP, " << xfade_report.stats[render::kWhole].clipped() << " clipped, fade GR "
                  << xfade_report.max_gain_reduction_db[render::kFade] << " dB, Bridge " << 100.0 * bridge.contribution
                  << "% of fade, echo/space energy " << 100.0 * echo_share << "/" << 100.0 * (total > 0.0 ? 1.0 - echo_share : 0.0)
                  << "%, tail RT60 " << tail.rt60_s << " s, -60 dB after " << tail.to_minus60_s << " s\n";
    }

    std::cout << spec.name << ": baseline " << baseline_report.true_peak_dbtp[render::kWhole] << " dBTP ("
              << baseline_report.stats[render::kWhole].clipped() << " clipped) -> protected "
              << protected_report.true_peak_dbtp[render::kWhole] << " dBTP ("
              << protected_report.stats[render::kWhole].clipped() << " clipped), max gain reduction "
              << protected_report.max_gain_reduction_db[render::kWhole] << " dB\n"
              << "  xfade (" << xfade_render.strategy << "): " << xfade_report.true_peak_dbtp[render::kWhole] << " dBTP ("
              << xfade_report.stats[render::kWhole].clipped() << " clipped), fade GR "
              << xfade_report.max_gain_reduction_db[render::kFade] << " dB; Bridge contribution "
              << 100.0 * bridge.contribution << "%, novelty " << bridge.novelty << "\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: xfade_render <spec.ini> <out_dir> [--root <repo_root>] [--continuation] [--mirror]\n"
                     "       [--latent-depth d] [--tempo v1|v2] [--prior <A bpm> <B bpm>] [--excursion e]\n";
        return 2;
    }
    fs::path root = fs::current_path();
    float latent_depth = 0.75f;
    bool continuation = false, mirror = false, dub_report = false;
    render::EngineOptions listening;
    for (int i = 3; i < argc; ++i) {
        if (std::string(argv[i]) == "--continuation") continuation = true;
        if (std::string(argv[i]) == "--mirror") mirror = true;
    }
    render::EngineExtras extras;
    for (int i = 3; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--tempo") extras.tempo = std::string(argv[i + 1]) == "v2" ? features::TempoVersion::V2 : features::TempoVersion::V1;
        if (std::string(argv[i]) == "--excursion") extras.excursion = std::stof(argv[i + 1]);
        if (std::string(argv[i]) == "--prior" && i + 2 < argc) {
            extras.prior_bpm[0] = std::stod(argv[i + 1]);
            extras.prior_bpm[1] = std::stod(argv[i + 2]);
        }
    }
    render::set_engine_extras(extras);
    for (int i = 3; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--root") root = argv[i + 1];
        if (std::string(argv[i]) == "--latent-depth") latent_depth = std::stof(argv[i + 1]);
        if (std::string(argv[i]) == "--dub") {
            const std::string v = argv[i + 1];
            if (v != "v1" && v != "v2") {
                std::cerr << "xfade_render: --dub takes v1 or v2\n";
                return 2;
            }
            listening.version = v == "v2" ? 2 : 1;
            dub_report = true;
        }
        if (std::string(argv[i]) == "--dub-space") {
            listening.space = std::stof(argv[i + 1]);
            dub_report = true;
        }
        if (std::string(argv[i]) == "--strategy") listening.strategy = argv[i + 1];
        if (std::string(argv[i]) == "--grain-neural") listening.grain_neural = std::stof(argv[i + 1]);
        if (std::string(argv[i]) == "--b-in-offset") listening.b_in_offset_s = std::stod(argv[i + 1]);
        if (std::string(argv[i]) == "--a-ends") listening.a_ends_s = std::stod(argv[i + 1]);
        if (std::string(argv[i]) == "--grain-adr" && i + 3 < argc) {
            listening.grain_adr_set = true;
            listening.grain_attack_ms = std::stof(argv[i + 1]);
            listening.grain_decay_ms = std::stof(argv[i + 2]);
            listening.grain_release = std::stof(argv[i + 3]);
            if (i + 4 < argc && argv[i + 4][0] != '-') listening.grain_body = std::stof(argv[i + 4]);
        }
    }
    if ((listening.grain_adr_set || listening.grain_neural != 0.0f) && listening.strategy.empty()) {
        std::cerr << "xfade_render: --grain-adr / --grain-neural need --strategy (a listening render)\n";
        return 2;
    }
    try {
        return run(argv[1], argv[2], root, latent_depth, continuation, mirror, listening, dub_report);
    } catch (const std::exception& e) {
        std::cerr << "xfade_render: " << e.what() << "\n";
        return 1;
    }
}
