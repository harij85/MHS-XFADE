#include "xfade/features/tempo_tracker_v2.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::features {

namespace {

// Metrical relatives checked for the alternate and the prior, as num/den of the other tempo
// relative to the reference tempo.
constexpr std::array<std::array<int, 2>, 7> kRatios = {{{1, 1}, {1, 2}, {2, 1}, {2, 3}, {3, 2}, {3, 4}, {4, 3}}};

} // namespace

void TempoTrackerV2::prepare(double sample_rate, std::size_t hop_samples) {
    sample_rate_ = sample_rate;
    hop_ = static_cast<double>(hop_samples);
    hops_per_second_ = sample_rate / hop_;
    history_len_ = std::min(kMaxHistory, static_cast<std::size_t>(kHistoryS * hops_per_second_));
    const double update_s = static_cast<double>(kUpdateEveryHops) / hops_per_second_;
    alpha_ = 1.0 - std::exp(-update_s / kSmoothingS);
    reset();
}

void TempoTrackerV2::reset() noexcept {
    env_.fill(0.0f);
    head_ = count_ = since_update_ = 0;
    hyp_ = {};
    primary_ = -1;
    reading_ = {};
}

void TempoTrackerV2::metrical_ratio(double a_bpm, double b_bpm, int& num, int& den) noexcept {
    num = den = 0;
    if (!(a_bpm > 0.0) || !(b_bpm > 0.0)) return;
    for (const auto& r : kRatios) {
        const double expected = a_bpm * r[0] / r[1];
        if (std::abs(b_bpm / expected - 1.0) <= kRatioTolerance) {
            num = r[0];
            den = r[1];
            return;
        }
    }
}

double TempoTrackerV2::envelope_at(double hops_back) const noexcept {
    // Linear interpolation into the ring; 0 = newest value (as v1).
    if (hops_back < 0.0 || hops_back > static_cast<double>(count_ - 1)) return 0.0;
    const auto i0 = static_cast<std::size_t>(hops_back);
    const double frac = hops_back - static_cast<double>(i0);
    const auto at = [&](std::size_t back) {
        return static_cast<double>(env_[(head_ + kMaxHistory - 1 - back) % kMaxHistory]);
    };
    const double a = at(i0);
    const double b = i0 + 1 < count_ ? at(i0 + 1) : a;
    return a + (b - a) * frac;
}

bool TempoTrackerV2::add(float onset_strength, std::uint64_t position, std::uint64_t centre_offset) noexcept {
    env_[head_] = std::isfinite(onset_strength) ? onset_strength : 0.0f;
    head_ = (head_ + 1) % kMaxHistory;
    count_ = std::min(count_ + 1, history_len_);
    centre_offset_ = centre_offset;
    if (++since_update_ < kUpdateEveryHops || count_ < history_len_ / 2) return false;
    since_update_ = 0;
    update(position);
    return true;
}

double TempoTrackerV2::acf_at(double lag) const noexcept {
    // Peak-tolerant: the best of lag and lag +- half a hop (linear interpolation), so a period that
    // falls between hops, or a sub-level at a few hops, is not missed. Negative correlation = 0.
    double best = 0.0;
    for (double c : {lag - 0.5, lag, lag + 0.5}) {
        if (c < 1.0) continue;
        const auto i = static_cast<std::size_t>(c);
        if (i + 1 > acf_last_) continue;
        const double f = c - static_cast<double>(i);
        best = std::max(best, acf_[i] + (acf_[i + 1] - acf_[i]) * f);
    }
    return best;
}

double TempoTrackerV2::metrical_score(double period) const noexcept {
    const double bar = 0.5 * (acf_at(2.0 * period) + acf_at(4.0 * period));
    // Ternary evidence only counts where it beats the duple subdivision: a beat subdivided in two is
    // never penalised, and a pulse that only divides in three (2/3 or 4/3 of the beat) is.
    const double ternary = std::max(0.0, acf_at(period / 3.0) - acf_at(period / 2.0));
    double s = acf_at(period) + kBarWeight * bar - kTernaryPenalty * ternary;
    s = std::max(0.0, s);
    const double bpm = 60.0 * hops_per_second_ / period;
    const double octaves = std::log2(bpm / kPreferredBpm) / kPreferenceOctaves;
    return s * std::exp(-0.5 * octaves * octaves);
}

void TempoTrackerV2::refine(double period, double& best_period, double& best_phase) const noexcept {
    // v1's comb: period within +-1.5 hops, phase over one period, up to 12 beats back.
    double best_score = -1.0;
    best_period = period;
    best_phase = 0.0;
    for (double p = period - 1.5; p <= period + 1.5; p += 0.02) {
        if (p < 2.0) continue;
        for (double phase = 0.0; phase < p; phase += 0.25) {
            double score = 0.0;
            int beats = 0;
            for (double back = phase; back < static_cast<double>(count_ - 1) && beats < 12; back += p, ++beats)
                score += envelope_at(back);
            if (beats > 0 && score / beats > best_score) {
                best_score = score / beats;
                best_period = p;
                best_phase = phase;
            }
        }
    }
}

void TempoTrackerV2::update(std::uint64_t newest_position) noexcept {
    // Mean-removed envelope, newest first.
    double mean = 0.0;
    for (std::size_t i = 0; i < count_; ++i) mean += envelope_at(static_cast<double>(i));
    mean /= static_cast<double>(count_);
    double energy = 0.0;
    for (std::size_t i = 0; i < count_; ++i) {
        x_[i] = envelope_at(static_cast<double>(i)) - mean;
        energy += x_[i] * x_[i];
    }
    const auto decay_all = [&] {
        for (auto& h : hyp_) h.score *= 1.0 - alpha_;
    };
    if (energy <= 1e-12) {
        decay_all();
        reading_.estimate.valid = false;
        reading_.estimate.confidence = 0.0;
        return;
    }

    // Autocorrelation, normalised per overlapping sample (as v1), out to 4x the slowest beat.
    const double min_period = 60.0 * hops_per_second_ / kMaxBpm;
    const double max_period = 60.0 * hops_per_second_ / kMinBpm;
    acf_last_ = std::min({count_ - 1, kMaxLag + 1, static_cast<std::size_t>(std::ceil(4.0 * max_period)) + 2});
    const double norm = energy / static_cast<double>(count_);
    acf_.fill(0.0);
    for (std::size_t lag = 1; lag <= acf_last_; ++lag) {
        double s = 0.0;
        for (std::size_t i = 0; i + lag < count_; ++i) s += x_[i] * x_[i + lag];
        acf_[lag] = s / static_cast<double>(count_ - lag) / norm;
    }

    // 1. Candidates: local maxima of the metrical score over beat periods (quarter-hop steps).
    struct Candidate {
        double period = 0.0, score = 0.0;
    };
    std::array<Candidate, kMaxCandidates> cand{};
    std::size_t n_cand = 0;
    double prev2 = -1.0, prev1 = -1.0, prev1_period = 0.0;
    for (double p = min_period; p <= max_period + 0.25; p += 0.25) {
        const double s = metrical_score(p);
        if (prev1 > 0.0 && prev1 >= prev2 && prev1 >= s) {
            // Insert keeping the list sorted by score (fixed size: drop the weakest).
            Candidate c{prev1_period, prev1};
            if (n_cand < kMaxCandidates) cand[n_cand++] = c;
            else if (c.score > cand[n_cand - 1].score) cand[n_cand - 1] = c;
            for (std::size_t k = n_cand - 1; k > 0 && cand[k].score > cand[k - 1].score; --k) std::swap(cand[k], cand[k - 1]);
        }
        prev2 = prev1;
        prev1 = s;
        prev1_period = p;
    }

    // 2. Leaky hypotheses: matched ones follow their candidate, the rest decay; strong new
    //    candidates take the weakest slot.
    std::array<bool, kMaxCandidates> used{};
    for (auto& h : hyp_) {
        if (!h.active) continue;
        double target = 0.0;
        for (std::size_t c = 0; c < n_cand; ++c) {
            if (!used[c] && std::abs(cand[c].period / h.period - 1.0) <= kSameTempo) {
                used[c] = true;
                target = cand[c].score;
                h.period += 0.5 * (cand[c].period - h.period);
                break;
            }
        }
        h.score += alpha_ * (target - h.score);
    }
    for (std::size_t c = 0; c < n_cand; ++c) {
        if (used[c]) continue;
        std::size_t weakest = 0;
        for (std::size_t k = 1; k < kMaxHypotheses; ++k)
            if (!hyp_[k].active || (hyp_[weakest].active && hyp_[k].score < hyp_[weakest].score)) weakest = k;
        const double entry = alpha_ * cand[c].score;
        if (!hyp_[weakest].active || entry > hyp_[weakest].score) {
            if (primary_ == static_cast<int>(weakest)) primary_ = -1;
            hyp_[weakest] = {true, cand[c].period, entry};
        }
    }

    // 3. Primary with hysteresis, then the best other hypothesis as the alternate.
    int best = -1, alt = -1;
    for (std::size_t k = 0; k < kMaxHypotheses; ++k)
        if (hyp_[k].active && (best < 0 || hyp_[k].score > hyp_[static_cast<std::size_t>(best)].score)) best = static_cast<int>(k);
    if (best < 0) return;
    if (primary_ < 0 || !hyp_[static_cast<std::size_t>(primary_)].active ||
        hyp_[static_cast<std::size_t>(best)].score > kSwitchMargin * hyp_[static_cast<std::size_t>(primary_)].score)
        primary_ = best;
    const Hypothesis& prim = hyp_[static_cast<std::size_t>(primary_)];
    for (std::size_t k = 0; k < kMaxHypotheses; ++k) {
        if (static_cast<int>(k) == primary_ || !hyp_[k].active) continue;
        if (std::abs(hyp_[k].period / prim.period - 1.0) <= kSameTempo) continue;
        if (alt < 0 || hyp_[k].score > hyp_[static_cast<std::size_t>(alt)].score) alt = static_cast<int>(k);
    }

    const double acoustic_bpm = 60.0 * hops_per_second_ / prim.period;
    reading_.acoustic_bpm = acoustic_bpm;
    reading_.alt_bpm = 0.0;
    reading_.alt_support = 0.0;
    reading_.alt_num = reading_.alt_den = 0;
    if (alt >= 0) {
        const Hypothesis& a = hyp_[static_cast<std::size_t>(alt)];
        reading_.alt_bpm = 60.0 * hops_per_second_ / a.period;
        reading_.alt_support = prim.score > 0.0 ? a.score / prim.score : 0.0;
        metrical_ratio(acoustic_bpm, reading_.alt_bpm, reading_.alt_num, reading_.alt_den);
    }

    // 4. Prior: report at the prior's level when the music supports a metrical relative of it — the
    //    primary first, else a well-supported alternate (the contract above: "the acoustic primary or
    //    the alternate"). Before, only the primary was checked, so a 1:1 alternate at the prior with
    //    about the primary's support (HYBRID: primary 127.5, alternate 160.2 at 0.98–1.20 for the set's
    //    160) was reported at the unrelated primary until the hysteresis let the hypotheses swap.
    double level_period = prim.period;
    reading_.prior_applied = false;
    if (prior_bpm_ > 0.0) {
        int num = 0, den = 0;
        metrical_ratio(acoustic_bpm, prior_bpm_, num, den);
        if (num > 0) {
            level_period = prim.period * den / num;
            reading_.prior_applied = num != den;
        } else if (alt >= 0 && reading_.alt_support >= kPriorAlternateSupport) {
            metrical_ratio(reading_.alt_bpm, prior_bpm_, num, den);
            if (num > 0) {
                level_period = hyp_[static_cast<std::size_t>(alt)].period * den / num;
                reading_.prior_applied = true; // reported away from the acoustic primary
            }
        }
    }

    // 5. Refine period and phase at the chosen level; beats are stamped at the window centre.
    double period = level_period, phase = 0.0;
    if (level_period >= 2.0) refine(level_period, period, phase);
    reading_.estimate.period_samples = period * hop_;
    reading_.estimate.bpm = 60.0 * hops_per_second_ / period;
    reading_.estimate.confidence = std::clamp(acf_at(prim.period), 0.0, 1.0);
    reading_.estimate.valid = reading_.estimate.confidence >= kMinConfidence;
    const double back_samples = phase * hop_ + static_cast<double>(centre_offset_);
    reading_.estimate.last_beat =
        newest_position > back_samples ? newest_position - static_cast<std::uint64_t>(back_samples) : 0;
}

} // namespace xfade::features
