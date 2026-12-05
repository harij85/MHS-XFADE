#pragma once

// Timefield 3b / SpaceField stage 1 (ADR-0045, proposed): a linear, fixed feedback delay network (rulebook §P.3).
//
//   N = 4 or 8 lines with integer delays m_i (distinct primes), an orthogonal feedback matrix A and a per-line gain
//   g_i = gamma^m_i with gamma = 10^(-3 / (T60 fs)):
//     y_i[n] = g_i s_i[n - m_i],   s_i[n] = in_i[n] + sum_j A_ij y_j[n]   (outputs tap y)
//   Because A is orthogonal and every line loses exactly gamma per sample of its length, the network is the lossless
//   one with z -> z / gamma: every mode decays by the same 60 dB in T60 seconds. T60 = infinity (gamma = 1) is
//   lossless (energy in the lines is conserved), which the freeze contract (3e) will use.
//   A: Householder I - (2/N) 1 1^T (N = 4) or the normalised Hadamard matrix (N = 8, fast Walsh-Hadamard): O(N log N).
//   Input: left feeds the even lines and right the odd ones, with alternating signs. Output: L = sum y_i / sqrt(N),
//   R = sum p_i y_i / sqrt(N) with p = +1 for the first half and -1 for the second (orthogonal to L).
//
// Stage 2 adds frequency-dependent decay (damping, crossover; see configure()). damping 1 is exactly stage 1.
// Stages 5-6 (Phase 2 completion C4, C5): the network evolves while it sounds. At control rate (16 samples):
//   - size glide: configure(s, glide = true) moves each line's length toward its new prime with a one-pole (kGlideS),
//     read fractionally, so the room changes size with its tail kept (and the Doppler of a moving room);
//   - motion: each line's length swings by up to kMotionMs (depth 0..1) at the motion rate, each line at its own
//     rate (1 + 0.07 i) and phase (i / N), and the damping crossover by +-1/2 octave: deterministic, no random state;
//   - freeze: the loss goes to none in the log domain (g -> g^(1 - f)) while the input closes (1 - f), f ramping
//     over kFreezeS; at f = 1 the network is lossless (T60 = infinity, absorption bypassed).
// Moving reads interpolate linearly (|H| <= 1): with every line gain below 1 and an orthogonal matrix the network
// stays contractive while it moves (rulebook §P: an allpass is lossless only when fixed - no allpass interpolation
// here). With depth 0, freeze off and no glide in progress the integer path of stages 1-2 runs unchanged, bit for bit.
//
// Real time: process(), prepare() and configure() are noexcept and allocation-free. reserve() allocates the lines
// (non-real-time, like the band network's).


#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace genesis::timefield {

class FeedbackDelayNetwork {
public:
  static constexpr std::size_t kMaxLines = 8;
  static constexpr double kMaxSize = 2.0;  // size scale 0.25 .. 2 of the base times
  static constexpr double kMinSize = 0.25;
  // Base delay times (ms) at size 1; 4 lines use every other one. Ratio ~2.4 from shortest to longest.
  static constexpr std::array<double, kMaxLines> kBaseMs = {23.1, 27.7, 31.9, 36.7, 41.3, 45.9, 50.3, 54.7};
  static constexpr double kMotionMs = 1.0;   // stage 5: the largest line-length swing at depth 1
  static constexpr double kGlideS = 0.25;    // stage 5: the size glide's time constant
  static constexpr double kFreezeS = 0.050;  // stage 6: freeze in and out
  static constexpr std::size_t kTick = 16;   // control rate

  struct Settings {
    int lines = 4;           // 4 or 8
    double size = 1.0;       // scales the base times
    double t60Seconds = 2.0; // > 0; infinity = lossless
    double damping = 1.0;       // stage 2: T60 above the crossover / T60 below it, 0.05 .. 1 (1 = no damping)
    double crossoverHz = 2000.0; // stage 2: where the decay changes, 200 .. 8000 Hz
  };

  static std::size_t capacityFor(double sampleRate) noexcept {
    return static_cast<std::size_t>(std::ceil((kBaseMs.back() * kMaxSize + kMotionMs) * 1e-3 * sampleRate)) + 64;
  }
  // Non-real-time: allocates every line for the largest size at this rate (kept if already large enough).
  bool reserve(double sampleRate) noexcept {
    if (!(sampleRate > 0.0)) return false;
    fs_ = sampleRate;
    const std::size_t capacity = capacityFor(sampleRate);
    if (lines_[0].size() < capacity) {
      try {
        for (auto& line : lines_) line.assign(capacity, 0.0f);
      } catch (...) {
        return false;
      }
    }
    configure(settings_);
    reset();
    return true;
  }
  // Allocation-free. Without a reserve() for this rate the network is silent (process returns zeros).
  void prepare(double sampleRate) noexcept {
    fs_ = sampleRate;
    configure(settings_);
    reset();
  }
  bool ready() const noexcept { return ready_; }

  // glide (stage 5): the lines keep their present lengths and glide to the new ones (the same line count only; a change
  // of line count is structural and snaps). Without glide every length is set at once (a silent or reset network).
  void configure(const Settings& s, bool glide = false) noexcept {
    glide = glide && ready_ && (s.lines == 8 ? 8u : 4u) == n_;
    settings_ = s;
    n_ = s.lines == 8 ? 8 : 4;
    ready_ = lines_[0].size() >= capacityFor(fs_);
    if (!ready_) return;
    const double size = std::clamp(s.size, kMinSize, kMaxSize);
    std::size_t previous = 0;
    for (std::size_t i = 0; i < n_; ++i) {
      const double ms = kBaseMs[n_ == 8 ? i : 2 * i] * size;
      std::size_t m = nearestPrime(std::max<std::size_t>(2, static_cast<std::size_t>(std::lround(ms * 1e-3 * fs_))));
      if (m <= previous) m = nextPrime(previous + 1); // distinct, increasing
      m = std::min(m, lines_[i].size() - 1);
      lengths_[i] = m;
      previous = m;
    }
    const double gamma = std::isinf(s.t60Seconds) ? 1.0 : std::pow(10.0, -3.0 / (std::max(1e-3, s.t60Seconds) * fs_));
    // Stage 2 (Jot absorption): each line's loss is a first-order shelf, g_low below the crossover and g_high above,
    // H = g_low LP + g_high (1 - LP) with a TPT one-pole LP. Both gains are gamma^m for their own T60, so low and high
    // frequencies each decay at one rate across all lines. |H| <= g_low < 1 everywhere: the network stays stable.
    const double damping = std::clamp(s.damping, 0.05, 1.0);
    const double gammaHigh = std::isinf(s.t60Seconds) ? 1.0 : std::pow(10.0, -3.0 / (std::max(1e-3, s.t60Seconds) * damping * fs_));
    damped_ = damping < 1.0;
    const double g = std::tan(3.14159265358979323846 * std::clamp(s.crossoverHz, 200.0, std::min(8000.0, 0.45 * fs_)) / fs_);
    lpG_ = g / (1.0 + g);
    for (std::size_t i = 0; i < n_; ++i) {
      gains_[i] = std::pow(gamma, static_cast<double>(lengths_[i]));
      highGains_[i] = damped_ ? std::pow(gammaHigh, static_cast<double>(lengths_[i])) : gains_[i];
    }
    staticGains_ = gains_; // stages 5-6: the exact stage 1-2 gains, restored when the network is at rest again
    staticHigh_ = highGains_;
    staticLpG_ = lpG_;
    lnGamma_ = std::log(gamma);
    lnGammaHigh_ = std::log(gammaHigh);
    crossoverHz_ = std::clamp(s.crossoverHz, 200.0, std::min(8000.0, 0.45 * fs_));
    if (glide) { // len_ keeps the present lengths; control() glides them to lengths_ (moving only if one differs)
      for (std::size_t i = 0; i < n_; ++i) moving_ = moving_ || len_[i] != static_cast<double>(lengths_[i]);
    } else {
      for (std::size_t i = 0; i < kMaxLines; ++i) len_[i] = eff_[i] = static_cast<double>(lengths_[i]);
    }
    moving_ = moving_ || depth_ > 0.0 || freezeAmount_ > 0.0 || freezeTarget_ > 0.0;
    if (!moving_) restoreStatic();
  }

  // Stage 5: motion depth 0..1 (lengths +-kMotionMs, crossover +-1/2 octave) at rateHz (0.01..2). Stage 6: freeze.
  void setMotion(double depth, double rateHz) noexcept {
    depth_ = std::clamp(depth, 0.0, 1.0);
    rateHz_ = std::clamp(rateHz, 0.01, 2.0);
    if (depth_ > 0.0) moving_ = true;
  }
  void setFreeze(bool on) noexcept {
    freezeTarget_ = on ? 1.0 : 0.0;
    if (freezeTarget_ != freezeAmount_) moving_ = true;
  }
  double freezeAmount() const noexcept { return freezeAmount_; }
  bool moving() const noexcept { return moving_; }
  double currentLength(std::size_t i) const noexcept { return eff_[i]; }

  void reset() noexcept {
    for (auto& line : lines_) std::fill(line.begin(), line.end(), 0.0f);
    lpState_.fill(0.0);
    write_ = 0;
    // Stages 5-6: a reset lands at rest - the target lengths, the motion at its start, the freeze at its target.
    for (std::size_t i = 0; i < kMaxLines; ++i) {
      len_[i] = eff_[i] = static_cast<double>(lengths_[i]);
      phase_[i] = static_cast<double>(i) / static_cast<double>(kMaxLines);
    }
    crossoverPhase_ = 0.0;
    freezeAmount_ = freezeTarget_;
    tick_ = 0;
    moving_ = depth_ > 0.0 || freezeAmount_ > 0.0;
    if (!moving_) restoreStatic();
  }

  std::pair<double, double> process(double left, double right) noexcept {
    if (!ready_) return {0.0, 0.0};
    if (moving_) return processMoving(left, right);
    std::array<double, kMaxLines> y{};
    for (std::size_t i = 0; i < n_; ++i) y[i] = absorb(i, read(i)); // the loss sits on the line that delayed the sample
    double outL = 0.0, outR = 0.0;
    const std::size_t half = n_ / 2;
    for (std::size_t i = 0; i < n_; ++i) {
      outL += y[i];
      outR += i < half ? y[i] : -y[i];
    }
    mix(y);
    for (std::size_t i = 0; i < n_; ++i) {
      const double in = (i % 2 == 0 ? left : right) * ((i / 2) % 2 == 0 ? 1.0 : -1.0);
      write(i, in + y[i]);
    }
    write_ = write_ + 1 == lines_[0].size() ? 0 : write_ + 1;
    const double norm = 1.0 / std::sqrt(static_cast<double>(n_));
    return {outL * norm, outR * norm};
  }

  // Applies the feedback matrix in place (exposed for the orthogonality test).
  void mix(std::array<double, kMaxLines>& y) const noexcept {
    if (n_ == 4) {
      const double k = 0.5 * (y[0] + y[1] + y[2] + y[3]); // (2/N) sum
      for (std::size_t i = 0; i < 4; ++i) y[i] -= k;
      return;
    }
    for (std::size_t h = 1; h < n_; h *= 2) // fast Walsh-Hadamard
      for (std::size_t i = 0; i < n_; i += 2 * h)
        for (std::size_t j = i; j < i + h; ++j) {
          const double a = y[j], b = y[j + h];
          y[j] = a + b;
          y[j + h] = a - b;
        }
    const double norm = 1.0 / std::sqrt(static_cast<double>(n_));
    for (std::size_t i = 0; i < n_; ++i) y[i] *= norm;
  }

  // Test hooks: the energy held in the lines (sum of squares of the samples still to come out), the lengths.
  double stateEnergy() const noexcept {
    double e = 0.0;
    const std::size_t cap = lines_[0].size();
    for (std::size_t i = 0; i < n_; ++i)
      for (std::size_t k = 1; k <= lengths_[i]; ++k) {
        const double v = lines_[i][(write_ + cap - k) % cap];
        e += v * v;
      }
    return e;
  }
  std::size_t lines() const noexcept { return n_; }
  std::size_t length(std::size_t i) const noexcept { return lengths_[i]; }
  double gain(std::size_t i) const noexcept { return gains_[i]; }

private:
  double read(std::size_t i) const noexcept {
    const std::size_t cap = lines_[i].size();
    return lines_[i][(write_ + cap - lengths_[i]) % cap];
  }
  void write(std::size_t i, double v) noexcept { lines_[i][write_] = static_cast<float>(v); }
  double absorb(std::size_t i, double x) noexcept {
    if (!damped_) return gains_[i] * x; // stage 1 exactly
    const double v = (x - lpState_[i]) * lpG_;
    const double lp = v + lpState_[i];
    lpState_[i] = lp + v;
    return gains_[i] * lp + highGains_[i] * (x - lp);
  }

  // Stages 5-6: the same network with moving lengths (linear interpolation), the control-rate update and the freeze.
  std::pair<double, double> processMoving(double left, double right) noexcept {
    if (tick_ == 0) control();
    tick_ = tick_ + 1 == kTick ? 0 : tick_ + 1;
    const double frozen = freezeAmount_;
    std::array<double, kMaxLines> y{};
    for (std::size_t i = 0; i < n_; ++i) {
      const double x = readFractional(i, eff_[i]);
      y[i] = frozen >= 1.0 ? x : absorb(i, x); // fully frozen: lossless, the absorption bypassed
    }
    double outL = 0.0, outR = 0.0;
    const std::size_t half = n_ / 2;
    for (std::size_t i = 0; i < n_; ++i) {
      outL += y[i];
      outR += i < half ? y[i] : -y[i];
    }
    mix(y);
    const double open = 1.0 - frozen; // the input closes as the freeze comes in
    for (std::size_t i = 0; i < n_; ++i) {
      const double in = (i % 2 == 0 ? left : right) * ((i / 2) % 2 == 0 ? 1.0 : -1.0);
      write(i, open * in + y[i]);
    }
    write_ = write_ + 1 == lines_[0].size() ? 0 : write_ + 1;
    const double norm = 1.0 / std::sqrt(static_cast<double>(n_));
    return {outL * norm, outR * norm};
  }

  double readFractional(std::size_t i, double delay) const noexcept {
    const std::size_t cap = lines_[i].size();
    const double d = std::clamp(delay, 1.0, static_cast<double>(cap - 2));
    const auto whole = static_cast<std::size_t>(d);
    const double frac = d - static_cast<double>(whole);
    const float a = lines_[i][(write_ + cap - whole) % cap];
    const float b = lines_[i][(write_ + cap - whole - 1) % cap];
    return a + frac * (static_cast<double>(b) - a);
  }

  // Every kTick samples while moving: the glide, the motion, the freeze ramp and the gains that follow the lengths.
  void control() noexcept {
    const double dt = static_cast<double>(kTick) / fs_;
    const double glideK = 1.0 - std::exp(-dt / kGlideS);
    const double freezeStep = dt / kFreezeS;
    freezeAmount_ = freezeTarget_ > freezeAmount_ ? std::min(freezeTarget_, freezeAmount_ + freezeStep)
                                                  : std::max(freezeTarget_, freezeAmount_ - freezeStep);
    const double swing = depth_ * kMotionMs * 1e-3 * fs_;
    bool gliding = false;
    for (std::size_t i = 0; i < n_; ++i) {
      const double target = static_cast<double>(lengths_[i]);
      len_[i] += (target - len_[i]) * glideK;
      if (std::abs(target - len_[i]) < 1e-3) len_[i] = target;
      else gliding = true;
      phase_[i] += rateHz_ * (1.0 + 0.07 * static_cast<double>(i)) * dt;
      phase_[i] -= std::floor(phase_[i]);
      eff_[i] = len_[i] + (swing > 0.0 ? swing * std::sin(2.0 * 3.14159265358979323846 * phase_[i]) : 0.0);
    }
    crossoverPhase_ += rateHz_ * 0.83 * dt;
    crossoverPhase_ -= std::floor(crossoverPhase_);
    if (!gliding && depth_ == 0.0 && freezeAmount_ == 0.0 && freezeTarget_ == 0.0) { // at rest: back to stages 1-2 exactly
      moving_ = false;
      restoreStatic();
      return;
    }
    const double keep = 1.0 - freezeAmount_; // the loss in the log domain: g^(1 - f)
    for (std::size_t i = 0; i < n_; ++i) {
      gains_[i] = std::exp(eff_[i] * lnGamma_ * keep);
      highGains_[i] = damped_ ? std::exp(eff_[i] * lnGammaHigh_ * keep) : gains_[i];
    }
    if (damped_) {
      const double hz = std::clamp(crossoverHz_ * std::exp2(0.5 * depth_ * std::sin(2.0 * 3.14159265358979323846 * crossoverPhase_)),
                                   200.0, std::min(8000.0, 0.45 * fs_));
      const double g = std::tan(3.14159265358979323846 * hz / fs_);
      lpG_ = g / (1.0 + g);
    }
  }

  void restoreStatic() noexcept {
    gains_ = staticGains_;
    highGains_ = staticHigh_;
    lpG_ = staticLpG_;
    for (std::size_t i = 0; i < kMaxLines; ++i) eff_[i] = len_[i] = static_cast<double>(lengths_[i]);
  }

  static bool isPrime(std::size_t n) noexcept {
    if (n < 2) return false;
    for (std::size_t d = 2; d * d <= n; ++d)
      if (n % d == 0) return false;
    return true;
  }
  static std::size_t nextPrime(std::size_t n) noexcept {
    while (!isPrime(n)) ++n;
    return n;
  }
  static std::size_t nearestPrime(std::size_t n) noexcept {
    for (std::size_t d = 0;; ++d) {
      if (d < n && isPrime(n - d)) return n - d;
      if (isPrime(n + d)) return n + d;
    }
  }

  double fs_ = 48000.0;
  Settings settings_{};
  std::size_t n_ = 4;
  std::array<std::vector<float>, kMaxLines> lines_{};
  std::array<std::size_t, kMaxLines> lengths_{};
  std::array<double, kMaxLines> gains_{};
  std::array<double, kMaxLines> highGains_{};
  std::array<double, kMaxLines> lpState_{};
  double lpG_ = 0.0;
  bool damped_ = false;
  bool ready_ = false;
  std::size_t write_ = 0;
  // Stages 5-6.
  std::array<double, kMaxLines> staticGains_{}, staticHigh_{};
  std::array<double, kMaxLines> len_{}, eff_{}, phase_{};
  double staticLpG_ = 0.0, lnGamma_ = 0.0, lnGammaHigh_ = 0.0, crossoverHz_ = 2000.0;
  double depth_ = 0.0, rateHz_ = 0.1, crossoverPhase_ = 0.0;
  double freezeTarget_ = 0.0, freezeAmount_ = 0.0;
  std::size_t tick_ = 0;
  bool moving_ = false;
};

} // namespace genesis::timefield
