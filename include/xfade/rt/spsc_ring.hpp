#pragma once

// SpscRing — a fixed-capacity, lock-free queue for exactly one producer thread and one consumer
// thread. This is how the audio thread and the workers talk (DJ mixer brief §3): feature taps out,
// policy snapshots in, diagnostics out. Neither side ever blocks or allocates.
//
// - Capacity is a compile-time power of two; storage lives inside the object (no heap).
// - try_push() returns false when full: the caller decides what to drop and counts it.
// - try_pop() returns false when empty.
// - Element type should be trivially copyable (snapshots, feature frames, audio blocks).

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace xfade::rt {

template <typename T, std::size_t Capacity>
class SpscRing {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0, "capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>, "SpscRing elements must be trivially copyable");

public:
    // Producer thread only.
    bool try_push(const T& item) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) == Capacity) return false; // full
        slots_[head & kMask] = item;
        head_.store(head + 1, std::memory_order_release); // publish the slot to the consumer
        return true;
    }

    // Consumer thread only.
    bool try_pop(T& item) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false; // empty
        item = slots_[tail & kMask];
        tail_.store(tail + 1, std::memory_order_release); // hand the slot back to the producer
        return true;
    }

    // Approximate when called while the other thread is active; exact when it is idle.
    std::size_t size() const noexcept {
        return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
    }
    static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    static constexpr std::size_t kMask = Capacity - 1;
    static constexpr std::size_t kCacheLine = 64;

    // Head and tail on separate cache lines so the two threads don't contend for one line.
    alignas(kCacheLine) std::atomic<std::size_t> head_{0}; // next slot to write (producer)
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0}; // next slot to read (consumer)
    alignas(kCacheLine) std::array<T, Capacity> slots_{};
};

} // namespace xfade::rt
