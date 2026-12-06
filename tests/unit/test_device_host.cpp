// DeviceHost: the Max for Live device's logic, tested without Max (Sprint 5).

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <vector>

#include "device_host.hpp"

using xfade::host::DeviceHost;
using xfade::transition::Strategy;

namespace {

constexpr double kFs = 48000.0;

// Two different test signals, A pulsing like a beat, B a steady higher tone.
struct Signals {
    std::vector<double> a, b;
    explicit Signals(std::size_t n) : a(n), b(n) {
        for (std::size_t i = 0; i < n; ++i) {
            a[i] = 0.5 * std::sin(0.02 * static_cast<double>(i)) * ((i % 24000) < 6000 ? 1.0 : 0.3);
            b[i] = 0.4 * std::sin(0.09 * static_cast<double>(i));
        }
    }
};

// Runs `frames` through the host from `offset`, appending the left output.
void run(DeviceHost& host, const Signals& s, std::size_t& offset, std::size_t frames, std::vector<double>& out_left) {
    std::vector<double> l(frames), r(frames);
    const double* ins[4] = {&s.a[offset], &s.a[offset], &s.b[offset], &s.b[offset]};
    double* outs[2] = {l.data(), r.data()};
    host.process(ins, outs, frames);
    out_left.insert(out_left.end(), l.begin(), l.end());
    offset += frames;
}

std::filesystem::path write_model() {
    std::vector<xfade::latent::FeatureVector> rows;
    std::uint64_t s = 9;
    for (int i = 0; i < 300; ++i) {
        xfade::latent::FeatureVector r{};
        for (auto& v : r) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            v = static_cast<float>(static_cast<double>(s >> 11) / 9007199254740992.0);
        }
        rows.push_back(r);
    }
    const auto dir = std::filesystem::temp_directory_path() / "xfade_device_host_test";
    std::filesystem::create_directories(dir);
    xfade::latent::PcaModel::fit(rows, 4).save(dir / "model.txt", "device host test");
    return dir;
}

} // namespace

TEST(DeviceHost, UiIndicesMapToEngineSettings) {
    EXPECT_EQ(xfade::host::strategy_for_index(0), Strategy::Auto);
    EXPECT_EQ(xfade::host::strategy_for_index(1), Strategy::T01);
    EXPECT_EQ(xfade::host::strategy_for_index(2), Strategy::T02);
    EXPECT_EQ(xfade::host::strategy_for_index(3), Strategy::T03);
    EXPECT_EQ(xfade::host::strategy_for_index(4), Strategy::None);
    EXPECT_EQ(xfade::host::strategy_for_index(5), Strategy::T04); // Euclid, appended to the menu
    EXPECT_EQ(xfade::host::strategy_for_index(-7), Strategy::Auto); // out of range: safe default
    EXPECT_EQ(xfade::host::curve_for_index(0), xfade::dsp::FaderCurve::Linear);
    EXPECT_EQ(xfade::host::curve_for_index(1), xfade::dsp::FaderCurve::EqualPower);
    EXPECT_EQ(xfade::host::curve_for_index(2), xfade::dsp::FaderCurve::Dipped);
    EXPECT_EQ(xfade::host::curve_for_index(3), xfade::dsp::FaderCurve::FastCut);
    EXPECT_EQ(xfade::host::curve_for_index(99), xfade::dsp::FaderCurve::EqualPower);
}

TEST(DeviceHost, SilentUntilPrepared) {
    auto host = std::make_unique<DeviceHost>();
    Signals s(256);
    std::size_t off = 0;
    std::vector<double> out;
    run(*host, s, off, 128, out);
    for (double v : out) EXPECT_EQ(v, 0.0);
}

// The host adds nothing of its own: same controls, same audio as driving the engine directly —
// including Max vectors larger than the host's chunk size.
TEST(DeviceHost, OutputIsBitIdenticalToTheEngineItWraps) {
    const std::size_t block = 10000; // > kMaxVector
    Signals s(block * 40);
    auto host = std::make_unique<DeviceHost>();
    host->prepare(kFs, false);
    host->set_mode(3);
    host->set_curve(2);

    auto direct = std::make_unique<xfade::engine::XfadeEngine>();
    direct->set_tempo_version(xfade::features::TempoVersion::V2); // the device's default tracker
    direct->prepare(kFs, xfade::engine::AnalysisMode::Offline, 1);
    direct->set_curve(xfade::dsp::FaderCurve::Dipped);
    direct->set_strategy(Strategy::T03);
    direct->set_adaptive(false);
    direct->set_latent_enabled(false);
    direct->set_latent_depth(0.5f);

    std::size_t off = 0;
    std::vector<double> host_out;
    std::vector<float> fa(block), fb(block), l(block), r(block);
    for (int n = 0; n < 40; ++n) {
        const float u = std::clamp(static_cast<float>(n - 5) / 25.0f, 0.0f, 1.0f);
        host->set_position(u);
        direct->set_fader_position(u);
        for (std::size_t i = 0; i < block; ++i) {
            fa[i] = static_cast<float>(s.a[off + i]);
            fb[i] = static_cast<float>(s.b[off + i]);
        }
        const std::size_t before = host_out.size();
        run(*host, s, off, block, host_out);
        direct->process(fa.data(), fa.data(), fb.data(), fb.data(), l.data(), r.data(), block);
        for (std::size_t i = 0; i < block; ++i) ASSERT_EQ(host_out[before + i], static_cast<double>(l[i])) << n << ":" << i;
    }
}

// Rhythmic bridge Phase 4: the grain controls reach the engine as the same setter calls a direct engine
// gets (output bit-identical, including a live change), and are sanitised on the way in. (A new engine
// gets them too: apply_controls forces every control on a swap.)
TEST(DeviceHost, GrainControlsReachTheEngine) {
    const std::size_t block = 4800;
    Signals s(block * 30);
    auto host = std::make_unique<DeviceHost>();
    host->prepare(kFs, false);
    host->set_mode(3);
    host->set_grain_adr(20.0f, 150.0f, 0.4f, 0.3f);
    host->set_grain_neural(std::numeric_limits<float>::quiet_NaN()); // -> 0
    host->set_grain_neural(0.7f);
    auto direct = std::make_unique<xfade::engine::XfadeEngine>();
    direct->prepare(kFs, xfade::engine::AnalysisMode::Offline, 1);
    direct->set_strategy(Strategy::T03);
    direct->set_grain_adr(20.0f, 150.0f, 0.4f, 0.3f);
    direct->set_grain_neural(0.7f);
    std::size_t off = 0;
    std::vector<double> host_out;
    std::vector<float> fa(block), fb(block), l(block), r(block);
    for (int n = 0; n < 30; ++n) {
        const float u = std::clamp(static_cast<float>(n - 5) / 15.0f, 0.0f, 1.0f);
        host->set_position(u);
        direct->set_fader_position(u);
        if (n == 12) { // a live change: both get it before the next block
            host->set_grain_adr(5.0f, 0.0f, 0.1f);
            direct->set_grain_adr(5.0f, 0.0f, 0.1f);
        }
        for (std::size_t i = 0; i < block; ++i) {
            fa[i] = static_cast<float>(s.a[off + i]);
            fb[i] = static_cast<float>(s.b[off + i]);
        }
        const std::size_t before = host_out.size();
        run(*host, s, off, block, host_out);
        direct->process(fa.data(), fa.data(), fb.data(), fb.data(), l.data(), r.data(), block);
        for (std::size_t i = 0; i < block; ++i) ASSERT_EQ(host_out[before + i], static_cast<double>(l[i])) << n << ":" << i;
    }
}

// Loading a latent model mid-performance swaps engines with a short crossfade: no click, the old
// engine is handed back and freed on the main thread, and unloading works the same way.
TEST(DeviceHost, ModelLoadSwapsEnginesWithoutAClick) {
    const auto dir = write_model();
    Signals s(48000 * 12);
    auto host = std::make_unique<DeviceHost>();
    host->prepare(kFs, false);
    host->set_mode(4); // Off: a steady signal path, so any click would come from the swap itself
    std::size_t off = 0;
    std::vector<double> out;
    for (int n = 0; n < 1500; ++n) run(*host, s, off, 128, out); // 4 s
    const auto max_step = [](const std::vector<double>& x, std::size_t from, std::size_t to) {
        double m = 0.0;
        for (std::size_t i = from + 1; i < to; ++i) m = std::max(m, std::abs(x[i] - x[i - 1]));
        return m;
    };
    const double steady = max_step(out, 48000, out.size());

    std::string error;
    ASSERT_TRUE(host->load_latent(dir, error)) << error;
    const std::size_t swap_at = out.size();
    for (int n = 0; n < 200; ++n) run(*host, s, off, 128, out);
    host->collect_garbage();
    EXPECT_LE(max_step(out, swap_at, out.size()), steady * 1.5 + 1e-3);

    xfade::host::Status st;
    for (int n = 0; n < 50; ++n) run(*host, s, off, 128, out);
    ASSERT_TRUE(host->poll_status(st));
    EXPECT_TRUE(st.latent_loaded);
    EXPECT_EQ(st.swaps, 1u);

    host->unload_latent();
    for (int n = 0; n < 100; ++n) run(*host, s, off, 128, out);
    ASSERT_TRUE(host->poll_status(st));
    EXPECT_FALSE(st.latent_loaded);
    EXPECT_EQ(st.swaps, 2u);
    EXPECT_FALSE(host->swap_pending());

    EXPECT_FALSE(host->load_latent(dir / "missing", error));
    EXPECT_FALSE(error.empty());
}

// Status reaches the main thread ~30 times a second and reports what the engine is doing.
TEST(DeviceHost, StatusReportsModeStateAndKill) {
    Signals s(48000 * 20);
    auto host = std::make_unique<DeviceHost>();
    host->prepare(kFs, false);
    host->set_mode(3);
    std::size_t off = 0;
    std::vector<double> out;
    xfade::host::Status st;
    int updates = 0;
    for (int n = 0; n < 375; ++n) { // 1 s at rest
        run(*host, s, off, 128, out);
        updates += host->poll_status(st) ? 1 : 0;
    }
    EXPECT_GE(updates, 25);
    EXPECT_LE(updates, 35);
    EXPECT_EQ(st.state, xfade::transition::State::Idle);

    for (int n = 0; n < 2000; ++n) { // into the transition
        host->set_position(std::min(0.4f, static_cast<float>(n) / 2000.0f));
        run(*host, s, off, 128, out);
    }
    ASSERT_TRUE(host->poll_status(st));
    EXPECT_EQ(st.strategy, Strategy::T03);
    EXPECT_EQ(st.generator, xfade::transition::Generator::Dub);
    EXPECT_GT(st.bridge_gain, 0.0f);

    host->kill_bridge();
    for (int n = 0; n < 40; ++n) run(*host, s, off, 128, out);
    ASSERT_TRUE(host->poll_status(st));
    EXPECT_TRUE(st.bridge_killed);
    EXPECT_EQ(st.bridge_gain, 0.0f);
    for (double v : out) ASSERT_TRUE(std::isfinite(v));
}

TEST(DeviceHost, ControlsAreClampedAndSanitised) {
    Signals s(48000);
    auto host = std::make_unique<DeviceHost>();
    host->prepare(kFs, false);
    host->set_position(NAN);
    host->set_latent_depth(7.0f);
    host->set_position(-3.0f);
    std::size_t off = 0;
    std::vector<double> out;
    for (int n = 0; n < 100; ++n) run(*host, s, off, 128, out);
    for (double v : out) ASSERT_TRUE(std::isfinite(v));
    const float ceiling = std::pow(10.0f, -1.0f / 20.0f) * (1.0f + 1e-6f);
    for (double v : out) ASSERT_LE(std::abs(v), ceiling);
}

// Sprint 6N: the device continues a finished track by default and says so; switched off, it doesn't.
TEST(DeviceHost, ContinuationIsOnByDefaultAndReported) {
    for (bool on : {true, false}) {
        auto host = std::make_unique<DeviceHost>();
        host->prepare(kFs, false);
        host->set_mode(4);
        host->set_position(0.3f);
        if (!on) host->set_continuation(false);
        host->set_transport(480.0, 120.0, 0.0); // ignored unless Live tempo is on
        const std::size_t end = 48000 * 12;
        Signals s(48000 * 16);
        for (std::size_t i = end; i < s.a.size(); ++i) s.a[i] = 0.0; // track A finishes at 12 s
        std::size_t off = 0;
        std::vector<double> out;
        xfade::host::Status st;
        while (off + 128 <= s.a.size()) {
            run(*host, s, off, 128, out);
            host->poll_status(st);
        }
        EXPECT_EQ(st.continuation[0] == xfade::generate::Continuation::State::Generating, on) << on;
    }
}

// Latent visualiser: every engine the host builds publishes telemetry (~31 Hz) that the main thread
// polls. Without a model the display-only map appears once both decks have played a few seconds; with
// a model it is the model's space, and the newest engine (after a swap) is the one read.
TEST(DeviceHost, TelemetryReachesTheMainThreadAndFollowsModelLoads) {
    Signals s(48000 * 30);
    auto host = std::make_unique<DeviceHost>();
    xfade::analysis::LatentTelemetry t;
    EXPECT_FALSE(host->poll_telemetry(t)) << "nothing before prepare";
    host->prepare(kFs, false);
    host->set_mode(4);
    std::size_t off = 0;
    std::vector<double> out;
    int updates = 0;
    for (int n = 0; n < 375 * 8; ++n) { // 8 s
        run(*host, s, off, 128, out);
        updates += host->poll_telemetry(t) ? 1 : 0;
    }
    EXPECT_NEAR(updates / 8.0, 31.25, 1.5);
    EXPECT_EQ(t.basis, xfade::analysis::LatentTelemetry::Basis::View);
    EXPECT_GT(t.view_fits, 0u);
    EXPECT_EQ(t.flags & 3, 3) << "both decks heard";

    // Trajectory and excursion reach the engine (and the picture).
    host->set_latent_trajectory(1);
    host->set_latent_excursion(0.75f);
    host->set_position(0.5f);
    for (int n = 0; n < 40; ++n) run(*host, s, off, 128, out);
    ASSERT_TRUE(host->poll_telemetry(t));
    EXPECT_EQ(t.trajectory, 1);
    EXPECT_FLOAT_EQ(t.excursion, 0.75f);
    EXPECT_FLOAT_EQ(t.u, 0.5f);
    host->set_latent_excursion(9.0f);
    for (int n = 0; n < 40; ++n) run(*host, s, off, 128, out);
    ASSERT_TRUE(host->poll_telemetry(t));
    EXPECT_FLOAT_EQ(t.excursion, 1.0f) << "clamped";

    const auto dir = write_model();
    std::string error;
    ASSERT_TRUE(host->load_latent(dir, error)) << error;
    for (int n = 0; n < 200; ++n) run(*host, s, off, 128, out);
    host->collect_garbage();
    ASSERT_TRUE(host->poll_telemetry(t));
    EXPECT_EQ(t.basis, xfade::analysis::LatentTelemetry::Basis::Model);
    EXPECT_EQ(t.trajectory, 1) << "controls are re-applied to the new engine";
    host->unload_latent();
    for (int n = 0; n < 200; ++n) run(*host, s, off, 128, out);
    ASSERT_TRUE(host->poll_telemetry(t));
    EXPECT_NE(t.basis, xfade::analysis::LatentTelemetry::Basis::Model);
}

// The device defaults to TempoTrackerV2; switching the tracker rebuilds the engine with the same
// click-free swap as a model load, and asking for the version already running does nothing.
TEST(DeviceHost, TempoVersionSwitchRebuildsWithoutAClick) {
    Signals s(48000 * 8);
    auto host = std::make_unique<DeviceHost>();
    EXPECT_EQ(host->tempo_version(), 2);
    host->prepare(kFs, false);
    host->set_mode(4);
    host->set_tempo_hint(true);
    host->set_euclid_in_auto(true);
    std::size_t off = 0;
    std::vector<double> out;
    for (int n = 0; n < 1000; ++n) run(*host, s, off, 128, out);
    double steady = 0.0;
    for (std::size_t i = 48001; i < out.size(); ++i) steady = std::max(steady, std::abs(out[i] - out[i - 1]));
    host->set_tempo_version(2); // already running: no rebuild
    host->set_tempo_version(1);
    EXPECT_EQ(host->tempo_version(), 1);
    const std::size_t swap_at = out.size();
    for (int n = 0; n < 200; ++n) run(*host, s, off, 128, out);
    host->collect_garbage();
    double step = 0.0;
    for (std::size_t i = swap_at + 1; i < out.size(); ++i) step = std::max(step, std::abs(out[i] - out[i - 1]));
    EXPECT_LE(step, steady * 1.5 + 1e-3);
    xfade::host::Status st;
    ASSERT_TRUE(host->poll_status(st));
    EXPECT_EQ(st.swaps, 1u);
    EXPECT_FALSE(host->swap_pending());
}

// Dub v2 and its Space <-> Time dial reach the engine unchanged (bit-identical to driving it directly),
// and garbage values are refused.
TEST(DeviceHost, DubVersionAndSpaceReachTheEngine) {
    const std::size_t block = 512;
    Signals s(block * 400);
    auto host = std::make_unique<DeviceHost>();
    host->prepare(kFs, false);
    host->set_mode(3);
    host->set_dub_version(2);
    host->set_dub_space(0.8f);
    host->set_dub_space(NAN);  // ignored
    host->set_dub_version(9);  // = 1 ...
    host->set_dub_version(2);  // ... and back

    auto direct = std::make_unique<xfade::engine::XfadeEngine>();
    direct->set_tempo_version(xfade::features::TempoVersion::V2); // the device's default tracker
    direct->prepare(kFs, xfade::engine::AnalysisMode::Offline, 1);
    direct->set_curve(xfade::dsp::FaderCurve::EqualPower);
    direct->set_strategy(Strategy::T03);
    direct->set_adaptive(false);
    direct->set_latent_enabled(false);
    direct->set_latent_depth(0.5f);
    direct->set_dub_version(2);
    direct->set_dub_space(0.8f);

    std::size_t off = 0;
    std::vector<double> host_out;
    std::vector<float> fa(block), fb(block), l(block), r(block);
    for (int n = 0; n < 400; ++n) {
        const float u = std::clamp(static_cast<float>(n - 50) / 250.0f, 0.0f, 1.0f);
        host->set_position(u);
        direct->set_fader_position(u);
        if (n == 200) {
            host->set_dub_space(-4.0f); // clamped to 0
            direct->set_dub_space(0.0f);
        }
        for (std::size_t i = 0; i < block; ++i) {
            fa[i] = static_cast<float>(s.a[off + i]);
            fb[i] = static_cast<float>(s.b[off + i]);
        }
        const std::size_t before = host_out.size();
        run(*host, s, off, block, host_out);
        direct->process(fa.data(), fa.data(), fb.data(), fb.data(), l.data(), r.data(), block);
        for (std::size_t i = 0; i < block; ++i) ASSERT_EQ(host_out[before + i], static_cast<double>(l[i])) << n << ":" << i;
    }
    EXPECT_EQ(direct->active_dub_version(), 2);
}
