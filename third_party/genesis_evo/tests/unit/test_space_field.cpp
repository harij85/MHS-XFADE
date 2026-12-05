// SpaceField stage 3 (ADR-0045): early taps, allpass diffusion, and the separation of early and late. Category A.

#include "core/timefield/space_field.hpp"
#include "support/check.hpp"

#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using genesis::timefield::FeedbackDelayNetwork;
using genesis::timefield::SpaceField;

namespace {
constexpr double kFs = 48000.0;
SpaceField make(double size, double t60, double diffusion, int lines = 8) {
  SpaceField f;
  CHECK(f.reserve(kFs));
  f.configure({lines, size, t60, 1.0, 2000.0});
  f.setDiffusion(diffusion);
  f.reset();
  return f;
}
} // namespace

GENESIS_TEST("space field: early taps land at their whole-sample times with unit power, scale with size, and end by the last tap") {
  for (double size : {1.0, 2.0, 0.5}) {
    SpaceField f = make(size, 2.0, 0.7);
    std::vector<double> el(static_cast<std::size_t>(0.2 * kFs)), er(el.size()), ll(el.size());
    for (std::size_t n = 0; n < el.size(); ++n) {
      const auto o = f.process(n == 0 ? 1.0 : 0.0, n == 0 ? 1.0 : 0.0, 0.0);
      el[n] = o.earlyL, er[n] = o.earlyR, ll[n] = o.lateL;
    }
    bool exact = true;
    double powerL = 0.0, powerR = 0.0;
    int nonzero = 0;
    for (std::size_t k = 0; k < SpaceField::kTaps; ++k) {
      const auto tl = static_cast<std::size_t>(std::round(SpaceField::kTapMs[0][k] * size * 1e-3 * kFs));
      const auto tr = static_cast<std::size_t>(std::round(SpaceField::kTapMs[1][k] * size * 1e-3 * kFs));
      exact = exact && std::abs(el[tl] - f.tapGain(0, k)) < 1e-7 && std::abs(er[tr] - f.tapGain(1, k)) < 1e-7;
      powerL += el[tl] * el[tl];
      powerR += er[tr] * er[tr];
    }
    for (double v : el) nonzero += v != 0.0;
    const auto last = static_cast<std::size_t>(std::round(SpaceField::kTapMs[1].back() * size * 1e-3 * kFs));
    bool endsEarly = true;
    for (std::size_t n = last + 1; n < el.size(); ++n) endsEarly = endsEarly && el[n] == 0.0 && er[n] == 0.0;
    // Late starts with the shortest FDN line: nothing before it (the diffusers pass -g x at once, into the lines).
    bool lateWaits = true;
    for (std::size_t n = 0; n < f.network().length(0); ++n) lateWaits = lateWaits && ll[n] == 0.0;
    std::printf("    size %.1f: 8 taps exact %s, power L %.6f R %.6f, %d non-zero early samples, early over by %.1f ms, late from %.1f ms\n", size,
                exact ? "yes" : "NO", powerL, powerR, nonzero, 1e3 * static_cast<double>(last) / kFs,
                1e3 * static_cast<double>(f.network().length(0)) / kFs);
    CHECK(exact && std::abs(powerL - 1.0) < 1e-6 && std::abs(powerR - 1.0) < 1e-6 && nonzero == 8 && endsEarly && lateWaits);
  }
}

GENESIS_TEST("space field: the diffusers are allpass - unit energy for an impulse and flat for sines (diffusion 1, g 0.7)") {
  SpaceField f = make(1.0, 2.0, 1.0);
  for (std::size_t ch = 0; ch < 2; ++ch) {
    double energy = 0.0;
    for (int n = 0; n < 48000; ++n) {
      const double y = f.diffuseForTest(ch, n == 0 ? 1.0 : 0.0);
      energy += y * y;
    }
    double worstDb = 0.0;
    for (double hz : {50.0, 440.0, 1000.0, 3333.0, 9000.0, 17000.0}) {
      f.reset();
      // RMS ratio over the second second: a whole number of periods at every frequency here (a sampled peak reads low).
      double in2 = 0.0, out2 = 0.0;
      for (int n = 0; n < 96000; ++n) {
        const double x = std::sin(2.0 * std::numbers::pi * hz * n / kFs);
        const double y = f.diffuseForTest(ch, x);
        if (n >= 48000) in2 += x * x, out2 += y * y;
      }
      worstDb = std::max(worstDb, std::abs(10.0 * std::log10(out2 / in2)));
    }
    std::printf("    channel %zu: impulse energy %.9f, sines 50 Hz - 17 kHz within %.4f dB\n", ch, energy, worstDb);
    CHECK(std::abs(energy - 1.0) < 1e-6 && worstDb < 0.01);
    f.reset();
  }
}

GENESIS_TEST("space field: diffusion raises the late echo density and leaves the decay time alone") {
  for (int lines : {4, 8}) {
    std::array<double, 2> density{}, t60{};
    for (int d = 0; d < 2; ++d) {
      SpaceField f = make(1.0, 2.0, d == 0 ? 0.0 : 1.0, lines);
      const auto total = static_cast<std::size_t>(2.0 * kFs);
      std::vector<double> h(total);
      for (std::size_t n = 0; n < total; ++n) h[n] = f.process(n == 0 ? 1.0 : 0.0, 0.0, 0.0).lateL;
      std::size_t nz = 0;
      for (std::size_t n = static_cast<std::size_t>(0.10 * kFs); n < static_cast<std::size_t>(0.15 * kFs); ++n) nz += std::abs(h[n]) > 1e-9;
      density[static_cast<std::size_t>(d)] = static_cast<double>(nz) / (0.05 * kFs);
      std::vector<double> edc(total);
      double acc = 0.0;
      for (std::size_t n = total; n-- > 0;) edc[n] = (acc += h[n] * h[n]);
      double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
      int count = 0;
      for (std::size_t n = 0; n < total; ++n) {
        const double db = 10.0 * std::log10(edc[n] / edc[0]);
        if (db > -5.0 || db < -35.0) continue;
        const double t = static_cast<double>(n) / kFs;
        sx += t, sy += db, sxx += t * t, sxy += t * db;
        ++count;
      }
      t60[static_cast<std::size_t>(d)] = -60.0 / ((count * sxy - sx * sy) / (count * sxx - sx * sx));
    }
    std::printf("    %d lines: echo density 100-150 ms %.2f -> %.2f with diffusion; Schroeder T60 %.3f -> %.3f s (set 2 s)\n", lines, density[0], density[1],
                t60[0], t60[1]);
    CHECK(density[1] > density[0] && std::abs(t60[1] / 2.0 - 1.0) < 0.03);
  }
}
