# XFADE

**A transition instrument for DJs and live performers.** XFADE listens to two tracks at once and, as you move between them, creates the transition rather than just fading one out and the other in. It understands the music on both sides (energy, rhythm, brightness and space) and shapes how they meet.

XFADE runs entirely on your Mac, inside Ableton Live. No audio is ever uploaded and no internet connection is needed.

> **Status: proof of concept — playable in Ableton Live. Beta 3 is out to beta testers as a signed Mac installer.**
> - Built and tested: the mixer and its safety systems; the listening, morphing and generated-material layers; **Continue**, which keeps a finished track going with music made from it by small neural networks learning on your Mac; and the Live device.
> - New in beta 2: the **morph map** (a live picture of the transition), the experimental **Euclid** style for tracks at very different tempos, a steadier **tempo tracker** that can take each scene's tempo as a hint, and offline **Set map** tools that read a whole Live set (songs, stems, tempos, lighting cues).
> - New in beta 3: Euclid works with the steadier tempo tracker and your scene tempos; the Set map makes a ready-to-load **morph model for every transition** in your set; and a **one-click installer** (no Terminal needed).
> - Every installed version is kept, so you can go back to the last good one in one step (see the User Manual).
> - Also new: a tape-echo **Dub v2** with a **Space ↔ Time** control (switch **Tape** on in the device to try it; the original Dub stays the default until it has been heard).
> - Next: listening sessions in Live (each style, Continue, Euclid, Dub v2), then the final timing test on the demo audio device.
>
> See [What works today](#what-works-today).

## For artists

Beta testers receive **XFADE-beta3.pkg** through the beta program: quit Live, double-click it, and follow the steps. Then start with the **[User Manual](docs/USER_MANUAL.md)**. It explains in plain steps how to set up your Mac and Live set, how to play a transition with the mouse, and what each control does.

## How it works, in one picture

```mermaid
flowchart LR
    A[Track A] --> X[XFADE]
    B[Track B] --> X
    X --> O[Your speakers]
    F[You: crossfader + controls] --> X
```

Inside XFADE there are four layers:
1. **The mixer.** A dependable DJ crossfader with clean curves and output protection, so it never clips. Everything else builds on it, and you can always fall back to it.
2. **Morph.** XFADE maps the character of both tracks and steers EQ, filtering and space so one track's character flows into the other as you move the fader.
3. **Bridge.** New material made live from the two tracks (rhythmic re-sequencing, timbre transfer, dub echoes, frozen textures) to carry the moment between them.
4. **Continue.** When a track finishes before you've moved fully across, XFADE keeps it going.
   - Small neural networks have been learning the track while it played, and they re-sequence its last bars half a beat at a time.
   - It runs until you reach the other side. Pull the fader back and it comes back up.

Everything runs the same way from A to B as from B to A.

Developers: see **[Architecture](docs/ARCHITECTURE.md)**.

## What works today

| Part | Status |
|---|---|
| Mixer: crossfader curves, smooth gain, input trim, true-peak output protection | ✅ Built and tested |
| Offline renderer and real-time stress tester (developer tools) | ✅ Built and tested |
| 4-band EQ / isolator (from Genesis-Evo), transparent when not in use | ✅ Built and tested |
| Track sections (pad intro, full, rhythmic fade, tail…) | ✅ Built and tested; matches a reference analysis on 12 of 13 checks |
| Listening to both tracks (energy, brightness, timbre, rhythm, tempo) | ✅ Built and tested; tempo agrees with a reference analyser on 4 of 5 test tracks |
| Adaptive fading (the fade adjusts to how alike the two tracks are) | ✅ Built and tested; falls back to the normal fade if analysis stops |
| Morph layer (PCA-based, calibrated) | 🧪 Built, safe and off by default. A subtle benefit is heard in listening tests, though measurements show no steering gain yet. A model without calibration data now works too (it used to stay silently off) |
| Bridge: re-cut rhythm from both tracks, and B's sound playing A's groove | ✅ Built and tested; in the Live device |
| Transition styles: beat-aligned bass swap; staged frequency handover | ✅ Built and tested |
| Dub style (tempo-gliding echo, frozen space, from Genesis-Evo) | ✅ Built and tested; tails always decay on their own |
| **Dub v2:** tape echo first (repeats get darker and thinner, gentle saturation, slight wow), with a wide reverb that ducks under the music; one **Space ↔ Time** dial | 🧪 Built and tested; not yet the default (v1 stays until you have listened). In the device: **Tape** on, then the **Time ↔ Space** slider |
| Ableton Live device (mouse-driven), fed by two buses | ✅ Works in Live 12: first sound check passed; style-by-style listening next |
| **Continue:** when a track finishes, XFADE keeps playing new music made from it (small neural networks learn the track as it plays, on your Mac only) until you move fully to the next track | 🧪 Built and tested on all six test transitions: no loops, steady level, never above −1 dB. **Variation** and **Keep / Recycle** controls. Being tried in Live |
| Same behaviour in both directions (A → B and B → A) | ✅ Tested: the two directions match to within about −95 dB or better, on test tones and real tracks |
| Tempo: a steadier tracker (v2, the device default), which can use Live's tempo as each track's hint (**Tempo hint**, off by default) | 🧪 Built and tested: with the set's tempos it reads all 5 test tracks at the right tempo (the first tracker: 4 of 5) |
| **Euclid** style (experimental): for tracks at very different tempos that still share a rhythmic cycle (e.g. 12 beats against 17); the bass swaps where both beat grids meet. Idea from the Rhythmic Bridge project | 🧪 Built and tested; choose it in **Mode** (Auto uses it only with **Euclid in Auto** on). Euclidean grain patterns with **Attack / Decay / Release / Body** and a **Neural** amount (how much generated sound comes through) |
| Set map (developer tool for now): reads a whole Live set offline: songs (scenes or arrangement sections) made of the stems you choose, tempos from scenes and locators, a style, warnings and a ready-to-load morph model for each transition in your set's order (never reordered) | 🧪 Built and tested offline; not in the device yet |
| Lighting cues (developer tool for now): reads the DMXIS light show and Resolume notes from the set; you label the DMX channels once in a prep file | 🧪 Built and tested offline. Using cues to shape the sound (**Cue follow**, off by default; Cues or Busking) is planned. XFADE never sends anything to the lights |
| Morph map: a live picture of both tracks and the transition in the device, drag along the path to move the fader | 🧪 Built and tested (display only: it never changes the sound); trying it in Live next |
| Morph **Path** (Linear / DJ) and **Excursion** (a darker detour mid-transition, from the latent-space-fader prototype) | 🧪 Built and tested: off changes nothing, and both directions match |
| Mac installer (`.pkg`, signed): installs the device and its Max parts, keeps the version for rollback, includes an uninstaller | ✅ Signed and notarised by Apple (opens without a warning); shared through the beta program, never in this repo |
| Saving the loaded morph model with the Live set | ⏳ Planned |

## For developers: build and test

macOS (Apple silicon), Apple clang, CMake and Ninja. Dependencies come from Homebrew:

```sh
brew install ninja googletest libsndfile portaudio
cmake -B build -G Ninja && cmake --build build
ctest --test-dir build -L "unit|realtime|genesis"
```

To use XFADE in Ableton Live on your Mac (needs Live 12 Suite):

```sh
git clone --depth 1 https://github.com/Cycling74/max-sdk-base.git external/max-sdk-base   # MIT, not in this repo
cmake -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release -DXFADE_BUILD_TESTS=OFF
cmake --build build-rel --target xfade_tilde xfade_latent
tools/m4l/install.sh build-rel beta3   # with Live and Max closed: installs the signed Max package and the device, and keeps a copy as "beta3"
tools/m4l/rollback.sh                  # lists the kept versions; tools/m4l/rollback.sh beta1 puts beta 1 back
```

Known-good versions are also tagged in git (`xfade-beta1`, `xfade-beta2`, `xfade-beta3`).

To make the beta installer (needs the Developer ID certificates; the `.pkg` goes to `dist/`, which is git-ignored and never pushed):

```sh
tools/installer/make_pkg.sh build-rel beta3                        # signed
NOTARY_PROFILE=xfade-notary tools/installer/make_pkg.sh build-rel beta3   # signed, notarised and stapled
```

Every push runs the same tests in the cloud (GitHub Actions), including a memory-safety build and an offline timing check. Tests that need the benchmark audio run only on the development machine, because that audio is never shared. Details are in [Architecture](docs/ARCHITECTURE.md).

## Credits

- Effects (Timefield, SpaceField, filter bank) and the true-peak detector come from [Genesis-Evo](https://github.com/harij85/Genesis-Evo); see [`third_party/genesis_evo/PROVENANCE.md`](third_party/genesis_evo/PROVENANCE.md).
- Continue's small feed-forward network and its fragment-choosing approach, and the morph map's look and excursion, are ported from the Latent Space Fader research prototype (branch `codex/latent-space-fader-poc`).
- The Euclid style's shared-cycle and Euclidean-pattern ideas come from Rhythmic Bridge, another hackathon project (reimplemented in C++; no code copied).
- Built for the Music Hackspace hackathon.

## License

Licensed under the [MIT License](LICENSE), covering the project source code and documentation. Third-party dependencies retain their respective licenses; vendored source attribution is recorded in [Genesis-Evo provenance](third_party/genesis_evo/PROVENANCE.md).
