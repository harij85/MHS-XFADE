#include "xfade/generate/continuation_model.hpp"

#include <algorithm>
#include <limits>

namespace xfade::generate {

ContinuationModel::ContinuationModel(std::uint64_t seed) {
    for (std::size_t i = 0; i < decks_.size(); ++i) {
        decks_[i].seed = seed * 2 + i;
        decks_[i].esn.prepare(decks_[i].seed);
        decks_[i].mlp.prepare(static_cast<std::uint32_t>(0x56daff1u + i));
        reset_deck(decks_[i], 0);
    }
}

void ContinuationModel::reset_deck(Deck& d, std::uint32_t epoch) noexcept {
    d.esn.reset();
    d.linear.reset();
    d.persistence.reset();
    for (auto& e : d.pool) e.valid = false;
    d.next_slot = 0;
    d.epoch = epoch;
    d.recent.fill(std::numeric_limits<std::uint64_t>::max());
    d.recent_next = 0;
    d.sum_esn = d.sum_linear = d.sum_persistence = d.sum_mlp = 0.0;
    d.scored = d.scored_mlp = d.mlp_trainings = 0;
    d.mlp.prepare(static_cast<std::uint32_t>(d.seed * 2654435761u + 1u));
    d.history_next = d.history_count = d.since_retrain = 0;
    d.context0.fill(0.0f);
    d.context1.fill(0.0f);
}

void ContinuationModel::step() noexcept {
    if (!link_) return;
    SliceEvent e;
    while (link_->events.try_pop(e)) on_event(e);
    ChoiceRequest r;
    while (link_->requests.try_pop(r)) answer(r);
}

void ContinuationModel::on_event(const SliceEvent& e) noexcept {
    if (e.deck > 1) return;
    const int index = e.deck;
    Deck& d = decks_[static_cast<std::size_t>(index)];
    if (e.kind == SliceEvent::Kind::Reset) {
        reset_deck(d, e.epoch);
        const auto i = static_cast<std::size_t>(index);
        obs_[i].store(0, std::memory_order_relaxed);
        mean_esn_[i].store(0.0, std::memory_order_relaxed);
        mean_linear_[i].store(0.0, std::memory_order_relaxed);
        mean_persistence_[i].store(0.0, std::memory_order_relaxed);
        mean_mlp_[i].store(0.0, std::memory_order_relaxed);
        trainings_[i].store(0, std::memory_order_relaxed);
        return;
    }
    if (e.epoch != d.epoch) return; // from before a reset
    d.ring_capacity = e.ring_capacity;

    if (e.kind == SliceEvent::Kind::Real) {
        // Score each predictor on this slice before learning from it (gate N2), then learn.
        if (d.esn.observations() >= kWarmup) {
            d.sum_esn += squared_error(d.esn.predict(), e.features);
            d.sum_linear += squared_error(d.linear.predict(), e.features);
            d.sum_persistence += squared_error(d.persistence.predict(), e.features);
            ++d.scored;
            if (d.mlp.trained()) {
                d.sum_mlp += squared_error(d.mlp.infer(d.context0, d.context1), e.features);
                ++d.scored_mlp;
                mean_mlp_[static_cast<std::size_t>(index)].store(d.sum_mlp / static_cast<double>(d.scored_mlp),
                                                                 std::memory_order_relaxed);
            }
            const auto n = static_cast<double>(d.scored);
            mean_esn_[static_cast<std::size_t>(index)].store(d.sum_esn / n, std::memory_order_relaxed);
            mean_linear_[static_cast<std::size_t>(index)].store(d.sum_linear / n, std::memory_order_relaxed);
            mean_persistence_[static_cast<std::size_t>(index)].store(d.sum_persistence / n, std::memory_order_relaxed);
        }
        d.esn.learn(e.features);
        d.linear.learn(e.features);
        d.persistence.learn(e.features);
        obs_[static_cast<std::size_t>(index)].store(d.esn.observations(), std::memory_order_relaxed);
        d.history[d.history_next] = e.features;
        d.history_next = (d.history_next + 1) % d.history.size();
        d.history_count = std::min(d.history_count + 1, d.history.size());
        if (++d.since_retrain >= kRetrainEvery && d.history_count >= kMinExamples) retrain(d);
    } else {
        // Generated material: follow it (the state tracks what is playing) but never learn from it.
        d.esn.advance(e.features);
    }
    d.context1 = d.context0;
    d.context0 = e.features;
    active_[static_cast<std::size_t>(index)].store(static_cast<std::uint8_t>(best(d)), std::memory_order_relaxed);
    Entry& slot = d.pool[d.next_slot];
    slot = {true, e.beat_in_bar, e.position, e.length, e.features};
    d.next_slot = (d.next_slot + 1) % kPool;
}

void ContinuationModel::retrain(Deck& d) noexcept {
    // Examples in playing order: (x[t], x[t-1]) -> x[t+1], from the real slices held (oldest first).
    const std::size_t size = d.history.size(), first = (d.history_next + size - d.history_count) % size;
    std::size_t count = 0;
    for (std::size_t k = 2; k < d.history_count && count < TransitionMlp::kMaxExamples; ++k) {
        auto& ex = d.examples[count++];
        ex.older = d.history[(first + k - 2) % size];
        ex.current = d.history[(first + k - 1) % size];
        ex.target = d.history[(first + k) % size];
    }
    d.mlp.train(d.examples, count);
    d.since_retrain = 0;
    ++d.mlp_trainings;
    // The MLP's score keeps accumulating across retrains (its average over everything since it was
    // first trained), so it stays eligible between trainings.
    trainings_[static_cast<std::size_t>(&d - decks_.data())].store(d.mlp_trainings, std::memory_order_relaxed);
}

Predictor ContinuationModel::best(const Deck& d) noexcept {
    if (d.scored < kWarmup) return Predictor::EchoState;
    const double n = static_cast<double>(d.scored);
    Predictor p = Predictor::EchoState;
    double e = d.sum_esn / n;
    if (d.mlp.trained() && d.scored_mlp >= kWarmup && d.sum_mlp / static_cast<double>(d.scored_mlp) < e) {
        p = Predictor::Mlp;
        e = d.sum_mlp / static_cast<double>(d.scored_mlp);
    }
    if (d.sum_linear / n < e) {
        p = Predictor::Linear;
        e = d.sum_linear / n;
    }
    if (d.sum_persistence / n < e) p = Predictor::Persistence;
    return p;
}

const char* predictor_name(Predictor p) noexcept {
    switch (p) {
    case Predictor::Mlp: return "MLP";
    case Predictor::Linear: return "Linear";
    case Predictor::Persistence: return "Persistence";
    default: return "ESN";
    }
}

SliceVector ContinuationModel::prediction(const Deck& d) const noexcept {
    switch (best(d)) {
    case Predictor::Mlp: return d.mlp.infer(d.context0, d.context1);
    case Predictor::Linear: return d.linear.predict();
    case Predictor::Persistence: return d.persistence.predict();
    default: return d.esn.predict();
    }
}

void ContinuationModel::answer(const ChoiceRequest& r) noexcept {
    if (r.deck > 1) return;
    Deck& d = decks_[r.deck];
    if (r.epoch != d.epoch || d.ring_capacity == 0) return;
    const SliceVector want = prediction(d);
    // A slice is usable if it will still be in the ring while it plays: the write head moves on by
    // about two slices before this choice is used, so keep a margin of a few slice lengths.
    const Entry* best = nullptr;
    float best_cost = std::numeric_limits<float>::max();
    for (const Entry& e : d.pool) {
        if (!e.valid) continue;
        const std::uint64_t margin = 4ull * e.length;
        if (e.position + d.ring_capacity < r.now + margin) continue;   // about to be overwritten
        if (e.position + 2ull * e.length > r.now) continue;              // too close to the write head
        bool recent = false;
        for (auto p : d.recent) recent = recent || p == e.position;
        if (recent) continue;
        float cost = squared_error(want, e.features);
        if (e.beat_in_bar != r.want_beat) cost += kBeatPenalty;
        if (cost < best_cost) {
            best_cost = cost;
            best = &e;
        }
    }
    if (!best) return; // the audio thread falls back on its own
    d.recent[d.recent_next] = best->position;
    d.recent_next = (d.recent_next + 1) % kNoRepeat;
    if (link_->replies.try_push({r.deck, r.epoch, best->position, best->length})) replies_.fetch_add(1, std::memory_order_relaxed);
}

ContinuationModel::Scores ContinuationModel::scores(int deck) const noexcept {
    const auto i = static_cast<std::size_t>(deck & 1);
    Scores s;
    s.observations = obs_[i].load(std::memory_order_relaxed);
    s.esn = mean_esn_[i].load(std::memory_order_relaxed);
    s.linear = mean_linear_[i].load(std::memory_order_relaxed);
    s.persistence = mean_persistence_[i].load(std::memory_order_relaxed);
    s.mlp = mean_mlp_[i].load(std::memory_order_relaxed);
    s.mlp_trainings = trainings_[i].load(std::memory_order_relaxed);
    return s;
}

Predictor ContinuationModel::active_predictor(int deck) const noexcept {
    return static_cast<Predictor>(active_[static_cast<std::size_t>(deck & 1)].load(std::memory_order_relaxed));
}

} // namespace xfade::generate
