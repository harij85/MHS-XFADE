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
// predicts what should come next and answers with the held slice closest to that prediction
// (preferring the same beat in the bar, never an immediate repeat). Generated slices come back as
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
    enum class Kind : std::uint8_t { Real, Generated, Reset };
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
const char* predictor_name(Predictor p) noexcept;

class ContinuationModel {
public:
    static constexpr std::size_t kPool = 192;         // slices held per deck (48 s of beats at 240 BPM)
    static constexpr float kBeatPenalty = 0.5f;       // cost of a slice from a different beat in the bar
    static constexpr std::size_t kNoRepeat = 3;       // never reuse one of the last few choices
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

private:
    struct Entry {
        bool valid = false;
        std::uint8_t beat_in_bar = 0;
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
        std::array<std::uint64_t, kNoRepeat> recent{};
        std::size_t recent_next = 0;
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
    std::atomic<std::uint64_t> replies_{0};
    std::array<std::atomic<std::uint64_t>, 2> obs_{};
    std::array<std::atomic<double>, 2> mean_esn_{}, mean_linear_{}, mean_persistence_{}, mean_mlp_{};
    std::array<std::atomic<std::uint64_t>, 2> trainings_{};
    std::array<std::atomic<std::uint8_t>, 2> active_{};
};

} // namespace xfade::generate
