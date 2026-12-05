# XFADE

**A transition instrument for DJs and live performers.** XFADE listens to two tracks at once and, as you move between them, creates the transition rather than just fading one out and the other in. It understands the music on both sides (energy, rhythm, brightness and space) and shapes how they meet.

XFADE runs entirely on your Mac, inside Ableton Live. No audio is ever uploaded and no internet connection is needed.

> **Status: proof of concept, in development.** The core mixer, its safety systems and the test tools are built and tested. The listening, morphing and generated-material layers are built; the Ableton Live devices are built and now being tested inside Live. Next: small local neural listeners. See [What works today](#what-works-today).

## For artists

Start with the **[User Manual](docs/USER_MANUAL.md)**. It explains in plain steps how to set up your Mac and Live set, how to play a transition with the mouse, and what each control does.

## How it works, in one picture

```mermaid
flowchart LR
    A[Track A] --> X[XFADE]
    B[Track B] --> X
    X --> O[Your speakers]
    F[You: crossfader + controls] --> X
```

Inside XFADE there are three layers:
1. **The mixer.** A dependable DJ crossfader with clean curves and output protection, so it never clips. Everything else builds on it, and you can always fall back to it.
2. **Morph.** XFADE maps the character of both tracks and steers EQ, filtering and space so one track's character flows into the other as you move the fader.
3. **Bridge.** New material made live from the two tracks (rhythmic re-sequencing, timbre transfer, dub echoes, frozen textures) to carry the moment between them.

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
| Morph layer (PCA-based, calibrated) | 🧪 Built, safe and off by default; listening tests pending (first measurements show no steering benefit yet) |
| Bridge: re-cut rhythm from both tracks, and B's sound playing A's groove | ✅ Built and tested offline; not yet in Live |
| Transition styles: beat-aligned bass swap; staged frequency handover | ✅ Built and tested |
| Dub style (tempo-gliding echo, frozen space, from Genesis-Evo) | ✅ Built and tested; tails always decay on their own |
| Ableton Live devices (mouse-driven): XFADE + XFADE Send | ✅ Built and unit-tested; ⏳ being tested inside Live |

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
cmake --build build-rel --target xfade_tilde
tools/m4l/install.sh        # copies the signed xfade~ package into Max, copies the devices into Live's User Library
```

Every push runs the same tests in the cloud (GitHub Actions), including a memory-safety build and an offline timing check. Tests that need the benchmark audio run only on the development machine, because that audio is never shared. Details are in [Architecture](docs/ARCHITECTURE.md).

## Credits

- Effects (Timefield, SpaceField, filter bank) and the true-peak detector come from [Genesis-Evo](https://github.com/harij85/Genesis-Evo); see [`third_party/genesis_evo/PROVENANCE.md`](third_party/genesis_evo/PROVENANCE.md).
- Built for the Music Hackspace hackathon.
