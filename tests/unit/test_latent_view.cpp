// LatentView: the xfade.latent display's logic without Max — the lview wire format, the picture's
// state (smoothing, trails, autoscale) and the geometry behind the drag-along-the-path gesture.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>

#include "latent_view.hpp"

using xfade::analysis::LatentTelemetry;
using xfade::host::LatentView;

namespace {

// A straight A -> B path from (-2, -1) to (2, 1), with the target at u.
LatentTelemetry telemetry(float u, LatentTelemetry::Basis basis = LatentTelemetry::Basis::View) {
    LatentTelemetry t;
    t.basis = basis;
    t.u = u;
    t.flags = LatentTelemetry::kHeardA | LatentTelemetry::kHeardB | LatentTelemetry::kHeardOut;
    t.a[0] = -2.0f, t.a[1] = -1.0f;
    t.b[0] = 2.0f, t.b[1] = 1.0f;
    t.out[0] = 4.0f * u - 2.0f, t.out[1] = 0.5f;
    for (std::size_t i = 0; i < LatentTelemetry::kPathPoints; ++i) {
        const float s = static_cast<float>(i) / static_cast<float>(LatentTelemetry::kPathPoints - 1);
        t.path[i][0] = -2.0f + 4.0f * s;
        t.path[i][1] = -1.0f + 2.0f * s;
    }
    t.target[0] = -2.0f + 4.0f * u;
    t.target[1] = -1.0f + 2.0f * u;
    t.explained[0] = 0.41f;
    t.explained[1] = 0.18f;
    t.ring_held[0] = (std::uint64_t{1} << 47) | 0x0F0F0F0F0F0Full;
    t.ring_generated[1] = std::uint64_t{1} << 46;
    t.ring_choice[0] = 0.25f;
    return t;
}

LatentView::Frame frame(const LatentTelemetry& t, float weight = 0.5f) {
    const auto atoms = LatentView::encode(t, weight, 1, 0);
    LatentView::Frame f;
    EXPECT_TRUE(LatentView::decode(atoms.data(), atoms.size(), f));
    return f;
}

} // namespace

TEST(LatentView, WireFormatRoundTripsExactly) {
    const auto t = telemetry(0.3f, LatentTelemetry::Basis::Model);
    const auto f = frame(t, 0.84f);
    EXPECT_EQ(LatentView::kAtoms, 60u);
    EXPECT_EQ(f.basis, LatentTelemetry::Basis::Model);
    EXPECT_FLOAT_EQ(static_cast<float>(f.u), 0.3f);
    EXPECT_FLOAT_EQ(static_cast<float>(f.weight), 0.84f);
    EXPECT_FLOAT_EQ(static_cast<float>(f.explained[0]), 0.41f);
    EXPECT_EQ(f.ring_held[0], t.ring_held[0]) << "48-bit masks survive exactly";
    EXPECT_EQ(f.ring_generated[1], t.ring_generated[1]);
    EXPECT_FLOAT_EQ(static_cast<float>(f.ring_choice[0]), 0.25f);
    EXPECT_EQ(f.continuation[0], 1);
    EXPECT_FLOAT_EQ(static_cast<float>(f.path[16][0]), 2.0f);
    // Short or non-finite messages are refused.
    auto atoms = LatentView::encode(t, 0.0f, 0, 0);
    LatentView::Frame g;
    EXPECT_FALSE(LatentView::decode(atoms.data(), atoms.size() - 1, g));
    atoms[7] = std::nan("");
    EXPECT_FALSE(LatentView::decode(atoms.data(), atoms.size(), g));
}

TEST(LatentView, DragAlongThePathGivesTheFaderPosition) {
    LatentView v;
    double u = -1.0;
    EXPECT_FALSE(v.nearest_u(100, 70, u)) << "no picture yet: no gesture";
    v.push(frame(telemetry(0.0f)));
    for (double want : {0.0, 0.1, 0.37, 0.5, 0.8, 1.0}) {
        const auto p = v.to_panel(-2.0 + 4.0 * want, -1.0 + 2.0 * want);
        double d = 0.0;
        ASSERT_TRUE(v.nearest_u(p[0], p[1], u, &d));
        EXPECT_NEAR(u, want, 1e-6);
        EXPECT_LT(d, 1e-6);
        // A point off to the side of the path maps to the nearest point on it.
        ASSERT_TRUE(v.nearest_u(p[0] - 3.0, p[1] - 6.0, u));
        EXPECT_NEAR(u, want, 0.08);
    }
    // Every plotted point is inside the plot.
    const auto& P = LatentView::kPlot;
    for (const double* z : {v.frame().a, v.frame().b, v.frame().out}) {
        const auto s = v.to_panel(z[0], z[1]);
        EXPECT_TRUE(P.contains(s[0], s[1]));
    }
    EXPECT_DOUBLE_EQ(LatentView::morph_u(LatentView::kMorph.x), 0.0);
    EXPECT_DOUBLE_EQ(LatentView::morph_u(LatentView::kMorph.x + LatentView::kMorph.w), 1.0);
    EXPECT_DOUBLE_EQ(LatentView::morph_u(-50.0), 0.0);
}

TEST(LatentView, TrailsAreBoundedAndANewBasisStartsOver) {
    LatentView v;
    for (int i = 0; i < 400; ++i) v.push(frame(telemetry(static_cast<float>(i % 100) / 100.0f)));
    EXPECT_EQ(v.trail_count(), LatentView::kTrail);
    EXPECT_EQ(v.deck_trail_count(0), LatentView::kDeckTrail);
    // Smoothed for display: the target moves towards the new value, not past it.
    const double before = v.frame().target[0];
    v.push(frame(telemetry(1.0f)));
    EXPECT_GT(v.frame().target[0], before);
    EXPECT_LT(v.frame().target[0], 2.0);
    // A model loaded: a different space, so the old trails would be meaningless.
    v.push(frame(telemetry(0.5f, LatentTelemetry::Basis::Model)));
    EXPECT_EQ(v.trail_count(), 1u);
    EXPECT_FLOAT_EQ(static_cast<float>(v.frame().target[0]), 0.0f) << "a new picture is not smoothed from the old one";
    // No basis: nothing is drawn or trailed.
    LatentView none;
    none.push(frame(telemetry(0.5f, LatentTelemetry::Basis::None)));
    EXPECT_FALSE(none.path_valid());
    EXPECT_EQ(none.trail_count(), 0u);
}

TEST(LatentView, ViewGrowsAtOnceShrinksSlowlyAndResetSnaps) {
    LatentView v;
    v.push(frame(telemetry(0.5f)));
    const auto first = v.bounds();
    auto big = telemetry(0.5f);
    big.out[0] = 30.0f; // the output far away: the view must include it at once
    v.push(frame(big));
    const auto grown = v.bounds();
    EXPECT_GT(grown.x1, first.x1);
    const auto s = v.to_panel(v.frame().out[0], v.frame().out[1]);
    EXPECT_TRUE(LatentView::kPlot.contains(s[0], s[1]));
    for (int i = 0; i < 5; ++i) v.push(frame(telemetry(0.5f)));
    EXPECT_LT(v.bounds().x1, grown.x1);           // shrinking...
    EXPECT_GT(v.bounds().x1, first.x1 + 1.0);     // ...slowly
    v.reset_view();
    EXPECT_LT(v.bounds().x1, first.x1 + 1.0);     // double-click: snap to what is there now
    // Distances for the bars: output halfway between A and B is ~0.5 |A - B| from each.
    LatentView w;
    auto mid = telemetry(0.5f);
    mid.out[0] = 0.0f;
    mid.out[1] = 0.0f;
    w.push(frame(mid));
    EXPECT_NEAR(w.distance_to(0), 0.5, 1e-6);
    EXPECT_NEAR(w.distance_to(1), 0.5, 1e-6);
}
