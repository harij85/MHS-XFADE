#include "xfade/generate/continuation_model.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xfade::generate {

ContinuationModel::ContinuationModel(std::uint64_t seed) {
    for (std::size_t i = 0; i < decks_.size(); ++i) {
        decks_[i].seed = seed; // the same for both decks: A->B and B->A must generate alike
        decks_[i].esn.prepare(decks_[i].seed);
        decks_[i].mlp.prepare(static_cast<std::uint32_t>(0x56daff1u));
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
    d.has_last = false;
    d.choices = 0;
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
    if (e.kind == SliceEvent::Kind::Played) { // Keep mode: what is playing, not a new slice to hold
        active_[static_cast<std::size_t>(index)].store(static_cast<std::uint8_t>(best(d)), std::memory_order_relaxed);
        return;
    }
    active_[static_cast<std::size_t>(index)].store(static_cast<std::uint8_t>(best(d)), std::memory_order_relaxed);
    Entry& slot = d.pool[d.next_slot];
    slot = {true, e.beat_in_bar, e.kind == SliceEvent::Kind::Generated, e.position, e.length, e.features};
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
    const auto usable = [&](const Entry& e) {
        if (!e.valid) return false;
        if (r.frozen_end) // Keep: any real slice wholly inside the frozen window
            return !e.generated && e.position + e.length + 512 <= r.frozen_end && e.position + d.ring_capacity >= r.frozen_end + 512;
        // Recycle: not about to be overwritten, clear of the write head, and generated material only
        // once it is at least half a ring old (fresh output read back would loop at that lag).
        if (e.generated && e.position + d.ring_capacity / 2 > r.now) return false;
        return e.position + d.ring_capacity >= r.now + 4ull * e.length && e.position + 2ull * e.length <= r.now;
    };
    // Per-feature spread over the usable pool, so no one feature dominates the distance.
    SliceVector mean{}, spread{};
    std::size_t n = 0;
    for (const Entry& e : d.pool)
        if (usable(e)) {
            for (std::size_t k = 0; k < kSliceDims; ++k) mean[k] += e.features[k];
            ++n;
        }
    if (n == 0) return; // the audio thread falls back on its own
    for (auto& m : mean) m /= static_cast<float>(n);
    for (const Entry& e : d.pool)
        if (usable(e))
            for (std::size_t k = 0; k < kSliceDims; ++k) spread[k] += (e.features[k] - mean[k]) * (e.features[k] - mean[k]);
    for (auto& v : spread) v = std::max(std::sqrt(v / static_cast<float>(n)), 1e-3f);

    const float jump_cost = kJumpCostMax + (kJumpCostMin - kJumpCostMax) * variation_.load(std::memory_order_relaxed);
    // Distances to the prediction, scaled by their median over the candidates: a typical candidate
    // costs ~1, so the groove, continuity and recency terms keep their intended weight whatever the
    // music (raw normalised distances can be huge and would swamp them).
    std::array<float, kPool> dist{}, sorted{};
    std::size_t candidates = 0;
    for (std::size_t i = 0; i < kPool; ++i) {
        const Entry& e = d.pool[i];
        dist[i] = -1.0f;
        if (!usable(e) || (d.has_last && e.position == d.last_position)) continue;
        float sum = 0.0f;
        for (std::size_t k = 0; k < kSliceDims; ++k) {
            const float z = (want[k] - e.features[k]) / spread[k];
            sum += z * z;
        }
        dist[i] = sum;
        sorted[candidates++] = sum;
    }
    if (candidates == 0) return;
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(candidates / 2),
                     sorted.begin() + static_cast<std::ptrdiff_t>(candidates));
    const float median = std::max(sorted[candidates / 2], 1e-6f);

    const Entry* best = nullptr;
    float best_cost = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < kPool; ++i) {
        if (dist[i] < 0.0f) continue;
        const Entry& e = d.pool[i];
        float cost = dist[i] / median;
        if (!(d.has_last && e.position == d.last_position + d.last_length)) cost += jump_cost;
        if ((e.beat_in_bar ^ r.want_beat) & 1u) cost += kOffbeatCost;
        else if (e.beat_in_bar != r.want_beat) cost += kBarPositionCost;
        float fade = 1.0f;
        for (std::size_t age = 1; age <= kHistory && age <= d.choices; ++age) {
            if (d.recent[(d.recent_next + kHistory - age) % kHistory] == e.position) cost += kRepeatCost * fade;
            fade *= kRepeatFade;
        }
        // Deterministic jitter (hash of position and choice count) breaks ties without a fixed order.
        std::uint64_t h = (e.position ^ (d.choices * 0x9e3779b97f4a7c15ull)) * 0xbf58476d1ce4e5b9ull;
        h ^= h >> 31;
        cost += kJitter * static_cast<float>(h % 1024) / 1024.0f;
        if (cost < best_cost) {
            best_cost = cost;
            best = &e;
        }
    }
    if (!best) return;
    if (d.has_last && best->position == d.last_position + d.last_length) continued_.fetch_add(1, std::memory_order_relaxed);
    d.recent[d.recent_next] = best->position;
    d.recent_next = (d.recent_next + 1) % kHistory;
    d.last_position = best->position;
    d.last_length = best->length;
    d.has_last = true;
    ++d.choices;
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

RingView ContinuationModel::ring_view(int deck) const noexcept {
    RingView v;
    const Deck& d = decks_[static_cast<std::size_t>(deck & 1)];
    if (d.ring_capacity == 0) return v;
    std::uint64_t head = 0;   // the newest audio the table knows of
    for (const Entry& e : d.pool)
        if (e.valid) head = std::max(head, e.position + e.length);
    const auto bin_of = [&](std::uint64_t position) -> int {
        if (position > head) return -1;
        const std::uint64_t age = head - position;
        if (age >= d.ring_capacity) return -1;
        const auto from_new = static_cast<std::size_t>(age * RingView::kBins / d.ring_capacity);
        return static_cast<int>(RingView::kBins - 1 - from_new);
    };
    for (const Entry& e : d.pool) {
        if (!e.valid) continue;
        ++v.slices;
        const int b = bin_of(e.position);
        if (b < 0) continue;
        v.held |= std::uint64_t{1} << b;
        if (e.generated) v.generated |= std::uint64_t{1} << b;
    }
    if (d.has_last && d.last_position <= head && head - d.last_position < d.ring_capacity)
        v.choice = 1.0f - static_cast<float>(static_cast<double>(head - d.last_position) / static_cast<double>(d.ring_capacity));
    return v;
}

} // namespace xfade::generate
