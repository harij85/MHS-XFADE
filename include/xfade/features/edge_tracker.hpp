#pragma once

// EdgeTracker — where a track is in its own arc: building in, playing, or winding down.
//
// Fed every listener frame, it follows the track's level over the last seconds and its "body" level
// (how loud it is when fully playing), and classifies the current section:
//
//   Silent         nothing above -60 dB
//   PadIntro       beatless (few onsets) and getting louder      e.g. HELIX / MOMENTUM / TERRAIN intros
//   Ambient        beatless, level steady
//   Tail           beatless and fading                            e.g. HELIX / MOMENTUM / SPLIT outros
//   RhythmicIntro  beats present, below the body level, rising    e.g. SPLIT's quiet drum intro
//   Full           beats present at (or near) the body level
//   RhythmicFade   beats present, below the body level, falling   e.g. TERRAIN's outro
//
// These drive the Bridge: a Tail or Ambient section is texture material, a Full section ahead of a
// fade is the loop candidate, and a PadIntro on the incoming track is space the Bridge can fill
// (docs/research findings, reproduced from the Vamp reference analysis of the test tracks).
//
// Thresholds are heuristics tuned on five tracks; they are reported, never used to override the
// performer. Analysis worker only; fixed-size state, no allocation.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "xfade/features/feature_schema.hpp"

namespace xfade::features {

enum class Section : std::uint8_t { Silent, PadIntro, Ambient, Tail, RhythmicIntro, Full, RhythmicFade };

inline const char* section_name(Section s) noexcept {
    switch (s) {
    case Section::Silent: return "silent";
    case Section::PadIntro: return "pad_intro";
    case Section::Ambient: return "ambient";
    case Section::Tail: return "tail";
    case Section::RhythmicIntro: return "rhythmic_intro";
    case Section::Full: return "full";
    case Section::RhythmicFade: return "rhythmic_fade";
    }
    return "?";
}

struct EdgeState {
    Section section = Section::Silent;
    double trend_db_per_s = 0.0;   // level slope over the last kTrendWindowS
    double below_body_db = 0.0;    // how far the current level sits under the body level (>= 0)
    double steadiness_db = 0.0;    // mean second-to-second level change over the window (low = loopable)
    double onset_density = 0.0;    // onsets per second
};

class EdgeTracker {
public:
    static constexpr double kTrendWindowS = 8.0;
    static constexpr double kSilentDb = -60.0;
    // Measured on the test tracks: beatless intros/tails 0.5–1.25 onsets/s (texture changes still
    // trigger a few), rhythmic bodies 5–6 onsets/s. 2.0 sits well between them.
    static constexpr double kBeatlessOnsetsPerS = 2.0;
    static constexpr double kRisingDbPerS = 0.3;     // beatless sections
    static constexpr double kRhythmicSlopeDbPerS = 0.15;
    static constexpr double kBelowBodyDb = 3.0;
    static constexpr double kInitialBodyDb = -12.0;  // a typical mastered track's body (rms_db)

    void prepare(double sample_rate) noexcept {
        hops_per_second_ = sample_rate / static_cast<double>(kHopSize);
        // One level point per ~0.25 s keeps the window short and the regression cheap.
        decimate_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(hops_per_second_ * 0.25)));
        reset();
    }

    void reset() noexcept {
        levels_.fill(0.0);
        head_ = count_ = hop_ = 0;
        accumulator_ = 0.0;
        body_db_ = kInitialBodyDb;
        state_ = {};
    }

    const EdgeState& update(const FeatureFrame& frame) noexcept {
        const double level = frame.values[kRmsDb];
        state_.onset_density = frame.values[kOnsetDensity];

        // Body level: rises quickly to the track's loud parts, decays slowly, never below the start value.
        const double dt = 1.0 / hops_per_second_;
        const double k = level > body_db_ ? 1.0 - std::exp(-dt / 2.0) : 1.0 - std::exp(-dt / 60.0);
        if (level > kSilentDb) body_db_ = std::max(kInitialBodyDb, body_db_ + (level - body_db_) * k);

        // Decimated level history for the trend and steadiness.
        accumulator_ += level;
        if (++hop_ >= decimate_) {
            levels_[head_] = accumulator_ / static_cast<double>(hop_);
            head_ = (head_ + 1) % levels_.size();
            count_ = std::min(count_ + 1, window_points());
            accumulator_ = 0.0;
            hop_ = 0;
            recompute();
        }

        state_.below_body_db = std::max(0.0, body_db_ - level);
        state_.section = classify(level);
        return state_;
    }

    const EdgeState& state() const noexcept { return state_; }
    double body_db() const noexcept { return body_db_; }

private:
    static constexpr std::size_t kMaxPoints = 64;

    std::size_t window_points() const noexcept {
        const double points_per_second = hops_per_second_ / static_cast<double>(decimate_);
        return std::min(kMaxPoints, static_cast<std::size_t>(kTrendWindowS * points_per_second));
    }

    double point(std::size_t age) const noexcept { // 0 = newest
        return levels_[(head_ + levels_.size() - 1 - age) % levels_.size()];
    }

    void recompute() noexcept {
        if (count_ < 4) return;
        const double seconds_per_point = static_cast<double>(decimate_) / hops_per_second_;
        // Least-squares slope of level against time over the window.
        double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
        for (std::size_t i = 0; i < count_; ++i) {
            const double x = -static_cast<double>(i) * seconds_per_point, y = point(i);
            sx += x;
            sy += y;
            sxx += x * x;
            sxy += x * y;
        }
        const double n = static_cast<double>(count_);
        const double denom = n * sxx - sx * sx;
        state_.trend_db_per_s = denom != 0.0 ? (n * sxy - sx * sy) / denom : 0.0;
        // Steadiness: mean absolute change between points one second apart.
        const auto step = static_cast<std::size_t>(std::max(1.0, std::round(1.0 / seconds_per_point)));
        double change = 0.0;
        std::size_t pairs = 0;
        for (std::size_t i = 0; i + step < count_; ++i, ++pairs) change += std::abs(point(i) - point(i + step));
        state_.steadiness_db = pairs ? change / static_cast<double>(pairs) : 0.0;
    }

    Section classify(double level) const noexcept {
        if (level < kSilentDb) return Section::Silent;
        const double trend = state_.trend_db_per_s;
        if (state_.onset_density < kBeatlessOnsetsPerS) {
            if (trend > kRisingDbPerS) return Section::PadIntro;
            if (trend < -kRisingDbPerS) return Section::Tail;
            return Section::Ambient;
        }
        if (state_.below_body_db > kBelowBodyDb) {
            if (trend < -kRhythmicSlopeDbPerS) return Section::RhythmicFade;
            if (trend > kRhythmicSlopeDbPerS) return Section::RhythmicIntro;
        }
        return Section::Full;
    }

    double hops_per_second_ = 93.75;
    std::size_t decimate_ = 23;
    std::array<double, kMaxPoints> levels_{};
    std::size_t head_ = 0, count_ = 0, hop_ = 0;
    double accumulator_ = 0.0;
    double body_db_ = kInitialBodyDb;
    EdgeState state_;
};

} // namespace xfade::features
