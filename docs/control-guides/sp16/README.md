# hdslave MoonBass for SP-16

MoonBass is an analog-style kick drum: a falling pitch sweep, a click and noise at the attack, a decaying tail, metallic noise, two LFOs and four virtual CV inputs. This SP-16 edition has the same sound engine, parameters, presets and saved state as MoonBass on other devices.

![The KICK page: the moon, PLAY, six controls and the pitch and amp graphs](kick.png)

This guide is for **0.2.4-sp16.2**. The ENV tab follows CV 3-4. The plug-in has been tested in software only (ARM build under an emulator). It has not yet been run on an SP-16, so touch response and audio load on the unit are untested.

## Start playing

1. Unzip the download on your computer. On the USB stick you start DriftOS from, open the `Plugins` folder (make it at the root of the stick if there is none) and drag `MoonBass.clap` and the `MoonBass` folder into it. If the computer asks, replace the older copies of these two. This guide and the licences are in `MoonBass/docs/`. The older `PluginDocs/hdslave MoonBass-docs/` can be deleted. The presets are built in.
2. In DriftOS, open **TRACK MENU** on an unused track. Set **TRACK TYPE** to **PLUGIN**, choose **SELECT PLUGIN → hdslave MoonBass**, then tap **OPEN UI**. Use the host's preset controls to change presets.
3. Tap the moon or **PLAY**, or press the selector, to hear the kick. Drag **Pitch** up or down to tune it, then **Decay** to lengthen or shorten its tail.
4. New instances start with **Key Range** at **All Keys**, so a DriftOS pad (MIDI key 60) plays the kick as set. Presets and saved projects keep their own Key Range: see [Which key plays the kick](#which-key-plays-the-kick).

## The page

| Area | What it does |
| --- | --- |
| Moon (left) | Tap anywhere on it to play the kick. It squashes, flashes and sends out a shockwave on every hit, from the pads, the sequencer or the page. A harder hit draws a stronger wave. |
| **PLAY** | Plays the kick, like the moon. It lights orange for a moment on every hit. |
| Tabs (top right) | **KICK**, **TONE**, **METAL+KEYS**, **LFO 1**, **LFO 2**, **CV 1-2**, **CV 3-4** and **ENV**. Tap one to show its controls. The six encoders follow the tab. Tap the lit tab again to bring them back to it from another page. |
| Cards | One for each encoder: **1–3** on the top row and **4–6** below. Blank cards have no assignment. Each card shows the name, the value and a bar for where the value sits in its range. |
| **PITCH** graph | The first 100, 250 or 500 ms of the pitch sweep, from **Tune**, **Pitch**, their CV routes, **Pitch Hold** and **Sweep**. |
| **AMP** graph | The level over 400, 1000, 2100 or 2700 ms (auto-scaled to **Gate Time** + **Amp Hold** + **Decay**), including **Compression**. |

## Touch and the selector

- Drag a card **up or right** to raise its value, **down or left** to lower it. The first movement picks the direction. The card keeps its parameter until you lift your finger, even if you slide across another one, and it has a lilac outline while you drag.
- A continuous control (Tune, Decay, Speed and so on) covers its whole range in 160 pixels of drag. A control with up to 17 steps (the choices, and Noise 2 Mask) moves one step every 12 pixels. Metal Noise 1 and 2 (500 settings) and the CV amounts (256) cover their range in 160 pixels, in whole steps; use the encoders for single steps.
- Tap a choice (**Wave**, **Dest**, **Mode**, **Clock**, **Key Range**, **Pitch Mode** or a **CV Dest**) to step to its next setting; after the last it starts again from the first. A tap still counts when the finger drifts up to 25 pixels; further than that it is a drag. A tap on any other card changes nothing.
- Turn the selector to move between tabs. Press it to play the kick.
- The hardware encoders and the touch screen edit the same values. Every finished drag or tap marks the project as changed, so a save keeps it.

## Pages

| Tab | Encoder 1 | Encoder 2 | Encoder 3 | Encoder 4 | Encoder 5 | Encoder 6 |
| --- | --- | --- | --- | --- | --- | --- |
| **KICK** | Tune | Pitch | Decay | Harmonics | Pulse | Noise |
| **TONE** | Attack | EQ | Volume | Gate Time | Compression | — |
| **METAL+KEYS** | Metal Noise 1 | Metal Noise 2 | Noise 2 Mask | Key Range | Pitch Mode | Dynamics |
| **LFO 1** | Wave | Speed | Int | Dest | Mode | Clock |
| **LFO 2** | Wave | Speed | Int | Dest | Mode | Clock |
| **CV 1-2** | CV 1 Dest | CV 1 Amt | CV 1 In | CV 2 Dest | CV 2 Amt | CV 2 In |
| **CV 3-4** | CV 3 Dest | CV 3 Amt | CV 3 In | CV 4 Dest | CV 4 Amt | CV 4 In |
| **ENV** | Sweep | Pitch Hold | Amp Hold | — | — | — |

### ENV

| Control | What it does |
| --- | --- |
| Encoder 1 · Sweep | Set the pitch fall time constant from 5 to 100 ms. Higher values make the drop slower. |
| Encoder 2 · Pitch Hold | Hold the starting pitch for 0–40 ms before the sweep begins. |
| Encoder 3 · Amp Hold | Keep the body at full level for 0–600 ms after Gate Time, then start Decay. |

Each change takes effect on the next hit. To reproduce the original envelope, use 20 ms for Sweep and zero for both holds.

**Play** is on no encoder page: it is a button that springs back, so it belongs to the moon, **PLAY** and the selector. Every control is described in the [MoonBass README](https://github.com/hdslave/hdslave-MoonBass-Synth#controls).

![The TONE page: its sixth place is empty](tone.png)

![The METAL+KEYS page](metal-keys.png)

![The LFO 1 page](lfo1.png)

![The CV 3-4 page](cv34.png)

![A hit: the moon squashed and lit, its shockwave spreading, PLAY lit](hit.png)

## Which key plays the kick

MoonBass can set the kick's pitch from the key it is played with, as the original hardware does. **Key Range** (on **METAL+KEYS**) chooses which keys count, from the range's lowest key up; **Pitch Mode** chooses how far each key moves it.

In this edition a new instance starts with Key Range at **All Keys**: every key plays the kick exactly as set. A DriftOS PLUGIN track sends MIDI key 60 for a pad with no transposition, so the pads play the kick at its **Pitch** setting.

To play the kick from a keyboard, choose a range such as **C1-F3** (MIDI 36–65) with **Semitones**: MIDI 36 then plays the kick at its Pitch setting and each key above it a semitone higher. In that range key 60 plays **24 semitones (two octaves) above** Pitch, so a 50 Hz kick sounds at 200 Hz; have the track send C1 (MIDI 36) for the kick as set.

Presets and saved projects keep their own Key Range, so check it after loading one. The Default preset and ten others use All Keys; Bass Line uses C1-F3 and Pad Tunings C1-C2.

## Notes

The images are 780 × 285 renders from the ARM plug-in under an emulator. The host adds its own header and encoder strip around them. This build has been tested in software only; it has not yet been run on an SP-16.
