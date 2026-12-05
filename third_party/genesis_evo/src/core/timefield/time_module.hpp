#pragma once

// ADR-0052 (CR-017 stage 1): one band's Timefield module, the T of the band's rack: its time line with feedback and
// damping and the ADR-0019 loop stage, per channel. The band network computes the controls per frame (smoothing, motion,
// ticks) and passes them in a Frame; this holds the band's audio state and runs exactly the arithmetic the network ran
// inline before (ADR-0052: bit-identical). Real time: noexcept, bounded, allocation-free; only setCapacity allocates.

#include "core/timefield/loop_shaper.hpp"
#include "core/timefield/primitives.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace genesis::timefield {

class TimeModule {
public:
  // One frame's controls, shared by both channels.
  struct Frame {
    double delay = 0.0;    // samples (rate-limited under motion)
    double feedback = 0.0; // -0.95 .. 0.95
    double damping = 0.0;  // one-pole coefficient in the loop
    double engage = 0.0;   // ADR-0019 loop stage: 0 off, 1 on, between: its 10 ms ramp
    double latency = 0.5;  // the loop stage's wet delay (ADR-0051), read early to compensate
    double dcR = 0.0;      // loop DC blocker pole
    const LoopShape* shape = nullptr;
    std::uint32_t epoch = 0; // bumped when `shape` changes (ADAA re-evaluates its history)
  };

  // Non-real-time: both lines hold `samples` (+ the interpolation margin). Never during process().
  void setCapacity(std::size_t samples) {
    for (auto& line : line_) line = DelayLine(samples);
  }
  std::size_t capacity() const noexcept { return line_[0].capacity(); }
  void setQuality(int quality) noexcept {
    for (auto& s : loop_) s.setQuality(quality);
  }
  void resetLoop() noexcept { // ADR-0019: engaging from off starts with clear history
    loop_[0].reset();
    loop_[1].reset();
  }
  void clear() noexcept {
    for (auto& s : loop_) s.reset();
    for (auto& line : line_) line.reset();
    damping_.fill(0.0);
  }

  // Channel ch's input sample y (the band as split) -> the delayed (wet) sample, before the return EQ and the slot mix.
  double process(std::size_t ch, double y, const Frame& f) noexcept {
    DelayLine& line = line_[ch];
    double d = f.delay;
    double wet = y;
    const double e = f.engage;
    if (f.feedback != 0.0) {
      d = std::max(d, 1.0); // causal loop: at least one sample
      if (e == 0.0) {
        wet = line.read(d - 1.0);
      } else { // ADR-0019: the stage inside the loop, read early for its wet delay
        const double nl = loopWet(ch, line.read(std::max(d - 1.0 - f.latency, 0.0)), f);
        if (e == 1.0) {
          wet = nl;
        } else {
          const double raw = line.read(d - 1.0);
          wet = raw + e * (nl - raw);
        }
      }
      double& s = damping_[ch];
      s += f.damping * (wet - s);
      line.push(y + f.feedback * s);
    } else {
      line.push(y);
      if (e == 0.0) {
        if (d > 0.0) wet = line.read(d);
      } else {
        const double nl = loopWet(ch, d > f.latency ? line.read(d - f.latency) : y, f);
        if (e == 1.0) {
          wet = nl;
        } else {
          const double raw = d > 0.0 ? line.read(d) : y;
          wet = raw + e * (nl - raw);
        }
      }
    }
    return wet;
  }

private:
  // The loop stage on one channel: x is the delay read early (ADR-0019 section 2).
  double loopWet(std::size_t ch, double x, const Frame& f) noexcept {
    const bool retick = seen_[ch] != f.epoch;
    seen_[ch] = f.epoch;
    return loop_[ch].process(x, *f.shape, retick, f.dcR);
  }

  std::array<DelayLine, 2> line_;
  std::array<double, 2> damping_{};
  std::array<OversampledLoopShaperState, 2> loop_{};
  std::array<std::uint32_t, 2> seen_{}; // the epoch each channel's loop state last used
};

} // namespace genesis::timefield
