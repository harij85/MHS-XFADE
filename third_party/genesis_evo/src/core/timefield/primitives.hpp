#pragma once

// Timefield primitives (ADR-0010 §P, ADR-0015): small, independently tested building blocks shared
// by the instrument family. All noexcept, allocation-free in process, double precision state.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace genesis::timefield {

// Second-order section, transposed direct form II. Coefficients normalised by a0.
struct BiquadCoefficients {
  double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
};

struct Biquad {
  double z1 = 0.0, z2 = 0.0;
  double process(double x, const BiquadCoefficients& c) noexcept {
    const double y = c.b0 * x + z1;
    z1 = c.b1 * x - c.a1 * y + z2;
    z2 = c.b2 * x - c.a2 * y;
    return y;
  }
  void reset() noexcept { z1 = z2 = 0.0; }
};

// Butterworth (Q = 1/sqrt 2) low pass, high pass and allpass at fc, all bilinear transforms of the
// same prewarped analog prototype 1/(s^2 + sqrt2 s + 1). Because the mapping is shared, the analog
// identity LP^2 + HP^2 = AP (the Linkwitz-Riley 4th-order sum) holds for the digital sections too.
enum class Section : std::uint8_t { LowPass, HighPass, AllPass };

inline BiquadCoefficients butterworth(Section kind, double fc, double sampleRate) noexcept {
  const double w0 = 2.0 * std::numbers::pi * fc / sampleRate;
  const double cw = std::cos(w0), alpha = std::sin(w0) / (2.0 * std::numbers::sqrt2 / 2.0); // sin / (2Q), Q = 1/sqrt2
  const double a0 = 1.0 + alpha;
  BiquadCoefficients c;
  switch (kind) {
    case Section::LowPass:
      c.b0 = (1.0 - cw) / 2.0, c.b1 = 1.0 - cw, c.b2 = (1.0 - cw) / 2.0;
      break;
    case Section::HighPass:
      c.b0 = (1.0 + cw) / 2.0, c.b1 = -(1.0 + cw), c.b2 = (1.0 + cw) / 2.0;
      break;
    case Section::AllPass:
      c.b0 = 1.0 - alpha, c.b1 = -2.0 * cw, c.b2 = 1.0 + alpha;
      break;
  }
  c.b0 /= a0, c.b1 /= a0, c.b2 /= a0;
  c.a1 = -2.0 * cw / a0;
  c.a2 = (1.0 - alpha) / a0;
  return c;
}

// First-order allpass (c + z^-1) / (1 + c z^-1): unity magnitude, phase lag rising from 0 at DC to
// 180 degrees at Nyquist. As c -> 1 it tends smoothly to the identity.
struct Allpass1 {
  double x1 = 0.0, y1 = 0.0;
  double process(double x, double c) noexcept {
    const double y = c * x + x1 - c * y1;
    x1 = x;
    y1 = y;
    return y;
  }
  void reset() noexcept { x1 = y1 = 0.0; }
};

// Coefficient giving a phase lag of theta (radians, 0 < theta < pi) at frequency f: the corner
// frequency fc satisfies theta = 2 atan(tan(pi f / fs) / tan(pi fc / fs)) (bilinear transform).
// theta -> 0 gives c -> 1 (identity).
inline double allpass1ForLag(double theta, double f, double sampleRate) noexcept {
  const double t = std::tan(std::numbers::pi * f / sampleRate) / std::tan(theta / 2.0);
  return (t - 1.0) / (t + 1.0);
}

// Fractional delay line: fixed capacity chosen at construction (never in process), float storage,
// third-order Lagrange interpolation over four neighbouring samples (exact at integer delays).
class DelayLine {
public:
  explicit DelayLine(std::size_t capacity = 0) : buffer_(capacity + 4, 0.0f) {}

  std::size_t capacity() const noexcept { return buffer_.size() - 4; }
  // Logical reset: no multi-megabyte clear on the audio thread (ADR-0043).
  void reset() noexcept { write_ = 0; valid_ = 0; }
  void push(double x) noexcept {
    write_ = write_ + 1 == buffer_.size() ? 0 : write_ + 1;
    buffer_[write_] = static_cast<float>(x);
    if (valid_ < buffer_.size()) ++valid_;
  }
  // The sample pushed `delay` samples ago (0 = the newest), delay in [0, capacity].
  double read(double delay) const noexcept {
    const double d = std::clamp(delay, 0.0, static_cast<double>(capacity()));
    const auto i = static_cast<std::size_t>(d);
    const double frac = d - static_cast<double>(i);
    if (frac == 0.0) return at(i);
    // Codex audit F02 (codex-revision c9f7c62): the one-sided cubic below one sample has gain > 1 and destabilises short
    // feedback loops; a convex read is passive. Centred cubic reads (one sample and beyond) are unchanged.
    if (i == 0) return (1.0 - frac) * at(0) + frac * at(1);
    // Nodes base..base+3 around d (base = i - 1 when possible, so d sits between nodes 1 and 2).
    const std::size_t base = i >= 1 ? i - 1 : 0;
    const double t = d - static_cast<double>(base); // in [1, 2) normally, [0, 1) at the start
    const double y0 = at(base), y1 = at(base + 1), y2 = at(base + 2), y3 = at(base + 3);
    const double l0 = -(t - 1.0) * (t - 2.0) * (t - 3.0) / 6.0;
    const double l1 = t * (t - 2.0) * (t - 3.0) / 2.0;
    const double l2 = -t * (t - 1.0) * (t - 3.0) / 2.0;
    const double l3 = t * (t - 1.0) * (t - 2.0) / 6.0;
    return l0 * y0 + l1 * y1 + l2 * y2 + l3 * y3;
  }

private:
  double at(std::size_t back) const noexcept {
    if (back >= valid_) return 0.0;
    const std::size_t n = buffer_.size();
    return buffer_[write_ >= back ? write_ - back : write_ + n - back];
  }
  std::vector<float> buffer_;
  std::size_t write_ = 0;
  std::size_t valid_ = 0;
};

} // namespace genesis::timefield
