#pragma once

// Denormal policy (ADR-0014, Phase 2 Stage 0b): every real-time render runs with subnormal
// floating-point results flushed to zero, so decaying feedback, resonator and filter tails (Timefield)
// never fall into the slow subnormal range. The previous control state is restored on exit, so the
// host's own settings are untouched. Scope it around a whole callback, never per sample.
//   arm64 (Apple silicon): FPCR.FZ (bit 24), which applies to single and double precision.
//   x86-64: MXCSR FTZ (bit 15) and DAZ (bit 6), SSE arithmetic.

#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace genesis {

class ScopedFlushToZero {
public:
  ScopedFlushToZero() noexcept {
#if defined(__aarch64__)
    std::uint64_t fpcr = 0;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    saved_ = fpcr;
    asm volatile("msr fpcr, %0" : : "r"(fpcr | kFz));
#elif defined(__x86_64__) || defined(_M_X64)
    saved_ = _mm_getcsr();
    _mm_setcsr(static_cast<unsigned>(saved_) | kFtzDaz);
#endif
  }
  ~ScopedFlushToZero() {
#if defined(__aarch64__)
    asm volatile("msr fpcr, %0" : : "r"(saved_));
#elif defined(__x86_64__) || defined(_M_X64)
    _mm_setcsr(static_cast<unsigned>(saved_));
#endif
  }
  ScopedFlushToZero(const ScopedFlushToZero&) = delete;
  ScopedFlushToZero& operator=(const ScopedFlushToZero&) = delete;

private:
  static constexpr std::uint64_t kFz = std::uint64_t{1} << 24;
  static constexpr unsigned kFtzDaz = 0x8040u;
  std::uint64_t saved_ = 0;
};

} // namespace genesis
