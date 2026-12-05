#pragma once

// CallbackTimer — measures how long each audio callback takes, for gate G2 (docs/ARCHITECTURE.md, Testing).
//
// The audio thread calls begin()/end() (or uses ScopedCallbackTiming) around its work. Each duration
// goes into a fixed histogram of 1 µs bins up to 10 ms (longer ones land in an overflow bin), and
// durations over the buffer deadline count as missed deadlines.
//
// Threading: one writer (the audio thread). Counters are relaxed atomics, so a worker can read a
// consistent-enough snapshot while audio runs (counts may be a callback apart). Percentiles are
// computed by the reader, never on the audio thread. No allocation anywhere.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace xfade::diagnostics {

class CallbackTimer {
public:
    static constexpr std::size_t kBins = 10000;      // 1 µs each: 0 .. 10 ms
    static constexpr std::uint64_t kBinNs = 1000;

    // Deadline = block_size / sample_rate. Also clears all counts. Not real-time safe (resets ~40 KB).
    void prepare(double sample_rate, std::size_t block_size) noexcept {
        deadline_ns_ = static_cast<std::uint64_t>(1e9 * static_cast<double>(block_size) / sample_rate);
        reset();
    }

    void reset() noexcept {
        for (auto& bin : bins_) bin.store(0, std::memory_order_relaxed);
        overflow_.store(0, std::memory_order_relaxed);
        count_.store(0, std::memory_order_relaxed);
        misses_.store(0, std::memory_order_relaxed);
        max_ns_.store(0, std::memory_order_relaxed);
    }

    // --- audio thread -------------------------------------------------------------------------
    void begin() noexcept { start_ = Clock::now(); }
    void end() noexcept {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start_).count();
        record_ns(static_cast<std::uint64_t>(std::max<std::int64_t>(0, ns)));
    }
    // Single-writer increments: load + store is enough (no read-modify-write contention).
    void record_ns(std::uint64_t ns) noexcept {
        const std::size_t bin = static_cast<std::size_t>(ns / kBinNs);
        auto& counter = bin < kBins ? bins_[bin] : overflow_;
        counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        count_.store(count_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (ns > deadline_ns_) misses_.store(misses_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (ns > max_ns_.load(std::memory_order_relaxed)) max_ns_.store(ns, std::memory_order_relaxed);
    }

    // --- any thread (reader) ------------------------------------------------------------------
    std::uint64_t count() const noexcept { return count_.load(std::memory_order_relaxed); }
    std::uint64_t deadline_misses() const noexcept { return misses_.load(std::memory_order_relaxed); }
    std::uint64_t max_ns() const noexcept { return max_ns_.load(std::memory_order_relaxed); }
    std::uint64_t deadline_ns() const noexcept { return deadline_ns_; }
    std::uint64_t overflow_count() const noexcept { return overflow_.load(std::memory_order_relaxed); }

    // Duration (ns, upper edge of its 1 µs bin) below which `fraction` of callbacks fall,
    // e.g. percentile_ns(0.99) = p99. Overflowed callbacks count as max_ns().
    std::uint64_t percentile_ns(double fraction) const noexcept {
        const std::uint64_t total = count();
        if (total == 0) return 0;
        const auto rank = static_cast<std::uint64_t>(std::ceil(std::clamp(fraction, 0.0, 1.0) * static_cast<double>(total)));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBins; ++i) {
            seen += bins_[i].load(std::memory_order_relaxed);
            if (seen >= std::max<std::uint64_t>(rank, 1)) return (i + 1) * kBinNs;
        }
        return max_ns();
    }

private:
    using Clock = std::chrono::steady_clock;

    std::array<std::atomic<std::uint32_t>, kBins> bins_{};
    std::atomic<std::uint32_t> overflow_{0};
    std::atomic<std::uint64_t> count_{0};
    std::atomic<std::uint64_t> misses_{0};
    std::atomic<std::uint64_t> max_ns_{0};
    std::uint64_t deadline_ns_ = 2'666'667; // 128 samples at 48 kHz
    Clock::time_point start_{};
};

// Times the enclosing scope on the audio thread.
class ScopedCallbackTiming {
public:
    explicit ScopedCallbackTiming(CallbackTimer& timer) noexcept : timer_(timer) { timer_.begin(); }
    ~ScopedCallbackTiming() { timer_.end(); }
    ScopedCallbackTiming(const ScopedCallbackTiming&) = delete;
    ScopedCallbackTiming& operator=(const ScopedCallbackTiming&) = delete;

private:
    CallbackTimer& timer_;
};

} // namespace xfade::diagnostics
