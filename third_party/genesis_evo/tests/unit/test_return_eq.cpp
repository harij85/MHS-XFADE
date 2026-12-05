// ADR-0048 option A: the return EQ (TPT state-variable bell / low shelf / high shelf). Checked against the RBJ cookbook
// sections (an independent derivation of the same bilinear prototype), measured with sines; phase at DC and at a bell's
// centre; low-frequency precision; stability under per-sample modulation; exact bypass. Category A.

#include "core/timefield/return_eq.hpp"
#include "support/check.hpp"

#include <cstdint>
#include <complex>
#include <cstdio>
#include <numbers>
#include <vector>

using genesis::timefield::ReturnEq;

namespace {

// The RBJ cookbook response at f (A = 10^(dB/40), alpha = sin(w0) / (2Q)).
std::complex<double> rbj(ReturnEq::Type type, double f0, double db, double q, double fs, double f) {
  const double a = std::pow(10.0, db / 40.0), w0 = 2.0 * std::numbers::pi * f0 / fs, c = std::cos(w0), alpha = std::sin(w0) / (2.0 * q);
  const double sa = 2.0 * std::sqrt(a) * alpha;
  double b0, b1, b2, a0, a1, a2;
  switch (type) {
    case ReturnEq::Type::Bell:
      b0 = 1 + alpha * a, b1 = -2 * c, b2 = 1 - alpha * a, a0 = 1 + alpha / a, a1 = -2 * c, a2 = 1 - alpha / a;
      break;
    case ReturnEq::Type::LowShelf:
      b0 = a * ((a + 1) - (a - 1) * c + sa), b1 = 2 * a * ((a - 1) - (a + 1) * c), b2 = a * ((a + 1) - (a - 1) * c - sa);
      a0 = (a + 1) + (a - 1) * c + sa, a1 = -2 * ((a - 1) + (a + 1) * c), a2 = (a + 1) + (a - 1) * c - sa;
      break;
    default:
      b0 = a * ((a + 1) + (a - 1) * c + sa), b1 = -2 * a * ((a - 1) + (a + 1) * c), b2 = a * ((a + 1) + (a - 1) * c - sa);
      a0 = (a + 1) - (a - 1) * c + sa, a1 = 2 * ((a - 1) - (a + 1) * c), a2 = (a + 1) - (a - 1) * c - sa;
      break;
  }
  const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * f / fs), z2 = z1 * z1;
  return (b0 + b1 * z1 + b2 * z2) / (a0 + a1 * z1 + a2 * z2);
}

// Measured gain (dB) and phase (degrees) at f: 2 s of sine, the second second correlated with sin and cos (whole periods).
std::pair<double, double> measure(ReturnEq eq, double fs, double f) {
  eq.reset();
  const auto n = static_cast<int>(fs);
  double si = 0.0, co = 0.0;
  for (int i = 0; i < 2 * n; ++i) {
    const double ph = 2.0 * std::numbers::pi * f * i / fs;
    const double y = eq.process(std::sin(ph));
    if (i >= n) si += y * std::sin(ph), co += y * std::cos(ph);
  }
  const double amp = 2.0 * std::hypot(si, co) / n;
  return {20.0 * std::log10(amp), std::atan2(co, si) * 180.0 / std::numbers::pi};
}

} // namespace

GENESIS_TEST("return EQ: bell, low shelf, high shelf match the RBJ sections (gain and phase) at 44.1 / 48 / 96 kHz") {
  double worstDb = 0.0, worstDeg = 0.0;
  int cases = 0;
  for (double fs : {44100.0, 48000.0, 96000.0})
    for (auto type : {ReturnEq::Type::Bell, ReturnEq::Type::LowShelf, ReturnEq::Type::HighShelf})
      for (double f0 : {25.0, 120.0, 1000.0, 8000.0})
        for (double db : {-12.0, 6.0, 12.0})
          for (double q : {0.7, 3.0}) {
            ReturnEq eq;
            eq.prepare(fs);
            eq.set(type, f0, db, q);
            for (double f : {20.0, 31.0, 50.0, 80.0, 125.0, 200.0, 440.0, 1000.0, 3000.0, 9000.0, 16000.0}) {
              const auto [gDb, gDeg] = measure(eq, fs, f);
              const auto ref = rbj(type, f0, db, q, fs, f);
              worstDb = std::max(worstDb, std::abs(gDb - 20.0 * std::log10(std::abs(ref))));
              double d = gDeg - std::arg(ref) * 180.0 / std::numbers::pi;
              d = std::remainder(d, 360.0);
              worstDeg = std::max(worstDeg, std::abs(d));
            }
            ++cases;
          }
  std::printf("    %d settings x 11 frequencies: worst |gain - RBJ| %.5f dB, worst |phase - RBJ| %.4f deg\n", cases, worstDb, worstDeg);
  CHECK(worstDb < 0.01 && worstDeg < 0.1);
}

GENESIS_TEST("return EQ: phase aligned at the poles - 0 at DC for every type, 0 at a bell's centre; low material unmoved") {
  for (double fs : {44100.0, 96000.0}) {
    double worstDc = 0.0, worstCentre = 0.0;
    for (auto type : {ReturnEq::Type::Bell, ReturnEq::Type::LowShelf, ReturnEq::Type::HighShelf})
      for (double db : {-12.0, 12.0}) {
        ReturnEq eq;
        eq.prepare(fs);
        eq.set(type, 80.0, db, 1.0);
        double y = 0.0;
        for (int i = 0; i < static_cast<int>(fs) * 2; ++i) y = eq.process(1.0); // DC: settles to its real gain, positive
        const double a2 = std::pow(10.0, db / 20.0), expected = type == ReturnEq::Type::LowShelf ? a2 : 1.0;
        worstDc = std::max(worstDc, std::abs(y / expected - 1.0));
        if (type == ReturnEq::Type::Bell) worstCentre = std::max(worstCentre, std::abs(measure(eq, fs, 80.0).second));
      }
    std::printf("    %.0f Hz: DC gain exact to %.1e (positive: phase 0), bell phase at its 80 Hz centre %.5f deg\n", fs, worstDc, worstCentre);
    CHECK(worstDc < 1e-9 && worstCentre < 0.01);
  }
}

GENESIS_TEST("return EQ: per-sample modulation of type, frequency and gain stays finite and bounded; gain 0 is an exact bypass") {
  ReturnEq eq;
  eq.prepare(48000.0);
  std::uint64_t s = 12345;
  // Bound: for |x| <= 1 a fixed filter's output is at most sum |h| (its impulse response's L1 norm). The strongest settings in
  // the sweep (every type at +18 dB, Q 0.3 and 10) is computed below at the frequencies the sweep visits; no growth over time is also required.
  double bound = 0.0;
  for (auto type : {ReturnEq::Type::Bell, ReturnEq::Type::LowShelf, ReturnEq::Type::HighShelf})
    for (double q : {0.3, 10.0})
      for (double f0 : {20.0, 100.0, 1000.0, 10000.0, 20000.0}) {
        ReturnEq h;
        h.prepare(48000.0);
        h.set(type, f0, 18.0, q);
        double l1 = 0.0;
        for (int i = 0; i < 480000; ++i) l1 += std::abs(h.process(i == 0 ? 1.0 : 0.0));
        bound = std::max(bound, l1);
      }
  double peak = 0.0, firstPeak = 0.0, lastPeak = 0.0;
  bool finite = true;
  for (int i = 0; i < 480000; ++i) {
    s ^= s << 13, s ^= s >> 7, s ^= s << 17;
    const double x = static_cast<double>(s >> 11) * (2.0 / 9007199254740992.0) - 1.0;
    const double t = static_cast<double>(i) / 480000.0;
    eq.set(static_cast<ReturnEq::Type>((i / 16000) % 3), 20.0 * std::pow(1000.0, 0.5 + 0.5 * std::sin(40.0 * t)), 18.0 * std::sin(13.0 * t),
           0.3 + 9.7 * (0.5 + 0.5 * std::sin(7.0 * t)));
    const double y = eq.process(x);
    finite = finite && std::isfinite(y);
    peak = std::max(peak, std::abs(y));
    if (i < 144000) firstPeak = std::max(firstPeak, std::abs(y));
    if (i >= 336000) lastPeak = std::max(lastPeak, std::abs(y));
  }
  ReturnEq off;
  off.prepare(48000.0);
  off.set(ReturnEq::Type::Bell, 100.0, 0.0, 1.0);
  bool exact = true;
  for (int i = 0; i < 1000; ++i) exact = exact && off.process(0.001 * i - 0.3) == 0.001 * i - 0.3;
  std::printf("    10 s of noise under per-sample sweeps (20 Hz-20 kHz, +-18 dB, Q 0.3-10, type every 1/3 s): peak %.2f (first 3 s %.2f, last 3 s %.2f), static L1 bound %.1f; bypass exact %s\n",
              peak, firstPeak, lastPeak, bound, exact ? "yes" : "NO");
  CHECK(finite && peak <= bound && lastPeak <= 1.5 * firstPeak && exact);
}
