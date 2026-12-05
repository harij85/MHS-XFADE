# Latent Space Fader — live trained-material continuation (v0.5)

Standalone local macOS research POC. The existing DJ X Fade implementation and root build are unchanged. This directory has its own CMake project and app bundle.

**All bridge sound now comes from the loaded training recording.** The app's oscillator, additive-vocoder, MIDI-note synthesis, and synthetic-melody paths have been removed. Earlier experiments remain in Git history, not selectable in this app. Neural inference controls the continuation/reordering of real trained audio fragments; it does not generate a substitute synthesizer voice.

## Build and run

Apple Silicon macOS, Xcode command-line tools, and CMake are sufficient. There are no downloaded models, cloud audio services, API keys, GPUs, or ML frameworks.

```sh
cmake -S experiments/latent-space-fader -B experiments/latent-space-fader/build -DCMAKE_BUILD_TYPE=Release
cmake --build experiments/latent-space-fader/build -j 4
open experiments/latent-space-fader/build/LatentSpaceFader.app
ctest --test-dir experiments/latent-space-fader/build --output-on-failure
```

Apple's ExtAudioFile decoder converts supported mono/stereo formats locally to 48 kHz stereo. Decoded material remains in memory, capped at 512 MiB per deck (about 23 minutes). Unsupported, corrupt, empty, and oversized files report errors. No audio is bundled.

## Use the experiment

1. Set the source BPM before loading. This sets the training interval and fragment grid (default 120 BPM, range 60–180). The POC does not detect tempo or beat-match tracks automatically. Reload to change a trained corpus's tempo.
2. Load A and/or B. Offline analysis fits the shared PCA basis and trains each source's transition network. Existing audio remains playable while loading/training runs.
3. **Play the outgoing deck first.** Neural continuation requires a real window from playing audio. Loading a file alone does not prime it. About 43 ms of fresh PCM is needed to fill the first analysis window. Recorded rests count as real playback; idle zeros from a stopped/unloaded deck do not.
4. Choose **Live neural source continuation** or **Live neural + PCA source continuation**, then press **Generate A/B**. The original file pauses and transitions into the source-material bridge. If there is no valid live context or trained corpus, the request reports that condition rather than synthesizing a fallback.
5. Alternatively select **Arm A/B at file end** while that deck plays. Neural arming uses the last audible source region so a silent file tail does not remove the live input before the bridge begins.
6. The bridge continues after the original file's playhead reaches EOF. Its actual rendered sound feeds the same live analysis buffer, closing the loop. It can run with the incoming deck stopped or unloaded.
7. Load and Play the incoming deck when ready. **Auto handoff** moves the DJ fader to that deck over two seconds and then stops the bridge. LINK also makes the latent fader follow that explicit DJ automation. Manual movement of either fader cancels the handoff. With Auto handoff off, mix and stop the bridge manually.

Each deck has independent **Play, Pause, Stop**, and waveform seeking. Pause holds position after a short fade; Stop rewinds. **Play both**, **Pause all**, and **Stop all** remain available. File transport and bridge transport are separate; use **Pause/Resume bridge** or **Stop bridge** for the continuation itself.

The conventional DJ fader retains its equal-power amplitude law. The latent fader is independent unless LINK is enabled (default linked). Turn LINK off to hold amplitude constant while testing PCA guidance. **Latent EQ / filter processing** bypasses the separate bounded spectral DSP; generator mode controls neural/PCA fragment selection.

**Granular source baseline** remains an explicitly non-neural comparison. It also uses only source PCM. There is no selectable synth-melody mode.

## Live signal path

```text
Playing deck / rendered source bridge
    -> deck EQ/filter and bypass blend
    -> preallocated lock-free stereo audio buffer
    -> worker: rolling FFT features -> frozen PCA -> trained neural inference
    -> trained-source fragment decision queue
    -> callback: bounded crossfaded source-PCM playback
    -> conventional DJ fader -> master output
```

The tap is **post deck DSP and before DJ/master gain**, separately for A and B. It therefore follows the actual deck signal, including generated material, while remaining independent of crossfader attenuation. This is not a microphone, external input, or master-output listener.

Each single-producer/single-consumer ring has 64 slots (63 usable), each holding 256 stereo frames plus sequence, stream epoch, and real-playback metadata. The audio callback only copies into preallocated storage. A full ring drops the newest complete block and increments a counter; it never waits or overwrites unread samples. Loads and ordinary seeks change the stream epoch. Sequence gaps and epoch changes reset the worker's rolling window/history before it can report a valid context again.

The worker drains bounded batches every 5 ms and extracts the same 24 descriptors used offline from rolling 2,048-sample Hann windows with a 1,024-sample hop. There is **no playhead-to-offline-feature lookup supplying neural input**. Both current and older neural input codes are computed from buffered PCM. The neural model is frozen during playback; training is offline.

A real-playback flag distinguishes natural silence/rests inside played material from an idle stream. This avoids inventing context from a loaded but stopped file and also avoids deadlocking the feedback loop on a musical rest.

The UI displays live input level, inference count, played trained-fragment count, and dropped input frames. These refer to the live path, not an offline model animation.

## Training and source-only output

- A 12 → 32 tanh → 6 neural network (614 trainable parameters) predicts the next source PCA state from the current buffered state and an older buffered state. Both inputs are variance-normalized retained PCA components, clipped to ±4.
- Offline examples come from source observations separated by the source's half-beat interval. At most approximately 768 source positions are sampled. All weights start from deterministic random initialization and train with backpropagation/Adam for 140 epochs. A 1-in-5 interleaved validation split and constant-mean baseline are reported. These correlated within-recording frames do not establish generalization to unseen music.
- Each source has a bounded corpus of up to 2,048 real audio fragments. Complete half-beat fragments include 256 extra frames for crossfade overlap. Fragments contain original stereo PCM; they are not oscillators, pitch carriers, generated MIDI, or decoded synthetic spectra.
- The trained network's prediction scores the next corpus fragment. The PCA mode adds a bounded target-distance term; continuity and immediate-repeat costs discourage arbitrary jumps and one-fragment repetition. Musical quality of this learned reordering is experimental, not established by PCA distance alone.
- Decisions carry their source fragment ID/range, generation tag, and the epoch/sequence of the actual live PCM used for inference. The callback validates the decision against the correct immutable training source, its frame count, and the exact approved range before playback. A same-length different file is rejected.
- Playback overlaps source fragments with short linear crossfades. Every output sample is a weighted combination of actual source samples, followed by the existing optional EQ/filter and output processing. Removing the source PCM makes neural continuation unavailable; weights alone cannot produce sound. If a decision is temporarily unavailable (for example during incoming-deck installation), the callback can overlap-repeat the last approved source fragment. This trained-material hold has its own visible counter and is not counted as a fresh neural decision.

Decisions are computed ahead of their sample positions and passed through another fixed-size SPSC queue. The callback contains playback, bounded crossfades, smoothing, mixing, and meters only: no FFT analysis, neural inference/training, decoding, allocation, mutex acquisition, file writing, or GUI work.

## PCA and DSP

The shared source basis retains up to six nondegenerate components from 24 descriptors: RMS, low/mid/high energy, centroid, bandwidth, flux, flatness, onset strength, crest factor, 12 MFCCs, stereo correlation, and side/mid level. With two sources each contributes half the combined standardized covariance regardless of duration. With one source, a source-only basis is fitted. Constant and invalid values are handled safely.

Source trajectories use actual offline observations. Current deck markers can use the live PCM analysis; the mix-output representation is still an estimate, not a measured master-output listener. PC1/PC2 explained variance and actual signed loadings are available. No fixed musical meaning is assigned to a PC.

The independent feature-domain DSP controller remains available: bounded three-band EQ (±6 dB), HP 20–240 Hz, and LP 3.5–22 kHz. Its output estimate assumes uncorrelated source band powers. It is not a calibrated sensitivity/least-squares controller. The original linear and excursion latent targets remain selectable; the excursion is derived from actual low/high-band loadings and resolves at both endpoints.

The output meter is sample peak, not true peak. The CPU meter is callback processing time divided by buffer duration, not total application CPU. Master starts at −6 dB. A final ±0.98 safety clamp counts clipped samples; reduce master level if that count rises. There is no automatic normalization, device selector, recording UI, streaming of large files, or saved session recovery.

## Verification and local evidence

```sh
# Reproducible synthetic training material, live-conditioned render, model, source ranges:
experiments/latent-space-fader/build/latent_material_tests --proof /tmp/live-material-proof

# AUDIBLE: capture the actual default-device render callback for 8 seconds:
experiments/latent-space-fader/build/latent_material_tests --device-proof /tmp/live-material-proof

# Memory/undefined-behaviour checks:
cmake -S experiments/latent-space-fader -B experiments/latent-space-fader/build-asan -DCMAKE_BUILD_TYPE=Debug -DLSF_SANITIZE=ON
cmake --build experiments/latent-space-fader/build-asan -j 4
ctest --test-dir experiments/latent-space-fader/build-asan --output-on-failure
```

The material tests verify:

- Actual PCM changes neural input/prediction while playback metadata stays the same.
- Exact per-sample source provenance under the documented envelope, including both stereo channels.
- Rejection of untrained ranges, a different same-length file, and missing source PCM.
- Lock-free FIFO ordering, deliberate overflow without overwriting unread blocks, and concurrent SPSC publication.
- Context reset after missing blocks, rejection of idle buffers, and acceptance of recorded rests.
- Closed-loop inference and audible output after the original playhead has reached EOF.
- Zero allocations in audio-buffer writes, trained fragment playback, and the full render callback.

| Artifact | Purpose |
|---|---|
| `trained-source.wav` | The actual synthetic recording used to train the test model |
| `live-conditioned-material-continuation.wav` | Callback/worker-path simulation: source then source-only continuation |
| `actual-device-material-continuation.wav` | Actual AudioUnit render callback capture; not speaker loopback |
| `fragment-provenance.csv` | Returned sample ranges and live input epoch/sequence for each decision |
| `material-model.json` | Trained transition weights and approved source ranges |
| `material-proof.json`, `device-evidence.json` | Input response, provenance, callback and buffer observations |

No user recording accompanied the brief, so the reproducible artifacts use explicitly synthetic **training audio**. The app output path still plays excerpts from that recorded training file; it does not invoke a synthesizer. This establishes architecture and provenance on the controlled source, not professional musical quality on arbitrary mixes. The native visual inspection tool previously timed out; a manual visual QA pass is not claimed.

Local v0.5 validation: Release and ASan/UBSan checks passed. The device run performed 17 live inferences and played 16 network-selected fragments, with one approved-source hold while the incoming deck was installed. It recorded zero dropped input frames, approximately 2.25 µs for the latest inference and a highest sampled callback load of approximately 2.93%. These are short-run observations; they do not establish subjective musical quality or worst-case scheduling performance.
