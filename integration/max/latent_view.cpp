#include "latent_view.hpp"

#include <algorithm>
#include <cmath>

namespace xfade::host {

using analysis::LatentTelemetry;

std::array<double, LatentView::kAtoms> LatentView::encode(const LatentTelemetry& t, float weight, int continuation_a,
                                                           int continuation_b) noexcept {
    std::array<double, kAtoms> v{};
    std::size_t i = 0;
    v[i++] = static_cast<double>(t.basis);
    v[i++] = t.outgoing;
    v[i++] = t.trajectory;
    v[i++] = t.flags;
    v[i++] = t.u;
    v[i++] = weight;
    v[i++] = t.excursion;
    v[i++] = t.tracking_error;
    v[i++] = t.explained[0];
    v[i++] = t.explained[1];
    for (const float* p : {t.a, t.b, t.out, t.target}) {
        v[i++] = p[0];
        v[i++] = p[1];
    }
    for (const auto& p : t.path) {
        v[i++] = p[0];
        v[i++] = p[1];
    }
    for (int d = 0; d < 2; ++d) v[kRingHeld + d] = static_cast<double>(t.ring_held[d]);
    for (int d = 0; d < 2; ++d) v[kRingGenerated + d] = static_cast<double>(t.ring_generated[d]);
    for (int d = 0; d < 2; ++d) v[kRingChoice + d] = t.ring_choice[d];
    v[kContinuation] = continuation_a;
    v[kContinuation + 1] = continuation_b;
    return v;
}

bool LatentView::decode(const double* atoms, std::size_t count, Frame& f) noexcept {
    if (count < kAtoms) return false;
    for (std::size_t i = 0; i < kAtoms; ++i)
        if (!std::isfinite(atoms[i])) return false;
    std::size_t i = 0;
    const int basis = static_cast<int>(atoms[i++]);
    f.basis = basis == 1 ? LatentTelemetry::Basis::Model : basis == 2 ? LatentTelemetry::Basis::View : LatentTelemetry::Basis::None;
    f.outgoing = static_cast<int>(atoms[i++]) == 1 ? 1 : 0;
    f.trajectory = static_cast<int>(atoms[i++]);
    f.flags = static_cast<int>(atoms[i++]);
    f.u = std::clamp(atoms[i++], 0.0, 1.0);
    f.weight = atoms[i++];
    f.excursion = atoms[i++];
    f.error = atoms[i++];
    f.explained[0] = atoms[i++];
    f.explained[1] = atoms[i++];
    for (double* p : {f.a, f.b, f.out, f.target}) {
        p[0] = atoms[i++];
        p[1] = atoms[i++];
    }
    for (auto& p : f.path) {
        p[0] = atoms[i++];
        p[1] = atoms[i++];
    }
    for (int d = 0; d < 2; ++d) {
        f.ring_held[d] = static_cast<std::uint64_t>(std::max(0.0, atoms[kRingHeld + d]));
        f.ring_generated[d] = static_cast<std::uint64_t>(std::max(0.0, atoms[kRingGenerated + d]));
        f.ring_choice[d] = atoms[kRingChoice + d];
        f.continuation[d] = static_cast<int>(atoms[kContinuation + d]);
    }
    return true;
}

void LatentView::push(const Frame& f) noexcept {
    // A new basis (model loaded, or the first view map) is a new picture: start the trails over.
    const bool new_picture = !has_frame_ || f.basis != last_basis_;
    last_basis_ = f.basis;
    if (new_picture) {
        shown_ = f;
        trail_n_ = 0;
        deck_n_ = {};
        view_set_ = false;
    } else {
        // Points are smoothed for display only (the engine's values are untouched); the path is smoothed
        // the same way, so the target stays on it.
        const auto ema = [](double* shown, const double* fresh) {
            for (int c = 0; c < 2; ++c) shown[c] += kSmoothing * (fresh[c] - shown[c]);
        };
        Frame next = f;
        for (auto [s, n] : {std::pair{shown_.a, next.a}, std::pair{shown_.b, next.b}, std::pair{shown_.out, next.out},
                            std::pair{shown_.target, next.target}}) {
            ema(s, n);
            n[0] = s[0];
            n[1] = s[1];
        }
        for (std::size_t i = 0; i < kPath; ++i) {
            ema(shown_.path[i], next.path[i]);
            next.path[i][0] = shown_.path[i][0];
            next.path[i][1] = shown_.path[i][1];
        }
        shown_ = next;
    }
    has_frame_ = true;
    if (shown_.basis == LatentTelemetry::Basis::None) return;
    trail_[trail_head_] = {shown_.target[0], shown_.target[1]};
    trail_head_ = (trail_head_ + 1) % kTrail;
    trail_n_ = std::min(trail_n_ + 1, kTrail);
    for (int d = 0; d < 2; ++d) {
        if (!(shown_.flags & (d == 0 ? LatentTelemetry::kHeardA : LatentTelemetry::kHeardB))) continue;
        const double* p = d == 0 ? shown_.a : shown_.b;
        deck_trail_[d][deck_head_[d]] = {p[0], p[1]};
        deck_head_[d] = (deck_head_[d] + 1) % kDeckTrail;
        deck_n_[d] = std::min(deck_n_[d] + 1, kDeckTrail);
    }
    // Autoscale: grow at once (no point leaves the plot), shrink slowly (no jitter).
    const Bounds w = wanted();
    if (!view_set_) {
        view_ = w;
        view_set_ = true;
        return;
    }
    constexpr double kShrink = 0.03;
    view_.x0 = w.x0 < view_.x0 ? w.x0 : view_.x0 + kShrink * (w.x0 - view_.x0);
    view_.y0 = w.y0 < view_.y0 ? w.y0 : view_.y0 + kShrink * (w.y0 - view_.y0);
    view_.x1 = w.x1 > view_.x1 ? w.x1 : view_.x1 + kShrink * (w.x1 - view_.x1);
    view_.y1 = w.y1 > view_.y1 ? w.y1 : view_.y1 + kShrink * (w.y1 - view_.y1);
}

LatentView::Bounds LatentView::wanted() const noexcept {
    double x0 = 1e300, x1 = -1e300, y0 = 1e300, y1 = -1e300;
    const auto add = [&](double x, double y) {
        x0 = std::min(x0, x);
        x1 = std::max(x1, x);
        y0 = std::min(y0, y);
        y1 = std::max(y1, y);
    };
    for (const double* p : {shown_.a, shown_.b, shown_.target}) add(p[0], p[1]);
    if (shown_.flags & LatentTelemetry::kHeardOut) add(shown_.out[0], shown_.out[1]);
    for (const auto& p : shown_.path) add(p[0], p[1]);
    // A minimum span, so two nearly equal points don't fill the plot with noise.
    const double span = std::max({x1 - x0, y1 - y0, 0.5});
    const double cx = 0.5 * (x0 + x1), cy = 0.5 * (y0 + y1);
    const double hx = 0.5 * std::max(x1 - x0, 0.25 * span) * (1.0 + 2.0 * kPad);
    const double hy = 0.5 * std::max(y1 - y0, 0.25 * span) * (1.0 + 2.0 * kPad);
    return {cx - hx, cx + hx, cy - hy, cy + hy};
}

void LatentView::reset_view() noexcept {
    if (has_frame_) view_ = wanted();
}

bool LatentView::path_valid() const noexcept {
    return has_frame_ && shown_.basis != LatentTelemetry::Basis::None;
}

double LatentView::distance_to(int deck) const noexcept {
    if (!path_valid() || !(shown_.flags & LatentTelemetry::kHeardOut)) return 0.0;
    const double* p = deck == 0 ? shown_.a : shown_.b;
    const double ab = std::hypot(shown_.a[0] - shown_.b[0], shown_.a[1] - shown_.b[1]);
    return std::hypot(shown_.out[0] - p[0], shown_.out[1] - p[1]) / std::max(ab, 1e-6);
}

std::array<double, 2> LatentView::to_panel(double zx, double zy) const noexcept {
    const double tx = (zx - view_.x0) / std::max(view_.x1 - view_.x0, 1e-9);
    const double ty = (zy - view_.y0) / std::max(view_.y1 - view_.y0, 1e-9);
    return {kPlot.x + std::clamp(tx, 0.0, 1.0) * kPlot.w, kPlot.y + kPlot.h - std::clamp(ty, 0.0, 1.0) * kPlot.h};
}

bool LatentView::nearest_u(double px, double py, double& u, double* distance) const noexcept {
    if (!path_valid()) return false;
    double best = 1e300;
    for (std::size_t i = 0; i + 1 < kPath; ++i) {
        const auto p = to_panel(shown_.path[i][0], shown_.path[i][1]);
        const auto q = to_panel(shown_.path[i + 1][0], shown_.path[i + 1][1]);
        const double dx = q[0] - p[0], dy = q[1] - p[1];
        const double len2 = dx * dx + dy * dy;
        const double t = len2 > 1e-12 ? std::clamp(((px - p[0]) * dx + (py - p[1]) * dy) / len2, 0.0, 1.0) : 0.0;
        const double d = std::hypot(px - (p[0] + t * dx), py - (p[1] + t * dy));
        if (d < best) {
            best = d;
            u = (static_cast<double>(i) + t) / static_cast<double>(kPath - 1);
        }
    }
    if (distance) *distance = best;
    return true;
}

double LatentView::morph_u(double px) noexcept { return std::clamp((px - kMorph.x) / kMorph.w, 0.0, 1.0); }

} // namespace xfade::host
