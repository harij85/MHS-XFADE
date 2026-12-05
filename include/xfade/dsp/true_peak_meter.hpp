#pragma once

// Streaming stereo true-peak meter built on the same detector as TruePeakLimiter, so the meter and
// the limiter agree exactly about what a true peak is. Reports the maximum inter-sample peak seen
// (lagging the input by TruePeakDetector::kDelay samples; flush() covers the tail).
// prepare() is control-thread; add()/flush() are allocation-free and real-time safe.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

#include "xfade/dsp/true_peak.hpp"

namespace xfade::dsp {

class TruePeakMeter {
public:
    static constexpr int kTaps = TruePeakDetector::kTaps;

    void prepare() noexcept {
        detector_.prepare();
        reset();
    }

    void reset() noexcept {
        for (auto& h : history_) h.fill(0.0);
        time_ = 0;
        peak_ = 0.0;
    }

    void add(float left, float right) noexcept {
        const std::size_t t = time_++;
        history_[0][t & kMask] = std::isfinite(left) ? left : 0.0;
        history_[1][t & kMask] = std::isfinite(right) ? right : 0.0;
        std::array<double, kTaps> w{};
        for (std::size_t ch = 0; ch < 2; ++ch) {
            double largest = 0.0;
            for (std::size_t j = 0; j < kTaps; ++j) {
                w[j] = history_[ch][(t - (kTaps - 1) + j) & kMask];
                largest = std::max(largest, std::abs(w[j]));
            }
            if (largest * detector_.peakBound() > peak_) peak_ = std::max(peak_, detector_.detectInterval(w.data()));
        }
    }

    // Feed the detector's look-ahead with silence so the last samples are measured too.
    void flush() noexcept {
        for (int i = 0; i < TruePeakDetector::kDelay; ++i) add(0.0f, 0.0f);
    }

    double peak() const noexcept { return peak_; }
    double peak_dbtp() const noexcept {
        return peak_ > 0.0 ? 20.0 * std::log10(peak_) : -std::numeric_limits<double>::infinity();
    }

private:
    static constexpr std::size_t kMask = kTaps - 1;

    TruePeakDetector detector_;
    std::array<std::array<double, kTaps>, 2> history_{};
    std::size_t time_ = 0;
    double peak_ = 0.0;
};

} // namespace xfade::dsp
