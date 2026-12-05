#pragma once

// CaptureRing — the last few seconds of one deck, kept so the Bridge can build new material from it.
//
// The audio thread writes every block (a pre-fader tap). Positions are the same sample clock as the
// IngestPort's, so a fragment chosen by the analysis side (e.g. "the 4 bars ending at A's last
// downbeat") maps straight onto ring contents. freeze() stops overwriting, so a fragment chosen for a
// transition can never be replaced mid-transition; positions keep counting while frozen.
//
// prepare() allocates (about 12 MB per deck for 32 s of stereo at 48 kHz); write() and read() are
// real-time safe.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace xfade::bridge {

struct Fragment {
    std::uint64_t start = 0;  // sample position
    std::uint64_t length = 0; // frames
};

class CaptureRing {
public:
    static constexpr double kDefaultSeconds = 32.0;

    void prepare(double sample_rate, double seconds = kDefaultSeconds) {
        capacity_ = static_cast<std::size_t>(sample_rate * seconds);
        left_.assign(capacity_, 0.0f);
        right_.assign(capacity_, 0.0f);
        reset();
    }

    void reset() noexcept {
        next_position_ = 0;
        written_from_ = 0;
        frozen_ = false;
    }

    // Audio thread. While frozen, nothing is overwritten but positions still advance.
    void write(const float* left, const float* right, std::size_t frames) noexcept {
        if (!frozen_ && capacity_ > 0) {
            for (std::size_t i = 0; i < frames; ++i) {
                const std::size_t slot = static_cast<std::size_t>((next_position_ + i) % capacity_);
                left_[slot] = left[i];
                right_[slot] = right[i];
            }
            if (next_position_ + frames > capacity_) written_from_ = std::max(written_from_, next_position_ + frames - capacity_);
            frozen_end_ = next_position_ + frames;
        }
        next_position_ += frames;
    }

    void freeze() noexcept { frozen_ = true; }
    void unfreeze() noexcept {
        if (!frozen_) return;
        // Audio written while frozen is lost, so the valid span restarts at the current position.
        frozen_ = false;
        written_from_ = next_position_;
    }
    bool frozen() const noexcept { return frozen_; }

    // The span [oldest, newest) whose audio is held (newest stops at the freeze point while frozen).
    std::uint64_t oldest() const noexcept { return written_from_; }
    std::uint64_t newest() const noexcept { return frozen_ ? frozen_end_ : next_position_; }
    std::uint64_t position() const noexcept { return next_position_; }

    bool contains(const Fragment& f) const noexcept {
        return f.length > 0 && f.start >= oldest() && f.start + f.length <= newest();
    }

    // One frame at an absolute position; silence if it is not held.
    void frame(std::uint64_t position, float& left, float& right) const noexcept {
        if (position < oldest() || position >= newest() || capacity_ == 0) {
            left = right = 0.0f;
            return;
        }
        const std::size_t slot = static_cast<std::size_t>(position % capacity_);
        left = left_[slot];
        right = right_[slot];
    }

private:
    std::size_t capacity_ = 0;
    std::vector<float> left_, right_;
    std::uint64_t next_position_ = 0;
    std::uint64_t written_from_ = 0;
    std::uint64_t frozen_end_ = 0;
    bool frozen_ = false;
};

// LoopPlayer — plays a captured fragment as a seamless loop.
//
// The seam: over the last `seam` frames of the loop, the loop's own audio is crossfaded (equal power)
// with the audio that came just *before* the fragment's start. At the wrap the output therefore
// continues exactly as the original recording continued into the start, so the loop never clicks,
// whatever its length. Needs `seam` frames of audio before the fragment in the ring.
class LoopPlayer {
public:
    void set_fragment(const Fragment& fragment, std::size_t seam_frames) noexcept {
        fragment_ = fragment;
        seam_ = std::min<std::uint64_t>(seam_frames, fragment.length / 2);
        index_ = 0;
    }

    // Adds the loop into out (mixing), scaled by gain.
    void render(const CaptureRing& ring, float* out_left, float* out_right, std::size_t frames, float gain) noexcept {
        if (fragment_.length == 0) return;
        for (std::size_t i = 0; i < frames; ++i) {
            float l, r;
            ring.frame(fragment_.start + index_, l, r);
            const std::uint64_t seam_start = fragment_.length - seam_;
            if (seam_ > 0 && index_ >= seam_start) {
                // Equal-power blend towards the audio that originally led into the loop start.
                const float x = static_cast<float>(index_ - seam_start + 1) / static_cast<float>(seam_);
                const float a = std::cos(x * 1.5707963f), b = std::sin(x * 1.5707963f);
                float pl, pr;
                ring.frame(fragment_.start - seam_ + (index_ - seam_start), pl, pr);
                l = a * l + b * pl;
                r = a * r + b * pr;
            }
            out_left[i] += gain * l;
            out_right[i] += gain * r;
            if (++index_ >= fragment_.length) index_ = 0;
        }
    }

    const Fragment& fragment() const noexcept { return fragment_; }

private:
    Fragment fragment_{};
    std::uint64_t seam_ = 0;
    std::uint64_t index_ = 0;
};

} // namespace xfade::bridge
