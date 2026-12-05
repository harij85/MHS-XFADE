#pragma once

// ADR-0054 (CR-017 stage 3): a band's Space module, the S of the band's rack. Its own SpaceField (ADR-0045: predelay, early
// taps, diffusers, FDN) with the controls the global Space has - mix, size, decay, damping, crossover, diffusion, early,
// predelay, lines, width and the return EQ (ADR-0048) - separate from the global Space (CR-017 D3). The slot law is the
// rack's: out = x + mix (wet - x). A size or line-count change crossfades the slot to dry, reconfigures, and fades back
// (the global Space's gate, here towards dry so the band never dips). Controls glide per control tick with the global
// Space's smoothing times (log for decay, crossover, EQ frequency and Q). Real time: noexcept, bounded, allocation-free;
// only reserve() allocates.

#include "core/smoother.hpp"
#include "core/timefield/return_eq.hpp"
#include "core/timefield/space_field.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace genesis::timefield {

class SpaceModule {
public:
  enum Control : int { Mix, Size, Decay, Damping, Crossover, Diffusion, EarlyDb, PredelayMs, Lines, Width, EqType, EqHz, EqDb, EqQ, kControls };
  static constexpr std::array<double, kControls> kDefaults{0.5, 1.0, 2.5, 0.5, 2000.0, 0.7, -6.0, 10.0, 1.0, 1.0, 0.0, 1000.0, 0.0, 0.707};

  // Non-real-time: the field's lines at this rate. Never during process().
  bool reserve(double sampleRate) noexcept { return field_.reserve(sampleRate); }

  void prepare(double sampleRate, std::uint32_t tickSamples) noexcept {
    fs_ = sampleRate;
    field_.prepare(sampleRate);
    for (auto& e : eq_) e.prepare(sampleRate);
    mix_.prepare(0.020, sampleRate);
    gateStep_ = 1.0 / (0.020 * sampleRate);
    const auto keep = [&](double tauS) { return std::exp(-static_cast<double>(tickSamples) / (tauS * sampleRate)); };
    keep50_ = keep(0.050);
    keep20_ = keep(0.020);
    snap();
  }

  void set(int control, double value, bool snapNow) noexcept {
    if (control < 0 || control >= kControls || !std::isfinite(value)) return;
    target_[static_cast<std::size_t>(control)] = value;
    if (snapNow) snap();
  }
  double value(int control) const noexcept { return target_[static_cast<std::size_t>(control)]; }

  // A clean field (entering a band's rack, or the network's tail snap).
  void clear() noexcept {
    field_.reset();
    for (auto& e : eq_) e.reset();
    gate_ = 1.0;
    pending_ = false;
    if (settings_.lines != wanted_.lines || settings_.size != wanted_.size) {
      settings_ = wanted_;
      field_.configure(settings_);
    }
  }

  // Control rate: glide the controls; decay, damping and crossover reconfigure the loss only (lengths stay); a size or
  // line-count change is left to process(), which fades to dry first.
  void tick() noexcept {
    const auto glide = [](double& v, double target, double keep) { v = target + (v - target) * keep; };
    glide(decayLog2_, std::log2(target_[Decay]), keep50_);
    glide(damping_, target_[Damping], keep50_);
    glide(crossLog2_, std::log2(target_[Crossover]), keep50_);
    glide(diffusion_, target_[Diffusion], keep50_);
    glide(earlyDb_, target_[EarlyDb], keep20_);
    glide(predelayMs_, target_[PredelayMs], keep50_);
    glide(width_, target_[Width], keep20_);
    glide(eqHzLog2_, std::log2(target_[EqHz]), keep20_);
    glide(eqDb_, target_[EqDb], keep20_);
    glide(eqQLog2_, std::log2(target_[EqQ]), keep20_);
    if (std::abs(eqDb_ - target_[EqDb]) < 1e-9) eqDb_ = target_[EqDb]; // lands exactly (0 dB: off)
    mix_.setTarget(target_[Mix]);
    controls();
  }

  // One frame of the slot: (l, r) -> x + mix gate (wet - x).
  void process(double& l, double& r) noexcept {
    const double s = mix_.next();
    if (pending_) {
      gate_ = std::max(0.0, gate_ - gateStep_);
      if (gate_ == 0.0) {
        settings_ = wanted_;
        field_.configure(settings_);
        field_.reset();
        pending_ = false;
      }
    } else if (gate_ < 1.0) {
      gate_ = std::min(1.0, gate_ + gateStep_);
    }
    const auto o = field_.process(l, r, predelay_);
    double wl = early_ * o.earlyL + o.lateL, wr = early_ * o.earlyR + o.lateR;
    if (width_ != 1.0) { // mid / side: width 0 is mono
      const double mid = 0.5 * (wl + wr), side = 0.5 * (wl - wr) * width_;
      wl = mid + side;
      wr = mid - side;
    }
    if (eqOn_) {
      wl = eq_[0].process(wl);
      wr = eq_[1].process(wr);
    }
    const double g = s * gate_;
    l += g * (wl - l);
    r += g * (wr - r);
  }

private:
  void snap() noexcept {
    decayLog2_ = std::log2(target_[Decay]);
    damping_ = target_[Damping];
    crossLog2_ = std::log2(target_[Crossover]);
    diffusion_ = target_[Diffusion];
    earlyDb_ = target_[EarlyDb];
    predelayMs_ = target_[PredelayMs];
    width_ = target_[Width];
    eqHzLog2_ = std::log2(target_[EqHz]);
    eqDb_ = target_[EqDb];
    eqQLog2_ = std::log2(target_[EqQ]);
    mix_.snapTo(target_[Mix]);
    controls();
    settings_ = wanted_;
    field_.configure(settings_);
    pending_ = false;
    gate_ = 1.0;
  }

  void controls() noexcept {
    field_.setDiffusion(diffusion_);
    early_ = earlyDb_ <= -60.0 ? 0.0 : std::pow(10.0, earlyDb_ / 20.0);
    predelay_ = predelayMs_ * 1e-3 * fs_;
    wanted_ = {target_[Lines] >= 0.5 ? 8 : 4, target_[Size], std::exp2(decayLog2_), damping_, std::exp2(crossLog2_)};
    if (wanted_.lines != settings_.lines || wanted_.size != settings_.size) {
      pending_ = true; // process() fades to dry, reconfigures and returns
    } else if (!pending_ && (wanted_.t60Seconds != settings_.t60Seconds || wanted_.damping != settings_.damping ||
                             wanted_.crossoverHz != settings_.crossoverHz)) {
      settings_ = wanted_;
      field_.configure(settings_);
    }
    const bool wasOn = eqOn_;
    eqOn_ = eqDb_ != 0.0 || !(eq_[0].bypassed() && eq_[1].bypassed());
    if (eqOn_) {
      if (!wasOn)
        for (auto& e : eq_) e.reset();
      for (auto& e : eq_)
        e.set(static_cast<ReturnEq::Type>(std::clamp(static_cast<int>(std::lround(target_[EqType])), 0, 2)), std::exp2(eqHzLog2_), eqDb_,
              std::exp2(eqQLog2_));
    }
  }

  SpaceField field_;
  std::array<ReturnEqFader, 2> eq_{};
  OnePoleSmoother mix_;
  std::array<double, kControls> target_ = kDefaults;
  FeedbackDelayNetwork::Settings settings_{}, wanted_{};
  double fs_ = 48000.0, keep50_ = 0.0, keep20_ = 0.0, gate_ = 1.0, gateStep_ = 0.0;
  double decayLog2_ = 0.0, damping_ = 0.5, crossLog2_ = 0.0, diffusion_ = 0.7, earlyDb_ = -6.0, predelayMs_ = 10.0, width_ = 1.0;
  double eqHzLog2_ = 0.0, eqDb_ = 0.0, eqQLog2_ = 0.0;
  double early_ = 0.0, predelay_ = 0.0;
  bool pending_ = false, eqOn_ = false;
};

} // namespace genesis::timefield
