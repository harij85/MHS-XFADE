#pragma once

// SetMap — one shared latent space for a whole set, and a playlist through it (Sprint 7S).
//
// Input: the listener frames of every track (TrackAnalysis). Output:
//   * one PcaModel fitted on all tracks (audible frames only, every track contributing the same
//     number of frames so no track dominates, chroma masked: the per-pair fit's recipe, set-wide);
//   * per track: tempo, energy, key, intro/outro profiles, latent centroid and spread;
//   * per ordered pair A -> B: the latent distance from A's outro to B's intro, the tempo gap, a cost
//     and the transition style the controller's Auto would pick;
//   * the cheapest playlist (an open path through every track) and next-track suggestions.
//
// Pair cost (dimensionless, lower = smoother):
//   cost = d(outro A, intro B) / median d  +  tempo_weight * min(gap, kStyleT02Gap) / kStyleT02Gap
// The latent term is normalised by the set's own median pair distance, so 1.0 is "a typical jump in
// this set". The tempo gap is octave-folded as the controller folds it, and stops counting at the
// T02/T03 boundary: beyond it the transition is dub (no beat link), so a 20% gap is no worse than 9%.
// An unreliable tempo on either side counts as that boundary.
//
// The style is not re-implemented: auto_style() drives a real TransitionController in Auto, so the set
// map always agrees with the device's thresholds.
//
// Everything is deterministic: fixed iteration order, ties broken by the lower index, no clocks.
// Host-side and offline only.

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "track_analysis.hpp"
#include "xfade/latent/pca_model.hpp"
#include "xfade/transition/transition_controller.hpp"

namespace xfade::setmap {

inline constexpr int kSetMapVersion = 1;
// The controller's T02/T03 boundary (transition_controller.cpp, choose()); the test
// SetMapStyle.MatchesControllerThresholds keeps the two in step.
inline constexpr double kStyleT02Gap = 0.08;

struct SetMapConfig {
    double edge_seconds = 30.0;      // intro = first, outro = last edge_seconds of the audible span
    double audible_db = -60.0;       // frames quieter than this are silence
    double variance_share = 0.9;     // PCA components kept: smallest k reaching this share...
    std::size_t min_components = 4;  // ...clamped to [min, max]
    std::size_t max_components = 8;
    double tempo_weight = 1.0;
    double min_valid_tempo_share = 0.25; // share of frames with a valid tempo for the tempo to count
    std::size_t suggestions = 3;
    std::size_t exact_limit = 12;    // exact playlist search up to this many tracks
};

struct EdgeProfile {
    double start_s = 0.0, end_s = 0.0;
    features::Section dominant = features::Section::Silent;
    double mean_rms_db = 0.0;
    bool tempo_valid = false;
    double bpm = 0.0;
    latent::LatentVector centroid{};
};

struct TrackSummary {
    std::string name;
    std::filesystem::path file;
    double sample_rate = 0.0, duration_s = 0.0;
    double audible_start_s = 0.0, audible_end_s = 0.0;
    std::size_t audible_frames = 0;
    bool tempo_valid = false;
    double bpm = 0.0;
    double tempo_confidence = 0.0;   // share of audible frames with a valid tempo
    double energy_db = 0.0;          // mean audible rms_db
    double body_db = 0.0;            // 90th percentile rms_db (the loud body)
    std::string key;                 // e.g. "D minor"
    double key_strength = 0.0;       // profile correlation (-1..1)
    latent::LatentVector centroid{}, spread{}; // mean and sd per component
    double spread_rms = 0.0;         // sqrt of the summed variances
    EdgeProfile intro, outro;
};

struct PairScore {
    std::size_t from = 0, to = 0;
    double latent_distance = 0.0;
    double latent_term = 0.0;
    double tempo_gap = 0.0;          // octave-folded relative gap (-1 when either tempo is unreliable)
    double tempo_term = 0.0;
    double cost = 0.0;
    transition::Strategy style = transition::Strategy::T03;
};

struct SetMap {
    latent::PcaModel model;
    std::size_t frames_per_track = 0;
    std::vector<TrackSummary> tracks;
    double median_distance = 0.0;
    std::vector<PairScore> pairs;    // every ordered pair, from-major, `to` ascending
    std::vector<std::size_t> playlist;
    double playlist_cost = 0.0;
    bool playlist_exact = false;
    double given_order_cost = 0.0;   // the input order, for comparison
    std::vector<std::vector<std::size_t>> suggestions; // per track: indices into `pairs`

    const PairScore& pair(std::size_t from, std::size_t to) const;
};

// Octave-folded relative tempo gap, as the controller measures it (x1, x2, x0.5).
double tempo_gap(double bpm_a, double bpm_b) noexcept;

// The strategy TransitionController picks in Auto for these two tempos.
transition::Strategy auto_style(bool valid_a, double bpm_a, bool valid_b, double bpm_b);

// Krumhansl–Schmuckler key from a 12-bin chroma (C..B). Returns e.g. "A minor"; strength = correlation.
std::string estimate_key(const std::array<double, 12>& chroma, double& strength);

// Summary of one track without its latent fields (no model needed).
TrackSummary summarise_track(const TrackAnalysis& track, const std::string& name, const SetMapConfig& config);

// Latent centroid/spread and intro/outro centroids, given the set model.
void place_track(const TrackAnalysis& track, const latent::PcaModel& model, const SetMapConfig& config, TrackSummary& summary);

// Fits the set model on all tracks (balanced audible frames). Throws if fewer than 2 tracks have
// audible frames.
latent::PcaModel fit_set_model(const std::vector<TrackAnalysis>& tracks, const SetMapConfig& config,
                               std::size_t& frames_per_track);

// Every ordered pair's score; median_distance receives the normaliser.
std::vector<PairScore> score_pairs(const std::vector<TrackSummary>& tracks, std::size_t components,
                                   const SetMapConfig& config, double& median_distance);

// Cheapest open path through all n nodes for cost(i, j) = costs[i * n + j]. Exact (Held–Karp) when
// n <= exact_limit, else greedy from every start + move/swap improvement. `exact` reports which.
std::vector<std::size_t> best_path(const std::vector<double>& costs, std::size_t n, std::size_t exact_limit, bool& exact);
double path_cost(const std::vector<double>& costs, std::size_t n, const std::vector<std::size_t>& path);

// Everything: summaries, model, placements, pairs, playlist, suggestions.
SetMap build_set_map(const std::vector<TrackAnalysis>& tracks, const std::vector<std::string>& names,
                     const SetMapConfig& config);

// Ranking only, from finished summaries (no audio): pairs, playlist, suggestions. Used by
// build_set_map and directly by tests.
void rank_set(SetMap& map, std::size_t components, const SetMapConfig& config);

} // namespace xfade::setmap
