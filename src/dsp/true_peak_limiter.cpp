#include "xfade/dsp/true_peak_limiter.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::dsp {
namespace {

constexpr std::size_t kHistoryMask = TruePeakLimiter::kTaps - 1; // kTaps is a power of two
static_assert((TruePeakLimiter::kTaps & (TruePeakLimiter::kTaps - 1)) == 0);

// k(tau) = 1 - exp(-1 / (tau * fs)), via expm1 for precision at long time constants.
double one_pole_coefficient(double tau_s, double sample_rate) noexcept {
    return -std::expm1(-1.0 / (tau_s * sample_rate));
}

double db_to_gain(double db) noexcept { return std::pow(10.0, db / 20.0); }

} // namespace

std::uint32_t TruePeakLimiter::latency_for(double sample_rate) noexcept {
    const double fs = std::min(sample_rate, kMaxSampleRate);
    return std::max<std::uint32_t>(static_cast<std::uint32_t>(std::ceil(kLookaheadS * fs)),
                                   static_cast<std::uint32_t>(kDetectorDelay));
}

void TruePeakLimiter::prepare(double sample_rate) noexcept {
    sample_rate_ = std::min(sample_rate, kMaxSampleRate);
    detector_.prepare();
    lookahead_ = latency_for(sample_rate_);
    window_ = lookahead_ - static_cast<std::uint32_t>(kDetectorDelay) + 1;
    release_coefficient_ = one_pole_coefficient(kReleaseS, sample_rate_);
    ceiling_coefficient_ = one_pole_coefficient(kCeilingSmoothingS, sample_rate_);
    if (ceiling_target_ <= 0.0) ceiling_target_ = db_to_gain(kDefaultCeilingDb);
    reset();
}

void TruePeakLimiter::reset() noexcept {
    for (auto& h : history_) h.fill(0.0);
    for (auto& d : delay_) d.fill(0.0);
    required_.fill(1.0);
    box_ring_.fill(1.0);
    box_sum_ = static_cast<double>(window_);
    min_count_ = 0;
    min_head_ = 0;
    gain_ = 1.0;
    min_gain_ = 1.0;
    time_ = 0;
    ceiling_ = ceiling_target_;
}

void TruePeakLimiter::set_ceiling_db(double db, bool snap) noexcept {
    ceiling_target_ = db_to_gain(std::clamp(db, -24.0, 0.0));
    if (snap) ceiling_ = ceiling_target_;
}

double TruePeakLimiter::ceiling_db() const noexcept { return 20.0 * std::log10(ceiling_target_); }

double TruePeakLimiter::next_ceiling() noexcept {
    const double out = ceiling_;
    if (ceiling_ != ceiling_target_) {
        ceiling_ += (ceiling_target_ - ceiling_) * ceiling_coefficient_;
        if (std::abs(ceiling_target_ - ceiling_) < 1e-9) ceiling_ = ceiling_target_;
    }
    return out;
}

double TruePeakLimiter::take_min_gain() noexcept {
    const double g = min_gain_;
    min_gain_ = 1.0;
    return g;
}

void TruePeakLimiter::process(float in_left, float in_right, float& out_left, float& out_right) noexcept {
    const double c = next_ceiling();
    const double left = std::isfinite(in_left) ? static_cast<double>(in_left) : 0.0;
    const double right = std::isfinite(in_right) ? static_cast<double>(in_right) : 0.0;

    const std::size_t t = static_cast<std::size_t>(time_);
    history_[0][t & kHistoryMask] = left;
    history_[1][t & kHistoryMask] = right;
    delay_[0][t % kRing] = left;
    delay_[1][t % kRing] = right;

    // Detector for interval m = t - d, window x[m-15 .. m+16] = x[t-31 .. t].
    std::array<std::array<double, kTaps>, kChannels> w{};
    double largest = 0.0;
    for (std::size_t ch = 0; ch < kChannels; ++ch)
        for (std::size_t j = 0; j < kTaps; ++j) {
            w[ch][j] = history_[ch][(t - (kTaps - 1) + j) & kHistoryMask];
            largest = std::max(largest, std::abs(w[ch][j]));
        }
    // Exact shortcut: when even the bound on the true peak is within the ceiling, the detector could
    // only return p <= c, whose requirement is exactly 1.0.
    double required = 1.0;
    if (largest * detector_.peakBound() > c) {
        double p = 0.0;
        for (std::size_t ch = 0; ch < kChannels; ++ch) p = std::max(p, detector_.detectInterval(w[ch].data()));
        required = p > c ? c / p : 1.0;
    }
    required_[t % kRing] = required;

    // Sliding minimum over the last A values (monotonic deque in a fixed ring).
    while (min_count_ > 0 && min_values_[(min_head_ + min_count_ - 1) % kRing] >= required) --min_count_;
    min_values_[(min_head_ + min_count_) % kRing] = required;
    min_times_[(min_head_ + min_count_) % kRing] = time_;
    ++min_count_;
    while (min_times_[min_head_] + window_ <= time_) {
        min_head_ = (min_head_ + 1) % kRing;
        --min_count_;
    }
    const double held = min_values_[min_head_];

    // A-tap moving average of the min-hold: guarantees gain(q) <= g_req(q), q = t - L.
    box_sum_ += held - box_ring_[(t + kRing - window_) % kRing]; // drop the value from A samples ago
    box_ring_[t % kRing] = held;
    const double box = box_sum_ / static_cast<double>(window_);

    gain_ = box < gain_ ? box : gain_ + (box - gain_) * release_coefficient_;
    // Exact bound despite rounding in the running sum: never exceed the sample's own requirement.
    const std::size_t q = (t + kRing - lookahead_) % kRing;
    const double g = std::min(gain_, time_ >= lookahead_ ? required_[q] : 1.0);
    min_gain_ = std::min(min_gain_, g);
    out_left = static_cast<float>(delay_[0][q] * g);
    out_right = static_cast<float>(delay_[1][q] * g);
    ++time_;
}

void TruePeakLimiter::process_block(const float* in_left, const float* in_right, float* out_left, float* out_right,
                                    std::size_t frames) noexcept {
    for (std::size_t i = 0; i < frames; ++i) {
        const float l = in_left[i]; // read before writing: out may alias in
        const float r = in_right[i];
        process(l, r, out_left[i], out_right[i]);
    }
}

} // namespace xfade::dsp
