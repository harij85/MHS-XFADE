#include "device_host.hpp"

#include <algorithm>
#include <cmath>

#include "core/denormal.hpp"
#include "xfade/latent/sensitivity_io.hpp"

namespace xfade::host {

using transition::Generator;
using transition::Strategy;

transition::Strategy strategy_for_index(int index) noexcept {
    switch (static_cast<ModeIndex>(index)) {
    case ModeIndex::Rhythm: return Strategy::T01;
    case ModeIndex::Spectral: return Strategy::T02;
    case ModeIndex::Dub: return Strategy::T03;
    case ModeIndex::Off: return Strategy::None;
    case ModeIndex::Euclid: return Strategy::T04;
    default: return Strategy::Auto; // includes out-of-range values
    }
}

dsp::FaderCurve curve_for_index(int index) noexcept {
    switch (index) {
    case 0: return dsp::FaderCurve::Linear;
    case 2: return dsp::FaderCurve::Dipped;
    case 3: return dsp::FaderCurve::FastCut;
    default: return dsp::FaderCurve::EqualPower;
    }
}

const char* generator_name(Generator g) noexcept {
    switch (g) {
    case Generator::SliceResequencer: return "Slices";
    case Generator::GrooveTimbre: return "Groove";
    case Generator::Dub: return "Dub";
    default: return "None";
    }
}

DeviceHost::DeviceHost() {
    for (auto& b : in_) b.assign(kMaxVector, 0.0f);
    for (auto& b : out_) b.assign(kMaxVector, 0.0f);
    for (auto& b : fade_out_) b.assign(kMaxVector, 0.0f);
}

DeviceHost::~DeviceHost() {
    // Max has removed the object from the DSP chain before freeing it: no audio thread is running,
    // so the audio thread's engines can be freed here too.
    destroy(pending_.exchange(nullptr));
    destroy(current_);
    destroy(fading_from_);
    collect_garbage();
}

void DeviceHost::destroy(engine::XfadeEngine* e) {
    if (!e) return;
    e->stop_analysis();
    delete e;
}

engine::XfadeEngine* DeviceHost::build_engine() {
    auto* e = new engine::XfadeEngine();
    e->set_tempo_version(tempo_version_);
    e->prepare(sample_rate_, live_analysis_ ? engine::AnalysisMode::Live : engine::AnalysisMode::Offline, seed_);
    if (latent_model_) e->load_latent(*latent_model_, latent_j_.get());
    e->enable_monitor(); // the visualiser's telemetry (read-only)
    if (live_analysis_) e->start_analysis();
    return e;
}

void DeviceHost::install(engine::XfadeEngine* e) {
    // The audio thread takes engines with exchange(nullptr), so an engine handed back here was never
    // seen by it and can be freed at once.
    newest_ = e; // set before a superseded pending engine (possibly the previous newest) is freed
    destroy(pending_.exchange(e, std::memory_order_acq_rel));
    collect_garbage();
}

void DeviceHost::prepare(double sample_rate, bool live_analysis) {
    if (!(sample_rate > 0.0)) return;
    if (sample_rate == sample_rate_ && live_analysis == live_analysis_) return;
    sample_rate_ = sample_rate;
    live_analysis_ = live_analysis;
    install(build_engine());
}

bool DeviceHost::load_latent(const std::filesystem::path& dir, std::string& error) {
    try {
        if (!std::filesystem::exists(dir / "model.txt")) {
            error = "no model.txt in " + dir.string();
            return false;
        }
        auto model = std::make_unique<latent::PcaModel>(latent::PcaModel::load(dir / "model.txt"));
        std::unique_ptr<latent::Sensitivity> j;
        if (std::filesystem::exists(dir / "sensitivity.txt"))
            j = std::make_unique<latent::Sensitivity>(latent::load_sensitivity(dir / "sensitivity.txt").j);
        latent_model_ = std::move(model);
        latent_j_ = std::move(j);
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
    latent_loaded_.store(true, std::memory_order_relaxed);
    if (prepared()) install(build_engine());
    return true;
}

void DeviceHost::set_tempo_version(int version) {
    const auto v = version == 1 ? features::TempoVersion::V1 : features::TempoVersion::V2;
    if (v == tempo_version_) return;
    tempo_version_ = v;
    if (prepared()) install(build_engine());
}

void DeviceHost::unload_latent() {
    latent_model_.reset();
    latent_j_.reset();
    latent_loaded_.store(false, std::memory_order_relaxed);
    if (prepared()) install(build_engine());
}

void DeviceHost::collect_garbage() {
    engine::XfadeEngine* e = nullptr;
    while (retired_.try_pop(e)) destroy(e);
}

bool DeviceHost::poll_status(Status& out) { return status_.read(out); }

bool DeviceHost::poll_telemetry(analysis::LatentTelemetry& out) { return newest_ && newest_->read_telemetry(out); }

void DeviceHost::set_position(float u) noexcept {
    position_.store(std::isfinite(u) ? std::clamp(u, 0.0f, 1.0f) : 0.0f, std::memory_order_relaxed);
}

void DeviceHost::set_transport(double ppq, double bpm, double ticks) noexcept {
    if (!(ppq > 0.0) || !std::isfinite(bpm) || !std::isfinite(ticks)) return;
    transport_bpm_.store(bpm, std::memory_order_relaxed);
    transport_beats_.store(ticks / ppq, std::memory_order_relaxed);
    transport_seq_.fetch_add(1, std::memory_order_release);
}

void DeviceHost::set_latent_depth(float d) noexcept {
    latent_depth_.store(std::isfinite(d) ? std::clamp(d, 0.0f, 1.0f) : 0.0f, std::memory_order_relaxed);
}

void DeviceHost::set_latent_excursion(float e) noexcept {
    excursion_.store(std::isfinite(e) ? std::clamp(e, 0.0f, 1.0f) : 0.0f, std::memory_order_relaxed);
}

void DeviceHost::set_grain_adr(float attack_ms, float decay_ms, float release, float body) noexcept {
    grain_attack_.store(attack_ms, std::memory_order_relaxed);
    grain_decay_.store(decay_ms, std::memory_order_relaxed);
    grain_release_.store(release, std::memory_order_relaxed);
    grain_body_.store(body, std::memory_order_relaxed);
    grain_seq_.fetch_add(1, std::memory_order_release);
}

void DeviceHost::apply_controls(engine::XfadeEngine& e, Applied& a, bool force) noexcept {
    const float position = position_.load(std::memory_order_relaxed);
    const int curve = curve_.load(std::memory_order_relaxed), mode = mode_.load(std::memory_order_relaxed);
    const int adaptive = adaptive_.load(std::memory_order_relaxed), latent = latent_on_.load(std::memory_order_relaxed);
    const float depth = latent_depth_.load(std::memory_order_relaxed);
    const std::uint32_t kills = kills_.load(std::memory_order_relaxed), aborts = aborts_.load(std::memory_order_relaxed);
    const int cont = continuation_.load(std::memory_order_relaxed), cmode = continuation_mode_.load(std::memory_order_relaxed);
    const int grid = live_grid_.load(std::memory_order_relaxed);
    const std::uint32_t transport = transport_seq_.load(std::memory_order_acquire);
    if (force || cont != a.continuation) e.set_continuation(cont != 0);
    if (force || cmode != a.continuation_mode)
        e.set_continuation_mode(cmode == 1 ? generate::Continuation::Mode::Granular : generate::Continuation::Mode::Neural);
    if (force || grid != a.live_grid) e.set_external_grid(grid != 0);
    const int memory = memory_.load(std::memory_order_relaxed);
    const float variation = variation_.load(std::memory_order_relaxed);
    if (force || memory != a.memory)
        e.set_continuation_memory(memory == 1 ? generate::Continuation::Memory::Recycle : generate::Continuation::Memory::Keep);
    if (force || variation != a.variation) e.set_continuation_variation(variation);
    const int dub_version = dub_version_.load(std::memory_order_relaxed);
    const float dub_space = dub_space_.load(std::memory_order_relaxed);
    if (force || dub_version != a.dub_version) e.set_dub_version(dub_version);
    if (force || dub_space != a.dub_space) e.set_dub_space(dub_space);
    if (force || transport != a.transport)
        e.set_transport(transport_bpm_.load(std::memory_order_relaxed), transport_beats_.load(std::memory_order_relaxed));
    const std::uint32_t grain_adr = grain_seq_.load(std::memory_order_acquire);
    const float grain_neural = grain_neural_.load(std::memory_order_relaxed);
    if (force || grain_adr != a.grain_adr)
        e.set_grain_adr(grain_attack_.load(std::memory_order_relaxed), grain_decay_.load(std::memory_order_relaxed),
                        grain_release_.load(std::memory_order_relaxed), grain_body_.load(std::memory_order_relaxed));
    if (force || grain_neural != a.grain_neural) e.set_grain_neural(grain_neural);
    if (force || position != a.position) e.set_fader_position(position);
    if (force || curve != a.curve) e.set_curve(curve_for_index(curve));
    if (force || mode != a.mode) e.set_strategy(strategy_for_index(mode));
    if (force || adaptive != a.adaptive) e.set_adaptive(adaptive != 0);
    if (force || latent != a.latent) e.set_latent_enabled(latent != 0);
    if (force || depth != a.latent_depth) e.set_latent_depth(depth);
    const int trajectory = trajectory_.load(std::memory_order_relaxed);
    const float excursion = excursion_.load(std::memory_order_relaxed);
    if (force || trajectory != a.trajectory)
        e.set_latent_trajectory(trajectory == 1 ? latent::Trajectory::DJInformed : latent::Trajectory::Linear);
    if (force || excursion != a.excursion) e.set_latent_excursion(excursion);
    const int hint = tempo_hint_.load(std::memory_order_relaxed), euclid = euclid_auto_.load(std::memory_order_relaxed);
    if (force || hint != a.tempo_hint) e.set_tempo_hint(hint != 0);
    if (force || euclid != a.euclid_auto) e.set_t04_in_auto(euclid != 0);
    // Kill and abort are momentary: act on presses since the last block (not on a forced re-apply).
    if (!force && kills != a.kills) e.kill_bridge();
    if (!force && aborts != a.aborts) e.abort();
    a = {position, curve, mode, adaptive, latent, depth, kills, aborts, cont, cmode, grid, memory, variation, transport,
         trajectory, excursion, hint, euclid, dub_version, dub_space, grain_adr, grain_neural};
}

void DeviceHost::process(const double* const* ins, double* const* outs, std::size_t frames) noexcept {
    genesis::ScopedFlushToZero ftz;

    // Take a freshly built engine, but only between swaps: a new one waits while a fade is running.
    if (!fading_from_) {
        if (auto* next = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
            if (current_) {
                fading_from_ = current_;
                applied_fading_ = applied_current_;
                fade_pos_ = 0;
                fade_len_ = std::max<std::size_t>(1, static_cast<std::size_t>(kSwapMs * 1e-3 * sample_rate_));
            }
            current_ = next;
            apply_controls(*current_, applied_current_, true);
        }
    }

    if (!current_) {
        for (std::size_t i = 0; i < frames; ++i) outs[0][i] = outs[1][i] = 0.0;
        return;
    }

    for (std::size_t offset = 0; offset < frames; offset += kMaxVector) {
        const std::size_t n = std::min(kMaxVector, frames - offset);
        for (int c = 0; c < 4; ++c)
            for (std::size_t i = 0; i < n; ++i) in_[c][i] = static_cast<float>(ins[c][offset + i]);

        apply_controls(*current_, applied_current_, false);
        current_->process(in_[0].data(), in_[1].data(), in_[2].data(), in_[3].data(), out_[0].data(), out_[1].data(), n);

        if (fading_from_) {
            apply_controls(*fading_from_, applied_fading_, false);
            fading_from_->process(in_[0].data(), in_[1].data(), in_[2].data(), in_[3].data(), fade_out_[0].data(),
                                  fade_out_[1].data(), n);
            for (std::size_t i = 0; i < n; ++i) {
                const float t = fade_pos_ < fade_len_ ? static_cast<float>(fade_pos_) / static_cast<float>(fade_len_) : 1.0f;
                if (fade_pos_ < fade_len_) ++fade_pos_;
                for (int c = 0; c < 2; ++c) out_[c][i] = t * out_[c][i] + (1.0f - t) * fade_out_[c][i];
            }
            if (fade_pos_ >= fade_len_ && retired_.try_push(fading_from_)) {
                fading_from_ = nullptr;
                swaps_.fetch_add(1, std::memory_order_relaxed);
            }
        }

        for (std::size_t i = 0; i < n; ++i) {
            outs[0][offset + i] = out_[0][i];
            outs[1][offset + i] = out_[1][i];
        }
        publish_status(n);
    }
}

void DeviceHost::publish_status(std::size_t frames) noexcept {
    const auto m = current_->mixer().take_meters();
    min_limiter_gain_ = std::min(min_limiter_gain_, m.min_limiter_gain);
    output_peak_ = std::max(output_peak_, m.output_peak);
    input_peak_a_ = std::max(input_peak_a_, m.input_peak_a);
    input_peak_b_ = std::max(input_peak_b_, m.input_peak_b);
    if (status_countdown_ > frames) {
        status_countdown_ -= frames;
        return;
    }
    status_countdown_ = static_cast<std::size_t>(sample_rate_ / kStatusHz);
    const auto& d = current_->diagnostics();
    Status s;
    s.state = d.state;
    s.strategy = d.strategy;
    s.generator = d.generator;
    s.bridge_gain = current_->mixer().bridge_effective_gain();
    s.limiter_gr_db = static_cast<float>(-20.0 * std::log10(std::max(min_limiter_gain_, 1e-6)));
    s.output_peak_db = 20.0f * std::log10(std::max(output_peak_, 1e-6f));
    s.input_a_db = 20.0f * std::log10(std::max(input_peak_a_, 1e-6f));
    s.input_b_db = 20.0f * std::log10(std::max(input_peak_b_, 1e-6f));
    s.latent_weight = d.latent_weight;
    s.latent_loaded = latent_loaded_.load(std::memory_order_relaxed);
    s.bridge_killed = current_->bridge_killed();
    s.swaps = swaps_.load(std::memory_order_relaxed);
    s.continuation = d.continuation;
    s.predictor = current_->continuation_model().active_predictor(0);
    if (d.continuation[1] == generate::Continuation::State::Generating) s.predictor = current_->continuation_model().active_predictor(1);
    status_.write(s);
    min_limiter_gain_ = 1.0;
    output_peak_ = 0.0f;
    input_peak_a_ = input_peak_b_ = 0.0f;
}

} // namespace xfade::host
