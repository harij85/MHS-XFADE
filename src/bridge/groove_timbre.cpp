#include "xfade/bridge/groove_timbre.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::bridge {

void GrooveTimbre::prepare(double sample_rate) noexcept {
    bank_.prepare(sample_rate);
    bank_.configure(kBands, kStartHz, kResonance);
    // The followers copy the bank's centres and Q so A is measured exactly where B is shaped.
    const double two_r = 1.0 / bank_.q();
    for (std::size_t i = 0; i < kBands; ++i) {
        const double centre = std::min(bank_.centre(i), 0.45 * sample_rate);
        const double g = std::tan(std::numbers::pi * centre / sample_rate);
        g_[i] = g;
        two_r_[i] = two_r;
        h_[i] = 1.0 / (1.0 + two_r * g + g * g);
    }
    attack_ = 1.0 - std::exp(-1.0 / (kAttackMs * 1e-3 * sample_rate));
    release_ = 1.0 - std::exp(-1.0 / (kReleaseMs * 1e-3 * sample_rate));
    // The reference is updated once per control tick.
    reference_keep_ = std::exp(-static_cast<double>(genesis::kControlTickSamples) / (kReferenceReleaseS * sample_rate));
    reset();
}

void GrooveTimbre::reset() noexcept {
    bank_.reset();
    s1_.fill(0.0);
    s2_.fill(0.0);
    envelope_.fill(0.0);
    levels_.fill(1.0);
    reference_ = 0.0;
    tick_ = 0;
}

void GrooveTimbre::process(const float* a_left, const float* a_right, const float* b_left, const float* b_right,
                           float* out_left, float* out_right, std::size_t frames, float morph) noexcept {
    const double m = std::clamp(static_cast<double>(morph), 0.0, 1.0);
    for (std::size_t n = 0; n < frames; ++n) {
        // 1. Follow A's energy in each band (mono).
        const double x = 0.5 * (static_cast<double>(a_left[n]) + a_right[n]);
        for (std::size_t i = 0; i < kBands; ++i) {
            const double g = g_[i];
            const double hp = (x - (two_r_[i] + g) * s1_[i] - s2_[i]) * h_[i];
            const double bp = g * hp + s1_[i];
            s1_[i] = g * hp + bp;
            const double lp = g * bp + s2_[i];
            s2_[i] = g * bp + lp;
            const double level = std::abs(two_r_[i] * bp); // unity at the centre, as in the bank
            envelope_[i] += (level > envelope_[i] ? attack_ : release_) * (level - envelope_[i]);
            if (envelope_[i] < 1e-12) envelope_[i] = 0.0; // keep followers out of denormals
        }

        // 2. Once per control tick, B's band levels follow A's normalised envelopes (morph -> open).
        if (tick_++ % genesis::kControlTickSamples == 0) {
            double peak = 0.0;
            for (double e : envelope_) peak = std::max(peak, e);
            // Relative to a slowly decaying reference, not the instantaneous peak: otherwise a quiet
            // moment in A would be scaled back up to full and the groove would vanish.
            reference_ = std::max(peak, reference_ * reference_keep_);
            std::array<double, genesis::FilterBank::kMaxBands> target{};
            for (std::size_t i = 0; i < kBands; ++i) {
                const double groove = reference_ > 1e-9 ? std::min(1.0, envelope_[i] / reference_) : 0.0;
                levels_[i] = groove + (1.0 - groove) * m;
                target[i] = levels_[i];
            }
            bank_.setLevels(target);
        }

        // 3. B through the shaped bank.
        double l = b_left[n], r = b_right[n];
        bank_.process(l, r);
        out_left[n] = static_cast<float>(l);
        out_right[n] = static_cast<float>(r);
    }
}

} // namespace xfade::bridge
