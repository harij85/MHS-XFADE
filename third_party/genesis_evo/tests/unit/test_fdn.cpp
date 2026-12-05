// Timefield 3b / SpaceField stage 1 (ADR-0045, proposed): the linear, fixed FDN's verification (rulebook §P.3):
// orthogonal matrices, lossless energy, exact decay (every mode at the same rate), lengths at several sample rates,
// and bounded output under long noise. Category A (portable, headless).

#include "core/timefield/fdn.hpp"
#include "core/timefield/primitives.hpp"
#include "support/check.hpp"

#include <cmath>
#include <complex>
#include <numbers>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using genesis::timefield::FeedbackDelayNetwork;

namespace {

// A seeded uniform noise source in [-1, 1].
struct Noise {
  std::uint64_t s = 0x9E3779B97F4A7C15ull;
  double next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return static_cast<double>(s >> 11) * (2.0 / 9007199254740992.0) - 1.0;
  }
};

FeedbackDelayNetwork make(double fs, int lines, double size, double t60) {
  FeedbackDelayNetwork f;
  f.reserve(fs);
  f.prepare(fs);
  f.configure({lines, size, t60});
  f.reset();
  return f;
}

} // namespace

GENESIS_TEST("fdn: the Householder (4) and Hadamard (8) feedback matrices are orthogonal") {
  for (int lines : {4, 8}) {
    FeedbackDelayNetwork f = make(48000.0, lines, 1.0, 2.0);
    const std::size_t n = f.lines();
    double worst = 0.0;
    std::array<std::array<double, FeedbackDelayNetwork::kMaxLines>, FeedbackDelayNetwork::kMaxLines> col{};
    for (std::size_t j = 0; j < n; ++j) {
      col[j] = {};
      col[j][j] = 1.0;
      f.mix(col[j]);
    }
    for (std::size_t a = 0; a < n; ++a)
      for (std::size_t b = 0; b < n; ++b) {
        double dot = 0.0;
        for (std::size_t i = 0; i < n; ++i) dot += col[a][i] * col[b][i];
        worst = std::max(worst, std::abs(dot - (a == b ? 1.0 : 0.0)));
      }
    std::printf("    %d lines: max |A^T A - I| = %.2e\n", lines, worst);
    CHECK(worst < 1e-15);
  }
}

GENESIS_TEST("fdn: lengths are distinct increasing primes, the same times at 44.1 / 48 / 96 / 192 kHz") {
  for (int lines : {4, 8})
    for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
      FeedbackDelayNetwork f = make(fs, lines, 1.0, 2.0);
      double sum = 0.0;
      bool ok = true;
      for (std::size_t i = 0; i < f.lines(); ++i) {
        const std::size_t m = f.length(i);
        for (std::size_t d = 2; d * d <= m; ++d) ok = ok && m % d != 0;
        if (i > 0) ok = ok && m > f.length(i - 1);
        const double ms = 1e3 * static_cast<double>(m) / fs;
        const double want = FeedbackDelayNetwork::kBaseMs[lines == 8 ? i : 2 * i];
        ok = ok && std::abs(ms / want - 1.0) < 0.02; // the nearest prime: within 2 % of the design time at every rate
        sum += static_cast<double>(m);
      }
      // A lossless network of total length M has M poles on the unit circle: M / fs modes per Hz (computed).
      std::printf("    %d lines @ %6.0f Hz: total length %6.0f samples = %.3f modes/Hz (computed)\n", lines, fs, sum, sum / fs);
      CHECK(ok);
    }
}

GENESIS_TEST("fdn: lossless (T60 infinite) keeps the energy in the lines for 10 s") {
  for (int lines : {4, 8}) {
    FeedbackDelayNetwork f = make(48000.0, lines, 1.0, std::numeric_limits<double>::infinity());
    f.process(1.0, 0.5);
    const double e0 = f.stateEnergy();
    double worst = 0.0;
    for (int n = 1; n < 480000; ++n) {
      f.process(0.0, 0.0);
      if (n % 4800 == 0) worst = std::max(worst, std::abs(f.stateEnergy() / e0 - 1.0));
    }
    std::printf("    %d lines: energy drift over 10 s at 48 kHz: %.2e (float storage)\n", lines, worst);
    CHECK(worst < 1e-5);
  }
}

GENESIS_TEST("fdn: decay is exact - h_T60[n] = gamma^n h_lossless[n], and the Schroeder T60 matches") {
  for (int lines : {4, 8})
    for (double fs : {44100.0, 48000.0, 96000.0})
      for (double t60 : {0.5, 2.0, 8.0}) {
        FeedbackDelayNetwork lossy = make(fs, lines, 1.0, t60);
        FeedbackDelayNetwork lossless = make(fs, lines, 1.0, std::numeric_limits<double>::infinity());
        const double gamma = std::pow(10.0, -3.0 / (t60 * fs));
        const auto total = static_cast<std::size_t>(t60 * fs); // the whole T60: a cut-off integral reads short
        std::vector<double> h(total);
        double worstRel = 0.0, peak = 0.0;
        for (std::size_t n = 0; n < total; ++n) {
          const double x = n == 0 ? 1.0 : 0.0;
          const auto [a, ar] = lossy.process(x, x);
          const auto [b, br] = lossless.process(x, x);
          (void)ar;
          (void)br;
          h[n] = a;
          const double expected = std::pow(gamma, static_cast<double>(n)) * b;
          peak = std::max(peak, std::abs(expected));
          worstRel = std::max(worstRel, std::abs(a - expected));
        }
        // Schroeder backward integration; slope fitted between -5 and -35 dB.
        std::vector<double> edc(total);
        double acc = 0.0;
        for (std::size_t n = total; n-- > 0;) edc[n] = (acc += h[n] * h[n]);
        double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
        int count = 0;
        for (std::size_t n = 0; n < total; ++n) {
          const double db = 10.0 * std::log10(edc[n] / edc[0]);
          if (db > -5.0 || db < -35.0) continue;
          const double t = static_cast<double>(n) / fs;
          sx += t, sy += db, sxx += t * t, sxy += t * db;
          ++count;
        }
        const double slope = (count * sxy - sx * sy) / (count * sxx - sx * sx);
        const double measured = -60.0 / slope;
        std::printf("    %d lines @ %6.0f Hz, T60 %.1f s: max |h - gamma^n h0| = %.1e of peak, Schroeder T60 %.3f s (%+.2f %%)\n", lines, fs,
                    t60, worstRel / peak, measured, 100.0 * (measured / t60 - 1.0));
        CHECK(worstRel / peak < 1e-5);
        CHECK(std::abs(measured / t60 - 1.0) < 0.03);
      }
}

GENESIS_TEST("fdn: 10 s of full-scale noise at T60 30 s stays finite and within the energy bound") {
  for (int lines : {4, 8}) {
    FeedbackDelayNetwork f = make(48000.0, lines, 2.0, 30.0);
    Noise noise;
    double peak = 0.0;
    bool finite = true;
    for (int n = 0; n < 480000; ++n) {
      const auto [l, r] = f.process(noise.next(), noise.next());
      finite = finite && std::isfinite(l) && std::isfinite(r);
      peak = std::max({peak, std::abs(l), std::abs(r)});
    }
    // Each line holds at most sum_k g^k |in| <= 1 / (1 - g_min) per sample; the outputs sum N lines / sqrt(N).
    double gmin = 1.0;
    for (std::size_t i = 0; i < f.lines(); ++i) gmin = std::min(gmin, f.gain(i));
    const double bound = std::sqrt(static_cast<double>(f.lines())) / (1.0 - gmin);
    std::printf("    %d lines, size 2, T60 30 s: output peak %.1f (%.1f dBFS), bound %.0f\n", lines, peak, 20.0 * std::log10(peak), bound);
    CHECK(finite && peak < bound);
  }
}

GENESIS_TEST("fdn: echo density rises with time (reported, 8 lines vs 4)") {
  for (int lines : {4, 8}) {
    FeedbackDelayNetwork f = make(48000.0, lines, 1.0, 2.0);
    std::printf("    %d lines: fraction of non-zero samples per 50 ms window:", lines);
    std::size_t nonzero = 0;
    for (int n = 0; n < 48000 / 2; ++n) {
      const auto [l, r] = f.process(n == 0 ? 1.0 : 0.0, 0.0);
      (void)r;
      nonzero += l != 0.0;
      if ((n + 1) % 2400 == 0) {
        std::printf(" %.2f", static_cast<double>(nonzero) / 2400.0);
        nonzero = 0;
      }
    }
    std::printf("\n");
  }
  CHECK(true);
}

namespace {
// |H_i| of a line's absorption at f: g_low LP + g_high (1 - LP), LP the bilinear one-pole at the crossover.
double shelfMagnitude(double f, double fc, double fs, double gLow, double gHigh) {
  const double g = std::tan(std::numbers::pi * fc / fs);
  const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * f / fs);
  const std::complex<double> lp = g * (1.0 + z1) / ((1.0 + g) + (g - 1.0) * z1);
  return std::abs(gLow * lp + gHigh * (1.0 - lp));
}
} // namespace

GENESIS_TEST("fdn stage 2: decay darkens - the T60 measured in octave bands matches the absorption design") {
  constexpr double fs = 48000.0, t60 = 4.0, damping = 0.25, fc = 2000.0;
  using genesis::timefield::Biquad;
  using genesis::timefield::Section;
  using genesis::timefield::butterworth;
  for (int lines : {4, 8}) {
    FeedbackDelayNetwork f;
    f.reserve(fs);
    f.prepare(fs);
    f.configure({lines, 1.0, t60, damping, fc});
    f.reset();
    const auto total = static_cast<std::size_t>(t60 * fs);
    std::vector<double> h(total);
    for (std::size_t n = 0; n < total; ++n) h[n] = f.process(n == 0 ? 1.0 : 0.0, n == 0 ? 1.0 : 0.0).first;
    for (double centre : {125.0, 500.0, 2000.0, 8000.0}) {
      // Expected: at frequency f each line decays by |H_i(f)| per pass of m_i samples, so the field decays at the lines'
      // mean rate r(f). The band's energy is modelled as sum_f |BP(f)|^2 10^(2 r(f) t fs) over the band (a flat modal
      // density), and its Schroeder curve is fitted exactly like the measurement: the crossover band holds a range of rates.
      const double gl = std::pow(10.0, -3.0 / (t60 * fs)), gh = std::pow(10.0, -3.0 / (t60 * damping * fs));
      const auto hpC = butterworth(Section::HighPass, centre / std::numbers::sqrt2, fs);
      const auto lpC = butterworth(Section::LowPass, centre * std::numbers::sqrt2, fs);
      const auto mag2 = [&](const genesis::timefield::BiquadCoefficients& c, double fr) {
        const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * fr / fs), z2 = z1 * z1;
        return std::norm((c.b0 + c.b1 * z1 + c.b2 * z2) / (1.0 + c.a1 * z1 + c.a2 * z2));
      };
      std::vector<std::pair<double, double>> comps; // (weight, rate)
      for (int k = 0; k < 400; ++k) {
        const double fr = centre / 8.0 * std::pow(64.0, (k + 0.5) / 400.0); // 3 octaves either side, log spaced
        double rate = 0.0;
        for (std::size_t i = 0; i < f.lines(); ++i) {
          const double m = static_cast<double>(f.length(i));
          rate += std::log10(shelfMagnitude(fr, fc, fs, std::pow(gl, m), std::pow(gh, m))) / m;
        }
        rate /= static_cast<double>(f.lines());
        const double bp = mag2(hpC, fr) * mag2(hpC, fr) * mag2(lpC, fr) * mag2(lpC, fr);
        comps.emplace_back(bp * fr, rate); // x fr: equal energy per Hz on a log grid
      }
      std::vector<double> model(total);
      for (std::size_t n = 0; n < total; ++n) {
        double e = 0.0;
        if (n % 64 == 0)
          for (const auto& [w, r] : comps) e += w * std::pow(10.0, 2.0 * r * static_cast<double>(n));
        model[n] = n % 64 == 0 ? e * 64.0 : 0.0; // sampled every 64: the curve is smooth
      }
      const auto fitT60 = [&](const std::vector<double>& energy) {
        std::vector<double> edc(total);
        double sum = 0.0;
        for (std::size_t n = total; n-- > 0;) edc[n] = (sum += energy[n]);
        double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
        int count = 0;
        for (std::size_t n = 0; n < total; ++n) {
          const double db = 10.0 * std::log10(edc[n] / edc[0]);
          if (db > -5.0 || db < -35.0) continue;
          const double t = static_cast<double>(n) / fs;
          sx += t, sy += db, sxx += t * t, sxy += t * db;
          ++count;
        }
        return -60.0 / ((count * sxy - sx * sy) / (count * sxx - sx * sx));
      };
      const double expected = fitT60(model);
      // Octave band: 4th-order Butterworth high pass at centre / sqrt2 and low pass at centre * sqrt2.
      const auto hp = butterworth(Section::HighPass, centre / std::numbers::sqrt2, fs);
      const auto lp = butterworth(Section::LowPass, centre * std::numbers::sqrt2, fs);
      Biquad a, b, c, d;
      std::vector<double> band(total);
      for (std::size_t n = 0; n < total; ++n) band[n] = d.process(c.process(b.process(a.process(h[n], hp), hp), lp), lp);
      for (double& v : band) v *= v;
      const double measured = fitT60(band);
      std::printf("    %d lines, %5.0f Hz band: T60 measured %.3f s, modelled %.3f s (%+.1f %%)\n", lines, centre, measured, expected,
                  100.0 * (measured / expected - 1.0));
      CHECK(std::abs(measured / expected - 1.0) < 0.05);
    }
  }
}

GENESIS_TEST("fdn stage 2: strongest damping at every crossover stays finite and bounded under noise") {
  for (double fc : {200.0, 2000.0, 8000.0}) {
    FeedbackDelayNetwork f;
    f.reserve(48000.0);
    f.prepare(48000.0);
    f.configure({8, 2.0, 30.0, 0.05, fc});
    f.reset();
    Noise noise;
    double peak = 0.0;
    bool finite = true;
    for (int n = 0; n < 240000; ++n) {
      const auto [l, r] = f.process(noise.next(), noise.next());
      finite = finite && std::isfinite(l) && std::isfinite(r);
      peak = std::max({peak, std::abs(l), std::abs(r)});
    }
    double gmin = 1.0;
    for (std::size_t i = 0; i < f.lines(); ++i) gmin = std::min(gmin, f.gain(i));
    std::printf("    crossover %5.0f Hz, damping 0.05: peak %.1f, bound %.0f\n", fc, peak, std::sqrt(8.0) / (1.0 - gmin));
    CHECK(finite && peak < std::sqrt(8.0) / (1.0 - gmin));
  }
}
