#pragma once

// Listener — everything XFADE hears from one source (A or B).
//
// Fed AudioBlocks from the IngestPort, it keeps the latest analysis window and, every hop (512
// samples), produces a FeatureSchema frame plus the current tempo estimate. Each source has its own
// Listener with its own state, so A and B never influence each other.
//
// If blocks are missing (the ingest queue dropped them, so positions jump), the history is cleared
// and analysis restarts cleanly rather than splicing unrelated audio together.
//
// Tempo: kDefaultTempoVersion (below) unless prepare() is told otherwise. TempoVersion::V2 selects
// TempoTrackerV2 (metrical-level scoring, hypotheses, alternate reading, optional prior); only the
// selected tracker runs, and with V1 the output is exactly what it was before v2 existed.
// The prior (set_tempo_prior_bpm, e.g. Live's transport tempo) is read by V2 only.
//
// Analysis worker only. prepare() allocates; feed() does not.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "xfade/features/feature_extractor.hpp"
#include "xfade/features/feature_schema.hpp"
#include "xfade/features/tempo_tracker.hpp"
#include "xfade/features/tempo_tracker_v2.hpp"
#include "xfade/ingest/ingest_port.hpp"

namespace xfade::features {

struct ListenerOutput {
    FeatureFrame features;
    TempoEstimate tempo;
    bool onset = false;
    std::uint64_t onset_position = 0;
};

enum class TempoVersion : std::uint8_t { V1, V2 };

// The tempo tracker every Listener uses unless prepare() names one. THE ONE-LINE SWITCH: change V1
// to V2 here to make TempoTrackerV2 the default everywhere (Analyzer, engine, device, tools).
// User decision 2026-12-06: switch once the scene/transport tempo is fed in as the prior. Switching
// changes live tempo readings (not offline renders, which do not depend on them); rerun T1,
// render_baselines.sh and a G2-smoke after flipping.
inline constexpr TempoVersion kDefaultTempoVersion = TempoVersion::V1;

class Listener {
public:
    void prepare(double sample_rate, std::uint8_t source, TempoVersion tempo_version = kDefaultTempoVersion) {
        source_ = source;
        tempo_version_ = tempo_version;
        extractor_.prepare(sample_rate);
        tempo_.prepare(sample_rate, kHopSize);
        tempo_v2_.prepare(sample_rate, kHopSize);
        reset();
    }

    void reset() noexcept {
        left_.fill(0.0f);
        right_.fill(0.0f);
        filled_ = 0;
        pending_ = 0;
        has_expected_ = false;
        extractor_.reset();
        tempo_.reset();
        tempo_v2_.reset();
    }

    // Calls emit(const ListenerOutput&) once per completed hop.
    template <typename Emit>
    void feed(const ingest::AudioBlock& block, Emit&& emit) noexcept {
        if (has_expected_ && block.position != expected_) {
            ++gaps_;
            reset(); // never splice audio across a gap
        }
        has_expected_ = true;
        expected_ = block.position + block.frames;

        for (std::uint32_t i = 0; i < block.frames; ++i) {
            // The newest hop is assembled in the last kHopSize slots of the window.
            left_[kWindowSize - kHopSize + pending_] = block.left[i];
            right_[kWindowSize - kHopSize + pending_] = block.right[i];
            if (++pending_ < kHopSize) continue;

            pending_ = 0;
            filled_ = std::min(filled_ + kHopSize, kWindowSize);
            const std::uint64_t position = block.position + i + 1;
            if (filled_ == kWindowSize) {
                ListenerOutput out;
                out.features.source = source_;
                out.onset = extractor_.compute(left_.data(), right_.data(), position, out.features);
                out.onset_position = extractor_.last_onset_position();
                if (tempo_version_ == TempoVersion::V2) {
                    tempo_v2_.add(out.features.values[kOnsetStrength], position, kWindowSize / 2);
                    out.tempo = tempo_v2_.estimate();
                } else {
                    tempo_.add(out.features.values[kOnsetStrength], position, kWindowSize / 2);
                    out.tempo = tempo_.estimate();
                }
                emit(out);
            }
            // Slide the window one hop to make room for the next.
            std::memmove(left_.data(), left_.data() + kHopSize, (kWindowSize - kHopSize) * sizeof(float));
            std::memmove(right_.data(), right_.data() + kHopSize, (kWindowSize - kHopSize) * sizeof(float));
        }
    }

    std::uint64_t gaps() const noexcept { return gaps_; }
    const TempoEstimate& tempo() const noexcept {
        return tempo_version_ == TempoVersion::V2 ? tempo_v2_.estimate() : tempo_.estimate();
    }
    TempoVersion tempo_version() const noexcept { return tempo_version_; }
    // V2 only (meaningless with V1): the full reading.
    const TempoReading& tempo_reading() const noexcept { return tempo_v2_.reading(); }
    // V2's prior in BPM, e.g. Live's transport tempo whenever it changes; 0 (or anything not a
    // finite positive number) = none. Call it on the thread that calls feed() (the analysis
    // worker): it is a plain store, no allocation, no lock. It takes effect at the next tempo
    // update (~0.17 s) and does not reset the tempo hypotheses: only the reported level follows.
    // Survives reset() and prepare(); with V1 it is stored and ignored.
    void set_tempo_prior_bpm(double bpm) noexcept { tempo_v2_.set_prior_bpm(bpm); }

private:
    std::uint8_t source_ = 0;
    FeatureExtractor extractor_;
    TempoTracker tempo_;
    TempoTrackerV2 tempo_v2_;
    TempoVersion tempo_version_ = TempoVersion::V1;
    std::array<float, kWindowSize> left_{}, right_{};
    std::size_t filled_ = 0;
    std::size_t pending_ = 0;
    bool has_expected_ = false;
    std::uint64_t expected_ = 0;
    std::uint64_t gaps_ = 0;
};

} // namespace xfade::features
