#pragma once

// FeatureExtractor — computes one FeatureSchema v1 frame from the latest analysis window.
//
// One Hann-windowed FFT of the mid signal ((L + R) / 2) per hop feeds every spectral feature, so no
// FFT is duplicated. Level and stereo features use the raw window. Onsets are detected from the
// log-compressed spectral difference with an adaptive threshold, and the onset times are kept for
// onset density (and offered to the tempo tracker and to validation tools).
//
// Analysis worker only. prepare() allocates every table; compute() allocates nothing.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "xfade/features/feature_schema.hpp"
#include "xfade/features/fft.hpp"

namespace xfade::features {

class FeatureExtractor {
public:
    static constexpr std::size_t kMelBands = 26;
    static constexpr double kOnsetDensityWindowS = 4.0;
    static constexpr double kOnsetRefractoryS = 0.05;

    void prepare(double sample_rate);
    void reset() noexcept;

    // left/right: the latest kWindowSize frames, oldest first. position: sample index just after the
    // window's last frame. Fills every value of `out` and returns whether an onset was detected on
    // this hop (its time is last_onset_position()).
    bool compute(const float* left, const float* right, std::uint64_t position, FeatureFrame& out) noexcept;

    // Sample position assigned to the most recent onset: the window centre of the detecting hop,
    // which is where the spectral change is weighted most by the Hann window.
    std::uint64_t last_onset_position() const noexcept { return last_onset_position_; }
    float last_onset_strength() const noexcept { return last_strength_; }
    double sample_rate() const noexcept { return sample_rate_; }

private:
    double sample_rate_ = 48000.0;
    RealFft fft_;
    std::vector<float> window_, mid_, power_, previous_log_power_, scratch_;
    bool has_previous_ = false;

    // Per-bin lookup tables, built in prepare().
    std::vector<std::uint8_t> band_of_bin_;  // 0..3, or 255 below 20 Hz
    std::vector<std::int8_t> chroma_of_bin_; // 0..11, or -1 outside 55 Hz – 5 kHz
    std::vector<double> bin_hz_;
    std::array<std::size_t, kMelBands> mel_first_{}, mel_last_{};
    std::vector<float> mel_weights_;          // per band, bins first..last
    std::array<std::size_t, kMelBands> mel_offset_{};
    std::size_t contrast_first_ = 1, contrast_last_ = 1;

    // Onset detection state.
    std::array<float, 64> strength_history_{};  // ~0.7 s of onset strength for the adaptive threshold
    std::size_t strength_index_ = 0;
    std::size_t strength_count_ = 0;
    float last_strength_ = 0.0f;
    bool above_threshold_ = false;
    std::uint64_t last_onset_position_ = 0;
    bool has_onset_ = false;
    std::array<std::uint64_t, 128> onset_times_{}; // ring of recent onset positions
    std::size_t onset_head_ = 0;
    std::size_t onset_count_ = 0;
};

} // namespace xfade::features
