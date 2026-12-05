#include "xfade/generate/continuation.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace xfade::generate {

// --- Slice features ----------------------------------------------------------------------------

void Continuation::SliceAnalyzer::prepare(double fs) noexcept {
    const auto pole = [fs](double hz) { return static_cast<float>(1.0 - std::exp(-2.0 * std::numbers::pi * hz / fs)); };
    a_low = pole(200.0);
    a_high = pole(3000.0);
    a_env = static_cast<float>(1.0 - std::exp(-1.0 / (0.005 * fs)));
    a_slow = static_cast<float>(1.0 - std::exp(-1.0 / (0.05 * fs)));
    lp_low = lp_high = env = slow = 0.0f;
    reset_sums();
}

void Continuation::SliceAnalyzer::reset_sums() noexcept {
    e_low = e_mid = e_high = e_total = 0.0;
    onset = peak = 0.0f;
    n = 0;
}

void Continuation::SliceAnalyzer::add(float l, float r) noexcept {
    const float m = 0.5f * (l + r);
    lp_low += a_low * (m - lp_low);
    lp_high += a_high * (m - lp_high);
    const float mid = lp_high - lp_low, high = m - lp_high;
    e_low += static_cast<double>(lp_low) * lp_low;
    e_mid += static_cast<double>(mid) * mid;
    e_high += static_cast<double>(high) * high;
    e_total += static_cast<double>(m) * m;
    env += a_env * (std::abs(m) - env);
    slow += a_slow * (std::abs(m) - slow);
    onset = std::max(onset, env - slow);
    peak = std::max({peak, std::abs(l), std::abs(r)});
    ++n;
}

SliceVector Continuation::SliceAnalyzer::features() const noexcept {
    const double count = static_cast<double>(std::max<std::size_t>(n, 1));
    const auto level = [count](double e) { return static_cast<float>(std::log10(e / count + 1e-9) / 3.0); };
    const double total = e_total / count;
    return {level(e_low), level(e_mid), level(e_high), level(e_total),
            static_cast<float>(std::min(1.0, onset / (std::sqrt(total) + 1e-4))),
            static_cast<float>(std::clamp(e_high / (e_total + 1e-12), 0.0, 1.0))};
}

// --- Continuation -------------------------------------------------------------------------------

void Continuation::prepare(double sample_rate, int deck, ContinuationLink& link) {
    sample_rate_ = sample_rate;
    deck_ = deck;
    link_ = &link;
    capacity_ = static_cast<std::size_t>(kRingSeconds * sample_rate);
    left_.assign(capacity_, 0.0f);
    right_.assign(capacity_, 0.0f);
    analyzer_.prepare(sample_rate);
    gen_analyzer_.prepare(sample_rate);
    overlap_ = static_cast<std::size_t>(kOverlapMs * 1e-3 * sample_rate);
    state_ = State::Listening;
    epoch_ = 0;
    slice_open_ = false;
    heard_frames_ = silent_frames_ = loud_frames_ = 0;
    real_slices_ = 0;
    have_grid_ = false;
    current_ = tail_ = {};
    choices_count_ = 0;
    slices_generated_ = fallbacks_ = rewritten_ = 0;
}

void Continuation::push_event(SliceEvent::Kind kind, std::uint64_t position, std::uint32_t length, std::uint8_t beat,
                              const SliceVector& features) noexcept {
    SliceEvent e;
    e.kind = kind;
    e.deck = static_cast<std::uint8_t>(deck_);
    e.beat_in_bar = beat;
    e.epoch = epoch_;
    e.position = position;
    e.length = length;
    e.ring_capacity = capacity_;
    e.features = features;
    link_->events.try_push(e); // full: the worker is behind; drop (never block)
}

void Continuation::listen(const float* in_left, const float* in_right, std::size_t frames, std::uint64_t now,
                          const BeatGrid& grid) noexcept {
    if (grid.valid && grid.period > 0.0) {
        good_period_ = grid.period / kSlicesPerBeat;   // the slice grid: half beats
        good_beat_ = grid.last_beat;
        have_grid_ = true;
    }
    const auto fallback = static_cast<std::uint64_t>(kFallbackSliceS * sample_rate_);
    for (std::size_t i = 0; i < frames; ++i) {
        const std::uint64_t pos = now + i;
        if (!slice_open_) {
            // Slices follow the track's beats, so re-sequencing keeps its groove.
            slice_start_ = pos;
            if (have_grid_) {
                const double k = std::ceil((static_cast<double>(pos) - static_cast<double>(good_beat_)) / good_period_);
                double end = static_cast<double>(good_beat_) + k * good_period_;
                if (end - static_cast<double>(pos) < 0.25 * good_period_) end += good_period_;
                slice_end_ = static_cast<std::uint64_t>(std::llround(end));
                const long long beat = static_cast<long long>(std::llround((end - static_cast<double>(good_beat_)) / good_period_)) - 1;
                slice_beat_ = static_cast<std::uint8_t>(((beat % kSlotsPerBar) + kSlotsPerBar) % kSlotsPerBar);
            } else {
                slice_end_ = pos + fallback;
                slice_beat_ = static_cast<std::uint8_t>((slice_beat_ + 1) % kSlotsPerBar);
            }
            slice_open_ = true;
        }
        left_[pos % capacity_] = in_left[i];
        right_[pos % capacity_] = in_right[i];
        analyzer_.add(in_left[i], in_right[i]);
        if (pos + 1 >= slice_end_) {
            const std::size_t length = analyzer_.n;
            // Only music goes into the pool: the silence after the track ends is not material.
            if (analyzer_.peak > kSilence && length >= static_cast<std::size_t>(0.05 * sample_rate_) &&
                length <= static_cast<std::size_t>(2.0 * sample_rate_)) {
                push_event(SliceEvent::Kind::Real, slice_start_, static_cast<std::uint32_t>(length), slice_beat_,
                           analyzer_.features());
                ++real_slices_;
                last_real_slice_ = slice_start_;
                last_real_length_ = length;
            }
            analyzer_.reset_sums();
            slice_open_ = false;
        }
    }
}

bool Continuation::usable(std::uint64_t source, std::size_t length, std::uint64_t now) const noexcept {
    const std::uint64_t span = length + overlap_ + 2;
    if (memory_ == Memory::Keep && state_ != State::Listening) // the frozen real audio, never overwritten
        return source + span <= gen_start_ && source + capacity_ >= gen_start_ + span;
    // Fully written and clear of the write head, and not overwritten before it finishes playing.
    return source + span <= now && source + capacity_ >= now + 2 * span;
}

void Continuation::request_choice(std::uint64_t now, std::uint64_t want_beat) noexcept {
    ChoiceRequest r;
    r.deck = static_cast<std::uint8_t>(deck_);
    r.want_beat = static_cast<std::uint8_t>(want_beat % kSlotsPerBar);
    r.epoch = epoch_;
    r.now = now;
    r.frozen_end = memory_ == Memory::Keep ? gen_start_ : 0;
    link_->requests.try_push(r);
}

void Continuation::offer(const ChoiceReply& reply) noexcept {
    if (reply.epoch != epoch_ || state_ != State::Generating || choices_count_ >= choices_.size()) return;
    choices_[choices_count_++] = reply;
}

void Continuation::start_generation(std::uint64_t now) noexcept {
    double period = have_grid_ ? good_period_ : kFallbackSliceS * sample_rate_;
    while (period > 1.0 * sample_rate_) period *= 0.5;      // very slow: shorter slices
    while (period < 0.08 * sample_rate_) period *= 2.0;
    slice_length_ = static_cast<std::size_t>(std::llround(period));
    if (have_grid_) {
        const double k = std::ceil((static_cast<double>(now) - static_cast<double>(good_beat_)) / good_period_);
        next_boundary_ = static_cast<std::uint64_t>(std::llround(static_cast<double>(good_beat_) + k * good_period_));
        if (next_boundary_ < now) next_boundary_ = now;
        gen_beat_ = static_cast<std::uint64_t>(((static_cast<long long>(k) % kSlotsPerBar) + kSlotsPerBar) % kSlotsPerBar);
    } else {
        next_boundary_ = now;
        gen_beat_ = 0;
    }
    current_ = tail_ = {};
    grains_ = {};
    next_grain_ = now;
    grain_rng_ = 0x9e3779b9u ^ (epoch_ * 2654435761u); // not per deck: both directions generate alike
    gap_from_ = last_real_slice_ + last_real_length_;
    gap_to_ = now + static_cast<std::uint64_t>(sample_rate_);   // and the first second generated after it
    choices_count_ = 0;
    previous_source_ = last_real_slice_;
    gen_analyzer_.reset_sums();
    slices_generated_ = fallbacks_ = rewritten_ = 0;
    fade_in_ = 0.0f;
    loud_frames_ = 0;
    state_ = State::Generating;
    gen_start_ = now;
    // Two choices in flight: the worker answers well before each slice starts.
    request_choice(now, gen_beat_);
    request_choice(now, gen_beat_ + 1);
}

void Continuation::next_output_slice(std::uint64_t pos) noexcept {
    if (current_.active) ++slices_generated_;
    if (current_.active) {
        // Tell the model what just played (it follows, never learns). Recycle: it is also now held.
        push_event(memory_ == Memory::Recycle ? SliceEvent::Kind::Generated : SliceEvent::Kind::Played, gen_slice_start_, static_cast<std::uint32_t>(slice_length_),
                   static_cast<std::uint8_t>((gen_beat_ + kSlotsPerBar - 1) % kSlotsPerBar), gen_analyzer_.features());
    }
    gen_analyzer_.reset_sums();
    gen_slice_start_ = pos;

    // The model's choice, or a deterministic fallback that keeps the bar: one bar back, then two.
    std::uint64_t source = 0;
    bool found = false;
    while (choices_count_ > 0 && !found) {
        const ChoiceReply c = choices_[0];
        for (std::size_t k = 1; k < choices_count_; ++k) choices_[k - 1] = choices_[k];
        --choices_count_;
        if (usable(c.position, slice_length_, pos)) {
            source = c.position;
            found = true;
        }
    }
    if (!found) {
        ++fallbacks_;
        const std::uint64_t bar = kSlotsPerBar * slice_length_;
        for (std::uint64_t candidate : {previous_source_ >= bar ? previous_source_ - bar : 0,
                                        previous_source_ >= 2 * bar ? previous_source_ - 2 * bar : 0,
                                        previous_source_ + slice_length_, last_real_slice_}) {
            if (candidate > 0 && usable(candidate, slice_length_, pos)) {
                source = candidate;
                found = true;
                break;
            }
        }
    }
    tail_ = current_;
    tail_.pos = 0;
    if (found) {
        current_ = {true, source, 0, slice_length_};
        previous_source_ = source;
    } else {
        current_ = {};
    }
    next_boundary_ = pos + slice_length_;
    gen_beat_ = (gen_beat_ + 1) % kSlotsPerBar;
    request_choice(pos, gen_beat_ + 1);
}

void Continuation::granular(float* out_left, float* out_right, std::size_t frames, std::uint64_t now) noexcept {
    // Hann grains at 50% overlap sum to a constant gain; each starts at a random recent position.
    const auto grain = static_cast<std::size_t>(kGrainS * sample_rate_), hop = grain / 2;
    const auto window = static_cast<std::uint64_t>(kGrainWindowS * sample_rate_);
    const float fade_step = static_cast<float>(1.0 / (0.02 * sample_rate_));
    for (std::size_t i = 0; i < frames; ++i) {
        const std::uint64_t pos = now + i;
        if (pos >= next_grain_) {
            next_grain_ = pos + hop;
            // Keep: grains come from the frozen real audio (up to where the music ended).
            const std::uint64_t head = memory_ == Memory::Keep ? gap_from_ : pos;
            const std::uint64_t newest = head > 2 * grain ? head - 2 * grain : 0;
            const std::uint64_t span = std::min<std::uint64_t>(window, capacity_ / 2);
            std::uint64_t source = 0;
            bool found = false;
            for (int attempt = 0; attempt < 8 && !found; ++attempt) {
                grain_rng_ ^= grain_rng_ << 13;
                grain_rng_ ^= grain_rng_ >> 17;
                grain_rng_ ^= grain_rng_ << 5;
                const std::uint64_t back = span > grain ? grain_rng_ % (span - grain) : 0;
                source = newest > back ? newest - back : newest;
                const bool in_gap = source < gap_to_ && source + grain > gap_from_;
                found = !in_gap && usable(source, grain, pos);
            }
            if (!found && usable(last_real_slice_, grain, pos)) {
                source = last_real_slice_;
                found = true;
            }
            // The free voice (or the one closer to its end): never cut a grain that is mid-way.
            Voice& v = !grains_[0].active ? grains_[0]
                       : !grains_[1].active ? grains_[1]
                       : (grains_[0].pos >= grains_[1].pos ? grains_[0] : grains_[1]);
            v = {found, source, 0, grain};
            ++slices_generated_;
        }
        float l = 0.0f, r = 0.0f;
        for (Voice& v : grains_) {
            if (!v.active) continue;
            const float w = static_cast<float>(std::sin(std::numbers::pi * static_cast<double>(v.pos) /
                                                         static_cast<double>(v.length)));
            l += w * ring_l(v.source + v.pos);
            r += w * ring_r(v.source + v.pos);
            if (++v.pos >= v.length) v.active = false;
        }
        fade_in_ = std::min(1.0f, fade_in_ + fade_step);
        out_left[i] = fade_in_ * l;
        out_right[i] = fade_in_ * r;
        if (memory_ == Memory::Recycle) {
            left_[pos % capacity_] = out_left[i];
            right_[pos % capacity_] = out_right[i];
            ++rewritten_;
        }
    }
}

void Continuation::generate(float* out_left, float* out_right, std::size_t frames, std::uint64_t now) noexcept {
    if (mode_ == Mode::Granular) {
        granular(out_left, out_right, frames, now);
        return;
    }
    const float fade_step = static_cast<float>(1.0 / (0.02 * sample_rate_));
    for (std::size_t i = 0; i < frames; ++i) {
        const std::uint64_t pos = now + i;
        if (pos >= next_boundary_) next_output_slice(pos);
        float l = 0.0f, r = 0.0f;
        if (current_.active) {
            const float w = tail_.active && current_.pos < overlap_
                                ? static_cast<float>(current_.pos + 1) / static_cast<float>(overlap_ + 1)
                                : 1.0f;
            const std::uint64_t at = current_.source + current_.pos;
            l += w * ring_l(at);
            r += w * ring_r(at);
            ++current_.pos;
        }
        if (tail_.active) {
            // The previous slice runs on past its end, fading out under the new one.
            const float w = 1.0f - static_cast<float>(tail_.pos + 1) / static_cast<float>(overlap_ + 1);
            const std::uint64_t at = tail_.source + tail_.length + tail_.pos;
            l += w * ring_l(at);
            r += w * ring_r(at);
            if (++tail_.pos >= overlap_) tail_.active = false;
        }
        fade_in_ = std::min(1.0f, fade_in_ + fade_step);
        l *= fade_in_;
        r *= fade_in_;
        out_left[i] = l;
        out_right[i] = r;
        if (memory_ == Memory::Recycle) {
            // Write back: the generated audio replaces the oldest audio in the ring.
            left_[pos % capacity_] = l;
            right_[pos % capacity_] = r;
            ++rewritten_;
        }
        gen_analyzer_.add(l, r);
    }
}

void Continuation::stop(std::uint64_t) noexcept {
    state_ = State::Clearing;
    clear_pos_ = 0;
    ++epoch_;
    push_event(SliceEvent::Kind::Reset, 0, 0, 0, SliceVector{}); // the model forgets this deck
    current_ = tail_ = {};
    choices_count_ = 0;
    heard_frames_ = silent_frames_ = loud_frames_ = 0;
    real_slices_ = 0;
    slice_open_ = false;
    analyzer_.reset_sums();
}

bool Continuation::process(const float* in_left, const float* in_right, float* gen_left, float* gen_right,
                           std::size_t frames, std::uint64_t now, bool far_end, const BeatGrid& grid,
                           bool enabled) noexcept {
    float peak = 0.0f;
    for (std::size_t i = 0; i < frames; ++i) peak = std::max({peak, std::abs(in_left[i]), std::abs(in_right[i])});
    const bool loud = peak > kSilence;

    switch (state_) {
    case State::Listening: {
        if (!enabled) { // off: inert (nothing recorded or learned); the track is learned from switch-on
            heard_frames_ = silent_frames_ = 0;
            return false;
        }
        listen(in_left, in_right, frames, now, grid);
        if (loud) {
            heard_frames_ += frames;
            silent_frames_ = 0;
        } else {
            silent_frames_ += frames;
        }
        const bool ended = silent_frames_ >= static_cast<std::uint64_t>(kSilenceS * sample_rate_);
        // A track that ends while the fader is fully on the other deck is simply over: no continuation.
        if (ended && far_end) heard_frames_ = 0;
        if (enabled && ended && !far_end && heard_frames_ >= static_cast<std::uint64_t>(kMinHeardS * sample_rate_) &&
            real_slices_ >= kMinSlices)
            start_generation(now + frames);
        return false;
    }
    case State::Generating: {
        if (far_end) { // fully on the next track: this deck is silent at the fader, so stop here
            stop(now);
            return false;
        }
        loud_frames_ = loud ? loud_frames_ + frames : 0;
        const bool returned = loud_frames_ >= static_cast<std::uint64_t>(kReturnS * sample_rate_);
        if (!enabled || returned) {
            state_ = State::HandingBack;
            handback_pos_ = 0;
            handback_len_ = static_cast<std::size_t>(kHandbackS * sample_rate_);
        }
        generate(gen_left, gen_right, frames, now);
        if (state_ == State::HandingBack) {
            // Started handing back this block: mix in the real input from here on.
            for (std::size_t i = 0; i < frames; ++i) {
                const float t = std::min(1.0f, static_cast<float>(handback_pos_++) / static_cast<float>(handback_len_));
                gen_left[i] = (1.0f - t) * gen_left[i] + t * in_left[i];
                gen_right[i] = (1.0f - t) * gen_right[i] + t * in_right[i];
            }
            if (handback_pos_ >= handback_len_) stop(now + frames);
        }
        return true;
    }
    case State::HandingBack: {
        if (far_end) {
            stop(now);
            return false;
        }
        generate(gen_left, gen_right, frames, now);
        for (std::size_t i = 0; i < frames; ++i) {
            const float t = std::min(1.0f, static_cast<float>(handback_pos_++) / static_cast<float>(handback_len_));
            gen_left[i] = (1.0f - t) * gen_left[i] + t * in_left[i];
            gen_right[i] = (1.0f - t) * gen_right[i] + t * in_right[i];
        }
        if (handback_pos_ >= handback_len_) stop(now + frames);
        return true;
    }
    case State::Clearing: {
        // The memory is wiped a little per block (bounded work), then the deck listens again.
        const std::size_t n = std::min(kClearFramesPerCall, capacity_ - clear_pos_);
        std::fill_n(left_.begin() + static_cast<std::ptrdiff_t>(clear_pos_), n, 0.0f);
        std::fill_n(right_.begin() + static_cast<std::ptrdiff_t>(clear_pos_), n, 0.0f);
        clear_pos_ += n;
        if (clear_pos_ >= capacity_) state_ = State::Listening;
        return false;
    }
    }
    return false;
}

bool Continuation::ring_is_clear() const noexcept {
    for (std::size_t i = 0; i < capacity_; ++i)
        if (left_[i] != 0.0f || right_[i] != 0.0f) return false;
    return true;
}

} // namespace xfade::generate
