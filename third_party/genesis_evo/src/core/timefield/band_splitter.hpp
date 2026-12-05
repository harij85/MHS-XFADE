#pragma once

// ADR-0052 (CR-017 stage 1): the band splitter. An LR4 tree splits one channel into up to 8 bands (band i is the low pass
// of what remains after crossovers 0..i-1); each band then passes the allpasses of the crossovers it did not pass
// (compensation, so the bands sum to an allpass of the input), its gain and polarity, and its phase rotation (four
// first-order allpasses). Gain and phase are band-strip controls (CR-011): they act before the band's rack.
// The coefficients are set by the band network per control tick; this owns the filter states, per channel.
// Real time: noexcept, bounded, allocation-free. Exactly the arithmetic of BandNetwork::shape before (ADR-0052).

#include "core/timefield/primitives.hpp"

#include <array>
#include <cstddef>

namespace genesis::timefield {

class BandSplitter {
public:
  static constexpr int kMaxBands = 8;

  std::array<BiquadCoefficients, kMaxBands - 1> lowPass{}, highPass{}, allPass{}; // per crossover

  // One channel's input sample -> each band's signal. gain: per band (polarity included); phaseOn / phaseC: whether a
  // band's phase rotation runs this frame and its first-order allpass coefficient.
  void shape(std::size_t ch, double x, int bands, const std::array<double, kMaxBands>& gain,
             const std::array<bool, kMaxBands>& phaseOn, const std::array<double, kMaxBands>& phaseC,
             std::array<double, kMaxBands>& out) noexcept {
    Channel& c = channel_[ch];
    // Split: band i = LR4 low pass of what remains after crossovers 0..i-1 (high passed).
    double rest = x;
    for (int i = 0; i + 1 < bands; ++i) {
      const auto k = static_cast<std::size_t>(i);
      out[k] = c.split[k][1].process(c.split[k][0].process(rest, lowPass[k]), lowPass[k]);
      rest = c.split[k][3].process(c.split[k][2].process(rest, highPass[k]), highPass[k]);
    }
    out[static_cast<std::size_t>(bands - 1)] = rest;
    for (int b = 0; b < bands; ++b) {
      const auto bb = static_cast<std::size_t>(b);
      // Compensation: the allpasses of the crossovers band b did not pass (b+1 .. bands-2).
      double y = out[bb];
      for (int j = b + 1; j + 1 < bands; ++j) y = c.compensation[bb][static_cast<std::size_t>(j)].process(y, allPass[static_cast<std::size_t>(j)]);
      y *= gain[bb];
      if (phaseOn[bb])
        for (auto& section : c.phase[bb]) y = section.process(y, phaseC[bb]);
      out[bb] = y;
    }
  }

  // The inputs differ for the first time: channel 1 takes channel 0's filter state (identical so far).
  void unlink() noexcept {
    channel_[1].split = channel_[0].split;
    channel_[1].compensation = channel_[0].compensation;
    channel_[1].phase = channel_[0].phase;
  }

  void clear() noexcept {
    for (auto& ch : channel_) {
      for (auto& x : ch.split) for (auto& s : x) s.reset();
      for (auto& x : ch.compensation) for (auto& s : x) s.reset();
      for (auto& x : ch.phase) for (auto& s : x) s.reset();
    }
  }

private:
  struct Channel {
    std::array<std::array<Biquad, 4>, kMaxBands - 1> split{}; // per crossover: LP, LP, HP, HP
    std::array<std::array<Biquad, kMaxBands - 1>, kMaxBands> compensation{};
    std::array<std::array<Allpass1, 4>, kMaxBands> phase{};
  };
  std::array<Channel, 2> channel_{};
};

} // namespace genesis::timefield
