#pragma once

// DriftEstimator — detects when sources A and B run on different sample clocks.
//
// With both sources on one device (the supported setup, e.g. the "xfade_beta1" aggregate) they share
// a clock and drift is exactly zero. With two devices, their crystals differ by tens of ppm, which over
// a long transition slowly slides A against B. This compares how many frames each source delivered
// over the same host-time span: drift_ppm = (frames_B / frames_A - 1) * 1e6.
//
// Analysis worker only (not real-time critical); no allocation.

#include <cmath>
#include <cstdint>

namespace xfade::ingest {

class DriftEstimator {
public:
    // Ignore the first `settle_s` seconds (stream start-up jitter); report once `window_s` has passed.
    explicit DriftEstimator(double settle_s = 1.0, double threshold_ppm = 20.0) noexcept
        : settle_s_(settle_s), threshold_ppm_(threshold_ppm) {}

    // Call with each source's cumulative frame count observed at the same host time.
    void observe(double host_time_s, std::uint64_t frames_a, std::uint64_t frames_b) noexcept {
        if (!started_) {
            if (first_time_ < 0.0) first_time_ = host_time_s;
            if (host_time_s - first_time_ < settle_s_) return;
            started_ = true;
            start_a_ = frames_a;
            start_b_ = frames_b;
            return;
        }
        const double da = static_cast<double>(frames_a - start_a_);
        const double db = static_cast<double>(frames_b - start_b_);
        if (da > 0.0) ppm_ = (db / da - 1.0) * 1e6;
        span_frames_ = da;
    }

    double drift_ppm() const noexcept { return ppm_; }
    // Only meaningful after enough frames: 1 ppm needs ~1e6 frames (about 21 s at 48 kHz) to resolve
    // to one frame, so a 20 ppm threshold is reliable after about 1e5 frames (~2 s).
    bool drifting() const noexcept { return span_frames_ >= 1e5 && std::abs(ppm_) > threshold_ppm_; }
    double observed_frames() const noexcept { return span_frames_; }

private:
    double settle_s_;
    double threshold_ppm_;
    double first_time_ = -1.0;
    bool started_ = false;
    std::uint64_t start_a_ = 0, start_b_ = 0;
    double ppm_ = 0.0;
    double span_frames_ = 0.0;
};

} // namespace xfade::ingest
