#pragma once

// TempoTrackerV2 — tempo at the right metrical level, with the competing reading reported.
//
// Why a v2: v1 picks the strongest autocorrelation peak checked against its multiples (2x, 4x).
// On the test set that confuses metrical levels: 2/3 (MOMENTUM 113 for a set tempo of 170),
// 1/2 (HYBRID 80 for 160), 4/3 (TERRAIN 166 for 125). An onset autocorrelation alone cannot
// tell these apart, because each is a real pulse in the music. v2 keeps v1's front end (the
// same onset-strength envelope, one value per hop) and changes how a beat is chosen:
//
//   1. Metrical score per candidate beat period T (autocorrelation A over ~8 s):
//        s(T) = A(T) + kBar·mean(A(2T), A(4T))             the bar structure lines up with the beat
//                    − kTernary·max(0, A(T/3) − A(T/2))   dance music subdivides the beat in two; a
//                                                         2/3 or 4/3 artefact subdivides in three
//      (A plain duple bonus A(T/2) was tried first: it rewards every half-tempo candidate, since the
//      true beat is the half-tempo's subdivision, and pushed click trains to 1/2.)
//      times a broad log-tempo preference centred at 130 BPM (one octave wide), which only breaks
//      1:2 ties (85 vs 170, 62.5 vs 125) and never moves a clear winner.
//   2. Several hypotheses are kept (kMaxHypotheses), each with a leaky score (time constant
//      kSmoothingS). The primary changes only when a challenger beats it by kSwitchMargin, so
//      the reading does not flip at fills and breaks.
//   3. The best other hypothesis is reported as the alternate (its tempo, its support relative to
//      the primary, and whether it is a metrical relative: 1/2, 2/3, 3/4, 4/3, 3/2, 2).
//   4. Optional prior (set_prior_bpm, e.g. the set's scene tempo): if the acoustic primary or (failing
//      that) an alternate with support >= kPriorAlternateSupport is a metrical relative of the prior,
//      the beat is reported at the prior's level (that hypothesis' period scaled by the exact ratio,
//      phase re-found on that grid). An unrelated prior is ignored. A prior never invents a tempo the
//      music does not support.
//   5. Period and phase refinement is v1's comb search, at the chosen level.
// Confidence keeps v1's meaning (normalised autocorrelation at the acoustic beat period, valid at
// >= kMinConfidence), so callers can switch versions without new thresholds.
//
// Analysis worker only (never the audio callback). All state is fixed-size and preallocated in
// the object; add() and update() do not allocate. Deterministic: same input, same output.
// Cost: one autocorrelation (~750 x 330 multiply-adds) plus a comb search per update, about six
// updates a second: well under 1% of one core (measured in the gate report).

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "xfade/features/tempo_tracker.hpp"

namespace xfade::features {

// The extended reading. `estimate` is the drop-in v1-compatible view.
struct TempoReading {
    TempoEstimate estimate;          // reported beat (at the prior's level when the prior applied)
    double acoustic_bpm = 0.0;       // the primary hypothesis as heard, before any prior
    double alt_bpm = 0.0;            // best competing hypothesis (0 = none)
    double alt_support = 0.0;        // its smoothed score / the primary's (0..1+)
    int alt_num = 0, alt_den = 0;    // alt/primary as a metrical ratio (e.g. 3/2); 0/0 = unrelated
    bool prior_applied = false;      // the reported level comes from the prior
};

class TempoTrackerV2 {
public:
    static constexpr double kMinBpm = 70.0;
    static constexpr double kMaxBpm = 190.0;
    static constexpr double kHistoryS = 8.0;
    static constexpr double kMinConfidence = TempoTracker::kMinConfidence;
    static constexpr std::size_t kUpdateEveryHops = 16;
    static constexpr std::size_t kMaxHistory = 1024;   // hops; 8 s at 48 kHz / 512 = 750
    static constexpr std::size_t kMaxLag = 4 * 84 + 4;  // 4 x the slowest beat period at <= 48 kHz / 512 (clamped above)
    static constexpr std::size_t kMaxHypotheses = 4;
    static constexpr std::size_t kMaxCandidates = 6;

    static constexpr double kBarWeight = 0.5;
    static constexpr double kTernaryPenalty = 1.0;
    static constexpr double kPreferredBpm = 130.0;
    static constexpr double kPreferenceOctaves = 1.0;  // sigma of the log2-tempo preference
    static constexpr double kSmoothingS = 2.0;
    static constexpr double kSwitchMargin = 1.2;
    static constexpr double kSameTempo = 0.03;         // relative tolerance for "same hypothesis"
    static constexpr double kRatioTolerance = 0.04;    // relative tolerance for metrical ratios
    // The prior may pick the alternate's level only if the alternate is at least this well supported
    // (score relative to the primary), so a weak hypothesis is never promoted just for matching the prior.
    static constexpr double kPriorAlternateSupport = 0.5;

    void prepare(double sample_rate, std::size_t hop_samples);
    void reset() noexcept;

    // Prior in BPM (0 = none; NaN, infinite or <= 0 also mean none). Safe to change at any time
    // from the thread that calls add(); applies at the next update; reset() keeps it.
    void set_prior_bpm(double bpm) noexcept { prior_bpm_ = (std::isfinite(bpm) && bpm > 0.0) ? bpm : 0.0; }
    double prior_bpm() const noexcept { return prior_bpm_; }

    // Same contract as TempoTracker::add.
    bool add(float onset_strength, std::uint64_t position, std::uint64_t centre_offset) noexcept;
    const TempoEstimate& estimate() const noexcept { return reading_.estimate; }
    const TempoReading& reading() const noexcept { return reading_; }

    // Exposed for tests: the metrical ratio num/den of b relative to a (0/0 if none).
    static void metrical_ratio(double a_bpm, double b_bpm, int& num, int& den) noexcept;

private:
    struct Hypothesis {
        bool active = false;
        double period = 0.0;     // hops
        double score = 0.0;      // leaky
    };

    void update(std::uint64_t newest_position) noexcept;
    double envelope_at(double hops_back) const noexcept;
    double acf_at(double lag) const noexcept;       // peak-tolerant, clamped at 0
    double metrical_score(double period) const noexcept;
    void refine(double period, double& best_period, double& best_phase) const noexcept;

    double sample_rate_ = 48000.0;
    double hop_ = 512.0;
    double hops_per_second_ = 93.75;
    std::size_t history_len_ = 750;
    std::array<float, kMaxHistory> env_{};
    std::size_t head_ = 0, count_ = 0, since_update_ = 0;
    std::uint64_t centre_offset_ = 0;
    double alpha_ = 0.08;
    double prior_bpm_ = 0.0;

    std::array<double, kMaxHistory> x_{};
    std::array<double, kMaxLag + 2> acf_{};
    std::size_t acf_last_ = 0;
    std::array<Hypothesis, kMaxHypotheses> hyp_{};
    int primary_ = -1;
    TempoReading reading_;
};

} // namespace xfade::features
