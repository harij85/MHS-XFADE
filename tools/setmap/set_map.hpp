#pragma once

// SetMap — one shared latent space for a whole set, and what each transition in it will be (Sprint 7S).
//
// The set's order is the artist's and is never changed: the map follows it and says, for every
// transition in that order, which style XFADE's Auto will choose, how smooth it looks, and what to
// watch out for (a large tempo gap, a beatless intro, a set tempo the listener hears differently).
// It may list cheaper "alternatives" for the next song; they are information, never applied.
//
// Input: the listener frames of every song (the artist's chosen stems summed) and, optionally, of
// each stem. Output:
//   * one PcaModel fitted on all songs (audible frames only, every song contributing the same number
//     of frames so no song dominates, chroma masked: the per-pair fit's recipe, set-wide);
//   * per song: heard tempo and the set's tempo (scene / arrangement / manifest), energy, key,
//     intro/outro profiles, latent centroid and spread, and per-stem summaries;
//   * per ordered pair A -> B: the latent distance from A's outro to B's intro, the tempo gap, a cost
//     and the style.
//
// Tempo: the set's tempo wins when present (the artist's own number); otherwise the listener's. Both
// are reported, and a disagreement is flagged with the simple ratio it matches (e.g. 2/3).
//
// Pair cost (dimensionless, lower = smoother):
//   cost = d(outro A, intro B) / median d  +  tempo_weight * min(gap, kStyleT02Gap) / kStyleT02Gap
// The latent term is normalised by the set's own median pair distance, so 1.0 is "a typical jump in
// this set". The tempo gap is octave-folded as the controller folds it, and stops counting at the
// T02/T03 boundary: beyond it the transition is dub (no beat link), so a 20% gap is no worse than 9%.
// An unreliable tempo on either side counts as that boundary.
//
// Styles are not re-implemented: auto_style() drives a real TransitionController in Auto, so the map
// always agrees with the device's thresholds. Three are reported per pair:
//   style        from the tempos the map trusts (set tempo, else heard);
//   style_heard  from the whole-track heard tempos;
//   style_live   (optional, config.predict_live) from what the live listeners would hear at the
//                moment of the transition: A's outro tempo and B's intro tempo, each counted only when
//                the edge has a beat (a beatless edge -- pad intro, ambient, tail -- has no reliable
//                beat, so Auto would choose T03). Edge tempos are the listener's, never the set's.
//
// Everything is deterministic: fixed iteration order, ties broken by the lower index, no clocks.
// Host-side and offline only.

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "track_analysis.hpp"
#include "xfade/latent/pca_model.hpp"
#include "xfade/transition/transition_controller.hpp"

namespace xfade::setmap {

inline constexpr int kSetMapVersion = 2;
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
    double tempo_disagreement = 0.03;    // set vs heard beyond this (relative) is flagged
    double latent_jump_warning = 1.5;    // a latent term above this is flagged as a big change
    std::size_t alternatives = 2;        // cheaper next songs listed per transition (never applied)
    bool predict_live = false;           // also predict live Auto's choice from the edges
};

struct EdgeProfile {
    double start_s = 0.0, end_s = 0.0;
    features::Section dominant = features::Section::Silent;
    double mean_rms_db = 0.0;
    bool tempo_valid = false;
    double bpm = 0.0;
    latent::LatentVector centroid{};
};

// One stem of a song, as XFADE heard it on its own (for a future UI: which stems carry the edges).
struct StemSummary {
    std::string name;
    std::filesystem::path file;
    double offset_s = 0.0;
    double energy_db = 0.0;          // mean rms_db over the stem's audible frames
    double share = 0.0;              // share of the song's summed stem power (0..1)
    double onset_density = 0.0;      // mean onsets per second while audible
    double centroid_hz = 0.0;        // mean spectral centroid while audible
    bool tempo_valid = false;
    double bpm = 0.0;
    double intro_rms_db = 0.0;       // power-mean level within the song's intro window
    double outro_rms_db = 0.0;       // power-mean level within the song's outro window
};

struct TrackSummary {
    std::string name;
    std::filesystem::path file;      // one-stem song: the file; otherwise a label
    double sample_rate = 0.0, duration_s = 0.0;
    double audible_start_s = 0.0, audible_end_s = 0.0;
    std::size_t audible_frames = 0;
    // Heard (the listener over the whole song).
    bool tempo_valid = false;
    double bpm = 0.0;
    double tempo_confidence = 0.0;   // share of audible frames with a valid tempo
    // From the set (scene, arrangement or manifest), when the artist gave one.
    std::optional<double> set_bpm;
    std::string tempo_source;
    bool tempo_disagrees = false;
    std::string tempo_relation;      // set : heard as a simple ratio ("2/3", "2/1", "1/1"...), or "unrelated"
    double energy_db = 0.0;          // mean audible rms_db
    double body_db = 0.0;            // 90th percentile rms_db (the loud body)
    std::string key;                 // e.g. "D minor" (coarse chroma: reported, not ranked on)
    double key_strength = 0.0;       // profile correlation (-1..1)
    latent::LatentVector centroid{}, spread{}; // mean and sd per component
    double spread_rms = 0.0;         // sqrt of the summed variances
    EdgeProfile intro, outro;
    std::vector<StemSummary> stems;  // the stems that fed XFADE
    std::vector<std::string> notes;  // e.g. stems left out

    // The tempo the map trusts: the set's when given, else the heard one.
    bool effective_tempo_valid() const { return set_bpm.has_value() || tempo_valid; }
    double effective_bpm() const { return set_bpm ? *set_bpm : bpm; }
};

struct PairScore {
    std::size_t from = 0, to = 0;
    double latent_distance = 0.0;
    double latent_term = 0.0;
    double tempo_gap = 0.0;          // octave-folded relative gap (-1 when either tempo is unknown)
    double tempo_term = 0.0;
    double cost = 0.0;
    transition::Strategy style = transition::Strategy::T03;
    transition::Strategy style_heard = transition::Strategy::T03;
    std::optional<transition::Strategy> style_live;
};

// One transition in the set's order.
struct Transition {
    std::size_t from = 0, to = 0;
    std::size_t pair = 0;                   // index into SetMap::pairs
    std::vector<std::string> warnings;
    std::vector<std::size_t> alternatives;  // indices into pairs: cheaper next songs, never applied
};

struct SetMap {
    latent::PcaModel model;
    std::size_t frames_per_track = 0;
    std::vector<TrackSummary> tracks;       // the set's order
    double median_distance = 0.0;
    std::vector<PairScore> pairs;           // every ordered pair, from-major, `to` ascending
    std::vector<Transition> transitions;    // tracks[i] -> tracks[i + 1]
    double total_cost = 0.0;

    const PairScore& pair(std::size_t from, std::size_t to) const;
    std::size_t pair_index(std::size_t from, std::size_t to) const;
};

// Octave-folded relative tempo gap, as the controller measures it (x1, x2, x0.5).
double tempo_gap(double bpm_a, double bpm_b) noexcept;

// The strategy TransitionController picks in Auto for these two tempos.
transition::Strategy auto_style(bool valid_a, double bpm_a, bool valid_b, double bpm_b);
const char* style_description(transition::Strategy s) noexcept; // "rhythmic continuity", ...

// set : heard as the nearest simple ratio within 2% ("1/1", "2/1", "1/2", "3/2", "2/3", "4/3", "3/4"),
// else "unrelated".
std::string tempo_ratio_name(double set_bpm, double heard_bpm);

// Krumhansl–Schmuckler key from a 12-bin chroma (C..B). Returns e.g. "A minor"; strength = correlation.
std::string estimate_key(const std::array<double, 12>& chroma, double& strength);

// Summary of one song without its latent fields (no model needed).
TrackSummary summarise_track(const TrackAnalysis& track, const std::string& name, const SetMapConfig& config);

// Records the set's tempo for a song and flags a disagreement with what was heard.
void apply_set_tempo(TrackSummary& song, std::optional<double> set_bpm, const std::string& source, const SetMapConfig& config);

// Per-stem summaries for a song (stems analysed on their own, each at its offset). Shares are of the
// summed stem power.
std::vector<StemSummary> summarise_stems(const std::vector<TrackAnalysis>& stems, const std::vector<StemSpec>& specs,
                                         const TrackSummary& song, const SetMapConfig& config);

// Latent centroid/spread and intro/outro centroids, given the set model.
void place_track(const TrackAnalysis& track, const latent::PcaModel& model, const SetMapConfig& config, TrackSummary& summary);

// Fits the set model on all songs (balanced audible frames). Throws if fewer than 2 have audio.
latent::PcaModel fit_set_model(const std::vector<TrackAnalysis>& tracks, const SetMapConfig& config,
                               std::size_t& frames_per_track);

// One morph model per transition, in the set's order: tracks[i] -> tracks[i + 1], fitted on just that
// pair with the same recipe as the set model (xfade_fit_pca's). These are what the device's
// "Load model..." takes; they carry no calibration (sensitivity.txt needs an engine render per pair).
struct TransitionModel {
    std::size_t from = 0, to = 0;
    std::string folder;                 // "01 SPLIT -> HYBRID": file-system safe, sorts in set order
    latent::PcaModel model;
    std::size_t frames_per_track = 0;
    std::string error;                  // non-empty: no model (e.g. a song with no audible audio)
};

// "NN A -> B" with characters Finder or Live dislike ('/', ':', control characters) replaced by '-'.
std::string model_folder_name(std::size_t index, const std::string& from, const std::string& to);

// tracks and names in the set's order (as given to build_set_map).
std::vector<TransitionModel> fit_transition_models(const std::vector<TrackAnalysis>& tracks,
                                                   const std::vector<std::string>& names, const SetMapConfig& config);

// Every ordered pair's score; median_distance receives the normaliser.
std::vector<PairScore> score_pairs(const std::vector<TrackSummary>& tracks, std::size_t components,
                                   const SetMapConfig& config, double& median_distance);

// Pairs, transitions in the set's order (warnings, alternatives) and the total cost, from finished
// summaries. Used by build_set_map and directly by tests.
void rank_set(SetMap& map, std::size_t components, const SetMapConfig& config);

// Everything from analysed songs, in the order given (the set's order). `summaries` are songs already
// summarised (summarise_track + apply_set_tempo + stems); this fits the model and places them.
SetMap build_set_map(const std::vector<TrackAnalysis>& tracks, std::vector<TrackSummary> summaries, const SetMapConfig& config);
// Convenience: summarises each track with the given names (no set tempo, no stems).
SetMap build_set_map(const std::vector<TrackAnalysis>& tracks, const std::vector<std::string>& names, const SetMapConfig& config);

} // namespace xfade::setmap
