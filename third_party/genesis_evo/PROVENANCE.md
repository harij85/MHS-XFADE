# Genesis-Evo FX modules vendored into XFADE

**Source:** https://github.com/harij85/Genesis-Evo, tag **`phase2-completion-2026-11-25`**, commit `73affbf8c12d5028f41b2b608dc447666ad2f3c4`.

This is the most recent stable version: the Phase 2 completion milestone in its CHANGELOG. The later commits on `v1-beta` (`fc23447`, `d5efb96`, `cec62aa`) change documentation only, with no differences under `src/` or `tests/`.

**User decision (2026-12-05):** take XFADE's effects from Genesis-Evo's Timefield, SpaceField and filter bank instead of designing them from scratch.

## Rules

- These files are copied **unchanged**, with the same paths, the same `genesis` namespace and the same comments, so they can be compared against the tag and updated from it.
- The one exception is listed under Modifications.
- XFADE code wraps these modules; it does not edit them. Bounds that XFADE needs (for example delay feedback ≤ 0.75 from the DJ mixer brief) are enforced in the XFADE wrappers.
- When updating, copy the new versions from a newer stable tag, re-run the vendored tests, and update this file.

## Files

| File | Genesis-Evo role | XFADE use |
|---|---|---|
| `src/core/timefield/band_splitter.hpp` | LR4 crossover tree, up to 8 bands; allpass compensation so the bands sum to an allpass (flat magnitude, zero latency) | Sprint 3 **spectral processor**: 4 bands at 180 / 500 / 3000 Hz per deck (gate G4); per-band gain is the latent EQ-cut actuator |
| `src/core/timefield/return_eq.hpp` | TPT state-variable bell / low shelf / high shelf, glitch-free under modulation | Shelf and bell actuators; EQ on FX returns |
| `src/core/timefield/time_module.hpp`, `loop_shaper.hpp` | Band time line: Lagrange-3 delay, feedback (|g| ≤ 0.95) with damping, ADAA loop stage | **G5 tempo-bridging dub delay** (XFADE clamps feedback to ≤ 0.75). **Dub v2 tape echo** (`include/xfade/fx/tape_echo.hpp`): the loop stage is engaged — its soft curve is the tape saturation, its DC blocker the per-pass high pass, the damping the per-pass low pass; wow/flutter and the smoothstep glide are XFADE's, on the frame's delay |
| `src/core/timefield/fdn.hpp`, `space_field.hpp`, `space_module.hpp` | SpaceField: predelay, early taps, diffusion, FDN late field; exact T60; T60 = ∞ freeze | **Reverb send**; **freeze** for texture/tail capture (Bridge G3/E03). **Dub v2 controlled space** (`include/xfade/fx/controlled_space.hpp`): pre-delay, motion, freeze, and the T60 shortened on release through `configure(..., glide = true)`; send filters, sidechain ducking and mid/side are XFADE's |
| `src/core/timefield/response_module.hpp` | Stereo-linked dynamics + transient (±12 dB) unit | Dry-path ducking during overlap; transient actuator for the latent layer |
| `src/core/filter_bank.hpp` | 12/24/48-band resonant TPT band-pass bank, measured gain law, smooth level ramps | **Bridge G2** groove–timbre transfer (band-wise envelopes); **G6** key-tuned resonators |
| `src/core/timefield/primitives.hpp` | Biquad/Butterworth sections, first-order allpass, delay line | Support for the above; Dub v2's tape head low pass and its reverb send high/low passes |
| `src/core/smoother.hpp`, `math.hpp`, `sine_poly_*coefficients.hpp` | One-pole smoother, dB/one-pole helpers, sine polynomial tables | Support for the above |
| `src/core/denormal.hpp` | `ScopedFlushToZero` (arm64 FPCR.FZ / x86 FTZ+DAZ) | Wrap every XFADE audio callback so feedback and filter tails never go denormal |

Not taken: `band_network.cpp` (the Genesis engine's orchestrator: modulation, motion, parameter registry), `shaper.*`, `timefield_morph.hpp` (bound to the Genesis parameter registry), the synth voices and the oscillators.

## Modifications

1. `src/core/filter_bank.hpp`: `#include "core/partial_bank.hpp"` → `#include "core/control_tick.hpp"`. It used only `kControlTickSamples = 16` from that 1,100-line synth header.
2. `src/core/control_tick.hpp` is new (XFADE). It holds that one constant, copied unchanged.

All other files are byte-identical to the tag. Verify with:

```sh
git -C <genesis-evo clone> checkout phase2-completion-2026-11-25
for f in $(cd third_party/genesis_evo/src && find . -name '*.hpp' ! -name control_tick.hpp); do
  cmp third_party/genesis_evo/src/$f <genesis-evo clone>/src/$f || echo "changed: $f"; done
```

## Tests

Copied unchanged with their harness (`tests/main.cpp`, `tests/support/check.hpp`):
- `test_fdn.cpp`
- `test_space_field.cpp`
- `test_filter_bank.cpp`
- `test_return_eq.cpp`

They run as the CTest entry `genesis_evo_tests`, labelled `unit;genesis`.

The band splitter, time module, loop shaper and Response unit are tested in Genesis-Evo only through its engine (`test_band_rack`, `test_timefield_loop`, `test_response`), which XFADE does not vendor. XFADE therefore tests them through its own wrappers, in `tests/unit`, written in GoogleTest:
- splitter sum flat within ±0.5 dB from 30 Hz to 18 kHz (G4)
- delay feedback bounded and loop energy decaying
- Response gain = 1 at mix 0 (exact)
- zero allocations, with `RtGuard`

## Related earlier port

`include/xfade/dsp/true_peak*.hpp` and `src/dsp/true_peak*.cpp` were ported (namespace changed to `xfade::dsp`) from `src/core/true_peak*` and `OutputStage::limit()` at `cec62aa`. Those files are identical at `phase2-completion-2026-11-25`, so the port also matches the stable tag.
