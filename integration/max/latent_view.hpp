#pragma once

// LatentView — everything the xfade.latent display does except drawing, with no Max dependency, so it
// is unit-tested (the external is a thin jgraphics/mouse shell around it, like xfade~ around DeviceHost).
//
//   1. The wire format of the `lview` message (xfade~ -> xfade.latent, ~31 per second): a flat list of
//      kAtoms numbers encoded from analysis::LatentTelemetry plus two status fields. encode() is used
//      by xfade~, decode() by xfade.latent.
//   2. The picture's state on the main thread: lightly smoothed points (features jitter frame to frame),
//      the 180-point target trail, each deck's recent path, and an autoscaled view (grows at once so no
//      point leaves the plot, shrinks slowly; double-click resets it).
//   3. Geometry: latent <-> panel coordinates, and the fader position u nearest to a mouse point along
//      the drawn A -> B path (dragging along the path is a fader move: the external sends u to the
//      existing Position parameter, so Live automation keeps working).
//
// Layout (panel 264 x 169 px, the device's right-hand panel), in panel coordinates:
//   header y 1-13 | plot (4,16) 214 x 116 | distance bars x 222-260 | morph strip y 136-148 |
//   fragment strip y 151-167 (deck A row, deck B row).
//
// Main thread only (Max's), apart from encode(), which is pure.

#include <array>
#include <cstddef>
#include <cstdint>

#include "xfade/analysis/latent_monitor.hpp"

namespace xfade::host {

struct Rect {
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
    bool contains(double px, double py) const noexcept { return px >= x && px <= x + w && py >= y && py <= y + h; }
};

class LatentView {
public:
    static constexpr std::size_t kPath = analysis::LatentTelemetry::kPathPoints;
    static constexpr std::size_t kTrail = 180;       // target trail (~6 s at 30 Hz), as in the POC
    static constexpr std::size_t kDeckTrail = 240;   // each deck's recent path (~8 s)
    static constexpr std::size_t kBins = generate::RingView::kBins;
    static constexpr double kSmoothing = 0.35;       // display EMA per frame (points only)
    static constexpr double kPad = 0.12;             // view padding, as the POC

    // The lview message: basis outgoing trajectory flags u weight excursion error ex1 ex2
    //                    ax ay bx by ox oy tx ty, path (17 x 2), ring_held A B, ring_generated A B,
    //                    ring_choice A B, continuation state A B.
    static constexpr std::size_t kAtoms = 18 + 2 * kPath + 8;
    // Indices that carry 48-bit integers (ring bitmasks): sent as longs, exact.
    static constexpr std::size_t kRingHeld = 18 + 2 * kPath, kRingGenerated = kRingHeld + 2, kRingChoice = kRingGenerated + 2,
                                 kContinuation = kRingChoice + 2;

    struct Frame {
        analysis::LatentTelemetry::Basis basis = analysis::LatentTelemetry::Basis::None;
        int outgoing = 0, trajectory = 0, flags = 0;
        double u = 0.0, weight = 0.0, excursion = 0.0, error = 0.0;
        double explained[2]{};
        double a[2]{}, b[2]{}, out[2]{}, target[2]{};
        double path[kPath][2]{};
        std::uint64_t ring_held[2]{}, ring_generated[2]{};
        double ring_choice[2]{-1.0, -1.0};
        int continuation[2]{};   // generate::Continuation::State
    };

    static std::array<double, kAtoms> encode(const analysis::LatentTelemetry& t, float weight,
                                             int continuation_a, int continuation_b) noexcept;
    static bool decode(const double* atoms, std::size_t count, Frame& out) noexcept;

    // --- state ---
    void push(const Frame& f) noexcept;   // a new frame: smooth, extend trails, rescale
    void reset_view() noexcept;           // snap the view to what is visible now (double-click)
    bool has_frame() const noexcept { return has_frame_; }
    const Frame& frame() const noexcept { return shown_; }   // smoothed points, latest everything else
    // Trails, oldest first: i in [0, count).
    std::size_t trail_count() const noexcept { return trail_n_; }
    std::array<double, 2> trail(std::size_t i) const noexcept { return trail_[(trail_head_ + kTrail - trail_n_ + i) % kTrail]; }
    std::size_t deck_trail_count(int deck) const noexcept { return deck_n_[deck & 1]; }
    std::array<double, 2> deck_trail(int deck, std::size_t i) const noexcept {
        const int d = deck & 1;
        return deck_trail_[d][(deck_head_[d] + kDeckTrail - deck_n_[d] + i) % kDeckTrail];
    }
    bool path_valid() const noexcept;
    // Distances for the bars: |out - A| and |out - B| relative to |A - B| (0..1+), and the error.
    double distance_to(int deck) const noexcept;

    // --- geometry (panel coordinates) ---
    static constexpr Rect kPlot{4.0, 16.0, 214.0, 116.0};
    static constexpr Rect kBars{222.0, 18.0, 38.0, 104.0};
    static constexpr Rect kMorph{14.0, 137.0, 186.0, 10.0};
    static constexpr Rect kStrip{14.0, 151.0, 186.0, 16.0};
    std::array<double, 2> to_panel(double zx, double zy) const noexcept;
    // u in [0, 1] of the path point nearest (px, py); false if there is no path. `distance` in px.
    bool nearest_u(double px, double py, double& u, double* distance = nullptr) const noexcept;
    // u from the morph strip (a plain horizontal fader under the plot).
    static double morph_u(double px) noexcept;
    struct Bounds { double x0 = -1.0, x1 = 1.0, y0 = -1.0, y1 = 1.0; };
    const Bounds& bounds() const noexcept { return view_; }

private:
    Bounds wanted() const noexcept;

    Frame shown_{};
    bool has_frame_ = false;
    Bounds view_{};
    bool view_set_ = false;
    std::array<std::array<double, 2>, kTrail> trail_{};
    std::size_t trail_head_ = 0, trail_n_ = 0;
    std::array<std::array<std::array<double, 2>, kDeckTrail>, 2> deck_trail_{};
    std::array<std::size_t, 2> deck_head_{}, deck_n_{};
    analysis::LatentTelemetry::Basis last_basis_ = analysis::LatentTelemetry::Basis::None;
};

} // namespace xfade::host
