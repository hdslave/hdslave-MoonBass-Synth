# hdslave MoonBass — macOS (and Windows) Desktop CLAP Plug-in

Separate desktop CLAP build of **hdslave MoonBass** for **FL Studio** (2024+) and any other CLAP host on macOS (Apple Silicon / Intel) and Windows (x64).

![MoonBass desktop panel: its six screens, then Orbital Impact zoomed, kicks setting off the shockwave](assets/desktop-preview.webp)

- **Multi-Screen MPC Dashboard:** displays all of hdslave MoonBass's native MPC screens simultaneously on one resizable Retina/HiDPI panel (with the hardware `K1`–`K3` footer panels removed) and direct mouse, trackpad, and touch control over every parameter, plot, sequencer, and pad.
- **Standalone from the MPC Sample build:** this directory is completely separate from the MPC Sample build in the repository root (`../src`, `../build.sh`). GitHub releases remain MPC Sample-only for now while the desktop builds are being finalized.

On the last tile, the top row controls Sweep, Pitch Hold and Amp Hold. The trigger and X/Y pad stay below the CV controls. Try Plateau, Thud and Tide to hear the timing controls.

After 0.1.11, for the next version: a panel edit or a learned controller, and a value the host sets later in the same
block for that parameter, left the host showing the older value while MoonBass played the host's. The host is no longer
told the older one (the MPC build's 0.2.4 fix). And after a state the host loads, it is asked to read the values again.
`host_test` checks both.

Version 0.1.10 has the MPC build's load fixes (its 0.1.4 and 0.2.2). A state or preset loaded while MoonBass plays
settles every glide at the next block: loading Volume 0 over a ringing kick is silence from that block, not a ~1 ms
ease down. And a block that runs while a load is being written takes the whole load, settled, or none of it, even with
a panel edit or a flush still waiting when the load starts. `load_test` builds the plug-in with a hook at each step of
a load, runs a block there, and finds the same output, to the bit, as with that block before the load or after it; it
fails on 0.1.9, where a load never settled and a block partway through one could take part of it. It is not built
with MSVC.

0.1.10 also drops a panel edit still waiting to go to the plug-in when a state or preset loads, instead of applying
it over the load and telling the host, and a drag held across a load stops there instead of writing back the value it
began on. `host_test` checks both for every kind of load.

Version 0.1.9 has the MPC build's fix for values a host refuses. A desktop host may refuse an event when its queue is
full, and may flush a plug-in that is not active. Play's own release, refused, now goes first in the next block or
flush, before that call's own events, so the host hears it before another press there (always 0, so a retry never
presses Play again). A value a MIDI controller set, refused, goes after the next call's own events, the value then,
so a newer value the host sent is the last it hears. A state loaded meanwhile drops neither, and MoonBass asks the
host to run or flush it again; a flush with no output queue while not active asks for nothing. Play pressed through a
flush still does nothing, but now reports itself released, so the host's copy never stays pressed. What MoonBass tells
the host is now stamped inside the block even for an event a host stamps past it, as in the MPC build since 0.1.4.
`host_test` checks these through the desktop wrapper, and `tile_test` checks the times on the inner plug-in. Up to
0.1.8 a refused release or controller value was lost.

Version 0.1.8 has the MPC build's fix for an LFO in step with the song (Clock a note value, Mode Free): a place told
a little behind where it got to (a 64th note or less) holds it until the song is past it again, so no Square or Pulse
edge comes twice, and the place it counts from follows the place told, so a slow drift never builds up into a long
hold. Desktop hosts tell a straight place, so there it rarely mattered.

Version 0.1.7 brings the MPC build's hit shockwave to the Orbital Impact tile:
- a flash of the moon;
- a pressure wave that lights the grid;
- a blast in the plane of the moon's ring;
- sparks.

Its size follows velocity and Accent, and its length the Decay. Before 0.1.7 that tile never moved on a hit at all, not even the flattening: the panel paints its tiles whole every frame, and the page took every whole paint for a reopening. The tile now shows a hit unless the panel was shut since (no paint for a quarter of a second). `build-macos.sh` runs `tile_test`, which checks this through the inner plug-in.

Since 0.1.6, new instances and the Default preset start with **Key Range** at **C1-F3**. Key Range was called Split Mode before 0.1.7, and its **All Keys** choice Any Note; saved projects load unchanged.

## hdslave plug-in license

You may use these plug-ins to make, perform, record and sell music, including paid client work, without royalties or credit to hdslave. You may share complete, unchanged official releases for free with their notices intact. Selling the software, including it in a paid product or subscription, or distributing a modified version requires prior written permission from hdslave. Third-party components keep their own licenses. [Full plug-in license](../LICENSE.txt).

## Build & Install (macOS)

Requires Xcode Command Line Tools and CMake 3.20+ (Ninja optional):

```bash
cd mac-clap
./build-macos.sh
./install-macos.sh
```

`install-macos.sh` builds, ad-hoc signs, tests, and installs `MoonBass.clap` to `/Library/Audio/Plug-Ins/CLAP/` (pass `--user` to install to `~/Library/Audio/Plug-Ins/CLAP/`). Quit and reopen FL Studio after reinstalling so macOS reloads the updated bundle.

## Build (Windows x64)

```powershell
cd mac-clap
.\build-windows.ps1
```

Copy `build\windows\clap\Release\MoonBass.clap` to `C:\Program Files\Common Files\CLAP\`.
