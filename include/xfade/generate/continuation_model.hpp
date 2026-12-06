#pragma once

// ContinuationModel — the analysis-worker half of endless continuation (Sprint 6N).
//
// While a deck plays, the audio thread cuts it into beat slices and sends each slice's features here.
// Per deck this keeps:
//   - two neural predictors of the next slice: an Echo State Network (online, every slice) and the
//     POC's small MLP (retrained in the background every kRetrainEvery slices on the recent slices),
//     plus the two gate-N2 baselines; all are scored on the same stream and the best drives choices;
//   - a table of the slices currently held in that deck's RAM ring (real or generated).
// When the deck has finished and is generating, the audio thread asks for the next slice; this
// predicts what should come next and answers with the held slice that best balances (as in the
// latent-space-fader POC):
//   - closeness to the prediction (features normalised by their spread in the pool);
//   - continuity: following on from the previous choice is free, a jump costs between kJumpCostMax
//     and kJumpCostMin (the Variation control), so the continuation runs on through the track's own
//     material and jumps when the model says so;
//   - groove: an on-beat slice for an on-beat slot (kOffbeatCost), the same bar position preferred;
//   - recency: reusing something chosen recently costs kRepeatCost, fading over kHistory choices,
//     so it never settles into a loop; never the same slice twice running;
//   - a small deterministic jitter to break ties.
// (A same-beat-only rule made each bar position keep its favourite slice: an audible 1-2 bar loop.) Generated slices come back as
// events too, so the table follows the ring as generation overwrites the original audio.
//
// The model learns only from the real track, never from its own output. A Reset event (generation
// stopped, memory cleared) wipes the deck's table and everything learned.
//
// Threads: the audio thread produces events and requests, the worker consumes them and produces
// replies; all through fixed-size SPSC rings in ContinuationLink. step() runs on the worker (or
// inline, offline). Fixed-size state; no allocation after construction.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "xfade/generate/echo_state.hpp"
#include "xfade/generate/transition_mlp.hpp"
#include "xfade/rt/spsc_ring.hpp"

namespace xfade::generate {

struct SliceEvent {
    enum class Kind : std::uint8_t { Real, Generated, Reset, Played }; // Played: follow, don't hold
    Kind kind = Kind::Real;
    std::uint8_t deck = 0;
    std::uint8_t beat_in_bar = 0;
    std::uint32_t epoch = 0;       // generation epoch (bumped on each Reset)
    std::uint64_t position = 0;    // ring position (engine sample clock) of the slice start
    std::uint32_t length = 0;
    std::uint64_t ring_capacity = 0;
    SliceVector features{};
};

struct ChoiceRequest {
    std::uint8_t deck = 0;
    std::uint8_t want_beat = 0;    // beat in bar of the output slice this choice will fill
    std::uint32_t epoch = 0;
    std::uint64_t now = 0;         // write head when asked (slices must still be held after it moves on)
    std::uint64_t frozen_end = 0;  // Keep mode: the real audio ends here and is not overwritten (0 = Recycle)
};

struct ChoiceReply {
    std::uint8_t deck = 0;
    std::uint32_t epoch = 0;
    std::uint64_t position = 0;
    std::uint32_t length = 0;
};

// The queues between the audio thread (producer of events/requests) and the worker (producer of replies).
struct ContinuationLink {
    rt::SpscRing<SliceEvent, 512> events;
    rt::SpscRing<ChoiceRequest, 32> requests;
    rt::SpscRing<ChoiceReply, 32> replies;
};

enum class Predictor : std::uint8_t { EchoState, Mlp, Linear, Persistence };

// What a deck's RAM ring holds, for the latent visualiser's fragment strip: the ring (kRingSeconds)
// cut into kBins equal bins, oldest (bit 0) to newest (bit kBins - 1).
struct RingView {
    static constexpr std::size_t kBins = 48;
    std::uint64_t held = 0;        // bins holding at least one slice
    std::uint64_t generated = 0;   // bins holding generated (written-back) slices
    float choice = -1.0f;          // the last chosen slice: 0 (oldest) .. 1 (newest); -1 = none yet
    std::uint16_t slices = 0;      // slices held
};
const char* predictor_name(Predictor p) noexcept;

class ContinuationModel {
public:
    static constexpr std::size_t kPool = 384;         // slices held per deck (48 s of half beats at 240 BPM)
    // Variation 0..1 sets the cost of a jump: 0 = mostly runs on through the track (jumps rarely),
    // 1 = re-cuts freely. Any thread.
    static constexpr float kJumpCostMin = 0.1f, kJumpCostMax = 1.4f;
    void set_variation(float v) noexcept { variation_.store(v >= 0.0f && v <= 1.0f ? v : 0.5f, std::memory_order_relaxed); }
    float variation() const noexcept { return variation_.load(std::memory_order_relaxed); }
    static constexpr float kOffbeatCost = 0.6f;
    static constexpr float kBarPositionCost = 0.1f;
    static constexpr float kRepeatCost = 1.2f;
    static constexpr float kRepeatFade = 0.9f;        // per choice
    static constexpr float kJitter = 0.05f;
    static constexpr std::size_t kHistory = 48;       // choices remembered for the recency cost
    static constexpr std::uint64_t kWarmup = 8;       // observations before predictors are scored
    static constexpr std::size_t kRetrainEvery = 16;  // real slices between MLP retrains (~8 s at 120 BPM)
    static constexpr std::size_t kMinExamples = 24;

    explicit ContinuationModel(std::uint64_t seed = 1);
    void attach(ContinuationLink& link) noexcept { link_ = &link; }

    // Worker: drain events, answer requests.
    void step() noexcept;

    // Diagnostics (any thread; approximate while running).
    struct Scores {
        std::uint64_t observations = 0;
        double esn = 0.0, linear = 0.0, persistence = 0.0;   // mean squared next-slice error
        double mlp = 0.0;                                     // 0 until the MLP has been trained and scored
        std::uint64_t mlp_trainings = 0;
    };
    Scores scores(int deck) const noexcept;
    Predictor active_predictor(int deck) const noexcept;
    std::uint64_t replies_sent() const noexcept { return replies_.load(std::memory_order_relaxed); }
    // Choices that ran on from the previous slice (vs jumps): how "remix" vs "shuffle" it sounds.
    std::uint64_t continued() const noexcept { return continued_.load(std::memory_order_relaxed); }
    // The deck's held slices and last choice, as ring positions (display only). Worker thread only:
    // it reads the worker-owned slice table. Fixed work (kPool entries), no allocation.
    RingView ring_view(int deck) const noexcept;

private:
    struct Entry {
        bool valid = false;
        std::uint8_t beat_in_bar = 0;
        bool generated = false;
        std::uint64_t position = 0;
        std::uint32_t length = 0;
        SliceVector features{};
    };
    struct Deck {
        EchoStateNetwork esn;
        LinearPredictor linear;
        PersistencePredictor persistence;
        TransitionMlp mlp;
        std::array<SliceVector, TransitionMlp::kMaxExamples + 2> history{};   // real slices, ring
        std::size_t history_next = 0, history_count = 0, since_retrain = 0;
        std::array<TransitionMlp::Example, TransitionMlp::kMaxExamples> examples{};
        SliceVector context0{}, context1{};   // the last two slices heard or played (MLP input)
        double sum_mlp = 0.0;
        std::uint64_t scored_mlp = 0, mlp_trainings = 0;
        std::array<Entry, kPool> pool{};
        std::size_t next_slot = 0;
        std::uint64_t ring_capacity = 0;
        std::uint32_t epoch = 0;
        std::array<std::uint64_t, kHistory> recent{};   // newest at recent_next - 1
        std::size_t recent_next = 0;
        std::uint64_t last_position = 0, last_length = 0, choices = 0;
        bool has_last = false;
        double sum_esn = 0.0, sum_linear = 0.0, sum_persistence = 0.0;
        std::uint64_t scored = 0;
        std::uint64_t seed = 0;
    };

    void on_event(const SliceEvent& e) noexcept;
    void answer(const ChoiceRequest& r) noexcept;
    void reset_deck(Deck& d, std::uint32_t epoch) noexcept;
    void retrain(Deck& d) noexcept;
    static Predictor best(const Deck& d) noexcept;
    SliceVector prediction(const Deck& d) const noexcept;

    ContinuationLink* link_ = nullptr;
    std::array<Deck, 2> decks_;
    std::atomic<std::uint64_t> replies_{0}, continued_{0};
    std::atomic<float> variation_{0.5f};
    std::array<std::atomic<std::uint64_t>, 2> obs_{};
    std::array<std::atomic<double>, 2> mean_esn_{}, mean_linear_{}, mean_persistence_{}, mean_mlp_{};
    std::array<std::atomic<std::uint64_t>, 2> trainings_{};
    std::array<std::atomic<std::uint8_t>, 2> active_{};
};

} // namespace xfade::generate
