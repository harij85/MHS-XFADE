# XFADE — User Manual

This manual is for artists. No coding or technical background is needed.

> **Where things stand:** XFADE is still being built. The Ableton Live device described here is planned for the demo, and control names may change slightly. Sections marked **⏳ Coming** describe parts that are planned but not finished.

---

## 1. What XFADE does

A normal crossfader turns one track down while turning the other up. XFADE does more:
- **It listens** to both tracks: how loud, how bright, how busy and how spacious each one is.
- **It morphs** the sound of one into the other as you move the fader, using EQ, filters and space, so the change feels musical rather than mechanical.
- **It creates new material** from both tracks for the moment in between, such as echoes, re-cut rhythms or frozen textures. This is the Bridge.
- **It protects your speakers and ears:** the output never clips, however loud the two tracks are together.

You stay in control. Drag the fader all the way to one side and you hear only that track. Switch to **Classic** and XFADE behaves like an ordinary DJ crossfader.

Everything happens on your Mac. Nothing is uploaded, and no internet connection is needed.

---

## 2. What you need

- A Mac with Apple silicon (M1 or later).
- **Ableton Live 12 Suite** (Suite includes Max for Live, which XFADE runs in).
- Your audio interface, or your Mac's built-in output.
- The XFADE devices: **XFADE Send** and **XFADE** (⏳ coming).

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

### Step 3: Install the XFADE devices (⏳ coming)

Drag the **XFADE** folder into Live's **Places** sidebar (or into your User Library). Both devices then appear under **Max for Live → Audio Effects**.

---

## 4. Building your Live set

You need three audio tracks.

| Track | What goes on it | Track output ("Audio To") |
|---|---|---|
| **Track A** | Your outgoing track's clips + the **XFADE Send** device, set to **A** | **Sends Only** |
| **Track B** | Your incoming track's clips + the **XFADE Send** device, set to **B** | **Sends Only** |
| **XFADE** | No clips. The **XFADE** device. Set **Monitor** to **In** | **Master** |

- Tracks A and B don't play directly, so you never hear them twice. Everything you hear comes through the XFADE track.
- Leave Live's own crossfader (in the mixer) alone. XFADE has its own.

---

## 5. Playing a transition

1. Start Track A playing. Keep the XFADE fader fully to the left (**A**).
2. Start Track B, ideally on a phrase: transitions sound best when they begin at the start of an 8-bar section.
3. **Drag the XFADE fader** from **A** towards **B** with the mouse. Move fast for a quick change or slowly for a long blend. You can stop, hover in the middle, or go back.
4. Finish fully on **B**. Track A is now silent, and you can load the next track onto Track A.

Tips:
- **Endings and beginnings matter.** Many tracks have quiet, atmospheric outros and intros. XFADE uses these: an outro can be held or echoed while the next track's intro arrives.
- **Tracks at very different tempos** are fine. Use the **Dub** Morph style or a Bridge echo instead of trying to match beats.
- You can record your fader moves as automation in Live, like any other control.

---

## 6. The controls

### Crossfader section

| Control | What it does |
|---|---|
| **Fader** (large slider) | Moves from Track A (left) to Track B (right) |
| **Curve** | How the fade feels. **Smooth**: steady loudness, the safe choice for blends. **Dip**: a slight dip in the middle. **Straight**: a simple even fade. **Cut**: both tracks at full volume almost all the way, for quick cuts and scratch-style moves |
| **Classic** | Turns XFADE into an ordinary smooth crossfader at once. Your safety net: if anything sounds wrong, press it |

### Morph section (⏳ coming)

| Control | What it does |
|---|---|
| **Morph on/off** | Turns the morphing layer on or off. Off = mixer only |
| **Depth** | How strongly XFADE reshapes the sound while you fade (0% = none, 100% = maximum). It has no effect at the ends of the fader, only in between |
| **Style** | **Straight**: a direct journey from A's character to B's. **Musical**: different parts of the sound move at different times, such as bass swapping on the beat. **Dub**: takes a detour through echo, space and filtering before landing on B |

### Bridge section (built in the engine; ⏳ coming to the Live device)

| Control | What it does |
|---|---|
| **Amount** | How much newly created material you hear during the transition |
| **Character** | The kind of material: **re-cut rhythm** (a new pattern cut from both tracks' last few bars), **groove transfer** (B's sound playing A's rhythm), **dub echoes** whose timing glides from one tempo to the other, and a **held space** that keeps the old track's last moment hanging in the air |
| **Kill** | Silences the Bridge instantly (without a click) for the rest of the current transition |

### Display

- **Safety meter:** shows when XFADE's output protection is working. A little activity during a loud overlap is normal. Constant activity means the two tracks are very loud together, so consider a gentler curve.
- **Morph map** (⏳ coming): a small picture of where Track A, Track B and the transition are in the "character space".

---

### Transition style (built in the engine; ⏳ coming to the Live device)

| Style | What it does | Best for |
|---|---|---|
| **Auto** | Picks for you from what XFADE hears | Most of the time |
| **Beat swap** | Holds the new track's bass out, then swaps the basslines on the beat at the halfway point | Tracks at similar tempos |
| **Frequency handover** | The new track arrives highs first and the old one leaves highs first, with the bass changing over last | Tracks that differ in tempo or texture |
| **Dub** | The old track is thrown into echoes that slowly change tempo towards the new track, and into a space that holds its last moment; the new track arrives on its own | Very different tempos |

## 7. If something goes wrong

| Problem | Try this |
|---|---|
| No sound | Check that the XFADE track's **Monitor** is **In** and its output is **Master**, and that Tracks A and B output to **Sends Only** |
| You hear A and B twice | Tracks A and B must be set to **Sends Only** |
| Crackles or dropouts | Raise Live's **Buffer Size** to 256, close other apps, and make sure your Mac is plugged in |
| "xfade_beta1 not found" | Repeat Setup Step 1; the name must match exactly |
| Something sounds strange | Press **Classic**, then turn Morph and Bridge off |

---

## 8. Your music stays yours

XFADE analyses and processes your audio only on your Mac. It never uploads audio, never uses online AI services, and works with the internet switched off.
