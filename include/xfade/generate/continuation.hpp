#pragma once

// Continuation — endless generation for one deck once its track has finished (Sprint 6N).
//
// Musical contract (user brief):
//   - While the track plays, it is kept in a fixed RAM ring (kRingSeconds) and cut into beat slices;
//     each slice's features go to the ContinuationModel on the worker, which learns the track.
//   - When the track finishes (input silent for kSilenceS after at least kMinHeardS of music) and the
//     fader is not fully on the other deck, this deck's input is replaced by generated audio: held
//     slices re-sequenced on the track's own beat grid, chosen by the model. It passes through the
//     deck's trim, EQ and fader, so pulling the fader back towards this deck brings it up.
//   - It is endless. Two memory modes (user choice, by ear):
//       Keep     (default, as the latent-space-fader POC): while generating, the ring's real audio is
//                the fixed source; nothing is written back. Still RAM only, wiped when it stops.
//       Recycle  (the original brief): generated audio is written back at the write head, so within
//                one ring length none of the original remains. Generated material is only reused once
//                it is at least half a ring old: reading fresh output back is a feedback delay, i.e.
//                an audible loop at that lag (found by listening; the choice log showed it).
//   - It stops when the fader reaches the far end (fully the next track) or real audio returns
//     (a 50 ms crossfade back to it). Then the ring is zeroed (incrementally, a little per block) and
//     the model is told to forget the deck.
//   - Mode Granular is the non-neural listening baseline (as in the latent-space-fader POC): grains
//     (kGrainS, 50% overlap) from random positions in the recent ring, also written back. The window
//     is sine (power-complementary): random grains are uncorrelated, and a Hann window would lose
//     ~1.2 dB of power per pass through the write-back, fading the continuation away. Grains never
//     come from the silence between the track's end and the start of generation.
//   - Nothing is written to storage. If the worker is late, a deterministic fallback (the slice one
//     bar back) keeps the music going; the audio thread never waits.
//
// prepare() allocates the ring; process() is real-time safe (no allocation, no locks, bounded work).

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "xfade/generate/continuation_model.hpp"

namespace xfade::generate {

struct BeatGrid {
    bool valid = false;
    double period = 0.0;            // samples per beat
    std::uint64_t last_beat = 0;    // sample position of a recent beat
};

class Continuation {
public:
    static constexpr double kRingSeconds = 48.0;   // ~18 MB per deck; cleared when generation stops
    static constexpr double kSilenceS = 0.5;
    static constexpr double kMinHeardS = 8.0;
    static constexpr double kReturnS = 0.05;        // real audio back for this long -> hand back to it
    static constexpr double kHandbackS = 0.05;      // crossfade generated -> real
    static constexpr double kOverlapMs = 5.0;       // slice crossfade
    static constexpr double kFallbackSliceS = 0.25; // slice length when there is no beat grid
    static constexpr int kSlicesPerBeat = 2;        // half-beat fragments (as in the latent-space-fader POC)
    static constexpr int kSlotsPerBar = 4 * kSlicesPerBeat;
    static constexpr float kSilence = 0.00316f;     // -50 dBFS
    static constexpr std::size_t kClearFramesPerCall = 16384;
    static constexpr std::size_t kMinSlices = 8;

    enum class State : std::uint8_t { Listening, Generating, HandingBack, Clearing };
    enum class Mode : std::uint8_t { Neural, Granular };
    enum class Memory : std::uint8_t { Keep, Recycle };
    void set_memory(Memory m) noexcept { if (state_ != State::Generating) memory_ = m; } // applies to the next generation
    Memory memory() const noexcept { return memory_; }
    static constexpr double kGrainS = 0.2;
    static constexpr double kGrainWindowS = 8.0;   // grains come from the last 8 s held

    void set_mode(Mode m) noexcept { mode_ = m; }   // audio thread; takes effect at the next grain/slice
    Mode mode() const noexcept { return mode_; }

    void prepare(double sample_rate, int deck, ContinuationLink& link);

    // One block. `in` is the deck's real input; when this returns true the engine uses `gen` (which
    // this has filled) in its place. `far_end` is true while the fader is fully on the other deck.
    bool process(const float* in_left, const float* in_right, float* gen_left, float* gen_right, std::size_t frames,
                 std::uint64_t now, bool far_end, const BeatGrid& grid, bool enabled) noexcept;

    // From the engine, which routes the shared reply queue to the right deck.
    void offer(const ChoiceReply& reply) noexcept;

    State state() const noexcept { return state_; }
    std::uint64_t slices_generated() const noexcept { return slices_generated_; }
    std::uint64_t fallbacks() const noexcept { return fallbacks_; }
    std::uint64_t frames_rewritten() const noexcept { return rewritten_; }   // since generation started
    std::size_t ring_capacity() const noexcept { return capacity_; }
    bool ring_is_clear() const noexcept;     // tests: every sample zero (not real-time)

private:
    // Per-slice feature accumulator (cheap one-pole band split; DSP analysis, not a model).
    struct SliceAnalyzer {
        float a_low = 0, a_high = 0, a_env = 0, a_slow = 0;
        float lp_low = 0, lp_high = 0, env = 0, slow = 0;
        double e_low = 0, e_mid = 0, e_high = 0, e_total = 0;
        float onset = 0, peak = 0;
        std::size_t n = 0;
        void prepare(double fs) noexcept;
        void reset_sums() noexcept;
        void add(float l, float r) noexcept;
        SliceVector features() const noexcept;
    };
    struct Voice {
        bool active = false;
        std::uint64_t source = 0;   // ring position being read
        std::size_t pos = 0;        // frames played
        std::size_t length = 0;
    };

    void listen(const float* in_left, const float* in_right, std::size_t frames, std::uint64_t now,
                const BeatGrid& grid) noexcept;
    void generate(float* out_left, float* out_right, std::size_t frames, std::uint64_t now) noexcept;
    void granular(float* out_left, float* out_right, std::size_t frames, std::uint64_t now) noexcept;
    void start_generation(std::uint64_t now) noexcept;
    void stop(std::uint64_t now) noexcept;   // -> Clearing
    void next_output_slice(std::uint64_t now) noexcept;
    bool usable(std::uint64_t source, std::size_t length, std::uint64_t now) const noexcept;
    void request_choice(std::uint64_t now, std::uint64_t want_beat) noexcept;
    void push_event(SliceEvent::Kind kind, std::uint64_t position, std::uint32_t length, std::uint8_t beat,
                    const SliceVector& features) noexcept;
    float ring_l(std::uint64_t position) const noexcept { return left_[position % capacity_]; }
    float ring_r(std::uint64_t position) const noexcept { return right_[position % capacity_]; }

    double sample_rate_ = 48000.0;
    int deck_ = 0;
    ContinuationLink* link_ = nullptr;
    std::vector<float> left_, right_;
    std::size_t capacity_ = 0;
    State state_ = State::Listening;
    std::uint32_t epoch_ = 0;

    // Listening.
    SliceAnalyzer analyzer_;
    std::uint64_t slice_start_ = 0, slice_end_ = 0;
    std::uint8_t slice_beat_ = 0;
    bool slice_open_ = false;
    std::uint64_t heard_frames_ = 0, silent_frames_ = 0, loud_frames_ = 0;
    std::size_t real_slices_ = 0;
    std::uint64_t last_real_slice_ = 0;
    std::size_t last_real_length_ = 0;
    double good_period_ = 0.0;
    std::uint64_t good_beat_ = 0;
    bool have_grid_ = false;

    // Generating.
    std::size_t slice_length_ = 0, overlap_ = 0;
    std::uint64_t next_boundary_ = 0;
    std::uint64_t gen_beat_ = 0;    // beat in bar of the slice that starts at next_boundary_
    Voice current_, tail_;
    std::array<ChoiceReply, 4> choices_{};
    std::size_t choices_count_ = 0;
    std::uint64_t previous_source_ = 0;
    SliceAnalyzer gen_analyzer_;
    std::uint64_t gen_slice_start_ = 0;
    std::uint64_t gen_start_ = 0;   // where the real audio ends (Keep: the frozen source ends here)
    std::uint64_t slices_generated_ = 0, fallbacks_ = 0, rewritten_ = 0;
    float fade_in_ = 0.0f;
    Mode mode_ = Mode::Neural;
    Memory memory_ = Memory::Keep;
    std::array<Voice, 2> grains_{};
    std::uint64_t next_grain_ = 0;
    std::uint32_t grain_rng_ = 0x9e3779b9u;
    std::uint64_t gap_from_ = 0, gap_to_ = 0;   // the silence after the track ended (not material)

    // Handing back / clearing.
    std::size_t handback_pos_ = 0, handback_len_ = 0;
    std::size_t clear_pos_ = 0;
};

} // namespace xfade::generate
