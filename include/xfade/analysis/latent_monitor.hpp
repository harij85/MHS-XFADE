#pragma once

// LatentMonitor — what the latent visualiser (xfade.latent) draws, computed on the analysis worker.
//
// Every third deck-B listener frame (~31 Hz at 48 kHz) it projects the A and B frames of that same
// position (A's are held briefly until B's arrive, so neither deck is a frame behind: a percussive track
// moves a lot in one frame) and the latest output frame into a 2-D plane and publishes one fixed-size LatentTelemetry through a TripleBuffer; the
// Max main thread reads the newest (DeviceHost::poll_telemetry). Nothing here is ever read by the
// audio thread or by anything that shapes the audio: the monitor only reads (features, settings,
// the continuation table) and writes its own telemetry. Removing it changes no sample (tested).
//
// Which plane (the "basis"):
//   Model  a pair model is loaded: its first two components — the space that steers the audio. The
//          target and path come from the same TrajectoryShape the LatentController steers towards,
//          and are drawn whether or not the layer is on and also at the fader's ends (the controller
//          itself only runs mid-fade with the layer on).
//   View   no model: the display-only ViewMap, refitted every kRefitS from the last ~60 s of both decks.
//          It never steers anything (user decision, 2026-12-06).
//   None   neither yet (no model, and less than ViewMap::kMinRows of either deck).
//
// Direction-free: the target and path are measured from the outgoing deck (Trajectory), so a mirrored
// transition draws the mirrored picture.
//
// Real-time safety: on_frame() runs on the worker (or inline in offline mode) and makes no allocation;
// a refit is bounded (ViewMap). read() is for exactly one reader thread.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

#include "xfade/features/feature_schema.hpp"
#include "xfade/generate/continuation_model.hpp"
#include "xfade/latent/pca_model.hpp"
#include "xfade/latent/trajectory.hpp"
#include "xfade/latent/view_map.hpp"
#include "xfade/rt/triple_buffer.hpp"

namespace xfade::analysis {

struct LatentSettings;

struct LatentTelemetry {
    static constexpr std::size_t kPathPoints = 17;   // the trajectory at u = 0, 1/16, ..., 1
    enum class Basis : std::uint8_t { None, Model, View };
    enum Flags : std::uint8_t { kHeardA = 1, kHeardB = 2, kHeardOut = 4, kLatentOn = 8 };

    std::uint64_t seq = 0;          // update counter
    std::uint64_t position = 0;     // engine sample clock of the A/B frames drawn
    Basis basis = Basis::None;
    std::uint8_t outgoing = 0;      // the deck the transition leaves
    std::uint8_t trajectory = 0;    // latent::Trajectory
    std::uint8_t flags = 0;
    float u = 0.0f;                 // fader position
    float excursion = 0.0f;         // excursion amount in use
    float tracking_error = 0.0f;    // |z_target - z_out| over the basis's components (0 if no output)
    float explained[2]{};           // share of variance on each plotted axis
    float a[2]{}, b[2]{}, out[2]{}, target[2]{};
    float path[kPathPoints][2]{};
    std::uint64_t ring_held[2]{}, ring_generated[2]{};   // generate::RingView bins per deck
    float ring_choice[2]{-1.0f, -1.0f};
    std::uint32_t view_rows[2]{};   // rows the ViewMap holds per deck
    std::uint32_t view_fits = 0;
    float view_fit_us = 0.0f;       // duration of the last ViewMap fit (worker CPU, measured)
};
static_assert(std::is_trivially_copyable_v<LatentTelemetry>);

class LatentMonitor {
public:
    static constexpr unsigned kEveryFrames = 3;   // deck frames per update: 93.75 / 3 = ~31 Hz at 48 kHz
    static constexpr std::size_t kPendingA = 16;  // deck-A frames held until B's frame of the same position
    static constexpr double kRefitS = 5.0;

    // Control thread, before analysis starts. `model` (may be null) and `continuation` (may be null)
    // must outlive the monitor; `settings` is read with relaxed atomics.
    void configure(double sample_rate, const latent::PcaModel* model, const LatentSettings& settings,
                   const generate::ContinuationModel* continuation) noexcept;

    // Worker: every listener frame (A = 0, B = 1, output = 2).
    void on_frame(const features::FeatureFrame& f) noexcept;

    // Exactly one reader thread (the Max main thread): the newest telemetry, if any since the last read.
    bool read(LatentTelemetry& out) noexcept { return out_.read(out); }

    // Diagnostics (worker-owned; read after the worker stopped, or in offline mode).
    std::uint64_t updates() const noexcept { return seq_; }
    double max_fit_us() const noexcept { return max_fit_us_; }
    const latent::ViewMap& view() const noexcept { return view_; }

private:
    void publish(std::uint64_t position) noexcept;

    double sample_rate_ = 48000.0;
    const latent::PcaModel* model_ = nullptr;
    const LatentSettings* settings_ = nullptr;
    const generate::ContinuationModel* continuation_ = nullptr;
    latent::TrajectoryShape model_shape_, view_shape_;
    latent::ViewMap view_;

    std::array<latent::FeatureVector, 3> latest_{};
    struct PendingFrame {
        std::uint64_t position = 0;
        bool signal = false;
        latent::FeatureVector values{};
    };
    std::array<PendingFrame, kPendingA> pending_a_{};
    std::size_t pending_next_ = 0;
    std::array<bool, 3> heard_{};
    std::array<unsigned, 2> row_countdown_{};
    unsigned row_every_ = 9, frame_count_ = 0;
    std::uint64_t refit_every_ = 469, frames_since_fit_ = 0;
    std::uint64_t seq_ = 0;
    float last_fit_us_ = 0.0f;
    double max_fit_us_ = 0.0;
    rt::TripleBuffer<LatentTelemetry> out_;
};

} // namespace xfade::analysis
