# hdslave Reverie for desktop

**hdslave Reverie** is a VST3 and CLAP instrument for macOS (Apple Silicon and Intel) and Windows (x64). Both formats include the complete synth and editor and can be installed independently.

![Reverie’s desktop panel with its chord pads, motion lens and live output meter](assets/desktop-preview.webp)

[Annotated desktop control guide](../docs/control-guides/desktop/README.md)

Version **0.3.15** opens at its smallest size, **960 × 648**, and keeps the panel’s 40:27 proportions when resized. The glass panorama holds the sound preset selector, MIDI Learn and the live parameter readout. The six sections below it give direct access to all 86 parameters. The sixteen pads audition the chord bank from A01 at the lower left through A16 at the upper right.

Drag or scroll a value to edit it. Shift-drag or right-drag for fine adjustments. Click a choice to advance it, double-click to restore its default, or right-click for its menu. The wheel and the arrow keys leave a control alone while you drag it. From 0.3.16 a drag or wheel turn held while a state or sound loads stops there, so it cannot write the value it began on over the loaded one. Click MIDI Learn, select a parameter and move a MIDI controller to bind it. Selecting it leaves its value as it was, even by a double-click; a later double-click still restores the default while Learn waits for the controller. MIDI Learn accepts CC 0–119. Existing assignments in the Channel Mode range are preserved when loading a project. Actual MIDI mode messages bypass parameter mappings. A learned controller sets its parameter alone: a learned CC 1, for example, no longer also moves Motion Y. Learning the sustain pedal while it is down lets go of the notes it holds.

From 0.3.17, the CLAP reports a panel edit or a learned controller to the host only if the host sets no newer value of its own for that parameter in the same block, so the host no longer shows and records the older one. Reverie also tells the host how long its Delay and Reverb can ring after the last note (nothing with both off), for a bounce or freeze that waits for the tail. The figure is an upper bound. A new filter type or oscillator wave, picked or brought by another sound, now crossfades under held notes over 128 samples instead of clicking; a new Unison, Octave or Motion destination takes effect at once on them.

The **Phaser** row in Effects & output has Mix, Rate, Feedback (FB) and Filter Envelope (F.Env). Set Rate to 0 Hz to let the filter envelope drive the sweep with each chord. Turn F.Env negative to reverse it. **Undertow Wah** uses this routing to sweep a low Choir oscillator layered with Hollow Pulse. Try it on pad A08 of Velvet Night in C with Neo Soul voicing and a 30 ms strum.

The last four entries in the 25-sound preset menu are Opal Rain, Lantern Ferry, Cinder Cello and Cloud Loom.

## hdslave plug-in license

You may use these plug-ins to make, perform, record and sell music, including paid client work, without royalties or credit to hdslave. You may share complete, unchanged official releases for free with their notices intact. Selling the software, including it in a paid product or subscription, or distributing a modified version requires prior written permission from hdslave. Third-party components keep their own licenses. [Full plug-in license](../LICENSE.txt).

## Play chords or keys

Click **Pad Mode** in the Chord pads header to switch to **Key Mode**. Play a MIDI keyboard or click the onscreen keys
to play individual synth notes. The grey chord pads and their controls are inactive. Click **Key Mode** to return to the
saved pad setup. The plug-in instance remembers its mode when you save the project.

The editor draws text and controls into a 1280 × 864 backing surface. You can resize the editor in your host.

## Progression and Mood

With **Mood** set to **Off**, **Progression** selects the 46 original progressions, from Velvet Night through Moonstone. Choose a key and one of six voicing styles. A01–A08 play the eight chords in order. A09–A16 play their lifted voicings.

On the Chord pads panel, choose a **Mood** to play any of the 18 SQUID chord sets, each with 16 original voicings. **Mood shift** transposes the set by up to an octave in either direction. Progression, Voicing and Key are greyed out while a Mood is selected. Choose **Off** to use their stored settings again. The set stays selected when you change sounds.

![Selecting Dawn dims Progression, Voicing and Key while the chord pads keep playing](assets/mood-controls.webp)

**Strum** spreads the chord's notes out from low to high. From 0.3.17, letting go of a pad or MIDI note before the strum is through ends it with the chord: the notes still waiting join the chord's release at its current level, so a short **Amp Env → Release** cuts the strum short and a longer one lets it trail off. A chord let go the moment it is struck sounds as one let go a control tick (16 samples) later. **Latch** and the sustain pedal hold the gate open.

Desktop can import raw MPC Sample and SP-16 states saved with the Original progression bank, including the earlier Original-only state format. Hardware loads native `RVRE` state. A desktop project state wraps the synth state and MIDI Learn map in a desktop-specific envelope. To transfer a patch that uses a Factory progression, select an Original progression on the hardware and save a separate copy first. Desktop reports an unsupported Factory state without changing the current patch.

## Download and install

Choose CLAP or VST3 for your host. The VST3 ZIPs include optional pad presets. See the [illustrated desktop guide](../docs/control-guides/desktop/README.md).

| Platform | Version 0.3.17 download | VST3 installation folder | CLAP installation folder |
| --- | --- | --- | --- |
| macOS 11 or later, Apple Silicon or Intel | [CLAP](https://github.com/hdslave/hdslave-Reverie-Synth/releases/download/desktop-v0.3.17/Reverie-0.3.17-macOS-universal-CLAP.zip) · [VST3](https://github.com/hdslave/hdslave-Reverie-Synth/releases/download/desktop-v0.3.17/Reverie-0.3.17-macOS-universal-VST3.zip) | `~/Library/Audio/Plug-Ins/VST3` | `~/Library/Audio/Plug-Ins/CLAP` |
| Windows x64 | [CLAP](https://github.com/hdslave/hdslave-Reverie-Synth/releases/download/desktop-v0.3.17/Reverie-0.3.17-Windows-x64-CLAP.zip) · [VST3](https://github.com/hdslave/hdslave-Reverie-Synth/releases/download/desktop-v0.3.17/Reverie-0.3.17-Windows-x64-VST3.zip) | `C:\Program Files\Common Files\VST3` | `C:\Program Files\Common Files\CLAP` |

Quit your DAW and extract the ZIP. For VST3, copy the entire `Reverie.vst3` bundle or folder. For CLAP, copy `Reverie.clap`. Create the installation folder if needed. In FL Studio, reopen the app, go to **Options → Manage plugins → Find installed plugins**, then add **hdslave Reverie** as a generator. The macOS downloads are ad-hoc signed and unnotarized.

## Polyphony performance

Desktop 0.3.10 shares free-running Motion calculations between voices at the same chord position and clears previously reset effect taps in batches. The renderer specializes common block fragments. Apple Silicon processes four oscillator samples together and runs both stages of the stereo LP24 filter in one pass. The Windows x64 build mixes the stereo pair with SSE2.

With 24 sustained voices, four-way unison on both oscillators, LP24 and wet effects, the median time for 128 frames fell from 64.3 to 46.6 µs on Apple Silicon, 87.8 to 68.3 µs for the Intel Mac build under Rosetta, and 104.7 to 95.2 µs for Windows x64 under CrossOver. Each result compares four 1,500-block engine runs with 0.3.9. On a single default chord the Intel build measured 1.9% slower in this run and even in an earlier comparison. DAW load and physical Windows and Intel Mac timing remain unmeasured.

Desktop 0.3.11 keeps the shared wavetable address from activation. The Intel Mac and Windows renderers also interpolate four consecutive oscillator samples together using SSE2. Against the published 0.3.10 CLAP, the sustained 24-voice chord measured 39.64 to 38.48 µs on Apple Silicon, 61.53 to 51.23 µs under Rosetta, and 87.89 to 72.81 µs under CrossOver. The default single chord under Rosetta measured 17.37 to 16.21 µs. Each run averaged the time spent in 1,500 callbacks at 48 kHz and 128 frames. The figures give the median of eight runs per build.

## Build CLAP on macOS

Requires Xcode Command Line Tools and CMake 3.20+ (Ninja optional):

```bash
cd mac-clap
./build-macos.sh
```

To build and install in one step, use `./install-macos.sh`. It ad-hoc signs, tests, and installs `Reverie.clap` to `/Library/Audio/Plug-Ins/CLAP/` (pass `--user` to install to `~/Library/Audio/Plug-Ins/CLAP/`). Quit and reopen FL Studio after reinstalling so macOS reloads the updated bundle.

## Build CLAP on Windows x64

```powershell
cd mac-clap
.\build-windows.ps1
```

Copy `build\windows\clap\Release\Reverie.clap` to `C:\Program Files\Common Files\CLAP\`.

## Build VST3

Run these commands from `mac-clap/` in a checkout of `main` with CMake 3.27 or later, Ninja, Git and a C++17 toolchain. CMake fetches the pinned adapter and SDK on first configure.

On macOS, build both architectures and sign the bundle locally.

```sh
cmake -S . -B build/vst3-mac -G Ninja -DCMAKE_BUILD_TYPE=Release -DREVERIE_BUILD_VST3=ON -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64'
cmake --build build/vst3-mac --target ReverieVST3
codesign --force --sign - build/vst3-mac/vst3/Reverie.vst3
```

On Windows, use an x64 MinGW-w64 shell with GCC and Ninja on the path.

```sh
cmake -S . -B build/vst3-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DREVERIE_BUILD_VST3=ON -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DCMAKE_MODULE_LINKER_FLAGS=-static
cmake --build build/vst3-win --target ReverieVST3
```

Copy the complete `vst3/Reverie.vst3` directory from the chosen build folder to the VST3 installation folder above.

Run `host_test` with the CLAP bundle or file path to check parameters, state import, presets, MIDI Learn and the editor. Build the `vst3_automation_test` target to check that VST3 preserves dense sample-accurate automation across block sizes. Pass the full bundle path on macOS or the binary inside `Contents/x86_64-win` on Windows.

`vst3_test Reverie.clap Reverie.vst3` plays one performance through both formats at 1- to 4000-sample blocks and requires every sample to match. It also checks:

- states crossing between the formats;
- the program list, and a project's program kept for its first two seconds of audio at any block size and sample rate;
- notes and controllers in zero-sample calls, which come ahead of the next block's own and end with processing, and notes in blocks with no output bus;
- the output flags;
- the tail, which follows Delay and Reverb without restarting the plug-in;
- the editor's attach, resize and removal;
- the editor driven by mouse events as a VST3 host's window delivers them: edits while the host keeps Reverie inactive, edits that go out with the next block while the host processes, an overfull edit queue, a host whose idle tick falls so far behind that the queue to the controller fills (mid-drag, across a deactivation, and while a learned controller moves the dragged parameter), a host that hands user edits back late, and panel presets, which hold while a host still sends its earlier programs;
- the sustain pedal learned while it is down.

Several clap-wrapper files are compiled from patched copies. `cmake/ReverieVST3.cmake` explains each patch. CMake 3.27 or later is needed for the VST3.
