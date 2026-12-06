#include "xfade/analysis/latent_monitor.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "xfade/analysis/analyzer.hpp"

namespace xfade::analysis {

void LatentMonitor::configure(double sample_rate, const latent::PcaModel* model, const LatentSettings& settings,
                              const generate::ContinuationModel* continuation) noexcept {
    sample_rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    model_ = model && model->valid() ? model : nullptr;
    settings_ = &settings;
    continuation_ = continuation;
    if (model_) model_shape_.configure(*model_);
    const double frames_per_s = sample_rate_ / static_cast<double>(features::kHopSize);
    row_every_ = std::max(1u, static_cast<unsigned>(std::lround(frames_per_s / latent::ViewMap::kRowHz)));
    refit_every_ = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::lround(frames_per_s * kRefitS)));
    row_countdown_ = {};
    frame_count_ = 0;
    // The first fit as soon as a deck has enough rows: the countdown starts at kMinRows' worth.
    frames_since_fit_ = 0;
    heard_ = {};
    pending_a_ = {};
    pending_next_ = 0;
    view_.clear();
}

void LatentMonitor::on_frame(const features::FeatureFrame& f) noexcept {
    const std::size_t src = std::min<std::size_t>(f.source, 2);
    if (src == 2) {
        if (f.signal_present) {
            std::copy(f.values.begin(), f.values.end(), latest_[2].begin());
            heard_[2] = true;
        }
        return;
    }
    // The display-only map keeps ~10 rows/s of each deck while it has signal (no pair model needed).
    if (!model_ && f.signal_present) {
        if (row_countdown_[src] == 0) {
            latent::FeatureVector row;
            std::copy(f.values.begin(), f.values.end(), row.begin());
            view_.add(static_cast<int>(src), row);
            row_countdown_[src] = row_every_;
        }
        --row_countdown_[src];
    }
    if (src == 0) {
        // Hold A's frame until B's frame of the same position arrives (A is analysed first).
        PendingFrame& p = pending_a_[pending_next_];
        pending_next_ = (pending_next_ + 1) % kPendingA;
        p.position = f.position;
        p.signal = f.signal_present;
        std::copy(f.values.begin(), f.values.end(), p.values.begin());
        return;
    }
    // Deck B's frame: pair it with A's frame of the same position (or the newest earlier one).
    if (f.signal_present) {
        std::copy(f.values.begin(), f.values.end(), latest_[1].begin());
        heard_[1] = true;
    }
    const PendingFrame* match = nullptr;
    for (const auto& p : pending_a_)
        if (p.position <= f.position && (!match || p.position > match->position)) match = &p;
    if (match && match->position > 0 && match->signal) {
        latest_[0] = match->values;
        heard_[0] = true;
    }

    // Deck frames are the clock: refit the display-only map now and then, publish every third frame.
    if (!model_ && ++frames_since_fit_ >= refit_every_ && (view_.rows(0) >= latent::ViewMap::kMinRows ||
                                                          view_.rows(1) >= latent::ViewMap::kMinRows)) {
        frames_since_fit_ = 0;
        const auto t0 = std::chrono::steady_clock::now();
        if (view_.fit()) view_shape_.configure(view_);
        last_fit_us_ = static_cast<float>(
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
        max_fit_us_ = std::max(max_fit_us_, static_cast<double>(last_fit_us_));
    } else if (!model_ && !view_.valid() && (view_.rows(0) >= latent::ViewMap::kMinRows ||
                                            view_.rows(1) >= latent::ViewMap::kMinRows)) {
        // First map: don't wait a whole refit period once there is enough to show.
        frames_since_fit_ = refit_every_;
    }
    if (++frame_count_ % kEveryFrames == 0) publish(f.position);
}

void LatentMonitor::publish(std::uint64_t position) noexcept {
    LatentTelemetry t;
    t.seq = ++seq_;
    t.position = position;
    const float u = std::clamp(settings_->fader.load(std::memory_order_relaxed), 0.0f, 1.0f);
    const int outgoing = settings_->outgoing.load(std::memory_order_relaxed) == 1 ? 1 : 0;
    const auto trajectory = static_cast<latent::Trajectory>(settings_->trajectory.load(std::memory_order_relaxed));
    const float excursion = settings_->excursion.load(std::memory_order_relaxed);
    t.u = u;
    t.outgoing = static_cast<std::uint8_t>(outgoing);
    t.trajectory = static_cast<std::uint8_t>(trajectory);
    t.excursion = std::isfinite(excursion) ? std::clamp(excursion, 0.0f, 1.0f) : 0.0f;
    t.flags = static_cast<std::uint8_t>((heard_[0] ? LatentTelemetry::kHeardA : 0) |
                                        (heard_[1] ? LatentTelemetry::kHeardB : 0) |
                                        (heard_[2] ? LatentTelemetry::kHeardOut : 0) |
                                        (settings_->enabled.load(std::memory_order_relaxed) ? LatentTelemetry::kLatentOn : 0));

    const latent::TrajectoryShape* shape = nullptr;
    latent::LatentVector za{}, zb{}, zo{}, zt{};
    std::size_t k = 0;
    if (model_) {
        t.basis = LatentTelemetry::Basis::Model;
        shape = &model_shape_;
        k = model_->k();
        model_->project(latest_[0], za);
        model_->project(latest_[1], zb);
        model_->project(latest_[2], zo);
        for (std::size_t c = 0; c < 2; ++c) t.explained[c] = static_cast<float>(model_->explained_variance(c));
    } else if (view_.valid()) {
        t.basis = LatentTelemetry::Basis::View;
        shape = &view_shape_;
        k = view_.k();
        view_.project(latest_[0], za);
        view_.project(latest_[1], zb);
        view_.project(latest_[2], zo);
        for (std::size_t c = 0; c < 2; ++c) t.explained[c] = static_cast<float>(view_.explained_variance(c));
    }
    if (shape) {
        shape->target(za, zb, u, outgoing, trajectory, t.excursion, zt);
        for (std::size_t i = 0; i < LatentTelemetry::kPathPoints; ++i) {
            latent::LatentVector zp{};
            shape->target(za, zb, static_cast<float>(i) / static_cast<float>(LatentTelemetry::kPathPoints - 1), outgoing,
                          trajectory, t.excursion, zp);
            t.path[i][0] = zp[0];
            t.path[i][1] = zp[1];
        }
        double e = 0.0;
        if (heard_[2])
            for (std::size_t c = 0; c < k; ++c) e += static_cast<double>(zt[c] - zo[c]) * (zt[c] - zo[c]);
        t.tracking_error = static_cast<float>(std::sqrt(e));
        for (std::size_t c = 0; c < 2; ++c) {
            t.a[c] = za[c];
            t.b[c] = zb[c];
            t.out[c] = zo[c];
            t.target[c] = zt[c];
        }
    }
    if (continuation_) {
        for (int d = 0; d < 2; ++d) {
            const generate::RingView r = continuation_->ring_view(d);
            t.ring_held[d] = r.held;
            t.ring_generated[d] = r.generated;
            t.ring_choice[d] = r.choice;
        }
    }
    t.view_rows[0] = static_cast<std::uint32_t>(view_.rows(0));
    t.view_rows[1] = static_cast<std::uint32_t>(view_.rows(1));
    t.view_fits = static_cast<std::uint32_t>(view_.fits());
    t.view_fit_us = last_fit_us_;
    out_.write(t);
}

} // namespace xfade::analysis
