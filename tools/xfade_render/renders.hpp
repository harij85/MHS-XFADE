#pragma once

// The signal chains xfade_render can run over a benchmark. Each processes the audio in host-sized
// blocks, exactly as a real-time callback would, so the same DSP objects run here and live.

#include "xfade/features/listener.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "audio_file.hpp"
#include "benchmark_spec.hpp"
#include "timeline.hpp"
#include "xfade/latent/latent_controller.hpp"
#include "xfade/latent/pca_model.hpp"
#include "xfade/rhythm/relationship.hpp"

namespace xfade::render {

// Reference: the conventional equal-power crossfade, no trim, no protection.
// Its output hash is part of the frozen benchmark and must not change.
tools::StereoAudio render_baseline(const Timeline& timeline, const tools::StereoAudio& a,
                                   const tools::StereoAudio& b, std::size_t block_size);

struct ProtectedRender {
    tools::StereoAudio audio;
    std::vector<double> limiter_gain; // per frame, aligned with `audio`
    std::uint32_t limiter_latency = 0;  // removed from `audio` so it lines up with the timeline
};

// The real-time MixerCore (manual mode, equal-power curve) driven one fader position per block:
// input trim on A and B -> ramped fader VCAs -> true-peak limiter at the spec's ceiling.
// The limiter's look-ahead latency is compensated; `limiter_gain` has block resolution.
ProtectedRender render_protected(const Timeline& timeline, const tools::StereoAudio& a,
                                 const tools::StereoAudio& b, const tools::BenchmarkSpec& spec);

struct EngineRender {
    tools::StereoAudio audio;
    tools::StereoAudio bridge;        // the Bridge as mixed (amount x trim x level match, block resolution)
    std::vector<double> limiter_gain; // block resolution
    std::uint32_t latency = 0;
    std::string strategy;             // the strategy that ran
    std::uint64_t seed = 0;
    // Latent activity during the render: blocks with the layer applied, mean weight d*w(u), and the
    // mean (over those blocks) of the summed cuts across all actuators, in dB.
    std::uint64_t latent_blocks = 0;
    double latent_mean_weight = 0.0, latent_mean_total_cut_db = 0.0;
    // Dub (T03) network: energy written by its echo and its space over the whole render, before the
    // Bridge's amount VCA and level matcher (so their ratio is the network's own balance).
    double dub_echo_energy = 0.0, dub_space_energy = 0.0;
    // Rhythmic bridge listening renders: the first bass swap (timeline frame), the Bridge grid and
    // Euclidean pattern as set at Prepare, and the relationship the transition froze.
    bool bass_swapped = false;
    std::uint64_t bass_swap_frame = 0;
    std::uint64_t grid_origin = 0;
    double grid_step = 0.0;
    int pattern_k = 0, pattern_n = 0, relationship_p = 0, relationship_q = 0;
    std::string active_strategy;              // what the controller played once under way (Auto resolves; T04 may fall back to T03)
    double tracked_bpm[2] = {0.0, 0.0};       // the tempos the tracker reported when it was chosen
    bool tracked_valid[2] = {false, false};
    double tracked_period[2] = {0.0, 0.0};       // samples, as that snapshot carried them
    rhythm::Relationship snapshot_relationship{}; // the A-oriented relationship in that snapshot
    // Every change of the snapshot's relationship, a deck's tempo validity, or a tempo by > 1 BPM:
    // diagnostics for why T04 did or did not engage.
    struct RelationshipChange {
        std::uint64_t frame;
        bool valid;
        int p, q;
        bool valid_a, valid_b;
        double bpm_a, bpm_b;
    };
    std::vector<RelationshipChange> relationship_changes;
    std::vector<std::pair<std::uint64_t, std::string>> strategy_changes; // (timeline frame, strategy now active)
};

// Render overrides (read-only use of the frozen specs). Defaults = the spec's own render.
struct EngineOptions {
    std::string strategy;            // "" = from the spec; else T01, T02, T03, T04 or Auto
    // Dub (T03) generator: version 1 (default, the renders as frozen) or 2 (tape echo + controlled
    // space), and v2's Space <-> Time dial.
    int version = 1;
    float space = 0.3f;
    // T04's Euclidean grains.
    bool grain_adr_set = false;
    float grain_attack_ms = 1.0f, grain_decay_ms = 0.0f, grain_release = 0.0f, grain_body = 0.5f;
    float grain_neural = 0.0f;
    double b_in_offset_s = 0.0;      // listening only: cue B this much later (the spec file is not changed)
    double a_ends_s = -1.0;          // listening only: >= 0 silences A from this timeline time, Continue on
};

// Optional latent layer for an engine render (Sprint 3L variants).
struct LatentOptions {
    const latent::PcaModel* model = nullptr;      // null: no latent layer at all (V0)
    const latent::Sensitivity* sensitivity = nullptr;
    float depth = 0.75f;
    latent::Trajectory trajectory = latent::Trajectory::Linear;
    latent::Mapping mapping = latent::Mapping::Deterministic;
};

// Newer engine features for assessment renders (xfade_render --tempo v2 --prior A B --excursion e).
// Defaults change nothing. Priors belong to the tracks: a mirrored render swaps them with the tracks.
struct EngineExtras {
    features::TempoVersion tempo = features::kDefaultTempoVersion;
    double prior_bpm[2] = {0.0, 0.0};  // TempoTrackerV2 hint per track (A, B); 0 = none
    float excursion = 0.0f;            // POC excursion on the latent layer (latent/trajectory.hpp)
};
void set_engine_extras(const EngineExtras& extras);

// Direction check: `mirrored` swaps the tracks between the decks and mirrors the fader (u -> 1 - u),
// so a symmetric instrument produces the same output as the normal render (B -> A == A -> B).

// The complete XfadeEngine (offline analysis, deterministic) with the fixture's expected strategy
// (T03 falls back to Auto until the dub strategy exists) and a fixed seed.
EngineRender render_engine(const Timeline& timeline, const tools::StereoAudio& a, const tools::StereoAudio& b,
                           const tools::BenchmarkSpec& spec, std::uint64_t seed, const LatentOptions& latent = {},
                           bool mirrored = false, const EngineOptions& options = {});

} // namespace xfade::render
