#include "xfade/features/feature_extractor.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::features {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr float kTiny = 1e-12f;

float to_db(double power) { return power > 1e-12 ? static_cast<float>(10.0 * std::log10(power)) : kSilenceDb; }
double hz_to_mel(double hz) { return 2595.0 * std::log10(1.0 + hz / 700.0); }
double mel_to_hz(double mel) { return 700.0 * (std::pow(10.0, mel / 2595.0) - 1.0); }

} // namespace

void FeatureExtractor::prepare(double sample_rate) {
    sample_rate_ = sample_rate;
    fft_.prepare(kWindowSize);
    const std::size_t bins = kWindowSize / 2 + 1;

    window_.resize(kWindowSize);
    for (std::size_t i = 0; i < kWindowSize; ++i)
        window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / kWindowSize));
    mid_.assign(kWindowSize, 0.0f);
    power_.assign(bins, 0.0f);
    previous_log_power_.assign(bins, 0.0f);
    scratch_.assign(bins, 0.0f);

    bin_hz_.resize(bins);
    band_of_bin_.assign(bins, 255);
    chroma_of_bin_.assign(bins, -1);
    for (std::size_t k = 0; k < bins; ++k) {
        const double hz = static_cast<double>(k) * sample_rate / kWindowSize;
        bin_hz_[k] = hz;
        if (hz >= 20.0) {
            std::uint8_t band = 0;
            while (band < 3 && hz >= kBandSplitsHz[band]) ++band;
            band_of_bin_[k] = band;
        }
        if (hz >= 55.0 && hz <= 5000.0) {
            const long midi = std::lround(12.0 * std::log2(hz / 440.0) + 69.0);
            chroma_of_bin_[k] = static_cast<std::int8_t>(((midi % 12) + 12) % 12);
        }
    }

    // Contrast range: 20 Hz to 16 kHz (or just below Nyquist).
    const double top_hz = std::min(16000.0, 0.45 * sample_rate);
    contrast_first_ = static_cast<std::size_t>(std::ceil(20.0 * kWindowSize / sample_rate));
    contrast_last_ = static_cast<std::size_t>(std::floor(top_hz * kWindowSize / sample_rate));

    // Triangular mel filters between 20 Hz and 16 kHz.
    const double mel_lo = hz_to_mel(20.0), mel_hi = hz_to_mel(top_hz);
    std::array<double, kMelBands + 2> edges{};
    for (std::size_t m = 0; m < kMelBands + 2; ++m)
        edges[m] = mel_to_hz(mel_lo + (mel_hi - mel_lo) * static_cast<double>(m) / (kMelBands + 1));
    mel_weights_.clear();
    for (std::size_t m = 0; m < kMelBands; ++m) {
        const double lo = edges[m], centre = edges[m + 1], hi = edges[m + 2];
        mel_first_[m] = static_cast<std::size_t>(std::ceil(lo * kWindowSize / sample_rate));
        mel_last_[m] = std::max(mel_first_[m], static_cast<std::size_t>(std::floor(hi * kWindowSize / sample_rate)));
        mel_offset_[m] = mel_weights_.size();
        for (std::size_t k = mel_first_[m]; k <= mel_last_[m]; ++k) {
            const double hz = bin_hz_[std::min(k, bins - 1)];
            const double w = hz <= centre ? (hz - lo) / (centre - lo) : (hi - hz) / (hi - centre);
            mel_weights_.push_back(static_cast<float>(std::max(0.0, w)));
        }
    }
    reset();
}

void FeatureExtractor::reset() noexcept {
    std::fill(previous_log_power_.begin(), previous_log_power_.end(), 0.0f);
    has_previous_ = false;
    strength_history_.fill(0.0f);
    strength_index_ = strength_count_ = 0;
    last_strength_ = 0.0f;
    above_threshold_ = false;
    has_onset_ = false;
    onset_head_ = onset_count_ = 0;
}

bool FeatureExtractor::compute(const float* left, const float* right, std::uint64_t position,
                               FeatureFrame& out) noexcept {
    auto& v = out.values;
    out.schema_version = kSchemaVersion;
    out.position = position;
    const std::size_t bins = power_.size();

    // --- Level and stereo, from the raw window -------------------------------------------------
    double sum_sq = 0.0, sum_l2 = 0.0, sum_r2 = 0.0, sum_lr = 0.0, sum_mid2 = 0.0, sum_side2 = 0.0;
    float peak = 0.0f;
    for (std::size_t i = 0; i < kWindowSize; ++i) {
        const double l = left[i], r = right[i];
        sum_l2 += l * l;
        sum_r2 += r * r;
        sum_lr += l * r;
        const double m = 0.5 * (l + r), s = 0.5 * (l - r);
        sum_mid2 += m * m;
        sum_side2 += s * s;
        mid_[i] = static_cast<float>(m) * window_[i];
    }
    for (std::size_t i = kWindowSize - kHopSize; i < kWindowSize; ++i) // peak of the newest hop
        peak = std::max({peak, std::abs(left[i]), std::abs(right[i])});
    sum_sq = 0.5 * (sum_l2 + sum_r2) / kWindowSize;
    out.signal_present = sum_sq > 1e-10;

    v[kRmsDb] = to_db(sum_sq);
    v[kPeakDb] = to_db(static_cast<double>(peak) * peak);
    v[kCrestDb] = out.signal_present ? v[kPeakDb] - v[kRmsDb] : 0.0f;
    v[kLrCorrelation] = (sum_l2 > 1e-12 && sum_r2 > 1e-12) ? static_cast<float>(sum_lr / std::sqrt(sum_l2 * sum_r2)) : 1.0f;
    v[kSideMidDb] = sum_mid2 > 1e-12 ? std::max(kSilenceDb, to_db(sum_side2 / sum_mid2)) : kSilenceDb;

    // --- One FFT feeds every spectral feature --------------------------------------------------
    fft_.power_spectrum(mid_.data(), power_.data());

    std::array<double, 4> band{};
    std::array<double, 12> chroma{};
    double total = 0.0, weighted_hz = 0.0;
    for (std::size_t k = 1; k < bins; ++k) {
        const double p = power_[k];
        if (band_of_bin_[k] != 255) band[band_of_bin_[k]] += p;
        if (chroma_of_bin_[k] >= 0) chroma[static_cast<std::size_t>(chroma_of_bin_[k])] += p;
        total += p;
        weighted_hz += p * bin_hz_[k];
    }
    for (std::size_t b = 0; b < 4; ++b) v[kBandLowDb + b] = to_db(band[b]);

    const bool spectrum_present = total > 1e-14;
    const double centroid = spectrum_present ? weighted_hz / total : 0.0;
    double spread = 0.0;
    if (spectrum_present) {
        for (std::size_t k = 1; k < bins; ++k) spread += power_[k] * (bin_hz_[k] - centroid) * (bin_hz_[k] - centroid);
        spread = std::sqrt(spread / total);
    }
    v[kCentroidHz] = static_cast<float>(centroid);
    v[kSpreadHz] = static_cast<float>(spread);

    // Contrast: the dB gap between loud (95th percentile) and quiet (5th) bins.
    if (spectrum_present && contrast_last_ > contrast_first_) {
        const std::size_t n = contrast_last_ - contrast_first_ + 1;
        std::copy(power_.begin() + static_cast<long>(contrast_first_), power_.begin() + static_cast<long>(contrast_last_) + 1, scratch_.begin());
        auto* first = scratch_.data();
        std::nth_element(first, first + n * 95 / 100, first + n);
        const float hi = first[n * 95 / 100];
        std::nth_element(first, first + n * 5 / 100, first + n);
        const float lo = first[n * 5 / 100];
        v[kContrastDb] = static_cast<float>(10.0 * std::log10((hi + kTiny) / (lo + kTiny)));
    } else {
        v[kContrastDb] = 0.0f;
    }

    // Flux (linear magnitudes) and onset strength (log-compressed): positive changes only.
    double flux = 0.0, strength = 0.0;
    for (std::size_t k = 1; k < bins; ++k) {
        const float log_p = std::log1p(1e4f * power_[k]);
        if (has_previous_) {
            const float d = log_p - previous_log_power_[k];
            if (d > 0.0f) strength += d;
            const double dm = std::sqrt(static_cast<double>(power_[k])) - std::sqrt(std::expm1(previous_log_power_[k]) / 1e4);
            if (dm > 0.0) flux += dm * dm;
        }
        previous_log_power_[k] = log_p;
    }
    has_previous_ = true;
    v[kFlux] = static_cast<float>(std::sqrt(flux));
    v[kOnsetStrength] = static_cast<float>(strength / static_cast<double>(bins));

    // Onset detection: rising crossing of an adaptive threshold (recent mean x 1.5 + floor), with a
    // short refractory time so one hit is one onset.
    float mean = 0.0f;
    for (std::size_t i = 0; i < strength_count_; ++i) mean += strength_history_[i];
    if (strength_count_ > 0) mean /= static_cast<float>(strength_count_);
    const float threshold = 1.5f * mean + 0.002f;
    const float s = v[kOnsetStrength];
    const auto refractory = static_cast<std::uint64_t>(kOnsetRefractoryS * sample_rate_);
    const std::uint64_t centre = position >= kWindowSize / 2 ? position - kWindowSize / 2 : 0;
    bool onset = false;
    if (s > threshold && !above_threshold_ && out.signal_present &&
        (!has_onset_ || centre >= last_onset_position_ + refractory)) {
        onset = true;
        has_onset_ = true;
        last_onset_position_ = centre;
        onset_times_[onset_head_] = centre;
        onset_head_ = (onset_head_ + 1) % onset_times_.size();
        onset_count_ = std::min(onset_count_ + 1, onset_times_.size());
    }
    above_threshold_ = s > threshold;
    strength_history_[strength_index_] = s;
    strength_index_ = (strength_index_ + 1) % strength_history_.size();
    strength_count_ = std::min(strength_count_ + 1, strength_history_.size());
    last_strength_ = s;

    const auto density_window = static_cast<std::uint64_t>(kOnsetDensityWindowS * sample_rate_);
    std::size_t recent = 0;
    for (std::size_t i = 0; i < onset_count_; ++i)
        if (onset_times_[i] + density_window >= centre) ++recent;
    v[kOnsetDensity] = static_cast<float>(static_cast<double>(recent) / kOnsetDensityWindowS);

    // MFCC 1..8: log mel energies, then DCT-II (c0, overall level, is left out; rms_db carries it).
    std::array<double, kMelBands> log_mel{};
    for (std::size_t m = 0; m < kMelBands; ++m) {
        double e = 0.0;
        for (std::size_t k = mel_first_[m]; k <= mel_last_[m] && k < bins; ++k)
            e += mel_weights_[mel_offset_[m] + (k - mel_first_[m])] * power_[k];
        log_mel[m] = std::log(e + 1e-10);
    }
    for (std::size_t n = 1; n <= 8; ++n) {
        double c = 0.0;
        for (std::size_t m = 0; m < kMelBands; ++m)
            c += log_mel[m] * std::cos(kPi * static_cast<double>(n) * (static_cast<double>(m) + 0.5) / kMelBands);
        v[kMfcc1 + n - 1] = static_cast<float>(c * std::sqrt(2.0 / kMelBands));
    }

    // Chroma: pitch-class energy share; uniform when there is nothing to measure.
    double chroma_total = 0.0;
    for (double c : chroma) chroma_total += c;
    for (std::size_t p = 0; p < 12; ++p)
        v[kChroma0 + p] = chroma_total > 1e-14 ? static_cast<float>(chroma[p] / chroma_total) : 1.0f / 12.0f;

    return onset;
}

} // namespace xfade::features
