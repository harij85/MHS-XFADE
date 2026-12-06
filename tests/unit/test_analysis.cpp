// Correlation, policy snapshots, the Analyzer, and the adaptive mixer's resilience (gate G6):
// stale / invalid / missing snapshots and a stalled worker never stop audio and always fall back to
// the manual curve; with adaptation off the mixer is bit-identical to Sprint 1.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

#include "xfade/analysis/analyzer.hpp"
#include "xfade/mixer/mixer_core.hpp"

using namespace xfade;
using analysis::CorrelationMeter;
using analysis::PolicySnapshot;
using mixer::AdaptiveState;
using mixer::MixerCore;

namespace {

struct Noise {
    std::uint64_t s;
    float next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<float>(static_cast<double>(s >> 11) / 4503599627370496.0 - 1.0);
    }
};

double db(double p) { return 10.0 * std::log10(p); }

// Runs the mixer on constant-gain-friendly test audio; before_block(frames_done) may submit policy.
template <typename Before>
std::vector<float> run_mixer(MixerCore& m, std::size_t blocks, Before before_block, float a_val = 0.5f, float b_val = 0.25f) {
    std::vector<float> al(128, a_val), bl(128, b_val), ol(128), orr(128), out;
    for (std::size_t n = 0; n < blocks; ++n) {
        before_block(n * 128);
        m.process(al.data(), al.data(), bl.data(), bl.data(), ol.data(), orr.data(), 128);
        out.insert(out.end(), ol.begin(), ol.end());
    }
    return out;
}

PolicySnapshot fresh_policy(std::uint64_t position, float blend) {
    PolicySnapshot p;
    p.position = position;
    p.valid = true;
    p.confidence = 1.0f;
    p.curve_blend = blend;
    return p;
}

} // namespace

TEST(CorrelationMeter, RhoForIdenticalInvertedAndIndependent) {
    const auto rho_of = [](float sign, bool independent) {
        CorrelationMeter m;
        m.prepare(48000.0);
        Noise n1{1}, n2{2};
        std::vector<float> a(256), b(256);
        for (int blk = 0; blk < 400; ++blk) {
            for (std::size_t i = 0; i < a.size(); ++i) {
                a[i] = n1.next();
                b[i] = independent ? n2.next() : sign * a[i];
            }
            m.add(a.data(), a.data(), b.data(), b.data(), a.size());
        }
        EXPECT_TRUE(m.state().valid);
        return m.state().rho;
    };
    EXPECT_NEAR(rho_of(1.0f, false), 1.0, 1e-9);
    EXPECT_NEAR(rho_of(-1.0f, false), -1.0, 1e-9);
    EXPECT_NEAR(rho_of(1.0f, true), 0.0, 0.05);
}

TEST(CorrelationMeter, SilenceIsInvalid) {
    CorrelationMeter m;
    m.prepare(48000.0);
    std::vector<float> a(512, 0.3f), silent(512, 0.0f);
    for (int i = 0; i < 200; ++i) m.add(a.data(), a.data(), silent.data(), silent.data(), 512);
    EXPECT_FALSE(m.state().valid);
    EXPECT_EQ(m.state().rho, 0.0);
}

// Brief §5: Py = gA²PA + gB²PB + 2 gA gB C predicts the mixed power (partially correlated sources).
TEST(CorrelationMeter, PredictsMixedPowerWithinPointOneDb) {
    CorrelationMeter m;
    m.prepare(48000.0);
    Noise n1{3}, n2{4};
    std::vector<float> a(48000 * 3), b(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] = n1.next();
        b[i] = 0.6f * a[i] + 0.8f * n2.next();
    }
    for (std::size_t s = 0; s < a.size(); s += 512) {
        const std::size_t n = std::min<std::size_t>(512, a.size() - s); // the last block is shorter
        m.add(&a[s], &a[s], &b[s], &b[s], n);
    }
    for (auto [ga, gb] : {std::pair{0.7, 0.7}, std::pair{1.0, 0.3}, std::pair{0.2, 0.9}}) {
        double measured = 0.0;
        const std::size_t last_second = a.size() - 48000;
        for (std::size_t i = last_second; i < a.size(); ++i) {
            const double y = ga * a[i] + gb * b[i];
            measured += y * y;
        }
        measured /= 48000.0;
        EXPECT_NEAR(db(CorrelationMeter::predicted_power(m.state(), ga, gb)), db(measured), 0.1);
    }
}

TEST(Policy, BlendFollowsCorrelationAndBoundsAreChecked) {
    analysis::CorrelationState c;
    c.valid = true;
    c.rho = 1.0;
    EXPECT_EQ(analysis::make_policy(c, 0).curve_blend, 0.0f); // identical material: linear law
    c.rho = 0.0;
    EXPECT_EQ(analysis::make_policy(c, 0).curve_blend, 1.0f); // unrelated: equal power
    c.rho = -0.5;
    EXPECT_EQ(analysis::make_policy(c, 0).curve_blend, 1.0f);
    PolicySnapshot bad = fresh_policy(0, 0.5f);
    bad.curve_blend = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(analysis::snapshot_in_bounds(bad));
    bad.curve_blend = 1.5f;
    EXPECT_FALSE(analysis::snapshot_in_bounds(bad));
}

TEST(Analyzer, ProducesListenerFramesAndPolicyAndRealignsAfterADrop) {
    auto port = std::make_unique<ingest::IngestPort>();
    auto policy = std::make_unique<analysis::PolicyQueue>();
    analysis::Analyzer analyzer;
    std::size_t frames_a = 0, frames_b = 0;
    analyzer.prepare(48000.0, *port, *policy, [&](const features::ListenerOutput& o) {
        (o.features.source == 0 ? frames_a : frames_b)++;
    });
    Noise n{9};
    std::vector<float> x(128);
    PolicySnapshot latest;
    std::size_t received = 0;
    for (int blk = 0; blk < 400; ++blk) {
        for (auto& v : x) v = n.next() * 0.3f;
        port->push(ingest::Source::A, x.data(), x.data(), 128, 0.0, false);
        port->push(ingest::Source::B, x.data(), x.data(), 128, 0.0, false);
        if (blk == 200) {
            // Simulate a queue drop on B: the block is consumed before the analyzer sees it, so B's
            // positions jump ahead exactly as after a real overflow.
            ingest::AudioBlock lost;
            ASSERT_TRUE(port->pop(ingest::Source::B, lost));
        }
        analyzer.step();
        while (policy->try_pop(latest)) ++received; // the audio thread drains every block
    }
    EXPECT_GT(frames_a, 0u);
    EXPECT_GT(frames_b, 0u);
    EXPECT_GT(received, 0u);
    EXPECT_TRUE(latest.valid);
    EXPECT_NEAR(latest.rho, 1.0f, 1e-4f); // A and B were the same noise
    EXPECT_EQ(analyzer.misaligned_blocks(), 1u); // the unmatched A block was discarded once
    EXPECT_EQ(analyzer.listener(ingest::Source::B).gaps(), 1u);
}

TEST(AdaptiveMixer, DisabledIsBitIdenticalToTheManualMixer) {
    MixerCore plain, adaptive_off, adaptive_no_data;
    for (auto* m : {&plain, &adaptive_off, &adaptive_no_data}) {
        m->prepare(48000.0);
        m->set_fader_position(0.5f);
    }
    adaptive_off.set_adaptive(false);
    adaptive_no_data.set_adaptive(true); // enabled but nothing arrives: must stay on the manual curve
    const auto a = run_mixer(plain, 400, [](std::size_t) {});
    const auto b = run_mixer(adaptive_off, 400, [](std::size_t) {});
    const auto c = run_mixer(adaptive_no_data, 400, [](std::size_t) {});
    EXPECT_EQ(a, b);
    EXPECT_EQ(a, c);
    EXPECT_EQ(adaptive_no_data.adaptive_state(), AdaptiveState::Fallback);
}

TEST(AdaptiveMixer, FreshPolicyBlendsTheLawAndStalePolicyFallsBack) {
    MixerCore m;
    m.prepare(48000.0);
    m.set_fader_position(0.5f);
    m.set_adaptive(true);
    // Fresh, confident snapshots asking for the linear law (rho = 1).
    run_mixer(m, 200, [&](std::size_t done) { m.submit_policy(fresh_policy(done, 0.0f)); });
    EXPECT_EQ(m.adaptive_state(), AdaptiveState::Adaptive);
    EXPECT_NEAR(m.gain_a(), 0.5f, 1e-3f); // linear centre
    EXPECT_NEAR(m.gain_b(), 0.5f, 1e-3f);

    // The worker stalls: no new snapshots. After 250 ms the mixer falls back to equal power.
    run_mixer(m, 400, [](std::size_t) {});
    EXPECT_EQ(m.adaptive_state(), AdaptiveState::Fallback);
    EXPECT_EQ(m.adaptive_weight(), 0.0f);
    EXPECT_NEAR(m.gain_a(), std::sqrt(0.5f), 1e-6f);
}

TEST(AdaptiveMixer, InvalidLowConfidenceAndFastCutAreNeverAdapted) {
    MixerCore m;
    m.prepare(48000.0);
    m.set_fader_position(0.5f);
    m.set_adaptive(true);
    PolicySnapshot nan = fresh_policy(0, 0.0f);
    nan.confidence = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(m.submit_policy(nan));
    run_mixer(m, 100, [&](std::size_t done) {
        auto p = fresh_policy(done, 0.0f);
        p.confidence = 0.2f; // below the threshold
        m.submit_policy(p);
    });
    EXPECT_EQ(m.adaptive_state(), AdaptiveState::Fallback);
    m.set_curve(dsp::FaderCurve::FastCut);
    run_mixer(m, 100, [&](std::size_t done) { m.submit_policy(fresh_policy(done, 0.0f)); });
    EXPECT_EQ(m.adaptive_state(), AdaptiveState::Fallback);
    EXPECT_EQ(m.gain_a(), 1.0f); // fast cut centre, untouched
}

TEST(AdaptiveMixer, EndpointsStayExactWhileAdapting) {
    for (float position : {0.0f, 1.0f}) {
        MixerCore m;
        m.prepare(48000.0);
        m.set_adaptive(true);
        m.set_fader_position(position);
        run_mixer(m, 200, [&](std::size_t done) { m.submit_policy(fresh_policy(done, 0.3f)); });
        EXPECT_EQ(m.adaptive_state(), AdaptiveState::Adaptive);
        EXPECT_EQ(m.gain_a(), position == 0.0f ? 1.0f : 0.0f);
        EXPECT_EQ(m.gain_b(), position == 0.0f ? 0.0f : 1.0f);
    }
}

// A live worker that stalls mid-run: audio keeps flowing and the mixer falls back.
TEST(AdaptiveMixer, StalledWorkerFallsBackWithoutStoppingAudio) {
    auto port = std::make_unique<ingest::IngestPort>();
    auto policy = std::make_unique<analysis::PolicyQueue>();
    analysis::Analyzer analyzer;
    analyzer.prepare(48000.0, *port, *policy);
    analysis::AnalysisWorker worker(analyzer, 1);
    worker.start();

    MixerCore m;
    m.prepare(48000.0);
    m.set_adaptive(true);
    m.set_fader_position(0.5f);
    Noise n{5};
    std::vector<float> a(128), b(128), ol(128), orr(128);
    const auto run_for = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            for (std::size_t k = 0; k < 128; ++k) {
                a[k] = 0.3f * n.next();
                b[k] = 0.3f * n.next();
            }
            port->push(ingest::Source::A, a.data(), a.data(), 128, 0.0, false);
            port->push(ingest::Source::B, b.data(), b.data(), 128, 0.0, false);
            PolicySnapshot s;
            while (policy->try_pop(s)) m.submit_policy(s);
            m.process(a.data(), a.data(), b.data(), b.data(), ol.data(), orr.data(), 128);
            for (float v : ol) ASSERT_TRUE(std::isfinite(v));
            std::this_thread::sleep_for(std::chrono::microseconds(500)); // let the worker keep up
        }
    };
    run_for(600);
    EXPECT_EQ(m.adaptive_state(), AdaptiveState::Adaptive);
    worker.set_stalled(true);
    run_for(400); // > 250 ms of audio with no analysis
    EXPECT_EQ(m.adaptive_state(), AdaptiveState::Fallback);
    worker.stop();
}

// Tempo hint: Live's tempo belongs to the scene just launched, so each deck latches it as its own track
// starts and keeps it when the other deck's scene changes the tempo later. Switching the hint off drops
// it at once; an explicit per-deck value wins over the host tempo.
TEST(Analyzer, TempoHintIsLatchedPerDeckAsItsTrackStarts) {
    auto port = std::make_unique<ingest::IngestPort>();
    auto policy = std::make_unique<analysis::PolicyQueue>();
    analysis::Analyzer analyzer;
    analyzer.prepare(48000.0, *port, *policy, {}, features::TempoVersion::V2);
    Noise n{5};
    std::vector<float> a(128), b(128), silence(128, 0.0f);
    PolicySnapshot drained;
    const auto run_to = [&](std::size_t from_block, std::size_t to_block, bool b_playing) {
        for (std::size_t blk = from_block; blk < to_block; ++blk) {
            for (auto& v : a) v = n.next() * 0.3f;
            for (auto& v : b) v = n.next() * 0.3f;
            port->push(ingest::Source::A, a.data(), a.data(), 128, 0.0, false);
            const float* bs = b_playing ? b.data() : silence.data();
            port->push(ingest::Source::B, bs, bs, 128, 0.0, false);
            analyzer.step();
            while (policy->try_pop(drained)) {}
        }
    };
    constexpr std::size_t kSecond = 375; // blocks of 128 at 48 kHz
    analyzer.set_host_tempo(125.0);      // scene for A launched
    run_to(0, 3 * kSecond, false);
    EXPECT_EQ(analyzer.tempo_prior(0), 125.0);
    EXPECT_EQ(analyzer.tempo_prior(1), 0.0) << "B hasn't started: no hint yet";
    analyzer.set_host_tempo(170.0);      // scene for B launched: Live's tempo changes, B starts
    run_to(3 * kSecond, 6 * kSecond, true);
    EXPECT_EQ(analyzer.tempo_prior(0), 125.0) << "A keeps the tempo of its own scene";
    EXPECT_EQ(analyzer.tempo_prior(1), 170.0);
    analyzer.set_tempo_prior(0, 140.0);  // explicit (renders, tools) wins
    analyzer.set_host_tempo(0.0);        // hint switched off
    run_to(6 * kSecond, 7 * kSecond, true);
    EXPECT_EQ(analyzer.tempo_prior(0), 140.0);
    EXPECT_EQ(analyzer.tempo_prior(1), 0.0);
}
