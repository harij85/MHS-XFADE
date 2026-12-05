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
2. Each deck has **Play**, **Pause**, and **Stop**. Play starts or resumes only that deck; Pause holds its position after a short fade; Stop fades out and rewinds it. Click either waveform to seek independently. **Play both**, **Pause all**, and **Stop all** are also available. Tracks run at their original tempo; they are not beat matched.
3. LINK starts enabled. Either fader then moves both. Switch LINK off to control the two faders independently; enabling it again aligns the latent fader to the DJ fader.
4. Hold the DJ fader still and move the latent fader. Toggle **Latent processing** to compare with the conventional equal-power crossfade at the same playback positions and DJ gains. Bypass does not change either fader. Master output starts at −6 dB.
5. Start with **Linear latent fade**. Then try **Latent excursion**, whose depth adds a bass/brightness dip derived from the actual PCA loadings. Excursion is zero at both fader endpoints. Its audibility depends on the source material, retained basis, and controller bounds.
6. Inspect **PCA loadings / export**. The modal shows the strongest signed loadings for every retained PC. Export saves a local JSON report with feature names, means, standard deviations, eigenvalues, explained variance, all loadings, normalized reconstruction MSE, excursion direction, and each track's timestamps, features, and projections.

The smoothing slider sets a 0–500 ms feature EMA for the **next loaded track**. Reload both tracks to apply the same new value. Each track's actual smoothing setting is included in its JSON entry.

The plot shows the actual analysed trajectories, current A/B positions, the current linear or excursion path, a target cross, an estimated output diamond, and a fading target history. PC1/PC2 have their fitted explained variance; no semantic meaning is assigned to a PC without inspecting its loadings. The view clips markers to the training-data plot bounds when an excursion leaves the visible range.

## Source-derived musical bridge (granular baseline)

Choose **Granular baseline** for the v0.2 source-resequencing experiment, independent of PCA and EQ bypass. It creates a new arrangement from source audio using a four-voice granular sequencer: overlapping Hann-windowed grains, rhythmic slice reordering that varies by bar, and occasional half-speed or reversed grains. It is a deterministic source-derived composition technique, not a fixed phrase loop or neural waveform generation. It does not prove that PCA itself composes music or that entirely new melodies are learned.

To test with your own music:

1. Load the outgoing file on A and leave B stopped or unloaded. Set the DJ fader to A and enter the outgoing tempo in **BPM** (60–180; default 120). Tempo is manual, with no beat-detection claim.
2. Either play A and choose **Arm A at file end**, or click **Generate A** at an audible passage. Arming crossfades into generated material during the final 100 ms of the file. Manual generation pauses the original file and begins the bridge immediately.
3. The generator uses up to the preceding eight beats. Before first playback it uses an opening phrase; silent tails are avoided using the last audible analysis frame. Silent/very short phrases are rejected visibly. The duration and tempo of a running bridge stay frozen until it is generated again.
4. Listen beyond the outgoing file's end. The bridge can sustain indefinitely with no incoming deck loaded. File transport and bridge transport are independent: stopping/pausing the original file does not stop its generated continuation. Use **Pause bridge / Resume bridge**, **Stop bridge**, or **Stop all** to control the continuation.
5. Load B when ready. This preserves A's active bridge. With **Auto handoff** enabled, B's individual **Play** moves the DJ fader to B over two seconds and then releases the bridge. LINK makes the latent fader follow that explicit DJ automation. Either fader's manual movement cancels the handoff. Disable Auto handoff to mix manually; Stop bridge releases the generator. **Play both** does not initiate an automatic handoff.
6. The same operation works from B to A. The generated audio passes through the source deck's DSP and conventional DJ gain. Move the DJ fader to the source side when auditioning it. To return from a manual bridge to ordinary source playback, stop the bridge and play the source file.

During generation the plot uses a current source-grain position for its descriptor estimate; it does not measure the generated output. Grain overlap, resequencing, and playback-rate changes are not fully represented by that estimate.

The deterministic proof render produced by `--render-demo` contains:

| File / interval | Evidence |
|---|---|
| `bridge-source-a.wav` | Four seconds of synthetic outgoing musical audio |
| `bridge-incoming-b.wav` | Separate four-second incoming musical audio |
| `gap-without-bridge.wav` | A ends at 4 s; silence until B starts at 10 s |
| `generated-bridge-handoff.wav` | Generated source-derived material fills the gap; B starts at 10 s and completes the handoff at 12 s |
| `bridge-proof.json` | Timeline and measured RMS of the gap with and without generation |

The proof test verifies that A's file playhead has reached EOF, B's playhead remains at zero until Play, audio continues in the gap, generated bars differ, and the incoming track is audible after the bridge is released. A synthetic musical fixture makes the result reproducible; musical quality on your recordings still needs listening.

## Source melody continuation in real time (v0.4)

The v0.3 tests established neural and PCA causality, **not perceived musicality**. Nearest spectral-frame selection could repeatedly choose nearly the same timbre. There was no explicit note representation, bar memory, precise note scheduling, or reliable melody continuation. Low PCA error is not a musical-quality score.

The new default is **Neural melody + PCA expression**. **Neural source-melody continuation** removes the PCA expression bias for comparison. The older spectral and granular modes remain selectable as baselines.

### Try your melody

1. Set **BPM before loading** the outgoing file, then load a clear melodic source or isolated lead stem. Training and note extraction are local/offline. The tempo is manual; changing it after loading changes playback tempo but requires reloading to change the training grid.
2. Set the DJ fader to the outgoing source. Switch LINK off if you want to move the latent fader without changing source volume.
3. Select **Neural melody + PCA expression** and click **Generate A/B**, or arm generation at file end. The model is primed from the current source position (the ending phrase when generating before first playback).
4. Listen for the source's note contour, attacks, held notes, and rests continuing into synthesized audio. No backing track is added. Individual deck Play/Pause/Stop, bridge Pause/Stop, and incoming-deck handoff still work.
5. Compare **Neural source-melody continuation** with the PCA-expression variant. PCA has a bounded influence on note preference and the neural timbre code, so it does not override the learned melody with one constant nearest-frame sound. Source pitch governs oscillator frequencies.

The UI displays the estimated source pitch vocabulary, current generated MIDI pitch, note attacks, and late-note count. If no changing pitched line can be extracted, the melody mode reports that limitation instead of presenting a static spectral result as melody generation.

### What is learned and what is DSP

- An 8,192-sample offline FFT estimates the strongest pitched component, refines its peak frequency, and quantizes it to MIDI semitones. RMS and spectral concentration distinguish rests from pitched frames; pitch/RMS changes identify attacks. Notes, holds, and rests are placed on a sixteenth-note grid.
- A new **157 → 32 tanh → 51-logit neural classifier** learns the next note/hold/rest token. Its context includes the preceding token, one-beat and one-bar lookbacks, and beat/bar phase. All weights train from scratch using softmax cross-entropy and Adam. Three source-context passes prime phrase memory; for long sources training examples are subsampled, with ending-context emphasis. Reported cross-entropy is **source-training loss**, not a held-out musical-quality measure.
- Generation primes a 32-step history from the source, then runs the classifier autoregressively during playback. It chooses from learned probabilities, with a source-derived pitch vocabulary and limited alternative sampling near phrase endings. There is no hard-coded generated tune. Exact motif repetition is allowed and often expected in this small source-continuation model; novelty and long-form composition are not claimed.
- The existing trained neural spectral decoder supplies harmonic balance. A pitch-aware, four-voice harmonic renderer supplies exact note frequencies, attack/release envelopes, and bounded output. These envelopes and oscillator DSP are not described as learned. Zero spectral decoder output cannot produce a sounding note; zero note-network weights change the line.
- PCA supplies a small bounded pitch-preference bias and a 15% bounded influence on the learned timbre code. Its role is expressive steering while preserving melody. This revision does not claim that PCA independently learns musical grammar.

This is a new explicit melody model and pitch-aware synthesizer, not an attempt to make the old PCA-distance score stand in for musicality. Related primary research on [lookback models and longer-term musical structure](https://magenta.tensorflow.org/2016/07/15/lookback-rnn-attention-rnn/) motivates using bar context; this implementation is a small source-trained feed-forward autoregressive classifier, not Magenta's RNN or pretrained weights.

### Real-time path and reproducible listening evidence

The control worker wakes every 5 ms and predicts ahead by 50 ms. Generation-tagged note packets include absolute audio-sample positions. The callback starts them on the sample clock, so the worker wake-up interval does not accumulate into note-timing drift. The first neural event starts the bridge clock. Pausing freezes that clock; a model/session change schedules the next note safely ahead on the grid. Neural inference, training, and source pitch extraction never run inside the audio callback.

```sh
# Source phrase, 24-second continuation, source-change/weight controls, MIDI and logs:
experiments/latent-space-fader/build/latent_musical_tests --proof /tmp/neural-musicality

# AUDIBLE: capture 8 seconds from the actual default-device AudioUnit render callback:
experiments/latent-space-fader/build/latent_musical_tests --device-proof /tmp/neural-musicality
```

The live test physically removes the source PCM before starting the AudioUnit. The callback capture uses caller-owned preallocated memory; file writes happen after the AudioUnit is drained. It captures **live rendered PCM**, not speaker/microphone loopback. The source half of `source-then-live-neural.wav` is reduced by 6 dB to match the live output's master setting. The incoming deck is installed during the capture to check that the outgoing neural bridge survives loading.

| Artifact | Listening / inspection purpose |
|---|---|
| `source-then-live-neural.wav` | 8 seconds of synthetic source followed by 8 seconds captured from the live neural callback |
| `source-then-neural-continuation.wav` | Source followed by a 24-second deterministic continuation render |
| `note-network-ablated.wav` | Same synthesis with the note predictor's weights removed |
| `transposed-source-melody.wav`, `transposed-neural-continuation.wav` | A second source five semitones higher changes what the network generates |
| `neural-melody-continuation.mid`, `notes.csv` | Note pitches, learned onset/rest decisions, velocities, and probabilities |
| `melody-model.json` | Source-note model weights and extraction/training statistics |
| `real-time-evidence.json` | Live inference, note scheduling and sampled callback-load observations |
| `musicality-evidence.json` | Objective movement/continuation checks, explicitly not a subjective-musicality certificate |

On the C-minor synthetic source, the 24-second generation has 90 note attacks, 87 pitch changes, 10 distinct pitches, and 12 rest tokens. The first generated phrase matches the expected source notes/rests on all 64 grid steps; the separately trained transposed source also matches its own 64 steps. Removing note-network weights changes 168 of 192 generated decisions. This establishes source-derived note/rhythm continuation and a causal neural contribution on these controlled sources. It does not establish generalization, novelty, or a listener's judgment of musical quality.

Pitch extraction is the main limitation: it follows a prominent pitched component rather than separating lead instruments. Dense mixes can make it follow bass, harmonics, or the wrong voice. A clear melodic stem is the appropriate first listening experiment. No claim of reliable full-mix transcription, pretrained musical knowledge, or professional composition quality is made.

## Spectral neural generation and PCA event selection (v0.3 baseline)

These older spectral modes are retained for comparison; they are not the v0.4 musical default. The v0.3 comparison modes are: **Granular baseline**, **Neural generation · PCA guidance OFF**, and **Neural generation + PCA composition**. Changing modes restarts an active bridge. This makes the neural and PCA contributions separately audible.

Load the outgoing audio, wait for local analysis/training to finish, set the DJ fader to that source, and press **Generate A/B**, or arm generation at file end. With one loaded source, PCA is fitted to that source; the latent fader explores two calibrated source-palette anchors spanning PC1. With two loaded sources, both use the shared balanced PCA basis and the normal current-state interpolation target. Switch LINK off and bypass **Latent EQ / filter processing** to hold DJ amplitude constant while testing the compositional effect of the latent fader. That bypass affects EQ/filter modulation, not the selected generator or its PCA event guidance. Individual deck transports, bridge Pause/Stop, and the optional incoming-Play handoff remain available.

All weights start from a deterministic random initialization and train only on the loaded source. Nothing is downloaded or pretrained. Each source has two fully trainable C++ networks, using backpropagation and Adam:

- A **6 → 32 tanh → 128 spectral decoder** (4,448 parameters) maps variance-normalized source PCA codes to compressed spectral amplitudes. Targets come from local 4,096-sample Hann FFTs; at most 512 audible frames are used, with 100 epochs. A 1-in-5 interleaved frame split supplies a reported validation error and a constant-spectrum mean baseline.
- A **12 → 32 tanh → 6 autoregressive event predictor** (614 parameters) learns the next source PCA state from the previous two states, with 120 epochs. Event examples use 250 ms source positions (dense-frame fallback for short clips). At generation time its output supplies a learned transition preference. It is an autoregressive feed-forward network, not an RNN, transformer, or sample-level WaveNet.

The spectral decoder's live output drives a **128-oscillator additive vocoder**. That vocoder creates new PCM from oscillator phases and learned amplitudes. The neural modes do not read source PCM to render grains or replay audio. The synthesis engine is mono, duplicated into stereo, with bounded amplitude and a DSP note envelope. This is neural spectral synthesis through a DSP renderer; the network does not predict every waveform sample. It will often sound synthetic and does not preserve full mix fidelity, exact pitch, stereo imaging, or instrument separation.

PCA now affects composition **before synthesis**. Up to 48 source-code candidates are decoded neurally, synthesized, reanalysed, and projected into the frozen PCA basis offline. At each generated event, the sequencer selects a candidate using:

```text
score = 0.1 × distance(candidate code, neural next-state prediction)²
      + PCA-enabled × distance(calibrated synthesized candidate, current PCA target)²
      + immediate-repeat penalty
```

Distances use variance-normalized retained components, clipped to ±4. The chosen event code is fed back into the learned predictor and decoded neurally. Source onset descriptors choose one- or two-eighth-note event durations; BPM is manual. Thus the network learns spectral content and transition preferences, while PCA guides event identity/order and indirectly its associated duration. This is descriptor-guided event composition, not a demonstration of learned musical grammar or unrestricted melody writing. The source palette limits what the outgoing model can produce as the target approaches the incoming track.

Training and preview calibration happen offline on the loading worker. During playback the control worker runs event prediction, PCA selection, and neural decoding at event boundaries. A generation-tagged, fixed-size SPSC queue carries amplitudes to the audio callback, which only renders the vocoder and existing DSP. The UI displays a live neural-event inference count, latest inference time, and source validation MSE. The output diamond uses the calibrated neural candidate's projection, an **estimate**, not a live output listener.

Loading another track retrains against the new frozen shared basis before installation. Existing audio keeps playing while that work runs. Neural model failure is visible; choose Granular baseline or conventional playback rather than silently substituting granular audio under a neural label. Source-only PCA points are shown without inventing a missing deck.

The model export now contains the PCA report and each source's initial/trained decoder weights, trained predictor weights, validation statistics, and training time. Models remain in local memory unless you explicitly export. The native loading path and neural inference remain independent of cloud services and ML frameworks.

Related primary research: [DDSP](https://magenta.tensorflow.org/ddsp) demonstrates neural control of DSP synthesis. This POC uses its own much smaller spectral-regression/vocoder approach; it does not use the DDSP library, its models, or end-to-end differentiable waveform training.

### Reproduce the causal proof

```sh
experiments/latent-space-fader/build/latent_neural_tests --proof /tmp/neural-pca-proof
# Optional audible default-output test; master is reduced to −24 dB:
experiments/latent-space-fader/build/latent_neural_tests --device-smoke
```

The proof uses a documented four-second synthetic arpeggio, trains from scratch, and saves source audio, learned weights, PCA statistics, event CSVs, metrics, and these comparisons:

| Artifact | What changes |
|---|---|
| `neural-training-source.wav` | The actual synthetic training source |
| `neural-pca-composition.wav` | A 12-second generated composition following a changing PCA target |
| `neural-composition-no-pca.wav` | Same learned models and starting context, with PCA guidance removed |
| `neural-pca-low.wav` / `neural-pca-high.wav` | Same learned model, different fixed PCA targets; no EQ |
| `neural-untrained.wav` | Same selected event codes, original random decoder weights |
| `neural-decoder-zeroed.wav` | Same event path with zero decoder weights: silence |
| `neural-predictor-zeroed.wav` | Event predictor weights removed, changing the unguided composition |
| `neural-model.json`, `pca-model.json`, `neural-proof.json` | Weights, bases, training/validation and ablation evidence |
| `events-*.csv` | Chosen candidate, duration, target, distance and code for each event |

The renderer test physically detaches the source PCM after training and verifies continued neural audio. It also checks source-independent synthesis and renderer allocation guards. The proof measures both calibrated event-space error and **freshly reanalysed generated PCM** in the frozen source PCA basis, with EQ absent.

On the synthetic reference, spectral validation MSE improved from **0.0100991 to 0.00266911**, beating the constant-spectrum mean baseline **0.00532676**. Across the two fixed target conditions, combined normalized generated-output PCA distance fell from **29.7099 without guidance to 14.3182 with guidance**. Zero decoder weights produced zero RMS audio; zero predictor weights changed the unguided output. The 12-second target trajectory chose five distinct palette events across 24 events. These are reproducible causal checks on one constructed source and two palette-derived reference targets, not a claim about arbitrary tracks or professional musical quality. The interleaved validation frames come from the same correlated recording, so they do not establish generalization to unseen songs.

The short default-device check observed real neural inference during playback (roughly 6 µs for the latest event in one run) and a highest sampled callback load of about 5.2%. This is not a long-duration scheduling/dropout guarantee. No visual UI inspection is claimed; the native inspector previously timed out.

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

The callback performs in-memory playback, bounded grain, spectral-vocoder or four-voice harmonic rendering, sample-rate parameter/coefficient smoothing, five biquads per channel/deck, equal-power mixing, output gain, and meters. It does no decoding, FFT analysis, PCA fitting, decomposition, allocation, ownership destruction, logging, GUI work, or mutex acquisition. The control worker publishes fixed-size snapshots through a bounded single-producer/single-consumer queue; full queues drop an update. Callback draining is bounded to seven snapshots. Atomics used by audio are lock-free on the target platform.

Track replacement first closes a render gate, stops the AudioUnit and waits outside the callback for any in-flight callback to drain. Only then does the GUI thread replace raw audio pointers and release old ownership. GUI and control synchronization never locks the audio thread. Seeks use a 256-sample transition. Bypass, faders, transport and output level smooth over approximately 15 ms; coefficients smooth over 30 ms. Pausing advances briefly during the fade-out before holding the deck positions. Bridge grain storage is fixed-size; it reads immutable decoded audio without copying phrases, allocating, or training inside the callback. Its initial audible-phrase check samples at most 512 stereo frames and runs only on a trigger. Replacing the incoming deck preserves bridge ownership; replacing the source deck releases that bridge before old audio ownership is retired.

The meter is **audio-callback processing time / buffer duration**, not total application CPU. Output is sample peak, not true peak. A final ±0.98 hard safety clamp counts clipped samples; reduce master level if the counter increases. This is not the existing X Fade true-peak limiter. There is no automatic loudness normalization, device selector, recording UI, streaming large files, or saved session recovery in this POC. The musical test executable can capture its synthetic live output to preallocated memory and save it after playback.

Analysis failure removes latent modulation while leaving conventional playback available. The app does not persist audio, models, or configuration unless a JSON export is explicitly chosen. The proof executable writes its synthetic artifacts only when `--proof` is requested.

## Verification

The standalone core and neural tests cover known PCA rank/eigenvalues and inverse projection, duration balancing, silence/invalid features, FFT band discrimination, linear and excursion endpoints, latent-dependent bounded EQ, rendered audio differences with a fixed DJ fader, a render allocation guard, variable block lengths, independent seeking, pause settling, EOF clamping, snapshot queue limits/order, native WAV decoding, invalid file handling, report provenance, independent Play/Pause/Stop, EOF bridge continuation with the incoming deck stopped, per-bar variation, manual one-track generation, bridge Pause/Resume/Stop, and silent-source rejection. Neural checks cover learned versus initial weights, decoder/predictor ablations, PCA guidance and target ablations, source-PCM detachment, synthesized-output reanalysis, and zero allocations in neural rendering. A separate native run-loop regression test checks display refresh during slider dragging.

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

This checks that the default output callback advances and carries nonzero audio, then replaces deck storage during active callbacks and verifies that loading the incoming deck preserves an active outgoing bridge. It is intentionally excluded from CTest because CI may have no audio device. The window uses scrolling when the desktop is smaller than the control surface.

Local validation on 5 December 2026: Release tests, ASan/UBSan tests, native float WAV decoding, JSON parsing, and default-device smoke passed. The highest callback CPU value sampled in the initial short device smoke was approximately 1.4%; this is not a long-duration dropout or worst-case performance guarantee. The native UI inspection tool repeatedly timed out, so a visual/manual control check is not claimed. Process sampling confirmed an active AppKit event loop and CoreAudio callback.

Version 0.2 validation: the 4–10 s gap has RMS 0 without generation and approximately 0.0262 with the source-derived bridge. Release, ASan/UBSan, independent transport, allocation-guard, and display-tracking tests pass. The device smoke also passes while generating and replacing the incoming deck; the highest sampled callback load was approximately 2.3%. These short checks prove continuing PCM output and source-slice variation, not musical quality or long-duration dropout performance.

Version 0.4 local validation: all four Release and ASan/UBSan test groups passed. The eight-second live callback capture ran with source PCM detached and an incoming-deck installation during playback. It observed zero late scheduled notes, approximately 25 µs for the latest inference, and a highest sampled callback load of approximately 1.84%. Counters in the live report cover the device run, which can extend slightly beyond the fixed eight-second capture. These are short-run observations and objective continuation/timing checks; the listening artifacts, not these counters, are the evidence for a listener to assess musicality.
