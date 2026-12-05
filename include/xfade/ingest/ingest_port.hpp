#pragma once

// IngestPort — how audio enters XFADE's analysis side: two independent stereo sources (A and B),
// each delivered as timestamped blocks through its own lock-free queue.
//
// The audio callback (any backend: PortAudio, Max, or a file replayed in host-sized blocks) calls
// push() with whatever block size the host gives; the analysis worker calls pop() at its own pace.
// Everything downstream sees the same AudioBlocks whatever the backend, so offline tests exercise
// exactly the live code path.
//
// Overflow policy: if the analysis worker falls behind and a queue is full, the *newest* block is
// dropped and counted (DJ mixer brief §5: drop analysis work, never audio). The audio itself is
// never affected — this queue only feeds analysis. Sample positions keep counting, so the worker
// sees the gap (AudioBlock::position jumps) and can reset its history.
//
// Real time: push() and pop() are lock-free and allocation-free. Create the port with
// std::make_unique (it holds ~1 MB of preallocated blocks).

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "xfade/rt/spsc_ring.hpp"

namespace xfade::ingest {

// A and B are the decks; Output is the mixer's own output, tapped so the latent layer can hear what the
// audience hears (closed loop).
enum class Source : std::uint8_t { A = 0, B = 1, Output = 2 };

struct AudioBlock {
    static constexpr std::size_t kMaxFrames = 512;

    std::uint64_t position = 0;   // sample-clock index of the first frame (per source, contiguous)
    double host_time_s = 0.0;     // host clock at the start of the callback that delivered it
    std::uint32_t frames = 0;
    bool host_xrun = false;       // the host reported an over/underflow on this callback
    bool signal_present = false;  // any sample above the silence floor
    float left[kMaxFrames];
    float right[kMaxFrames];
};

// Counters per source, written by the producer (audio thread), readable from any thread.
struct IngestHealth {
    std::uint64_t blocks_pushed = 0;
    std::uint64_t blocks_dropped = 0;   // queue full: the worker fell behind
    std::uint64_t frames_pushed = 0;
    std::uint64_t host_xruns = 0;
    std::uint64_t max_queue_fill = 0;
};

class IngestPort {
public:
    static constexpr std::size_t kQueueBlocks = 128; // ~1.4 s at 48 kHz / 512-frame blocks
    // Below about -90 dBFS a block counts as silence (a missing source never stalls analysis).
    static constexpr float kSilenceFloor = 3.2e-5f;

    // Audio thread. Splits the host block into AudioBlocks of at most kMaxFrames frames.
    void push(Source source, const float* left, const float* right, std::size_t frames, double host_time_s,
              bool host_xrun) noexcept {
        Channel& ch = channel(source);
        if (host_xrun) bump(ch.host_xruns);
        for (std::size_t offset = 0; offset < frames; offset += AudioBlock::kMaxFrames) {
            const std::size_t n = std::min(AudioBlock::kMaxFrames, frames - offset);
            AudioBlock& block = ch.scratch;
            block.position = ch.next_position;
            block.host_time_s = host_time_s;
            block.frames = static_cast<std::uint32_t>(n);
            block.host_xrun = host_xrun;
            float peak = 0.0f;
            for (std::size_t i = 0; i < n; ++i) {
                block.left[i] = left[offset + i];
                block.right[i] = right[offset + i];
                peak = std::max({peak, std::abs(left[offset + i]), std::abs(right[offset + i])});
            }
            block.signal_present = peak > kSilenceFloor;
            ch.next_position += n;
            bump(ch.frames_pushed, n);

            if (ch.queue.try_push(block)) {
                bump(ch.blocks_pushed);
            } else {
                bump(ch.blocks_dropped);
            }
            const std::uint64_t fill = ch.queue.size();
            if (fill > ch.max_fill.load(std::memory_order_relaxed)) ch.max_fill.store(fill, std::memory_order_relaxed);
        }
    }

    // Analysis worker. Returns false when no block is waiting.
    bool pop(Source source, AudioBlock& block) noexcept { return channel(source).queue.try_pop(block); }

    IngestHealth health(Source source) const noexcept {
        const Channel& ch = channel(source);
        return {ch.blocks_pushed.load(std::memory_order_relaxed), ch.blocks_dropped.load(std::memory_order_relaxed),
                ch.frames_pushed.load(std::memory_order_relaxed), ch.host_xruns.load(std::memory_order_relaxed),
                ch.max_fill.load(std::memory_order_relaxed)};
    }

private:
    struct Channel {
        rt::SpscRing<AudioBlock, kQueueBlocks> queue;
        AudioBlock scratch{}; // assembled here, then copied into the queue (keeps push() off the stack)
        std::uint64_t next_position = 0;
        std::atomic<std::uint64_t> blocks_pushed{0}, blocks_dropped{0}, frames_pushed{0}, host_xruns{0}, max_fill{0};
    };

    static void bump(std::atomic<std::uint64_t>& counter, std::uint64_t by = 1) noexcept {
        counter.store(counter.load(std::memory_order_relaxed) + by, std::memory_order_relaxed);
    }
    Channel& channel(Source s) noexcept { return channels_[static_cast<std::size_t>(s)]; }
    const Channel& channel(Source s) const noexcept { return channels_[static_cast<std::size_t>(s)]; }

    std::array<Channel, 3> channels_;
};

} // namespace xfade::ingest
