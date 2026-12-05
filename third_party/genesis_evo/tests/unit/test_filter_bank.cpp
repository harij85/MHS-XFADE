// ADR-0043 step 1: the resonant filter bank primitive. Centres and spacing at 12 / 24 / 48 bands; a band is unity at
// its centre and -3 dB at the analytic edges; at the lowest resonance the bank is flat across its span; broadband
// power stays level as resonance rises; ringing follows Q; fast sweeps stay finite; block-independent.

#include "core/filter_bank.hpp"
#include "core/math.hpp"
#include "support/check.hpp"

#include <cstdint>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace genesis;

namespace {

// Steady-state gain of the bank for a sine at hz (left channel), all bands at `level`.
double gainAt(FilterBank& bank, double hz, double fs) {
  bank.reset();
  std::array<double, FilterBank::kMaxBands> ones{};
  ones.fill(1.0);
  bank.setLevels(ones);
  const auto settle = static_cast<std::size_t>(fs * std::max(0.2, 8.0 * bank.q() / (std::numbers::pi * hz)));
  const auto measure = static_cast<std::size_t>(fs * 0.2);
  double peak = 0.0;
  for (std::size_t n = 0; n < settle + measure; ++n) {
    double l = std::sin(kTwoPi * hz * static_cast<double>(n) / fs), r = l;
    bank.process(l, r);
    if (n >= settle) peak = std::max(peak, std::abs(l));
  }
  return peak;
}

double db(double x) { return 20.0 * std::log10(x); }

} // namespace

GENESIS_TEST("filter bank (ADR-0043): 12 / 24 / 48 bands span 8 octaves from Start, evenly in log frequency") {
  for (int n : {12, 24, 48}) {
    FilterBank bank;
    bank.prepare(48000.0);
    bank.configure(n, 27.5, 0.0);
    CHECK(bank.bands() == n);
    const double step = 8.0 / n;
    CHECK_NEAR(bank.centre(0), 27.5 * std::exp2(0.5 * step), 1e-9);
    CHECK_NEAR(std::log2(bank.centre(static_cast<std::size_t>(n - 1)) / bank.centre(0)), step * (n - 1), 1e-12);
  }
  CHECK(FilterBank::validBands(7) == 12 && FilterBank::validBands(30) == 48);
}

GENESIS_TEST("filter bank (ADR-0043): one band is unity at its centre and about -3 dB at its edges (44.1 / 48 / 96 kHz)") {
  for (double fs : {44100.0, 48000.0, 96000.0}) {
    FilterBank bank;
    bank.prepare(fs);
    bank.configure(12, 27.5, 1.0); // Q 200: neighbours far apart, so one band alone near its centre
    const double fc = bank.centre(6), q = bank.q();
    const double centre = gainAt(bank, fc, fs) / bank.compensation();
    // -3 dB edges of a 2-pole band-pass: fc (sqrt(1 + 1/(4Q^2)) +- 1/(2Q)) (bilinear warping is negligible at 1.8 kHz)
    const double hi = fc * (std::sqrt(1.0 + 1.0 / (4.0 * q * q)) + 1.0 / (2.0 * q));
    const double edge = gainAt(bank, hi, fs) / bank.compensation();
    std::printf("    fs %.0f: centre %.1f Hz gain %.4f, edge %.2f Hz %.2f dB\n", fs, fc, centre, hi, db(edge));
    CHECK_NEAR(centre, 1.0, 0.01);
    CHECK(std::abs(db(edge) + 3.01) < 0.3);
  }
}

GENESIS_TEST("filter bank (ADR-0043): at the lowest resonance the bank passes tones at 0 dB within 1 dB") {
  for (int n : {12, 24, 48}) {
    FilterBank bank;
    bank.prepare(48000.0);
    bank.configure(n, 27.5, 0.0);
    double lo = 1e9, hi = 0.0;
    for (double f = 110.0; f <= 3520.0; f *= std::exp2(1.0 / 7.0)) {
      const double g = gainAt(bank, f, 48000.0);
      lo = std::min(lo, g);
      hi = std::max(hi, g);
    }
    std::printf("    %d bands: gain %.2f to %.2f dB over 110-3520 Hz\n", n, db(lo), db(hi));
    CHECK(db(hi) - db(lo) < 1.0);                           // analytic ripple at 0.7 x the spacing Q: about 0.5 dB
    CHECK(std::abs(db(hi)) < 1.0 && std::abs(db(lo)) < 1.0); // tones at 0 dB on average
  }
}

GENESIS_TEST("filter bank (ADR-0043): broadband power stays level as resonance rises (within 1 dB)") {
  std::vector<double> powers;
  for (double res : {0.0, 0.5, 1.0}) {
    FilterBank bank;
    bank.prepare(48000.0);
    bank.configure(48, 27.5, res);
    std::uint64_t rng = 12345;
    double pin = 0.0, pout = 0.0;
    for (std::size_t n = 0; n < 480000; ++n) {
      rng ^= rng << 13;
      rng ^= rng >> 7;
      rng ^= rng << 17;
      double x = static_cast<double>(rng >> 11) * 0x1.0p-52 - 1.0, l = x, r = x;
      bank.process(l, r);
      if (n > 96000) {
        pin += x * x;
        pout += l * l;
      }
    }
    powers.push_back(10.0 * std::log10(pout / pin));
    std::printf("    resonance %.1f (Q %.1f): white-noise power %+.2f dB\n", res, bank.q(), powers.back());
  }
  CHECK(std::abs(powers[1] - powers[0]) < 1.0 && std::abs(powers[2] - powers[0]) < 1.0);
}

GENESIS_TEST("filter bank (ADR-0043): ringing follows Q (decay to 1/e in Q / (pi fc)); fast sweeps stay finite") {
  FilterBank bank;
  bank.prepare(48000.0);
  bank.configure(12, 27.5, 0.8);
  const double fc = bank.centre(6), q = bank.q(), tau = q / (std::numbers::pi * fc);
  std::array<double, FilterBank::kMaxBands> only{};
  only[6] = 1.0;
  bank.setLevels(only);
  for (int n = 0; n < 16; ++n) {
    double l = 0.0, r = 0.0;
    bank.process(l, r);
  }
  std::vector<double> y(48000);
  for (std::size_t n = 0; n < y.size(); ++n) {
    double l = n == 0 ? 1.0 : 0.0, r = l;
    bank.process(l, r);
    y[n] = l;
  }
  const auto envelopeAt = [&](double t) {
    const auto c = static_cast<std::size_t>(t * 48000.0);
    double p = 0.0;
    for (std::size_t n = c; n < c + static_cast<std::size_t>(48000.0 / fc) + 1; ++n) p = std::max(p, std::abs(y[n]));
    return p;
  };
  const double ratio = envelopeAt(0.02 + tau) / envelopeAt(0.02);
  std::printf("    band at %.1f Hz, Q %.1f: envelope over tau = %.4f s falls by %.4f (1/e = %.4f)\n", fc, q, tau, ratio, std::exp(-1.0));
  CHECK(std::abs(ratio - std::exp(-1.0)) < 0.05);
  FilterBank sweep;
  sweep.prepare(48000.0);
  double worst = 0.0;
  for (std::size_t n = 0; n < 96000; ++n) {
    if (n % 16 == 0) sweep.configure(n % 64 == 0 ? 48 : 24, 16.0 + static_cast<double>(n % 7) * 13.0, static_cast<double>(n % 11) / 10.0);
    double l = std::sin(0.01 * static_cast<double>(n)), r = l;
    sweep.process(l, r);
    worst = std::max(worst, std::abs(l));
    CHECK(std::isfinite(l) && std::isfinite(r));
  }
  std::printf("    random reconfiguration every tick: peak %.2f, finite\n", worst);
  CHECK(worst < 100.0);
}

GENESIS_TEST("filter bank (ADR-0043): cost per sample (48 / 24 / 12 bands, stereo), measured") {
  for (int n : {48, 24, 12}) {
    FilterBank bank;
    bank.prepare(48000.0);
    bank.configure(n, 27.5, 0.5);
    double sink = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < 480000; ++i) {
      double l = std::sin(0.001 * static_cast<double>(i)), r = l;
      bank.process(l, r);
      sink += l;
    }
    const double stereoNs = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 480000.0;
    for (double warmth : {0.0, 0.5}) { // the engine's mono path, linear and warm (Amendment 1)
      FilterBank mono;
      mono.prepare(48000.0);
      mono.configure(n, 27.5, 0.5);
      mono.setWarmth(warmth);
      const auto m0 = std::chrono::steady_clock::now();
      for (std::size_t i = 0; i < 480000; ++i) sink += mono.processMono(std::sin(0.001 * static_cast<double>(i)));
      std::printf("    %d bands mono, warmth %.1f: %.1f ns per sample\n", n, warmth,
                  std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - m0).count() / 480000.0);
    }
    const double ns = stereoNs;
    std::printf("    %d bands: %.1f ns per stereo sample (%.2f %% of a 48 kHz core per bank)%s\n", n, ns, ns * 48000.0 * 1e-7, sink == 1e300 ? "!" : "");
  }
  CHECK(true);
}
