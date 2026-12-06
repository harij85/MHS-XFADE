# XFADE — User Manual

This manual is for artists. No coding or technical background is needed.

> **Where things stand:** XFADE is a proof of concept. The Ableton Live device described here works in Live 12; control names may still change slightly. Sections marked **⏳ Coming** are planned but not finished.

---

## 1. What XFADE does

A normal crossfader turns one track down while turning the other up. XFADE does more:
- **It listens** to both tracks: how loud, how bright, how busy and how spacious each one is.
- **It morphs** the sound of one into the other as you move the fader, using EQ, filters and space, so the change feels musical rather than mechanical.
- **It creates new material** from both tracks for the moment in between, such as echoes, re-cut rhythms or frozen textures. This is the Bridge.
- **It keeps a finished track going** (Continue). If a track ends before you've moved fully across, XFADE carries on with music made from it, until you reach the other side.
- **It protects your speakers and ears:** the output never clips, however loud the two tracks are together.

You stay in control. Drag the fader all the way to one side and you hear only that track. Set **Mode** to **Off** and XFADE behaves like an ordinary DJ crossfader; press **Abort** at any moment to fall back to a plain smooth fade.

Everything happens on your Mac. Nothing is uploaded, and no internet connection is needed.

---

## 2. What you need

- A Mac with Apple silicon (M1 or later).
- **Ableton Live 12 Suite** (Suite includes Max for Live, which XFADE runs in).
- Your audio interface, or your Mac's built-in output.
- The **XFADE** device.

---

## 3. One-time setup

### Step 1: Create the "xfade_beta1" audio device

XFADE expects an audio device with this name, so every performance uses the same setup.

1. Open **Audio MIDI Setup** (in Applications → Utilities).
2. Click the **+** at the bottom left and choose **Create Aggregate Device**.
3. Double-click the new device's name and rename it to **xfade_beta1**.
4. Tick the box next to your audio interface (or **MacBook Pro Speakers** if you have no interface).
5. Set **Clock Source** to that same interface.

### Step 2: Set up Ableton Live's audio

1. Open Live → **Settings** → **Audio**.
2. **Audio Output Device:** choose **xfade_beta1**.
3. **Sample Rate:** **48000**.
4. **Buffer Size:** **128 samples**. If you hear crackles, try 256.

### Step 3: Install the XFADE device

1. **Save your set and quit Ableton Live (and Max, if it's open).** The installer stops if either is running, to protect your work.
2. Double-click **XFADE-beta3.pkg** (or the version you were sent).
   - If your Mac says it can't check the file for malicious software, **right-click** the file, choose **Open**, then **Open** again. You only need to do this the first time.
3. Click **Continue** and then **Install**, and enter your Mac password when asked.
4. Open Live. The **XFADE** device is in the browser under **User Library → Presets → Audio Effects → Max Audio Effect → XFADE**.

The installer also puts these in **Documents → XFADE Releases**:
- a saved copy of this version;
- **rollback.command**, to go back to an earlier version;
- **Uninstall XFADE.command**, to remove XFADE (your Live sets are never touched).

*Developers working from the source code can run `tools/m4l/install.sh` instead, after building. It does the same job.*

### Going back to an earlier version

Every install is kept in **Documents → XFADE Releases**, by name (for example **beta1**, **beta2**). If a new version misbehaves in a show or rehearsal:
1. Save your set and quit Live.
2. Double-click **rollback.command** in that folder to list the kept versions. To put one back, run it in Terminal with the version's name, for example `~/Documents/XFADE\ Releases/rollback.command beta2.1`. Developers can use `tools/m4l/rollback.sh beta2.1` instead.
3. Reopen Live. Your sets load with that version; controls it doesn't have are simply ignored.

---

## 4. Building your Live set

You need three audio tracks: two "buses" that hold your music, and the XFADE track that mixes them.

| Track | What goes on it | Audio From | Audio To | Monitor |
|---|---|---|---|---|
| **A** | Your outgoing track's clips | (as normal) | **Sends Only** | (as normal) |
| **B** | Your incoming track's clips | (as normal) | **XFADE** track, then **XFADE 3/4** in the second menu | (as normal) |
| **XFADE** | No clips. The **XFADE** device | **A**, then **Post FX** | **Master** | **In** |

- If you can't see the Audio From / Audio To menus, open the mixer's **I/O** section (the **IO** button at the right of the Session view).
- Tracks A and B are not heard on their own. Everything you hear comes through the XFADE track.
- Check on the device: with both tracks playing, **In A** and **In B** both show a level. If one reads about −120, that input isn't connected.
- Use one XFADE track per Live set.
- Leave Live's own crossfader (in the mixer) alone. XFADE has its own.

---

## 5. Playing a transition

1. Start Track A playing. Keep XFADE's **Position** fully to the left (**A**).
2. Start Track B, ideally on a phrase: transitions sound best when they begin at the start of an 8-bar section.
3. **Drag Position** from **A** towards **B** with the mouse. Move fast for a quick change or slowly for a long blend. You can stop, hover in the middle, or go back.
4. Finish fully on **B**. Track A is now silent. To go the other way next time, load the next track onto Track A and drag back to **A**. XFADE works exactly the same in both directions.

Tips:
- **Endings and beginnings matter.** An outro can be held or echoed while the next track's intro arrives.
- **Tracks at very different tempos** are fine. Choose **Dub** (or leave **Auto**) instead of trying to match beats.
- You can record your Position moves as automation in Live, like any other control.
- After the fader comes to rest, echoes and space keep sounding for a few seconds and then fade on their own. That is intentional.
- **If the outgoing track ends mid-transition**, nothing drops out: Continue keeps it going. Linger, pull back towards it, or move fully across; it stops when you reach the other side.

---

## 6. The controls

| Control | What it does |
|---|---|
| **Position** (wide slider) | Moves from Track A (left) to Track B (right) |
| **Curve** | How the fade feels. **Equal**: steady loudness, the safe choice for blends. **Dipped**: a slight dip in the middle. **Linear**: a simple even fade. **Cut**: both tracks at full volume almost all the way, for quick cuts |
| **Mode** | The transition style (below). **Off** = plain DJ mixer, no generated material |
| **Tempo v2** (top row, on) | XFADE's steadier tempo tracker. Turn it off to compare with the first one (the switch takes a moment, without a click) |
| **Tempo hint** (top row, off) | Uses Live's tempo as each track's tempo hint. Launching a scene sets Live's tempo, and XFADE remembers that tempo for the track that starts with it, so tracks are read at the tempo you set for their scene. Only turn it on if your scenes carry tempos |
| **EUCLID** column: **Attack**, **Decay**, **Release**, **Body**, **Neural** | Shapes the Euclid style's grains (see Transition styles) |
| **Tape** + **Time ↔ Space** (bottom row) | Dub v2: tape echo with a controlled wide reverb (below). **Tape** off = the original Dub |
| **Euclid in Auto** (top row, off) | Lets **Auto** choose **Euclid** for tracks at very different tempos that share a rhythmic cycle |
| **Kill** | Silences the newly created material (the Bridge) at once, without a click, for the rest of this transition |
| **Abort** | Your safety net: back to an ordinary smooth crossfade until the fader next rests at an end |
| **Adaptive** | Lets the fade law react to how similar the two tracks are at that moment |
| **Latent** + **Depth** | The morphing layer: gently reshapes the tone of both tracks between the ends of the fader (no effect at either end). Needs a model loaded (see section 8) |
| **Path** | How the morph travels: **Linear** (everything changes evenly) or **DJ** (the bass changes over late and the brightness early, as a DJ would) |
| **Excursion** | 0 = off. Higher: the morph takes a detour through a darker, thinner sound in the middle of the transition (less bass, softer highs), then arrives at the next track as normal. It only acts when Latent is on |
| **Load model…** | Choose a morph model folder made for this pair of tracks. A folder with calibration data (`sensitivity.txt`) assumes the two tracks are on the same decks as when it was made |

### Continue (when a track finishes)

| Control | What it does |
|---|---|
| **Continue** (on by default) | When a track finishes while the fader isn't fully on the other track, XFADE keeps it going with new music made from that track's own last bars. Pull the fader back towards it and it comes back up; move fully to the other track and it stops |
| **Neural / Granular** | **Neural**: small networks that learned the track while it played choose what comes next, half a beat at a time: it runs on through the track's own material and jumps where the networks expect something that fits. **Granular**: a simpler texture of short grains from the track, for comparison |
| **Variation** | Low: mostly carries on through the track with the odd jump. High: re-cuts it freely |
| **Keep / Recycle** | **Keep** (default): the last 48 s of the real track stay as the source while it continues. **Recycle**: what XFADE makes is fed back in place of the original as it plays, so it drifts further from the track over time. Either way it's in memory only and wiped when it stops |
| **Live tempo** (off by default) | Uses Live's tempo and beat for the continuation's rhythm. Only turn this on if you've set tempos for your scenes; otherwise XFADE follows each track's own tempo |
| **A / B / by** | Shows what each side is doing (Listening, Generating, Handing back, Clearing) and which predictor is choosing |

- It learns only while the track plays, and only on your Mac.
- The audio it remembers lives in a fixed amount of memory, about 48 seconds per side, and is wiped as soon as it stops. **Nothing is saved to disk.**
- If you start a new clip on that track, XFADE hands back to it smoothly.

### Transition styles (Mode)

| Style | What it does | Best for |
|---|---|---|
| **Auto** | Picks for you from what XFADE hears | Most of the time |
| **Rhythm** | Holds the new track's bass out, then swaps the basslines on the beat at the halfway point; a re-cut rhythm from both tracks carries the middle | Tracks at similar tempos |
| **Spectral** | The new track arrives highs first and the old one leaves highs first, with the bass changing over last; B's sound plays A's groove in the middle | Tracks that differ in texture |
| **Dub** | The old track is thrown into echoes that slowly change tempo towards the new track, and into a space that holds its last moment; the new track arrives on its own | Very different tempos |
| **Euclid** (experimental) | Finds where the two tracks' beats line up even at very different tempos (for example, every 12 beats of one and 17 of the other), swaps the bass on such a meeting point, and re-cuts both tracks into a rhythm that sits on the outgoing beat. If the tempos share no cycle it plays **Dub** instead | Very different tempos with a clear beat on both sides |

**Dub v2 (try it):** switch **Tape** on (bottom-left of the device). Dub then throws the old track into a **tape echo**: repeats that get darker and thinner each time, gently saturated, with a slight wobble, left and right at different note lengths, plus a wide reverb that ducks under the music and clears at the end. The **Time ↔ Space** slider beside it sets the balance: left = all tape echo, right = all reverb (start around a third of the way). It's safe to move while playing and can be automated. With **Tape** off you hear the original Dub.

**Euclid's grains (the EUCLID column, beside the morph map):** in Euclid, both tracks are re-cut into a Euclidean rhythm that sits on the outgoing beat. Each hit is a short grain you can shape:
- **Attack** (1–50 ms): short = tight, percussive hits; longer = soft swells.
- **Decay** (ms, 0 = off) and **Body** (0–1): how quickly each grain falls back, and to what level.
- **Release** (0–0.9 of the grain): how early each grain fades out before the next one.
- **Neural** (0–1): how much of XFADE's own generated sound comes through the grains instead of the real tracks. It has something to play once a track has finished and **Continue** is generating; otherwise the grains stay the real tracks.

The starting values give plain grains; every control is safe to move while playing and can be automated.

### Display

- **State / style / generator:** where the transition is (Idle, Prepare, Transition, Handover, Resolve, Complete), which style is playing, and what is making the new material.
- **Bridge:** how much created material you hear (0–1).
- **GR dB:** how hard the output protection is working. A little during a loud overlap is normal; constant activity means a gentler curve may sound better.
- **Peak:** the output level (never above −1 dB).
- **Latent:** how strongly the morphing layer is acting right now.
- **Morph map** (the panel on the right): a live picture of the two tracks' "character", described below.

### The morph map (right-hand panel)

The panel shows where the two tracks sit in a map of their sound (energy, brightness, timbre, stereo width), and where the transition is taking you. It moves as the music plays.

| You see | It means |
|---|---|
| **White circle (A)** and **grey square (B)** | Where each track is right now. The faint lines behind them show where each has been over the last few seconds |
| **Teal line** | The path the transition will take from A to B (it bends if you choose **DJ** or add **Excursion**) |
| **Teal +** and its trail | Where the morph is aiming at the current fader position, and where it has been |
| **White diamond** | Where the actual mix is, measured from what you hear |
| **Bars A / B / err** | How far the mix is from each track, and how far it is from where the morph is aiming |
| **u strip** | The fader position, and how strongly the morph is acting (the thin teal bar) |
| **A / B strips** | What Continue holds in memory for each side (about 48 s, oldest on the left). Teal = material XFADE has made; the bright mark = the fragment playing now |

- **Drag along the teal line** (or along the u strip) to move the fader. It moves the same **Position** control, so Live's automation and undo work as usual.
- **Double-click** the panel to re-centre the picture.
- **Before you load a model**, the map is drawn from the last minute of both tracks ("view map" in the corner). It is only a picture: it never changes the sound. With a model loaded ("model"), it shows the exact map the morph layer steers with.

## 7. If something goes wrong

| Problem | Try this |
|---|---|
| **In B** reads about −120 / B fades to silence | Track B's **Audio To** must be the **XFADE** track and, in the second menu, **XFADE 3/4** (not "Track In") |
| You hear A and B together at the A end | Track B is going into XFADE's main input: set its second Audio To menu to **XFADE 3/4** |
| XFADE shows a dashed box or "xfade~ not found" | The install step hasn't run on this Mac (Step 3) |
| Crackles or dropouts | Raise Live's **Buffer Size** to 256, close other apps, and make sure your Mac is plugged in |
| "xfade_beta1 not found" | Repeat Setup Step 1; the name must match exactly |
| Something sounds strange | Press **Abort**, then set **Mode** to **Off** and switch **Latent** off |
| A track keeps playing after its clip stopped | That's **Continue**. Move the fader fully to the other side to end it, or switch **Continue** off |
| Continue sounds too repetitive, or too choppy | Turn **Variation** up (more re-cutting) or down (follows the track more); try **Keep** if you're on **Recycle** |
| A new version misbehaves | Go back to the last good one: see **Going back to an earlier version** in Step 3 |
| Tempo looks wrong for a track (half, double, or ⅔) | Set a tempo on that track's scene and turn on **Tempo hint** |
| No sound at all from the XFADE track | Check the XFADE track's **Monitor** is **In** and **In A / In B** show levels; if they do, delete the device and drag a fresh copy in after re-running the install |

---

## 8. Models: making them, keeping them, loading them

XFADE uses two kinds of learned model. Neither one sends anything off your Mac.

| Model | What it does | Where it comes from | Saved? |
|---|---|---|---|
| **Morph model** (the **Load model…** button) | Shapes the tone between the two ends of the fader (**Latent** + **Depth**) | You make it before the gig, once for each pair of tracks | Yes, as a folder you choose |
| **Continue's memory** (Neural) | Learns each track while it plays, so it can carry the track on after the clip stops | Learned live, while the set plays | No. It starts fresh every time the device loads, and nothing needs preparing |

### What "Load model…" accepts

A morph model is a **folder** holding:
- `model.txt`: the map of the two tracks' sound. Required.
- `sensitivity.txt`: calibration showing how XFADE's EQ, filters and effects move the sound around that map. Optional, but it makes the morph more accurate.

When you press **Load model…** and pick the folder, the status line shows **model**. If the folder is wrong, the Max window says why (for example, "no model.txt"). To stop using it, switch **Latent** off: the sound is then exactly as it is with no model loaded.

**Only models made by XFADE's own tools will load.** The device has no way to run other kinds of model, such as Stable Audio, other Stability AI models or downloaded neural networks:
- A morph model is a small table of numbers, measured from XFADE's own listener (35 sound features).
- XFADE refuses any file written for a different feature set.
- XFADE never lets a model play audio directly. A model can only nudge EQ, filter, width and effect levels within safe limits, and the fader always wins.

Running a local generative model, such as Stable Audio Open on your Mac, could be added as a future option. It would run beside the audio, like Continue does, and would stay local only. It is not in this version.

### Where to keep models

XFADE doesn't make a fixed folder. Keep each pair's folder next to your Live set, so it travels with the set when you copy it, for example:

```
My Set Project/
  My Set.als
  XFADE models/
    HELIX → TERRAIN/      model.txt  sensitivity.txt
    TERRAIN → SPLIT/      model.txt
```

Name each folder after the two tracks it was made for.

The device doesn't remember which model was loaded. After opening the set, load the model for the transition you're about to play. A model made from the tracks in one order also works in the other order. Its calibration (`sensitivity.txt`) assumes the tracks are on the same sides as when it was made, so if you swap sides, use a model without calibration.

### Making models for your whole set (before the gig, easiest way)

The Set map tool makes a morph model for **every transition in your set, in your order**, in one go. Run it in the Terminal:

```
cd <XFADE folder>
build-rel/xfade_setmap --als "My Set Project/My Set.als" "My Set Project/XFADE models"
```

- It reads your set and listens to each song: every scene, or arrangement section between locators. It does not change or reorder the set.
- Use `--stems KICK,BASS` to choose which stems it listens to. The default is all of them.
- It writes one folder per transition, numbered in set order, ready for **Load model…**:
  ```
  XFADE models/models/01 SPLIT -> HYBRID/model.txt
  XFADE models/models/02 HYBRID -> TERRAIN/model.txt
  ```
- During the gig, load the next folder before each transition.
- `set_model.txt` in the same place is one map covering the whole set. It also loads, but it is less precise for any one pair.
- Add `--no-models` if you only want the report.
- A whole set takes seconds to a few minutes. Everything stays on your Mac.

These models have no calibration (`sensitivity.txt`). To calibrate one transition, use step 4 below.

### Making a model for one pair by hand

This is a prep job for the Terminal, done once for each transition in your set. It reads your own WAV files on your Mac. In the commands below, `<XFADE folder>` is where the XFADE code lives.

1. **Bounce the two songs** (or the stems XFADE listens to) to WAV at your set's sample rate, 48 kHz.
2. **Let XFADE listen to each one.** This writes what XFADE hears:
   ```
   cd <XFADE folder>
   build-rel/xfade_features "Song A.wav" "prep/song-a" --tempo v2
   build-rel/xfade_features "Song B.wav" "prep/song-b" --tempo v2
   ```
   If a song has a scene tempo, add `--prior-bpm 126` (with that song's tempo) to its command.
3. **Make the morph model.** This uses both songs equally:
   ```
   mkdir -p "My Set Project/XFADE models/A → B"
   build-rel/xfade_fit_pca prep/song-a/features.csv prep/song-b/features.csv "My Set Project/XFADE models/A → B/model.txt"
   ```
   The folder can now be loaded. Making it takes a few seconds.
4. **Calibrate (optional, recommended).**
   - Copy one of the example transition files, such as `benchmarks/T01/spec.ini`.
   - Point `a_file` and `b_file` at your two WAVs.
   - Set `a_out_s` (when A starts leaving), `b_in_s` (where B comes in) and `fade_s` (how long the fade lasts) to match how you play the transition.
   - Then run:
   ```
   build-rel/xfade_calibrate my-transition.ini "My Set Project/XFADE models/A → B/model.txt" "My Set Project/XFADE models/A → B/sensitivity.txt"
   ```
   This takes about a minute.

Repeat these steps for every pair you'll play, following your set order. A model made for one pair works on other tracks too, but less precisely, because the map was drawn from different music.

## 9. Preparing a whole set (Set map, ⏳ coming to the device)

Developer tools can already read your Live set offline and report on it. They never change your set and never reorder it:
- **Songs and stems:** each scene (or arrangement section between locators) is a song made of its stems. You choose which stems XFADE listens to for each song.
- **Tempos:** from your scenes, from scene names ending in "BPM", and from arrangement locators and tempo automation.
- **A morph model for every transition**, in your order (see section 8).
- **Your transitions, in your order:** the style XFADE would use for each, plus plain warnings (a big tempo gap, a beatless start or end) and, if you want them, smoother alternatives you're free to ignore.
- **Lighting:** the DMXIS light show and the Resolume notes in your set. In a prep session you label each DMX channel once (dimmer, colour, strobe, movement) in a simple text file the tool generates for you. Using the light show to shape XFADE's sound (**Cue follow**: written Cues or live Busking) is planned and will be off by default. XFADE never sends anything to your lights or visuals.

## 10. Your music stays yours

XFADE analyses and processes your audio only on your Mac. It never uploads audio, never uses online AI services, and works with the internet switched off.
