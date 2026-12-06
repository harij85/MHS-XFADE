# XFADE — Architecture (developer overview)

A short guide to how XFADE is put together. Artists should read the [User Manual](USER_MANUAL.md).

## Principles

- **The performer is in charge.** The fader reaches the audio without waiting for any analysis, and the endpoints are exact (all A or all B).
- **Layers, each a fallback for the next:** mixer → morph → bridge → continuation. Turning a layer off, or a layer failing, leaves the one below untouched (bit-identical, tested).
- **Direction-free.** Everything that depends on the direction of a transition is measured from the outgoing deck, so B → A is the exact mirror of A → B.
- **Real-time safe.** The audio thread never allocates, locks, waits or does file I/O. Workers communicate through lock-free queues.
- **Local only.** All analysis and processing happens on the machine. No network at runtime.
- **Tested before trusted.** Every module has unit tests, plus an allocation test for anything on the audio thread.

## Signal flow

```mermaid
flowchart LR
    subgraph Mixer["Layer 1: Mixer (built)"]
        TA[Trim A] --> EA[EQ A] --> VA[Fader VCA A]
        TB[Trim B] --> EB[EQ B] --> VB[Fader VCA B]
        VA --> S[Sum]
        VB --> S
        S --> L[True-peak limiter] --> O[Out]
    end
    LA["Listener A (built)"] & LB["Listener B (built)"] --> M["Layer 2: Morph (PCA + calibration)"]
    LA & LB --> AD["Adaptive fade law (built)"]
    AD -. validated snapshots .-> VA & VB
    M -. bounded EQ / filter / send offsets .-> EA & EB
    BR["Layer 3: Bridge (built: slice re-sequencer, groove–timbre, dub network)"] --> S
    TC["Transition controller (built)"] -. band trims, Bridge amount .-> EA & EB & BR
    F[Fader + controls] --> VA & VB & M & BR
    CO["Continuation (built): a finished deck's input, generated"] -. replaces .-> TA & TB
    LA & LB -. beat slices .-> CM["Continuation model (worker): ESN + MLP + baselines"]
    CM -. next fragment .-> CO
```

- **Mixer** (`include/xfade/mixer/mixer_core.hpp`): input trim → a fader gain from the selected curve (Linear, Equal power, Dipped, Fast cut) → sum → true-peak limiter at −1 dBTP. Every gain is ramped (`VirtualVca`), so nothing ever clicks. **Bypass** mode is a plain equal-power crossfade (what **Abort** falls back to), with the safety systems still on.
- **Listeners** (`include/xfade/features/`, `ingest/`, `analysis/`): each track is heard on its own through a lock-free ingest queue. Every 512 samples a listener measures a fixed, versioned set of 35 features (level, four frequency bands, brightness, flux, onsets, timbre (MFCC), stereo width, pitch classes) plus tempo and beat phase. A/B correlation drives an **adaptive fade law**, smoothly between linear and equal power. If analysis is stale or invalid it falls back to the performer's curve, and when switched off it is bit-identical to the plain mixer.
- **Morph** (built, experimental, off by default; `include/xfade/latent/`):
  - A shared PCA model per track pair (8 components from 23 features; chroma excluded) is fitted offline (`xfade_fit_pca`).
  - The output is heard by a third listener, so the controller works closed-loop.
  - A sensitivity matrix J, measured offline per pair (`xfade_calibrate`), drives a bounded, cut-only controller. J belongs to the deck orientation it was measured in. Without J, the deterministic mapping is used automatically.
  - The trajectory runs from the **outgoing** deck's state to the incoming one's (from the transition controller), so the DJ-informed timing (bass late, brightness early) holds in both directions.
  - Measurements show the layer is safe and transparent when off, but it does not yet steer the mix closer to its target; in listening tests a subtle benefit is heard.
- **Morph — design intent:**
  - Both tracks' features are projected into one shared PCA space, and the fader position traces a path from A's state to B's.
  - A calibrated sensitivity matrix turns that path into small, bounded changes to EQ, filters and sends.
  - It never changes the fader's gain law. At either end of the fader, or at depth 0, it has no effect.
- **EQ** (`include/xfade/fx/spectral_processor.hpp`): a 4-band isolator per deck (180 / 500 / 3000 Hz) built on Genesis-Evo's Linkwitz–Riley band splitter. Band trims are cut-only and sit before the fader. While every band is at unity the output is the untouched dry signal, because the crossover's phase shift alone raises peaks on mastered tracks.
- **Bridge** (`include/xfade/bridge/`): new material made live from both tracks.
  - **Slice re-sequencer:** a new pattern cut from the last 8 beats of each track, locked to the outgoing beat.
  - **Groove–timbre:** B through a resonant filter bank whose bands follow A's rhythm.
  - **Dub network:** Genesis-Evo's delay (time glides from A's beat to B's, damped feedback ≤ 0.75) and SpaceField reverb (fills while the send is open, frozen at the "throw", released at Resolve).
  - **Dub v2** (`TapeDubBridge`, selectable with `set_dub_version(2)` / `dubv 2`; v1 is the default): a tape echo (`fx::TapeEcho`: Genesis time line with its loop stage as saturation and per-pass high pass, damping as per-pass low pass, dotted-1/8 / 1/4 stereo offset, wow/flutter, smoothstep tempo glide) and a controlled space (`fx::ControlledSpace`: SpaceField behind HP/LP send filters and a tempo pre-delay, ducked by the dry send and the repeats, mid/side width, decay shortened on release). One **Space ↔ Time** dial (`set_dub_space`, `dubspace 0..1`, default 0.3) crossfades them at equal power through ramped VCAs. The version is latched per transition.
  - Capture rings keep the last 32 s of each deck.
  - Tails always finish on their own: a generator keeps sounding after the fader comes to rest until it is quiet (bounded at 8 s), then the Bridge fades out.
  - A level matcher keeps the Bridge below the dry mix (−3 dB, attenuation only). The Bridge has its own amount control and a 2 ms kill. While it plays, the dry tracks make room (energy-preserving), so it replaces rather than piles on.
- **Transition controller** (`include/xfade/transition/`): follows the fader through Idle → Prepare → Transition → Handover → Resolve → Complete, with hysteresis. It never moves the fader.
  - **T01:** a beat-aligned bass swap plus the slice re-sequencer.
  - **T02:** a staged band handover plus groove–timbre.
  - **T03:** the dub network carries the outgoing track away while the incoming one arrives independently, with no beatmatching.
  - **T04 Euclid** (experimental; `include/xfade/rhythm/`): the analysis worker finds the two beat grids' shared cycle (p·To ≈ q·Ti, p, q ≤ 24, cycle ≤ 8 s, drift ≤ max(5 ms, 0.1% of the cycle)) and publishes it A-oriented in the policy snapshot; the controller re-orients it for the outgoing deck and freezes it for the transition. Bands as T01, but the bass swaps at the next point where both grids coincide (10 ms); the Bridge is the slice re-sequencer. No shared cycle → T03.
  - **Auto** picks T01 (tempo gap under 3%), T02 (under 8%) or T03 (larger gap, or an unreliable tempo); with `t04_in_auto` (device: **Euclid in Auto**, off) it picks T04 for gaps ≥ 8% that share a cycle.
  - **Abort** returns to a plain crossfade.
- **Engine** (`include/xfade/engine/xfade_engine.hpp`): composes all of the above for one audio callback. With the strategy set to None it is exactly the mixer.
- **Tempo** (`include/xfade/features/`): `TempoTracker` (v1, the core default, so offline renders are unchanged) and `TempoTrackerV2` (the device default): bar-structure scoring, up to four hypotheses with hysteresis, an alternate reading (1/2, 2/3, 3/4, 4/3, 3/2, 2) and an optional **prior**. The prior is per deck: the analyzer latches the host tempo for a deck while its track starts (a Live scene launch sets the tempo and starts that scene's audio together) and holds it, so a later scene launch on the other deck doesn't relabel it.
- **Live device** (`integration/max/`):
  - `DeviceHost` holds all the device logic, with no Max dependency, so it is unit-tested.
    - Controls are atomics, safe from any thread.
    - Engines are built on the main thread and handed to the audio thread. Loading a morph model, or switching the tempo tracker, swaps engines with a 20 ms crossfade, so it never clicks, and the old engine is freed on the main thread.
    - Status reaches the display about 30 times a second through a lock-free "latest wins" buffer.
    - Its output is bit-identical to the engine it wraps.
  - `xfade~` is a thin Max/MSP shell around `DeviceHost`. Inputs: 4 signal (A L/R, B L/R). Outputs: 2 signal plus status messages.
  - The **XFADE** device (`tools/m4l/build_devices.py`) sits on its own track fed by two buses through Live's mixer: `plugin~ 1 2` is the track input (Audio From: track A) and `plugin~ 3 4` is an extra device input that track B's Audio To targets ("XFADE 3/4"), as in Ableton's four-in/four-out example.

- **Continuation** (`include/xfade/generate/`; built, on in the Live device, off in the engine by default):
  - **Audio thread** (`Continuation`):
    - Each deck is kept in a fixed 48 s RAM ring and cut into half-beat slices on the listener's beat grid.
    - When a deck's track ends (−50 dBFS for 0.5 s after at least 8 s of music) and the fader isn't fully on the other deck, its input is replaced by generated audio. It then goes through that deck's trim, EQ and fader, so the fader controls it.
    - Fragments play with 5 ms overlaps, chosen two ahead by the worker.
    - Memory **Keep** (default): the real audio is the fixed source while generating.
    - Memory **Recycle**: generated audio is written back at the write head, so within one ring length the original is gone. Generated material is reused only once it is half a ring old, because reading fresh output back is a feedback delay, i.e. a loop.
    - It stops at the far end of the fader, or when real audio returns (50 ms handback). The ring is then zeroed a little per block.
    - Nothing touches storage. If the worker is late, a fallback (one bar back) keeps it going.
  - **Worker** (`ContinuationModel`) scores four predictors of the next slice's features on the same stream. The best one sets the target, and the next fragment is chosen as in the research POC by:
    - distance to the prediction, scaled by the candidates' median;
    - continuity (a **Variation** control sets the jump cost);
    - on-beat / off-beat match;
    - a recency cost over the last 48 choices.

    The predictors are:
    - an echo state network (online, inputs centred);
    - a 12→32→6 MLP retrained in the background (ported from the latent-space-fader research POC);
    - an adaptive linear predictor;
    - persistence.
  - **Granular** is the non-neural baseline (sine-windowed grains, which keep their power through Recycle's write-back).
  - **Live's tempo** can optionally provide the beat grid.
  - **Off = bit-identical** (all benchmark renders sample-identical).
  - **Evidence:**
    - `xfade_render --continuation` renders neural Keep, neural Recycle and granular per fixture, and reports level, peak, the run-on share and predictor scores.
    - On all fixtures the continuation's bar-to-bar self-similarity is at or below the source's (no loops).
    - The neural predictors beat the baselines on 5 of 6 fixtures.

### Direction symmetry

A transition from A to B behaves exactly like the same transition from B to A. Swapping the tracks between the decks and mirroring the fader gives the same output to within float rounding (about −120 dB; −90 dB for the closed-loop morph layer).
- Tested in `tests/unit/test_symmetry.cpp`, and on the benchmark fixtures with `xfade_render --mirror`.
- Everything that depends on direction is measured from the **outgoing** deck: strategies, the morph trajectory and continuation.
- A calibrated morph model (`sensitivity.txt`) belongs to the deck orientation it was measured in.

### Morph map (latent visualiser)

The device's right-hand panel draws the transition in latent space. It is display only.
- **Worker:** `analysis::LatentMonitor` sees every listener frame (read-only). About 31 times a second it projects A, B and the output into a 2-D plane and publishes a fixed-size `LatentTelemetry` (264 bytes) through `rt::TripleBuffer`. It pairs A's and B's frames by position.
  - **With a pair model**, the plane is the model's first two components: the space the morph layer steers in. The target and path come from `latent::TrajectoryShape`, the same code the `LatentController` steers with.
  - **Without one**, it uses `latent::ViewMap`: a 2-D PCA of the last ~60 s of both decks, refitted every 5 s. It has fixed memory (~110 KB), takes about 0.3 ms per fit and never allocates. It never steers.
- **Main thread:** `DeviceHost::poll_telemetry` reads the newest engine. `xfade~` sends it as an `lview` message, and `xfade.latent` (a jbox UI external, no audio) decodes it with `host::LatentView` and redraws through a qelem.
- **Gesture:** a drag along the path sends u to the **Position** parameter, never straight to `xfade~`, so Live automation keeps working.
- **Path:** `TrajectoryShape` holds the path: Linear or DJ-informed, plus the optional **excursion** from the latent-space-fader prototype, e·sin(πp) toward −8 dB bass and −5 dB highs. It is measured from the outgoing deck. The excursion only moves the target, so it only changes the bounded cuts, and 0 adds nothing (bit-identical).

### Live integration notes

- Max for Live devices on different tracks are processed separately: `send~`/`receive~` between them delivered no audio, so B comes in through the device's extra input via Live's mixer routing.
- macOS on Apple silicon refuses an external whose signature doesn't cover the whole bundle; the build signs `xfade~.mxo` and `xfade.latent.mxo` after linking. Each has its own bundle identifier.
- Max's `.amxd` loader needs the complete project block in the patcher (a missing `searchpath` crashed Live while loading).

## Threads

| Thread | Does | Never does |
|---|---|---|
| Audio callback | Mixer, effects, Bridge, continuation playback (RAM ring, slices, incremental clear); applies the latest control snapshot | Allocate, lock, wait, I/O, analysis, model inference or training |
| Analysis worker | Listeners, PCA projection, morph controller (about 30 Hz); continuation model: learning, background MLP retrains, choosing fragments; morph map telemetry and its display-only map | Touch audio buffers directly |
| Control / UI | Parameter changes, meters, displays; the morph map (`xfade.latent` paints on Max's main thread via a qelem) | Block the audio thread |

Data moves through `rt::SpscRing` (lock-free, fixed size) and, for status and display, `rt::TripleBuffer` (latest value wins). Stale or invalid analysis makes the morph layer fade back to the plain mixer.

## Code map

| Path | Contents |
|---|---|
| `include/xfade/`, `src/` | Core library `xfade_core`: DSP (`dsp/`), mixer (`mixer/`), real-time utilities (`rt/`), diagnostics (`diagnostics/`), control (`control/`) |
| `third_party/genesis_evo/` | Effects from Genesis-Evo, unchanged: band splitter, EQ, delay, SpaceField reverb, filter bank. See `PROVENANCE.md` |
| `tools/xfade_render/` | Offline renderer: plays a benchmark transition through the real instrument and writes audio plus metrics. `--continuation`: the outgoing track ends and continues. `--mirror`: the direction check |
| `tools/xfade_live/` | Real-time stress tester on a real audio device (`--continuation`: track A ends every loop, so generation runs) |
| `integration/max/` | `DeviceHost`, `LatentView` (the morph map's logic, no Max), the `xfade~` Max external and the `xfade.latent` display external (both need the open-source Max SDK in `external/`, not in the repo) |
| `tools/m4l/` | Builds the Live device (`build_devices.py`, which also checks its audio, panel and control wiring) and installs it (`install.sh`: refuses while Live/Max run, signs and copies the Max package, copies the device into the User Library, and keeps each install in `~/Documents/XFADE Releases/<label>`); `rollback.sh` puts a kept version back; a Max smoke-test patch |
| `include/xfade/rhythm/` | Euclidean patterns (Bjorklund) and the two tempos' shared cycle, coincidence points and related echo periods (T04) |
| `tools/installer/` | Beta installer: `make_pkg.sh` stages the Max package (externals re-signed with Developer ID, hardened runtime), the device and the User Manual (`md_to_html.py`, one self-contained page) into a signed `.pkg`; `postinstall` copies them into the logged-in user's Max and Live folders and saves the version for rollback; optional notarisation (`NOTARY_PROFILE`). Output in git-ignored `dist/` |
| `tools/setmap/`, `tools/xfade_setmap/` | Offline Set map: reads an `.als` (gzipped XML) or a manifest; songs of chosen stems (summed in memory), tempos from scenes, scene names, locators and tempo automation; one shared latent space plus one morph model per transition (`models/NN A -> B/model.txt`, loadable by the device, uncalibrated); per-transition style and warnings in the set's order; lighting cues (DMXIS clip envelopes, Resolume notes) with an artist-written roles file. Derived data only, never committed |
| `tools/sonic-annotator/`, `tools/feature-validation/` | Offline reference analysis (Vamp, at 48 kHz) and checks; the tempo gate takes the set tempo, or else the best-supported reference, and reports related levels instead of passing them |
| `tools/xfade_bench/` | Offline timing check on synthetic audio (runs in CI) |
| `include/xfade/engine/`, `bridge/`, `transition/`, `fx/` | The whole instrument, the generators, the transition logic, the EQ |
| `include/xfade/generate/` | Continuation: `Continuation` (audio thread), `ContinuationModel` (worker), `EchoStateNetwork`, `TransitionMlp` |
| `include/xfade/latent/` | Morph: PCA model, trajectory (with the excursion), latent controller, sensitivity file I/O, the display-only view map |
| `tools/xfade_features/` | Runs the real listener over a track and writes features, onsets and tempo (validation and model fitting) |
| `tests/` | GoogleTest: `unit`, `realtime` (allocation checks), `benchmark` (local benchmark audio only) |
| `benchmarks/` | Local only (not in the repo): frozen benchmark transitions (`spec.ini`), reference analysis and latent models, all made from the artist's music |

## Testing

| Tier | Where | What |
|---|---|---|
| Local | Development Mac, about 1 min | Everything, including benchmark renders with the (unshared) benchmark audio |
| Cloud | GitHub Actions, macOS Apple silicon, every push | Unit, real-time and Genesis tests (including continuation and direction symmetry on synthetic audio); the same under AddressSanitizer + UBSan; offline timing check |
| Target | The demo Mac and its audio device | Real-time stress test: callback timing and dropout counting. It can't run in the cloud because cloud machines have no audio hardware |

```sh
brew install ninja googletest libsndfile portaudio
cmake -B build -G Ninja && cmake --build build
ctest --test-dir build -L "unit|realtime|genesis"          # what CI runs
cmake -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-rel
build-rel/xfade_bench --seconds 60                          # offline timing check
build-rel/xfade_live --list-devices                         # real-time tools (local)
build-rel/xfade_render benchmarks/T01/spec.ini out --root . --continuation   # continuation renders (local audio)
build-rel/xfade_render benchmarks/T01/spec.ini out --root . --mirror         # A->B vs B->A check (local audio)
build-rel/xfade_render benchmarks/T02/spec.ini out --root . --tempo v2 --prior 170 160 --excursion 0.5   # newer features
tools/installer/make_pkg.sh build-rel beta3       # signed beta installer -> dist/XFADE-beta3.pkg (NOTARY_PROFILE=... to notarise)
build-rel/xfade_setmap --manifest set.txt out    # Set map (also --als <set.als>, --cues-template <set.als>)
```

Renders are compared by their audio data, not by file hash: libsndfile writes a timestamp into each WAV header.

## Conventions

- One concept per module. Each header opens with what the module is for and its real-time contract.
- Comments explain *why*.
- Code taken from Genesis-Evo is not edited. It is wrapped, with any XFADE limits applied in the wrapper.
