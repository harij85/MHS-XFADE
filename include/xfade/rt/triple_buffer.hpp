#pragma once

// TripleBuffer — one writer thread, one reader thread, the latest value wins, and neither side ever
// blocks or allocates. Used for status and display data, where only the newest value matters
// (DeviceHost status from the audio thread, latent telemetry from the analysis worker).
//
// The writer fills its back slot and swaps it into the middle; the reader swaps the middle to its
// front only when something new is there. However long the reader stalls, it gets the newest value.
//
// Contract: write() from exactly one thread, read() from exactly one (other) thread. Both are
// real-time safe. T should be trivially copyable (it is copied by value).

#include <atomic>

namespace xfade::rt {

template <typename T>
class TripleBuffer {
public:
    void write(const T& value) noexcept {
        slots_[back_] = value;
        back_ = middle_.exchange(back_ | kFresh, std::memory_order_acq_rel) & kIndex;
    }
    // True (and `out` filled) only if a value was written since the last successful read.
    bool read(T& out) noexcept {
        if (!(middle_.load(std::memory_order_acquire) & kFresh)) return false;
        front_ = middle_.exchange(front_, std::memory_order_acq_rel) & kIndex;
        out = slots_[front_];
        return true;
    }

private:
    static constexpr unsigned kIndex = 3u, kFresh = 4u;
    T slots_[3]{};
    unsigned back_ = 0, front_ = 1;
    std::atomic<unsigned> middle_{2};
};

} // namespace xfade::rt
