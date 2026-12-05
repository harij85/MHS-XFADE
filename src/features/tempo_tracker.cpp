#include "xfade/features/tempo_tracker.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::features {

void TempoTracker::prepare(double sample_rate, std::size_t hop_samples) {
    sample_rate_ = sample_rate;
    hop_ = static_cast<double>(hop_samples);
    hops_per_second_ = sample_rate / hop_;
    history_len_ = std::min(kMaxHistory, static_cast<std::size_t>(kHistoryS * hops_per_second_));
    reset();
}

void TempoTracker::reset() noexcept {
    env_.fill(0.0f);
    head_ = count_ = since_update_ = 0;
    estimate_ = {};
}

double TempoTracker::envelope_at(double hops_back) const noexcept {
    // Linear interpolation into the ring; 0 = newest value.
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

bool TempoTracker::add(float onset_strength, std::uint64_t position, std::uint64_t centre_offset) noexcept {
    env_[head_] = std::isfinite(onset_strength) ? onset_strength : 0.0f;
    head_ = (head_ + 1) % kMaxHistory;
    count_ = std::min(count_ + 1, history_len_);
    centre_offset_ = centre_offset;
    if (++since_update_ < kUpdateEveryHops || count_ < history_len_ / 2) return false;
    since_update_ = 0;
    update(position);
    return true;
}

void TempoTracker::update(std::uint64_t newest_position) noexcept {
    // Mean-removed envelope (newest first) for the autocorrelation.
    std::array<double, kMaxHistory> x{};
    double mean = 0.0;
    for (std::size_t i = 0; i < count_; ++i) mean += envelope_at(static_cast<double>(i));
    mean /= static_cast<double>(count_);
    double energy = 0.0;
    for (std::size_t i = 0; i < count_; ++i) {
        x[i] = envelope_at(static_cast<double>(i)) - mean;
        energy += x[i] * x[i];
    }
    if (energy <= 1e-12) {
        estimate_ = {};
        return;
    }

    // 1. Coarse period from the autocorrelation (normalised per overlapping sample).
    const auto min_lag = static_cast<std::size_t>(std::floor(60.0 * hops_per_second_ / kMaxBpm));
    const auto max_lag = std::min(count_ / 2, static_cast<std::size_t>(std::ceil(60.0 * hops_per_second_ / kMinBpm)));
    if (max_lag <= min_lag + 2) return;
    // Autocorrelation out to four beat periods, so each candidate can be checked against its multiples.
    const std::size_t acf_last = std::min(count_ - 1, 4 * max_lag + 1);
    std::array<double, kMaxHistory> acf{};
    for (std::size_t lag = min_lag; lag <= acf_last; ++lag) {
        double s = 0.0;
        for (std::size_t i = 0; i + lag < count_; ++i) s += x[i] * x[i + lag];
        acf[lag] = s / static_cast<double>(count_ - lag) / (energy / static_cast<double>(count_));
    }

    // Score each candidate period by its own strength plus support at 2x and 4x (half bar, bar in
    // 4/4). The true beat lines up with the bar structure; a 3:2 or 4:3 artefact from hi-hats or
    // triplets does not, which a plain autocorrelation peak cannot tell apart.
    const auto support = [&](std::size_t l) {
        const auto at = [&](std::size_t k) { return k <= acf_last ? std::max(0.0, acf[k]) : 0.0; };
        return std::max(0.0, acf[l]) + 0.5 * at(2 * l) + 0.25 * at(4 * l);
    };
    std::array<double, kMaxHistory> score{};
    double best = 0.0;
    for (std::size_t l = min_lag + 1; l < max_lag; ++l) {
        const bool peak = acf[l] >= acf[l - 1] && acf[l] >= acf[l + 1];
        score[l] = peak ? support(l) : 0.0;
        best = std::max(best, score[l]);
    }
    if (best <= 0.0) {
        estimate_ = {};
        return;
    }
    // Among near-equal scores take the fastest, so a click track at 174 BPM is not reported as 87
    // (exact double time scores the same).
    std::size_t lag = max_lag;
    for (std::size_t l = min_lag + 1; l < max_lag; ++l) {
        if (score[l] >= 0.95 * best) {
            lag = l;
            break;
        }
    }

    // 2. Comb refinement: period within +-1.5 hops, phase over one period, 6 beats back.
    double best_score = -1.0, best_period = static_cast<double>(lag), best_phase = 0.0;
    for (double period = static_cast<double>(lag) - 1.5; period <= static_cast<double>(lag) + 1.5; period += 0.02) {
        if (period < 2.0) continue;
        for (double phase = 0.0; phase < period; phase += 0.25) {
            double score = 0.0;
            int beats = 0;
            for (double back = phase; back < static_cast<double>(count_ - 1) && beats < 12; back += period, ++beats)
                score += envelope_at(back);
            if (beats > 0 && score / beats > best_score) {
                best_score = score / beats;
                best_period = period;
                best_phase = phase;
            }
        }
    }

    // 3. Report: beat positions are stamped at the window centre, as the onsets are.
    estimate_.period_samples = best_period * hop_;
    estimate_.bpm = 60.0 * hops_per_second_ / best_period;
    estimate_.confidence = std::clamp(acf[lag], 0.0, 1.0);
    estimate_.valid = estimate_.confidence >= kMinConfidence;
    const double back_samples = best_phase * hop_ + static_cast<double>(centre_offset_);
    estimate_.last_beat = newest_position > back_samples ? newest_position - static_cast<std::uint64_t>(back_samples) : 0;
}

} // namespace xfade::features
