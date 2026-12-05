# Latent Space Fader

Standalone local macOS research POC. The existing DJ X Fade source, build, and behaviour are unchanged. This directory has its own CMake project and app bundle; it uses the existing FFT implementation without changing it.

## Build and run

Apple Silicon macOS, Xcode command-line tools, and CMake are sufficient. No JUCE, Eigen, package download, server, API key, neural network, or audio upload is needed.

From the repository root:

```sh
cmake -S experiments/latent-space-fader -B experiments/latent-space-fader/build -DCMAKE_BUILD_TYPE=Release
cmake --build experiments/latent-space-fader/build -j 4
open experiments/latent-space-fader/build/LatentSpaceFader.app
ctest --test-dir experiments/latent-space-fader/build --output-on-failure
```

The app uses the Mac's default audio output. Mono/stereo formats supported by Apple's ExtAudioFile decoder are converted locally to 48 kHz stereo. Decoded audio stays in memory, capped at 512 MiB per deck (roughly 23 minutes). Files that are empty, unsupported, corrupt, or too large produce a visible error and preserve the previously loaded decks. No audio is bundled.

## Try the experiment

1. Load A and B. Each load decodes and analyses on a background thread. Existing audio remains playable during loading; installation briefly stops and drains the callback before replacing a deck. The shared PCA basis is frozen until another file is loaded.
2. Press Play (Space), Pause, or Restart both. Click either waveform to seek that deck independently; each deck also has its own restart button. Tracks run at their original tempo with independent positions. They are not beat matched.
3. LINK starts enabled. Either fader then moves both. Switch LINK off to control the two faders independently; enabling it again aligns the latent fader to the DJ fader.
4. Hold the DJ fader still and move the latent fader. Toggle **Latent processing** to compare with the conventional equal-power crossfade at the same playback positions and DJ gains. Bypass does not change either fader. Master output starts at −6 dB.
5. Start with **Linear latent fade**. Then try **Latent excursion**, whose depth adds a bass/brightness dip derived from the actual PCA loadings. Excursion is zero at both fader endpoints. Its audibility depends on the source material, retained basis, and controller bounds.
6. Inspect **PCA loadings / export**. The modal shows the strongest signed loadings for every retained PC. Export saves a local JSON report with feature names, means, standard deviations, eigenvalues, explained variance, all loadings, normalized reconstruction MSE, excursion direction, and each track's timestamps, features, and projections.

The smoothing slider sets a 0–500 ms feature EMA for the **next loaded track**. Reload both tracks to apply the same new value. Each track's actual smoothing setting is included in its JSON entry.

The plot shows the actual analysed trajectories, current A/B positions, the current linear or excursion path, a target cross, an estimated output diamond, and a fading target history. PC1/PC2 have their fitted explained variance; no semantic meaning is assigned to a PC without inspecting its loadings. The view clips markers to the training-data plot bounds when an excursion leaves the visible range.

## Analysis and controller

- 2048-sample Hann FFT, 1024-sample hop at 48 kHz. Timestamps mark window centres in the original recording. Boundary windows are zero padded.
- 24 descriptors: RMS dB, low/mid/high energy dB (20/180/3000/24000 Hz edges), centroid, bandwidth, positive magnitude flux, spectral flatness, log-spectral onset strength, crest dB, 12 MFCCs, stereo correlation, side/mid dB.
- Spectral features use the stereo mid signal. Antiphase stereo material can cancel in that representation; it is a known POC limitation.
- One combined mean and population covariance, with **each recording contributing half** regardless of duration. Constant dimensions get scale 1; nonfinite values are sanitised. A bounded symmetric Jacobi eigensolver retains up to six nondegenerate components. A zero-rank model safely bypasses latent processing.
- At 30 Hz, a control worker interpolates descriptors at each deck's current sample position, projects into the shared basis, interpolates all retained components, and reconstructs target descriptors.
- This implements the brief's **simpler feature-domain fallback**, not sensitivity calibration or least-squares control. Reconstructed target low/mid/high energies are compared with an uncorrelated-source band-power estimate using the independent DJ gains. Errors drive common bounded EQ offsets on both decks (±6 dB), high-pass 20–240 Hz, and low-pass 3.5–22 kHz. Source audio supplies the waveform; PCA does not synthesize audio.
- Excursion projects a declared feature displacement (low −8 dB, high −5 dB) through the fitted loadings, multiplied by depth × sin(πu). It is informed by feature loadings, not an arbitrary PC direction.
- The output diamond is an **estimate** using band powers and analytically sampled filter responses. It does not measure the mix. It cannot account for coherent phase cancellation, all timbral changes, or rapid transients. Its latent tracking error is a diagnostic, not a convergence guarantee. Calibration and an output listener remain future work.

## Audio thread and safety

The callback performs in-memory playback, sample-rate parameter/coefficient smoothing, five biquads per channel/deck, equal-power mixing, output gain, and meters. It does no decoding, FFT analysis, PCA fitting, decomposition, allocation, ownership destruction, logging, GUI work, or mutex acquisition. The control worker publishes fixed-size snapshots through a bounded single-producer/single-consumer queue; full queues drop an update. Callback draining is bounded to seven snapshots. Atomics used by audio are lock-free on the target platform.

Track replacement first closes a render gate, stops the AudioUnit and waits outside the callback for any in-flight callback to drain. Only then does the GUI thread replace raw audio pointers and release old ownership. GUI and control synchronization never locks the audio thread. Seeks use a 256-sample transition. Bypass, faders, transport and output level smooth over approximately 15 ms; coefficients smooth over 30 ms. Pausing advances briefly during the fade-out before holding the deck positions.

The meter is **audio-callback processing time / buffer duration**, not total application CPU. Output is sample peak, not true peak. A final ±0.98 hard safety clamp counts clipped samples; reduce master level if the counter increases. This is not the existing X Fade true-peak limiter. There is no automatic loudness normalization, device selector, recording UI, streaming large files, or saved session recovery in this POC.

Analysis failure removes latent modulation while leaving conventional playback available. The app does not persist audio, models, or configuration unless a JSON export is explicitly chosen.

## Verification

The standalone tests cover known PCA rank/eigenvalues and inverse projection, duration balancing, silence/invalid features, FFT band discrimination, linear and excursion endpoints, latent-dependent bounded EQ, rendered audio differences with a fixed DJ fader, a render allocation guard, variable block lengths, independent seeking, pause settling, EOF clamping, snapshot queue limits/order, native WAV decoding, invalid file handling, and report provenance.

```sh
cmake -S experiments/latent-space-fader -B experiments/latent-space-fader/build-asan -DCMAKE_BUILD_TYPE=Debug -DLSF_SANITIZE=ON
cmake --build experiments/latent-space-fader/build-asan -j 4
ctest --test-dir experiments/latent-space-fader/build-asan --output-on-failure
```

Optional synthetic fixtures and audible comparison renders (local and git-ignored):

```sh
experiments/latent-space-fader/build/latent_tests --render-demo /tmp/latent-fader-demo
open -a "$PWD/experiments/latent-space-fader/build/LatentSpaceFader.app" --args /tmp/latent-fader-demo/synthetic-track-a.wav /tmp/latent-fader-demo/synthetic-track-b.wav
```

These deliberately synthetic test signals are never substituted for real audio in the working app. No user-supplied recordings accompanied the brief, so musical effectiveness on the intended pair still needs a listening experiment. The supplied brief ends mid-sentence in Gate 1; there are no assumed requirements after that cutoff.

For an optional **audible** real-device smoke test at −24 dB master output:

```sh
experiments/latent-space-fader/build/latent_tests --device-smoke
```

This checks that the default output callback advances and carries nonzero audio, then replaces deck storage during active callbacks. It is intentionally excluded from CTest because CI may have no audio device. The window uses scrolling when the desktop is smaller than the control surface.

Local validation on 5 December 2026: Release tests, ASan/UBSan tests, native float WAV decoding, JSON parsing, and default-device smoke passed. The highest callback CPU value sampled in the short device smoke was approximately 1.4%; this is not a long-duration dropout or worst-case performance guarantee. The native UI inspection tool repeatedly timed out, so a visual/manual control check is not claimed. Process sampling confirmed an active AppKit event loop and CoreAudio callback.
