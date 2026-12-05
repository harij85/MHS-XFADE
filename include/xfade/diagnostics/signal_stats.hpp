#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace xfade::diagnostics {

// Accumulates the technical acceptance checks over an output stream:
// peak, non-finite samples, clipped samples and a deterministic content hash.
// Allocation-free; safe to call from the audio thread.
class SignalStats {
public:
    void add(float sample) noexcept {
        ++samples_;
        hash_mix(sample);
        if (!std::isfinite(sample)) {
            ++non_finite_;
            return;
        }
        const float m = std::fabs(sample);
        if (m > peak_) peak_ = m;
        if (m > clip_threshold_) ++clipped_;
    }

    void set_clip_threshold(float linear) noexcept { clip_threshold_ = linear; }

    std::uint64_t samples() const noexcept { return samples_; }
    std::uint64_t non_finite() const noexcept { return non_finite_; }
    std::uint64_t clipped() const noexcept { return clipped_; }
    float peak() const noexcept { return peak_; }
    double peak_dbfs() const noexcept {
        return peak_ > 0.0f ? 20.0 * std::log10(static_cast<double>(peak_))
                            : -std::numeric_limits<double>::infinity();
    }
    // FNV-1a over the raw sample bits: identical output => identical hash.
    std::uint64_t hash() const noexcept { return hash_; }

private:
    void hash_mix(float sample) noexcept {
        std::uint32_t bits;
        std::memcpy(&bits, &sample, sizeof bits);
        for (int i = 0; i < 4; ++i) {
            hash_ ^= (bits >> (8 * i)) & 0xffu;
            hash_ *= 0x100000001b3ull;
        }
    }

    std::uint64_t samples_ = 0;
    std::uint64_t non_finite_ = 0;
    std::uint64_t clipped_ = 0;
    float peak_ = 0.0f;
    float clip_threshold_ = 1.0f;
    std::uint64_t hash_ = 0xcbf29ce484222325ull;
};

} // namespace xfade::diagnostics
