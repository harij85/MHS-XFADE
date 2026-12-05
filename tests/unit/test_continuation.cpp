// Sprint 6N: endless continuation of a finished track (gates N1, N2 on synthetic material).

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "xfade/engine/xfade_engine.hpp"
#include "xfade/generate/continuation.hpp"
#include "xfade/generate/continuation_model.hpp"
#include "xfade/generate/echo_state.hpp"
#include "xfade/generate/transition_mlp.hpp"

using namespace xfade::generate;

namespace {

constexpr double kFs = 48000.0;
constexpr std::uint64_t kBeat = 24000; // 120 BPM

// A small "track": a kick on every beat, a hat on the off-beat, and a bass note that changes each beat
// of a 4-beat bar, so slices differ and their order matters.
float track_sample(std::uint64_t n, int channel) {
    const std::uint64_t in_beat = n % kBeat, beat = n / kBeat;
    const double t = static_cast<double>(in_beat) / kFs;
    const double kick = 0.6 * std::exp(-t * 18.0) * std::sin(2.0 * M_PI * 55.0 * t);
    const double notes[4] = {110.0, 130.8, 146.8, 98.0};
    const double bass = 0.2 * std::sin(2.0 * M_PI * notes[beat % 4] * static_cast<double>(n) / kFs);
    std::uint64_t h = (n + 7919u * static_cast<std::uint64_t>(channel)) * 2654435761u;
    h ^= h >> 13;
    const double noise = static_cast<double>(h % 2001) / 1000.0 - 1.0;
    const double off = static_cast<double>((n + kBeat / 2) % kBeat) / kFs;
    const double hat = 0.15 * std::exp(-off * 60.0) * noise;
    return static_cast<float>(kick + bass + hat);
}

double rms_db(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double e = 0.0;
    for (std::size_t i = from; i < to; ++i) e += static_cast<double>(x[i]) * x[i];
    return 10.0 * std::log10(e / static_cast<double>(std::max<std::size_t>(to - from, 1)) + 1e-20);
}

// One deck's continuation with its model, driven block by block like the engine does.
struct Rig {
    ContinuationLink link;
    ContinuationModel model{7};
    Continuation cont;
    std::uint64_t now = 0;
    std::vector<float> out;        // what the deck would play (input or generated), left channel
    bool step_worker = true;
    Rig() {
        model.attach(link);
        cont.prepare(kFs, 0, link);
    }
    // Runs `frames` of input (track until `track_end`, then silence); returns true while substituting.
    bool run(std::size_t frames, std::uint64_t track_end, bool far_end = false, bool enabled = true,
             bool input_back = false) {
        bool substituted = false;
        std::vector<float> l(128), r(128), gl(128), gr(128);
        for (std::size_t done = 0; done < frames; done += 128) {
            for (std::size_t i = 0; i < 128; ++i) {
                const std::uint64_t n = now + i;
                const bool playing = n < track_end || input_back;
                l[i] = playing ? track_sample(n, 0) : 0.0f;
                r[i] = playing ? track_sample(n, 1) : 0.0f;
            }
            ChoiceReply reply;
            while (link.replies.try_pop(reply)) cont.offer(reply);
            const BeatGrid grid{now < track_end, static_cast<double>(kBeat), (now / kBeat) * kBeat};
            const bool sub = cont.process(l.data(), r.data(), gl.data(), gr.data(), 128, now, far_end, grid, enabled);
            substituted = substituted || sub;
            out.insert(out.end(), sub ? gl.begin() : l.begin(), sub ? gl.end() : l.end());
            if (step_worker) model.step();
            now += 128;
        }
        return substituted;
    }
};

} // namespace

// --- The network --------------------------------------------------------------------------------

TEST(EchoState, DeterministicBoundedAndIgnoresNonFinite) {
    EchoStateNetwork a, b;
    a.prepare(3);
    b.prepare(3);
    std::uint64_t s = 1;
    for (int i = 0; i < 20000; ++i) {
        SliceVector x{};
        for (auto& v : x) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            v = 50.0f * (static_cast<float>(s >> 40) / 16777216.0f - 0.5f); // large, noisy input
        }
        a.learn(x);
        b.learn(x);
    }
    const auto pa = a.predict(), pb = b.predict();
    for (std::size_t d = 0; d < kSliceDims; ++d) {
        EXPECT_EQ(pa[d], pb[d]);
        EXPECT_TRUE(std::isfinite(pa[d]));
    }
    SliceVector bad{};
    bad[0] = NAN;
    a.learn(bad);
    for (float v : a.predict()) EXPECT_TRUE(std::isfinite(v));
}

// On a repeating 4-step pattern the network learns what comes next far better than "same again".
TEST(EchoState, LearnsABarPatternBetterThanPersistence) {
    EchoStateNetwork esn;
    esn.prepare(11);
    PersistencePredictor persist;
    LinearPredictor linear;
    const SliceVector bar[4] = {{-1.0f, -2.0f, -2.5f, -1.0f, 0.9f, 0.1f}, {-2.0f, -1.2f, -1.5f, -1.4f, 0.2f, 0.4f},
                                {-1.5f, -2.2f, -1.0f, -1.2f, 0.5f, 0.6f}, {-2.5f, -1.8f, -2.0f, -1.8f, 0.1f, 0.2f}};
    double e_esn = 0.0, e_persist = 0.0;
    for (int i = 0; i < 4000; ++i) {
        const SliceVector& x = bar[i % 4];
        if (i >= 3000) {
            e_esn += squared_error(esn.predict(), x);
            e_persist += squared_error(persist.predict(), x);
        }
        esn.learn(x);
        persist.learn(x);
        linear.learn(x);
    }
    EXPECT_LT(e_esn, 0.1 * e_persist) << "esn " << e_esn << " persistence " << e_persist;
}

// --- The continuation ---------------------------------------------------------------------------

// The track plays, ends; the deck continues on its own, endlessly and at a steady level, and within
// one ring length the original recording has been entirely replaced by generated audio.
TEST(Continuation, StartsAfterTheTrackEndsAndRunsEndlessly) {
    auto rig = std::make_unique<Rig>();
    rig->cont.set_memory(Continuation::Memory::Recycle); // the rewrite check below is Recycle's
    const std::uint64_t end = 20 * 48000;
    EXPECT_FALSE(rig->run(end, end));
    rig->run(static_cast<std::size_t>(kFs), end); // 1 s after the end: silence, then generation
    ASSERT_EQ(rig->cont.state(), Continuation::State::Generating);
    rig->run(static_cast<std::size_t>(70 * kFs), end); // 70 s of continuation

    const auto& out = rig->out;
    const std::size_t sec = 48000;
    const double source = rms_db(out, 10 * sec, 19 * sec);
    const double early = rms_db(out, 23 * sec, 33 * sec), late = rms_db(out, 80 * sec, 90 * sec);
    EXPECT_NEAR(early, source, 3.0);
    EXPECT_NEAR(late, source, 3.0) << "no fade-away or build-up over a minute";
    for (float v : out) ASSERT_TRUE(std::isfinite(v));
    EXPECT_GE(rig->cont.frames_rewritten(), rig->cont.ring_capacity()) << "original fully overwritten";
    EXPECT_GT(rig->cont.slices_generated(), 100u);
    EXPECT_LT(rig->cont.fallbacks() * 5, rig->cont.slices_generated()) << "the model makes the choices";
    EXPECT_GT(rig->model.replies_sent(), 100u);
}

// Generation only replays and rearranges what was heard: the generated audio stays on the track's beat
// (energy peaks once per beat, as the kicks did).
TEST(Continuation, KeepsTheTracksBeat) {
    auto rig = std::make_unique<Rig>();
    const std::uint64_t end = 20 * 48000;
    rig->run(static_cast<std::size_t>(40 * kFs), end);
    // Fold 10 s of continuation onto one beat: the kick position should dominate.
    std::vector<double> fold(kBeat / 480, 0.0);
    for (std::size_t n = 28 * 48000; n < 38 * 48000; ++n) fold[(n % kBeat) / 480] += std::abs(rig->out[n]);
    const auto peak = std::max_element(fold.begin(), fold.end()) - fold.begin();
    EXPECT_LT(peak, 4) << "energy peaks at the start of each beat (the kick)";
}

// Fully on the next track: generation stops and the memory is wiped; the deck listens again.
TEST(Continuation, FarEndStopsAndClearsTheMemory) {
    auto rig = std::make_unique<Rig>();
    const std::uint64_t end = 20 * 48000;
    rig->run(static_cast<std::size_t>(30 * kFs), end);
    ASSERT_EQ(rig->cont.state(), Continuation::State::Generating);
    EXPECT_FALSE(rig->run(128, end, true));
    EXPECT_EQ(rig->cont.state(), Continuation::State::Clearing);
    rig->run(static_cast<std::size_t>(2 * kFs), end, true);
    EXPECT_EQ(rig->cont.state(), Continuation::State::Listening);
    EXPECT_TRUE(rig->cont.ring_is_clear());
    // Pulling the fader back now does not restart it: that track is over.
    EXPECT_FALSE(rig->run(static_cast<std::size_t>(5 * kFs), end, false));
}

// Real audio returning on the deck takes over (short crossfade), then the memory is cleared.
TEST(Continuation, RealAudioReturningTakesOver) {
    auto rig = std::make_unique<Rig>();
    const std::uint64_t end = 20 * 48000;
    rig->run(static_cast<std::size_t>(30 * kFs), end);
    ASSERT_EQ(rig->cont.state(), Continuation::State::Generating);
    rig->run(static_cast<std::size_t>(0.5 * kFs), end, false, true, true);
    EXPECT_NE(rig->cont.state(), Continuation::State::Generating);
    EXPECT_FALSE(rig->run(static_cast<std::size_t>(2 * kFs), end, false, true, true));
}

// The granular baseline: also endless, steady and fully rewritten, with no model at all.
TEST(Continuation, GranularBaselineRunsEndlessly) {
    auto rig = std::make_unique<Rig>();
    rig->cont.set_mode(Continuation::Mode::Granular);
    rig->cont.set_memory(Continuation::Memory::Recycle);
    const std::uint64_t end = 20 * 48000;
    rig->run(static_cast<std::size_t>(80 * kFs), end);
    ASSERT_EQ(rig->cont.state(), Continuation::State::Generating);
    const double source = rms_db(rig->out, 10 * 48000, 19 * 48000);
    EXPECT_NEAR(rms_db(rig->out, 25 * 48000, 35 * 48000), source, 4.0);
    EXPECT_NEAR(rms_db(rig->out, 70 * 48000, 80 * 48000), source, 4.0);
    EXPECT_GE(rig->cont.frames_rewritten(), rig->cont.ring_capacity());
    for (float v : rig->out) ASSERT_TRUE(std::isfinite(v));
}

// Keep (default): the real audio is the fixed source while generating (nothing written back), the
// continuation does not settle into a short loop, and the memory is still wiped when it stops.
TEST(Continuation, KeepModeDoesNotLoopAndStillClears) {
    auto rig = std::make_unique<Rig>();
    ASSERT_EQ(rig->cont.memory(), Continuation::Memory::Keep);
    const std::uint64_t end = 20 * 48000;
    rig->run(static_cast<std::size_t>(70 * kFs), end);
    ASSERT_EQ(rig->cont.state(), Continuation::State::Generating);
    EXPECT_EQ(rig->cont.frames_rewritten(), 0u);
    EXPECT_NEAR(rms_db(rig->out, 50 * 48000, 70 * 48000), rms_db(rig->out, 10 * 48000, 19 * 48000), 3.0);
    // A literal loop replays identical samples: compare consecutive 2-bar windows.
    const auto similarity = [&](std::size_t a, std::size_t b, std::size_t n) {
        double sum = 0, ea = 0, eb = 0;
        for (std::size_t i = 0; i < n; ++i) {
            sum += double(rig->out[a + i]) * rig->out[b + i];
            ea += double(rig->out[a + i]) * rig->out[a + i];
            eb += double(rig->out[b + i]) * rig->out[b + i];
        }
        return sum / std::sqrt(ea * eb + 1e-20);
    };
    const std::size_t two_bars = 8 * kBeat;
    int identical = 0;
    for (std::size_t k = 0; k < 6; ++k)
        identical += similarity(30 * 48000 + k * two_bars, 30 * 48000 + (k + 1) * two_bars, two_bars) > 0.999;
    EXPECT_LT(identical, 2) << "consecutive 2-bar windows should not be identical copies";
    rig->run(static_cast<std::size_t>(2 * kFs), end, true);
    EXPECT_TRUE(rig->cont.ring_is_clear());
}

TEST(Continuation, DisabledNeverSubstitutes) {
    auto rig = std::make_unique<Rig>();
    const std::uint64_t end = 20 * 48000;
    EXPECT_FALSE(rig->run(static_cast<std::size_t>(40 * kFs), end, false, false));
    EXPECT_EQ(rig->cont.state(), Continuation::State::Listening);
}

// With no worker at all (stalled or absent), the audio still continues: deterministic fallback.
TEST(Continuation, KeepsPlayingWhenTheWorkerNeverAnswers) {
    auto rig = std::make_unique<Rig>();
    rig->step_worker = false;
    const std::uint64_t end = 20 * 48000;
    rig->run(static_cast<std::size_t>(40 * kFs), end);
    ASSERT_EQ(rig->cont.state(), Continuation::State::Generating);
    EXPECT_GT(rms_db(rig->out, 30 * 48000, 40 * 48000), rms_db(rig->out, 10 * 48000, 19 * 48000) - 6.0);
    EXPECT_EQ(rig->cont.fallbacks(), rig->cont.slices_generated() + 1);
}

// --- In the engine ------------------------------------------------------------------------------

namespace {

// A ends at 20 s, B plays throughout; fader script: 0.3 until 45 s, back to 0 until 55 s, then 1.
std::vector<float> engine_run(bool continuation, std::vector<xfade::generate::Continuation::State>* states = nullptr) {
    auto e = std::make_unique<xfade::engine::XfadeEngine>();
    e->set_strategy(xfade::transition::Strategy::None);
    e->prepare(kFs, xfade::engine::AnalysisMode::Offline, 3);
    e->set_continuation(continuation);
    std::vector<float> a(128), ar(128), b(128), l(128), r(128), out;
    const std::uint64_t end = 20 * 48000;
    for (std::uint64_t now = 0; now < 62 * 48000; now += 128) {
        for (std::size_t i = 0; i < 128; ++i) {
            const std::uint64_t n = now + i;
            a[i] = n < end ? track_sample(n, 0) : 0.0f;
            ar[i] = n < end ? track_sample(n, 1) : 0.0f;
            b[i] = 0.2f * static_cast<float>(std::sin(2.0 * M_PI * 440.0 * static_cast<double>(n) / kFs));
        }
        const double t = static_cast<double>(now) / kFs;
        e->set_fader_position(t < 45.0 ? 0.3f : t < 55.0 ? 0.0f : 1.0f);
        e->process(a.data(), ar.data(), b.data(), b.data(), l.data(), r.data(), 128);
        out.insert(out.end(), l.begin(), l.end());
        if (states) states->push_back(e->diagnostics().continuation[0]);
    }
    return out;
}

} // namespace

TEST(ContinuationEngine, FinishedDeckFollowsTheFaderUntilFullyOnTheNextTrack) {
    std::vector<xfade::generate::Continuation::State> states;
    const auto with = engine_run(true, &states);
    const auto without = engine_run(false);
    const std::size_t sec = 48000;
    // Before A ends: identical (bit for bit).
    for (std::size_t i = 0; i < 20 * sec; ++i) ASSERT_EQ(with[i], without[i]) << i;
    // After A ends, at fader 0.3: the continuation is heard on top of B.
    EXPECT_GT(rms_db(with, 30 * sec, 44 * sec), rms_db(without, 30 * sec, 44 * sec) + 6.0);
    // Pulling back to A (fader 0, B fully down): the continuation alone, at the track's own level;
    // without it, silence.
    EXPECT_GT(rms_db(with, 47 * sec, 54 * sec), rms_db(without, 47 * sec, 54 * sec) + 40.0);
    EXPECT_NEAR(rms_db(with, 47 * sec, 54 * sec), rms_db(without, 10 * sec, 19 * sec), 4.0);
    // Fully on B: generation has stopped and the memory is cleared.
    EXPECT_EQ(states.back(), xfade::generate::Continuation::State::Listening);
    const float ceiling = std::pow(10.0f, -1.0f / 20.0f) * (1.0f + 1e-6f);
    for (float v : with) {
        ASSERT_TRUE(std::isfinite(v));
        ASSERT_LE(std::abs(v), ceiling);
    }
}

// The ported MLP learns the bar pattern from a bounded window of slices (gate N2 for the MLP path).
TEST(TransitionMlp, LearnsABarPatternFromRecentSlices) {
    TransitionMlp mlp;
    mlp.prepare(5);
    const SliceVector bar[4] = {{-1.0f, -2.0f, -2.5f, -1.0f, 0.9f, 0.1f}, {-2.0f, -1.2f, -1.5f, -1.4f, 0.2f, 0.4f},
                                {-1.5f, -2.2f, -1.0f, -1.2f, 0.5f, 0.6f}, {-2.5f, -1.8f, -2.0f, -1.8f, 0.1f, 0.2f}};
    std::array<TransitionMlp::Example, TransitionMlp::kMaxExamples> ex{};
    for (std::size_t i = 0; i < 64; ++i) ex[i] = {bar[(i + 1) % 4], bar[i % 4], bar[(i + 2) % 4]};
    double persistence = 0.0;
    for (std::size_t i = 0; i < 64; i += 5) persistence += squared_error(ex[i].current, ex[i].target);
    persistence /= 13.0;
    float loss = 0.0f;
    for (int round = 0; round < 4; ++round) loss = mlp.train(ex, 64);
    EXPECT_TRUE(mlp.trained());
    EXPECT_LT(loss, 0.1 * persistence);
}
