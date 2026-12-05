#pragma once

// CorrelationMeter — how A and B combine when both are heard (DJ mixer brief §5).
//
// Over aligned audio (same sample positions) it tracks, with a ~1 s exponential window:
//   PA = mean(A·A), PB = mean(B·B), C = mean(A·B)   (stereo: L and R both included, not mixed to mono)
//   rho = C / sqrt(PA·PB)                           (+1 identical, 0 unrelated, -1 opposite polarity)
// and predicts the output power of a mix with gains gA, gB:
//   Py = gA²·PA + gB²·PB + 2·gA·gB·C
// This is energy, not loudness, and a joint statistic: it cannot be derived from the two RMS values.
//
// Analysis worker only; no allocation.

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace xfade::analysis {

struct CorrelationState {
    double pa = 0.0, pb = 0.0, c = 0.0;
    double rho = 0.0;
    bool valid = false; // both sources above the silence guard and enough audio seen
};

class CorrelationMeter {
public:
    static constexpr double kWindowS = 1.0;
    static constexpr double kSilencePower = 1e-8; // about -80 dBFS

    void prepare(double sample_rate) noexcept {
        sample_rate_ = sample_rate;
        reset();
    }
    void reset() noexcept {
        state_ = {};
        raw_pa_ = raw_pb_ = raw_c_ = weight_ = 0.0;
        frames_seen_ = 0.0;
    }

    // Aligned stereo blocks of A and B (same positions, same length).
    void add(const float* al, const float* ar, const float* bl, const float* br, std::size_t frames) noexcept {
        double pa = 0.0, pb = 0.0, c = 0.0;
        for (std::size_t i = 0; i < frames; ++i) {
            pa += 0.5 * (double(al[i]) * al[i] + double(ar[i]) * ar[i]);
            pb += 0.5 * (double(bl[i]) * bl[i] + double(br[i]) * br[i]);
            c += 0.5 * (double(al[i]) * bl[i] + double(ar[i]) * br[i]);
        }
        const double n = static_cast<double>(frames);
        // Exponential window: the block's weight is its share of the window length.
        const double k = 1.0 - std::exp(-n / (kWindowS * sample_rate_));
        raw_pa_ += k * (pa / n - raw_pa_);
        raw_pb_ += k * (pb / n - raw_pb_);
        raw_c_ += k * (c / n - raw_c_);
        // The averages start from zero; dividing by the weight accumulated so far removes that
        // start-up bias (otherwise powers read low for several window lengths).
        weight_ += k * (1.0 - weight_);
        state_.pa = raw_pa_ / weight_;
        state_.pb = raw_pb_ / weight_;
        state_.c = raw_c_ / weight_;
        frames_seen_ += n;

        const bool audible = state_.pa > kSilencePower && state_.pb > kSilencePower;
        state_.valid = audible && frames_seen_ >= 0.25 * kWindowS * sample_rate_;
        state_.rho = audible ? std::clamp(state_.c / std::sqrt(state_.pa * state_.pb), -1.0, 1.0) : 0.0;
    }

    const CorrelationState& state() const noexcept { return state_; }

    static double predicted_power(const CorrelationState& s, double ga, double gb) noexcept {
        return ga * ga * s.pa + gb * gb * s.pb + 2.0 * ga * gb * s.c;
    }

private:
    double sample_rate_ = 48000.0;
    CorrelationState state_;
    double raw_pa_ = 0.0, raw_pb_ = 0.0, raw_c_ = 0.0, weight_ = 0.0;
    double frames_seen_ = 0.0;
};

} // namespace xfade::analysis
