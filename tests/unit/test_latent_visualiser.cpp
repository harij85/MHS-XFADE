// The latent visualiser's engine side: the POC excursion (latent/trajectory), the display-only
// ViewMap, and the LatentMonitor's telemetry. The rules tested here:
//   - excursion off = bit-identical; on = bounded, direction-free, endpoints exact;
//   - the ViewMap is the same PCA as PcaModel (agrees on the same rows) and keeps a stable picture;
//   - the monitor never changes a sample (with or without a pair model);
//   - telemetry is direction-free (a mirrored run draws the mirrored picture).

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "xfade/engine/xfade_engine.hpp"
#include "xfade/latent/latent_controller.hpp"
#include "xfade/latent/trajectory.hpp"
#include "xfade/latent/view_map.hpp"

using namespace xfade;
using latent::FeatureVector;
using latent::LatentVector;
using latent::PcaModel;

namespace {

constexpr double kFs = 48000.0;

std::uint64_t lcg(std::uint64_t& s) {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    return s >> 11;
}
double uniform(std::uint64_t& s) { return static_cast<double>(lcg(s)) / 9007199254740992.0 - 0.5; }

// Rows whose variance sits on a few band features (so loadings on band_low / band_high are real).
std::vector<FeatureVector> band_rows(std::uint64_t seed, int n) {
    std::vector<FeatureVector> rows;
    for (int i = 0; i < n; ++i) {
        FeatureVector r{};
        const double bass = uniform(seed), bright = uniform(seed);
        for (std::size_t f = 0; f < latent::kDims; ++f) r[f] = static_cast<float>(0.05 * uniform(seed));
        r[features::kBandLowDb] += static_cast<float>(12.0 * bass);
        r[features::kRmsDb] += static_cast<float>(6.0 * bass);
        r[features::kBandLowMidDb] += static_cast<float>(5.0 * bass); // bass/body spans 3 features: distinct PCs
        r[features::kBandHighDb] += static_cast<float>(9.0 * bright);
        r[features::kCentroidHz] += static_cast<float>(800.0 * bright);
        rows.push_back(r);
    }
    return rows;
}

// Two synthetic "tracks" (the same ones the symmetry test uses, shortened).
float track_x(std::uint64_t n, int ch) {
    const std::uint64_t beat = 24000, in_beat = n % beat;
    const double t = static_cast<double>(in_beat) / kFs;
    const double kick = 0.5 * std::exp(-t * 18.0) * std::sin(2.0 * M_PI * 55.0 * t);
    const double bass = 0.15 * std::sin(2.0 * M_PI * 110.0 * static_cast<double>(n) / kFs);
    std::uint64_t h = (n + 7919u * static_cast<std::uint64_t>(ch)) * 2654435761u;
    h ^= h >> 13;
    const double off = static_cast<double>((n + beat / 2) % beat) / kFs;
    const double hat = 0.1 * std::exp(-off * 60.0) * (static_cast<double>(h % 2001) / 1000.0 - 1.0);
    return static_cast<float>(kick + bass + hat);
}
float track_y(std::uint64_t n, int ch) {
    const double s = static_cast<double>(n) / kFs;
    const double pad = 0.2 * std::sin(2.0 * M_PI * (330.0 + (ch ? 0.7 : 0.0)) * s) * (0.6 + 0.4 * std::sin(2.0 * M_PI * 0.25 * s));
    const double pulse = 0.25 * std::exp(-static_cast<double>(n % 22857) / kFs * 9.0) * std::sin(2.0 * M_PI * 1760.0 * s);
    return static_cast<float>(pad + pulse);
}

struct Run {
    std::vector<float> pcm;
    std::vector<analysis::LatentTelemetry> telemetry;
    double max_fit_us = 0.0;
};

struct Options {
    bool monitor = false;
    const PcaModel* model = nullptr;
    bool latent_on = false;
    float excursion = -1.0f;   // < 0: never set
    latent::Trajectory trajectory = latent::Trajectory::Linear;
    bool mirrored = false;
    double seconds = 24.0;
};

Run run(const Options& o) {
    auto e = std::make_unique<engine::XfadeEngine>();
    e->set_strategy(transition::Strategy::Auto);
    e->prepare(kFs, engine::AnalysisMode::Offline, 3);
    if (o.model) e->load_latent(*o.model, nullptr);
    if (o.latent_on) {
        e->set_latent_enabled(true);
        e->set_latent_depth(1.0f);
    }
    e->set_latent_trajectory(o.trajectory);
    if (o.excursion >= 0.0f) e->set_latent_excursion(o.excursion);
    if (o.monitor) e->enable_monitor();
    Run r;
    std::vector<float> xl(128), xr(128), yl(128), yr(128), l(128), rr(128);
    const auto total = static_cast<std::uint64_t>(o.seconds * kFs);
    for (std::uint64_t now = 0; now < total; now += 128) {
        for (std::size_t i = 0; i < 128; ++i) {
            xl[i] = track_x(now + i, 0);
            xr[i] = track_x(now + i, 1);
            yl[i] = track_y(now + i, 0);
            yr[i] = track_y(now + i, 1);
        }
        const double t = static_cast<double>(now) / kFs;
        const double u = std::clamp((t - 8.0) / 12.0, 0.0, 1.0);
        e->set_fader_position(static_cast<float>(o.mirrored ? 1.0 - u : u));
        if (!o.mirrored) e->process(xl.data(), xr.data(), yl.data(), yr.data(), l.data(), rr.data(), 128);
        else e->process(yl.data(), yr.data(), xl.data(), xr.data(), l.data(), rr.data(), 128);
        for (std::size_t i = 0; i < 128; ++i) {
            r.pcm.push_back(l[i]);
            r.pcm.push_back(rr[i]);
        }
        analysis::LatentTelemetry t_;
        if (e->read_telemetry(t_)) r.telemetry.push_back(t_);
    }
    if (e->monitor()) r.max_fit_us = e->monitor()->max_fit_us();
    return r;
}

bool bit_identical(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

} // namespace

// --- Excursion (latent/trajectory) ---------------------------------------------------------------

TEST(Excursion, OffIsBitIdenticalAndEndpointsAreExact) {
    const auto model = PcaModel::fit(band_rows(5, 500), 3);
    latent::TrajectoryShape shape;
    shape.configure(model);
    LatentVector za{}, zb{};
    for (std::size_t c = 0; c < 3; ++c) {
        za[c] = 0.3f * static_cast<float>(c) - 1.1f;
        zb[c] = 1.7f - 0.2f * static_cast<float>(c);
    }
    for (auto traj : {latent::Trajectory::Linear, latent::Trajectory::DJInformed})
        for (int outgoing : {0, 1})
            for (int i = 0; i <= 20; ++i) {
                const float u = static_cast<float>(i) / 20.0f;
                LatentVector off{}, zero{};
                shape.target(za, zb, u, outgoing, traj, 0.0f, off);
                shape.target(za, zb, u, outgoing, traj, -0.0f, zero);
                EXPECT_EQ(0, std::memcmp(off.data(), zero.data(), sizeof(off)));
                // The old controller formula, verbatim: excursion 0 must reproduce it bit for bit.
                const float p = outgoing == 1 ? 1.0f - u : u;
                for (std::size_t c = 0; c < 3; ++c) {
                    const float phi = shape.progress(c, p, traj);
                    const float z_out = outgoing == 1 ? zb[c] : za[c], z_in = outgoing == 1 ? za[c] : zb[c];
                    const float want = (1.0f - phi) * z_out + phi * z_in;
                    EXPECT_EQ(std::memcmp(&want, &off[c], sizeof(float)), 0);
                }
            }
    // Endpoints: the bump is sin(pi p) = 0, so full excursion still targets the tracks themselves.
    LatentVector t0{}, t1{};
    shape.target(za, zb, 0.0f, 0, latent::Trajectory::Linear, 1.0f, t0);
    shape.target(za, zb, 1.0f, 0, latent::Trajectory::Linear, 1.0f, t1);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(t0[c], za[c], 1e-6f);
        EXPECT_NEAR(t1[c], zb[c], 1e-5f);
    }
}

TEST(Excursion, IsTheBassAndBrightnessDipBoundedAndDirectionFree) {
    const auto model = PcaModel::fit(band_rows(7, 800), 3);
    latent::TrajectoryShape shape;
    shape.configure(model);
    LatentVector za{}, zb{};
    za[0] = -1.0f;
    zb[0] = 1.0f;
    LatentVector lin{}, exc{};
    shape.target(za, zb, 0.5f, 0, latent::Trajectory::Linear, 1.0f, exc);
    shape.target(za, zb, 0.5f, 0, latent::Trajectory::Linear, 0.0f, lin);
    // In feature terms the excursion is the POC's move: band_low -8 dB, band_high -5 dB (as far as the
    // retained components can express it): reconstructed bass and highs go down mid-transition.
    FeatureVector x_lin, x_exc;
    model.reconstruct(lin, x_lin);
    model.reconstruct(exc, x_exc);
    EXPECT_LT(x_exc[features::kBandLowDb], x_lin[features::kBandLowDb] - 1.0f);
    EXPECT_LT(x_exc[features::kBandHighDb], x_lin[features::kBandHighDb] - 1.0f);
    EXPECT_GT(x_exc[features::kBandLowDb], x_lin[features::kBandLowDb] - 8.5f);   // never more than the POC move
    // Bounded: amount is clamped to [0, 1]; non-finite = off.
    LatentVector big{}, nan_amount{};
    shape.target(za, zb, 0.5f, 0, latent::Trajectory::Linear, 50.0f, big);
    shape.target(za, zb, 0.5f, 0, latent::Trajectory::Linear, std::nanf(""), nan_amount);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ(big[c], exc[c]);
        EXPECT_EQ(nan_amount[c], lin[c]);
    }
    // Direction-free: B -> A at u is A -> B at 1 - u with the decks swapped.
    for (int i = 0; i <= 10; ++i) {
        const float u = static_cast<float>(i) / 10.0f;
        LatentVector fwd{}, mir{};
        shape.target(za, zb, u, 0, latent::Trajectory::DJInformed, 0.7f, fwd);
        shape.target(zb, za, 1.0f - u, 1, latent::Trajectory::DJInformed, 0.7f, mir);
        for (std::size_t c = 0; c < 3; ++c) EXPECT_NEAR(fwd[c], mir[c], 1e-5f);
    }
}

TEST(Excursion, ControllerOffsetsStayInBoundsAndOffMatchesDefault) {
    const auto model = PcaModel::fit(band_rows(9, 600), 3);
    latent::LatentController plain, zeroed, dipped;
    for (auto* c : {&plain, &zeroed, &dipped}) {
        c->configure(model, nullptr);
        c->set_mapping(latent::Mapping::Deterministic);
    }
    zeroed.set_excursion(0.0f);
    dipped.set_excursion(1.0f);
    std::uint64_t s = 3;
    bool differs = false;
    for (int i = 0; i < 200; ++i) {
        FeatureVector a{}, b{}, out{};
        for (std::size_t f = 0; f < latent::kDims; ++f) {
            a[f] = static_cast<float>(uniform(s) * 4.0);
            b[f] = static_cast<float>(uniform(s) * 4.0);
            out[f] = 0.5f * (a[f] + b[f]);
        }
        const float u = static_cast<float>(i % 50) / 49.0f;
        const auto o1 = plain.update(a, b, out, u, i % 2);
        const auto o2 = zeroed.update(a, b, out, u, i % 2);
        const auto o3 = dipped.update(a, b, out, u, i % 2);
        EXPECT_EQ(0, std::memcmp(o1.data(), o2.data(), sizeof(o1)));
        latent::LatentOffsets lo;
        lo.valid = true;
        lo.db = o3;
        EXPECT_TRUE(latent::offsets_in_bounds(lo));
        if (std::memcmp(o1.data(), o3.data(), sizeof(o1)) != 0) differs = true;
    }
    EXPECT_TRUE(differs) << "the excursion must actually reach the offsets";
}

TEST(Excursion, EngineNullWhenOffAndInertWithTheLayerOff) {
    const auto model = PcaModel::fit(band_rows(11, 400), 4);
    Options base;
    base.model = &model;
    base.latent_on = true;
    base.seconds = 22.0;
    const auto never = run(base);
    Options zero = base;
    zero.excursion = 0.0f;
    EXPECT_TRUE(bit_identical(never.pcm, run(zero).pcm)) << "excursion 0 must be bit-identical";
    Options on = base;
    on.excursion = 1.0f;
    EXPECT_FALSE(bit_identical(never.pcm, run(on).pcm)) << "the excursion should change the bounded cuts";
    // With the latent layer off, the excursion has nothing to act on.
    Options off = base;
    off.latent_on = false;
    Options off_exc = off;
    off_exc.excursion = 1.0f;
    EXPECT_TRUE(bit_identical(run(off).pcm, run(off_exc).pcm));
}

// --- ViewMap ----------------------------------------------------------------------------------

TEST(ViewMap, IsTheSamePcaAsThePairModel) {
    auto rows = band_rows(21, 400);
    latent::ViewMap view;
    for (std::size_t i = 0; i < rows.size(); ++i) view.add(static_cast<int>(i % 2), rows[i]);
    ASSERT_TRUE(view.fit());
    // PcaModel on the same (balanced) rows with the same mask.
    std::vector<FeatureVector> same;
    for (int d = 0; d < 2; ++d)
        for (std::size_t i = static_cast<std::size_t>(d); i < rows.size(); i += 2) same.push_back(rows[i]);
    const auto model = PcaModel::fit(same, 2, PcaModel::core_features_mask());
    for (std::size_t c = 0; c < 2; ++c) {
        double dot = 0.0;
        for (std::size_t f = 0; f < latent::kDims; ++f) dot += static_cast<double>(view.loading(c, f)) * model.loading(c, f);
        EXPECT_NEAR(std::abs(dot), 1.0, 1e-4) << "component " << c;
        EXPECT_NEAR(view.explained_variance(c), model.explained_variance(c), 1e-4);
    }
}

TEST(ViewMap, RefitsKeepAStablePictureAndNeedEnoughRows) {
    latent::ViewMap view;
    auto rows = band_rows(31, 2000);
    for (std::size_t i = 0; i < 40; ++i) view.add(0, rows[i]);
    EXPECT_FALSE(view.fit()) << "too few rows: no map yet";
    for (std::size_t i = 40; i < 400; ++i) view.add(static_cast<int>(i % 2), rows[i]);
    ASSERT_TRUE(view.fit());
    LatentVector before{};
    view.project(rows[7], before);
    for (std::size_t i = 400; i < 1400; ++i) view.add(static_cast<int>(i % 2), rows[i]); // new data, same statistics
    ASSERT_TRUE(view.fit());
    LatentVector after{};
    view.project(rows[7], after);
    // Same underlying space: the point stays put (no flipped or swapped axes).
    EXPECT_GT(before[0] * after[0], 0.0f);
    EXPECT_NEAR(after[0], before[0], 0.25f * std::max(1.0f, std::abs(before[0])));
    EXPECT_NEAR(after[1], before[1], 0.25f * std::max(1.0f, std::abs(before[1])));
    EXPECT_EQ(view.rows(0), latent::ViewMap::kRowsPerDeck);   // bounded ring
}

// --- LatentMonitor -----------------------------------------------------------------------------

TEST(LatentMonitor, NeverChangesASample) {
    // No model: the monitor also turns on the output listener tap; still not one sample differs.
    Options plain;
    Options monitored;
    monitored.monitor = true;
    const auto a = run(plain), b = run(monitored);
    EXPECT_TRUE(bit_identical(a.pcm, b.pcm));
    EXPECT_GT(b.telemetry.size(), 100u);
    // With a model and the layer on (closed loop), and the excursion.
    const auto model = PcaModel::fit(band_rows(13, 400), 4);
    Options m1;
    m1.model = &model;
    m1.latent_on = true;
    m1.excursion = 0.5f;
    Options m2 = m1;
    m2.monitor = true;
    EXPECT_TRUE(bit_identical(run(m1).pcm, run(m2).pcm));
}

TEST(LatentMonitor, PublishesTheViewMapWithoutAModel) {
    Options o;
    o.monitor = true;
    const auto r = run(o);
    ASSERT_FALSE(r.telemetry.empty());
    // ~31 updates per second.
    const double rate = static_cast<double>(r.telemetry.size()) / o.seconds;
    EXPECT_NEAR(rate, 31.25, 1.5);
    EXPECT_EQ(r.telemetry.front().basis, analysis::LatentTelemetry::Basis::None);
    const auto& last = r.telemetry.back();
    EXPECT_EQ(last.basis, analysis::LatentTelemetry::Basis::View);
    EXPECT_GT(last.view_fits, 2u);
    EXPECT_EQ(last.flags & analysis::LatentTelemetry::kHeardOut, analysis::LatentTelemetry::kHeardOut);
    // The path runs from A (u = 0) to B (u = 1) and the target sits on it at the fader position.
    EXPECT_FLOAT_EQ(last.path[0][0], last.a[0]);
    EXPECT_FLOAT_EQ(last.path[analysis::LatentTelemetry::kPathPoints - 1][1], last.b[1]);
    EXPECT_FLOAT_EQ(last.u, 1.0f);
    EXPECT_NEAR(last.target[0], last.b[0], 1e-5f);
    for (const auto& t : r.telemetry)
        for (float v : {t.a[0], t.a[1], t.b[0], t.b[1], t.out[0], t.out[1], t.target[0], t.target[1], t.tracking_error})
            ASSERT_TRUE(std::isfinite(v));
    // The two tracks really are apart in the map.
    EXPECT_GT(std::hypot(last.a[0] - last.b[0], last.a[1] - last.b[1]), 0.5f);
    std::cout << "  view map fit: max " << r.max_fit_us << " us, last " << last.view_fit_us << " us, rows "
              << last.view_rows[0] << "/" << last.view_rows[1] << ", telemetry " << sizeof(analysis::LatentTelemetry)
              << " bytes\n";
}

TEST(LatentMonitor, ModelBasisIsTheSteeringSpaceAtEveryFaderPosition) {
    const auto model = PcaModel::fit(band_rows(17, 400), 4);
    Options o;
    o.monitor = true;
    o.model = &model;   // layer off: the controller does not run, the picture still does
    const auto r = run(o);
    ASSERT_FALSE(r.telemetry.empty());
    std::size_t at_rest = 0;
    for (const auto& t : r.telemetry) {
        EXPECT_EQ(t.basis, analysis::LatentTelemetry::Basis::Model);
        if (t.u == 0.0f && (t.flags & analysis::LatentTelemetry::kHeardA)) {
            ++at_rest;
            EXPECT_FLOAT_EQ(t.target[0], t.a[0]);
        }
    }
    EXPECT_GT(at_rest, 10u) << "points before the fade (u = 0) must be drawn too";
    EXPECT_NEAR(r.telemetry.back().explained[0], model.explained_variance(0), 1e-6);
}

TEST(LatentMonitor, MirroredRunDrawsTheMirroredPicture) {
    const auto model = PcaModel::fit(band_rows(19, 400), 4);
    for (const PcaModel* m : {static_cast<const PcaModel*>(nullptr), &model}) {
        Options f;
        f.monitor = true;
        f.model = m;
        f.excursion = 0.6f;
        f.trajectory = latent::Trajectory::DJInformed;
        Options g = f;
        g.mirrored = true;
        const auto fwd = run(f), mir = run(g);
        ASSERT_EQ(fwd.telemetry.size(), mir.telemetry.size());
        const auto& a = fwd.telemetry.back();
        const auto& b = mir.telemetry.back();
        ASSERT_EQ(a.basis, b.basis);
        const float tol = 0.02f;
        for (int c = 0; c < 2; ++c) {
            EXPECT_NEAR(a.a[c], b.b[c], tol);
            EXPECT_NEAR(a.b[c], b.a[c], tol);
            EXPECT_NEAR(a.target[c], b.target[c], tol);
        }
        // Mid-fade sample: the target (with excursion and DJ-informed timing) mirrors too.
        const std::size_t mid = fwd.telemetry.size() * 14 / 24;
        EXPECT_NEAR(fwd.telemetry[mid].u, 1.0f - mir.telemetry[mid].u, 1e-5f);
        for (int c = 0; c < 2; ++c) EXPECT_NEAR(fwd.telemetry[mid].target[c], mir.telemetry[mid].target[c], tol);
        for (std::size_t i = 0; i < analysis::LatentTelemetry::kPathPoints; ++i)
            for (int c = 0; c < 2; ++c)
                EXPECT_NEAR(fwd.telemetry[mid].path[i][c],
                            mir.telemetry[mid].path[analysis::LatentTelemetry::kPathPoints - 1 - i][c], tol);
    }
}
