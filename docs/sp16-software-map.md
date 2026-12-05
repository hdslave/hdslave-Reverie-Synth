# Reverie on the SP-16

A pad hit has two outputs. Reverie writes stereo samples into the host’s track buffers and publishes a small picture of the sounding voices for the panel. Rendering and telemetry publication run inside the audio callback. The panel consumes the telemetry and paints on the UI thread. The unit host renders 64 frames at 44,100 Hz, about **1.451 ms for the entire graph**. Its default thread map assigns audio to core 1 and the UI to core 0. Buffering, other tracks, effects, routing and device I/O all affect whether the listener hears a gap. [Host block geometry](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/base/Limits.h) · [Thread roles](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/base/threads/ThreadMap.cpp)

This map follows Reverie `0.4.4-sp16.21` and the standalone host at `87e332ae`. That host’s bundle manifest pins Reverie `0.4.4-sp16.20`. Both releases use the CLAP ID `com.hdslave.reverie`. Their descriptor versions and SHA-256 digests distinguish them. [Release manifest](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/tools/bundled-plugins.tsv)

```mermaid
flowchart LR
    H[Host pads and sequencer] --> E[CLAP events]
    U[Touch and encoders] --> E
    E --> C[Chord lookup and allocation]
    E --> K[16-sample controls]
    C --> V[Active and fading voices]
    K --> V
    V --> M[Stereo voice mix and Air]
    M --> F[Phaser, ensemble, delay, reverb]
    F --> O[Master gain and limiter]
    O --> B[Preset correction]
    B --> A[Host mix and codec]
    V --> T[Atomic telemetry]
    O -. output peak .-> T
    T --> D[SP-16 panel]
```

## From stick to track

| Stage | Where to look | What crosses the boundary |
|---|---|---|
| Package and scan | [Stick packager](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/tools/stick-package.py), [scanner](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/scan/Scanner.cpp), [probe](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/scan/Probe.cpp) | The packager verifies the release ZIP and plug-in digests. The host checks and probes the ELF in the shared `Plugins/` folder. |
| Create | [Host DSO registry](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/clap/DsoRegistry.cpp), [CLAP entry](../src/reverie.cpp), [export list](../src/exports.map) | `clap_entry` exposes an instrument factory and a preset-discovery factory. `factoryCreate` allocates one aligned `Plugin` for `com.hdslave.reverie`. `pluginInit` sets defaults, initializes the shared wave bank and discovers host extensions. |
| Restore and activate | [Track lifecycle](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/host/PluginTracks.cpp), [plug-in lifecycle](../src/reverie.cpp) | For a saved track, `PluginTracks::bringUp` restores native state or its preset reference before activation. `pluginActivate` accepts 8–192 kHz, prepares effects and voice state, and allocates scratch space for a mono host. |
| Play | [Instrument adapter](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/adapters/PluginInstrument.cpp), [host event list](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/clap/Events.cpp), [host process loop](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/clap/InstanceProcess.cpp) | The adapter supplies a note input and planar stereo output. The host carries frame offsets and note IDs. `Instance::process` supplies transport, parameters and output events, and manages wake, sleep and detach. |
| Mix and play back | [Engine](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/engine/Engine.cpp), [mixer](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/engine/mix/Mixer.cpp), [internal codec](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/platform/imx6/audio/CodecGroup.cpp) | The rendered track joins the host graph and output buses. The main playback stream requests ALSA silence fill on lateness, so the recovery-xrun count alone can miss audible gaps. |

## Inside one callback

1. **Accept edits and transport.** `pluginProcess` sets the denormal mode for this call, reads tempo and beat position, consumes pending state or preset changes, and returns queued UI edits to the host. A preset change releases held notes and starts a short output correction. Notes at frame zero and multiple events at the same frame retain their delivery order. [CLAP wrapper](../src/reverie.cpp)
2. **Render to the next event.** The wrapper renders up to the event’s sample, applies it with `handle` or `midi`, then resumes. A touch audition enters at the first rendered span. A single 64-frame callback can therefore contain many spans of one to three samples. [Event handling](../src/reverie.cpp)
3. **Advance the synth.** `Engine::render` subdivides each span at the existing 16-sample control boundaries. At each tick, controls advance, waiting strums can start, each active voice updates its DSP state, and the shared effects update their coefficients. At sample rate, voices and fading voices render into the outputs, Air is added, then the effects, master gain and soft limiter run. [Voice engine](../src/engine.h) · [Effects](../src/fx.h)
4. **Finish the block.** `PresetFade::apply` applies the 3 ms preset-boundary correction after the engine output. The wrapper requests a redraw when displayed state changes and returns a CLAP process status. Once releases finish, the engine waits for four seconds of sufficiently quiet effect output before resetting the tails and sleeping. The host has its own sleep checks. [CLAP wrapper](../src/reverie.cpp) · [Voice engine](../src/engine.h)

## From a pad to sounding voices

| Decision | Implementation and behavior |
|---|---|
| Which chord? | `padOf` maps SP-16 chromatic notes 60–75 and legacy notes 36–51 onto the same 16 slots. The internal touch keys 128–143 have independent ownership. Other MIDI banks select octave shifts. `performanceChord` selects a Mood or the progression, voicing, key and slot. There are 46 Original progressions, 208 Factory progressions, six voicings and 18 Mood sets. [Pad mapping](../src/chords.h) · [Progressions](../src/progressions.h) · [Voicing lookup](../src/voicings.h) · [Mood lookup](../src/mood.h) |
| Where do the pitches come from? | The factory voice-leading search runs at build time. Playback reads a packed chord from the generated Factory table or the historical Original table. Mood data supplies the original bass and upper intervals. Bass level, transposition, velocity, humanize and strum determine which notes start, how loudly and on which tick. [Generator](../tools/voicings.cpp) · [Original table](../mac-clap/src/voicings.inc) · [Mood data](../src/mood_data.h) · [Engine::noteOn](../src/engine.h) |
| Who owns a note? | A voice carries channel, key, CLAP note ID, strike group, birth time and chord position. Repeats on the same key and channel at the same sample keep the louder strike and its original jitter. An intervening release permits a fresh strike. Glide can reuse held notes in pitch order. Release, choke, latch, sustain, CC 84 ties, and notes released before their strum turn have distinct paths. Channel silence clears shared effect returns once all their contributing channels are silenced. [Note and controller handling](../src/engine.h) |
| What happens at capacity? | There are 24 active voice slots. Allocation prefers free slots, then releasing voices, then the oldest held voices, with protection for the incoming chord. An audible stolen voice can occupy one of 24 separate fade slots for up to 32 samples. A simultaneous chord replacement can temporarily render **48 voice states**. Each has up to two oscillators with four unison streams apiece. [Engine::allocate and Engine::fadeOut](../src/engine.h) |

## Where DSP time goes

| Cadence | Work and state |
|---|---|
| Library initialization / instance activation | The immutable `WaveBank` is shared across instances of the loaded library and built from harmonic spectra. Its 12 waves each have four morph frames and ten band-limit levels. Values and frame differences are stored together, including an interpolation endpoint. Each instance owns its voices, fade slots, effects rings, control grids and telemetry. [Wave generation](../src/waves.h) · [Instance ownership](../src/reverie.cpp) |
| Every 16 samples | `tick`, `derive` and `advanceClocks` advance smoothed parameters, transport and Motion. `control` computes each note’s two envelopes, glide, LFO, deterministic drift, four X/Y routes, pan, oscillator increments, wavetable band limit and filter coefficients. Free-running Motion can share a point across voices at the same chord position. Retriggered Motion follows each voice’s start. [Engine controls](../src/engine.h) · [Control mappings](../src/params.h) |
| Each sounding sample | `renderVoice` interpolates the wavetable at each stream’s phase and morph position, then sums streams in oscillator and unison order. A stereo state-variable filter selects LP12, LP24, BP or HP. LP24 feeds the first stage directly into the second. Amplitude scales the filtered pair before it joins the mix. Air uses a single stereo noise generator under the sum of the voices’ Air envelopes. Fading voices also advance their sample state. [Voice render and filter](../src/engine.h) |
| One stereo effects chain per instance | Phaser follows the newest voice’s filter envelope. Ensemble uses three modulated delay taps per channel. PingPong uses tempo-derived delay and filtered cross-feedback. Reverb high-passes, pre-delays and diffuses the input into eight modulated, damped feedback lines with a Hadamard mix and optional octave-up shimmer feedback. Ring reset invalidates prior contents and clears stale read locations as required. [Effects and line storage](../src/fx.h) |
| Output and display handoff | Gain ramps and soft limiting run after reverb. Telemetry publishes sounding/held bits, per-voice pitches, levels and X/Y positions, the newest voice’s morph and envelopes, and post-limiter peak. The panel can observe adjacent updates through relaxed atomics. Painting takes place outside the audio callback. [Telemetry](../src/engine.h) · [Screen host bridge](../src/reverie.cpp) |

## Parameters, saved projects and the panel

- **Public contract.** The SP-16 exposes 88 parameters. IDs 0–79 cover the original controls, 80–83 the phaser, and 97–100 Mood, Mood Shift, Original progression and Prog Bank. IDs 84–96 remain reserved. Factory preset discovery exposes 25 sounds. Loading one updates the sound rows and preserves the chord setup. [IDs and ranges](../src/params.h) · [Factory sounds](../src/presets.h)
- **Project state.** `stateSave` writes the `RVRE` tag, version 3, entry count, and public-ID/value pairs. `stateLoad` defaults missing rows, skips unknown IDs, clamps recognized values and reads the complete payload before applying it. Version 1 maps the old progression into Original. Version 2 selects Factory. The host stores native state separately from its preset references. [Serialization and preset load](../src/reverie.cpp) · [Host state files](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/clap/StateFiles.cpp) · [User presets](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/clap/UserPresets.cpp)
- **Graphics and input.** The 780 × 285 panel exposes Perform (Chords / Motion), Synth (Oscillators / Filter), and Output (Amplitude / Effects), with 18 six-encoder banks. `Sp16Screen::renderV2` tracks a parameter snapshot, telemetry and animation time, paints its pixel buffer and reports changed rows. The v1 adapter reuses the renderer. The v2 bridge supports coalesced redraw requests, an optional 40 ms timer, remote-page suggestions and paired X/Y gestures. Parameter values, UI gestures and touch strikes cross to audio through atomic state and a bounded event queue. Touch release or a missing heartbeat releases an audition. [Panel and bank layout](../src/screen_sp16.cpp) · [Shared plots](../src/screen.cpp) · [Screen ABI](../third_party/sp16plugins/sixteen/screen.h) · [Host canvas](https://github.com/hdslave/hdslaveOS-SP16/blob/87e332ae/src/plugin/clap/PluginScreen.cpp)

The host’s six encoder assignments follow the selected bank. Changing Prog Bank switches the progression ID on the same encoder. An active Mood disables the progression, voicing and key controls until Mood returns to Off. [Bank definitions and control coverage](../src/screen_sp16.cpp)

| Tab | Section | Encoder banks |
|---|---|---|
| Perform | Chord pads | Progression, Feel, Mood |
| Perform | Motion | Path, Clock, X routes, Y routes |
| Synth | Oscillators | Morph, OSC 1, OSC 2, Voice |
| Synth | Filter & envelope | Response, Envelope |
| Output | Amplitude & LFO | Envelope, LFO |
| Output | Effects & output | Ens / Delay, Reverb, Phaser |

## Build products and checks

| Files | Role |
|---|---|
| [Makefile](../Makefile), [build.sh](../build.sh), [build instructions](../README.md#build-and-check-the-sp-16-clap) | `make sp16` builds the ARMv7 softfp/NEON CLAP with the unit toolchain. `sp16-preview` builds the SP-16 interface for the development host. `all test sanitize` exercises shared code on the AArch64 development target. |
| [Editable assets](../assets/README.md), [SP-16 art generator](../tools/bake_sp16_art.py), [shared raster primitives](../src/ui/page.h) | Art and font sources produce compiled panel resources. The SP-16 uses the generated `build/sp16_art.h`. The common Melodee screen and plots use their own raster resources. |
| [Factory progression import](../tools/make_progressions.py), [Mood import](../tools/make_moods.py), [voicing generator](../tools/voicings.cpp) | Source data and deterministic generators establish the musical lookup tables before playback. The SP-16 build uses the AArch64-generated Factory voicings to preserve pitch choices. |
| [SP-16 contract test](../tests/sp16.cpp), [CLAP audio fingerprints](../tests/fingerprint.cpp), [host regression suite](../tests/host.cpp) | The unit tests exercise the real plug-in file, screens, remote controls, presets, notes and phaser. Fingerprints hash both channels through the CLAP process entry. The host suite and sanitizers cover shared DSP behavior. |
| [Render fixture](../tests/render.cpp), [benchmark](../tests/bench.cpp), [desktop sources](../mac-clap/README.md) | WAV listening renders and the original AArch64 benchmark serve different purposes from the unit measurements below. MPC and desktop releases come from the repository’s main branch. The SP-16 build consumes historical Original chord data under `mac-clap/src`. |

## Measured polyphony cost

The table reports guest ARM instructions between markers around one CLAP process call under QEMU 7.2.22, configured for a Cortex-A9. Each scene runs for half a second at 44.1 kHz in 64-frame blocks. Counting starts after the first 48 blocks and covers 297 calls, including the final partial block. The burst occurs inside the measured window. Values are rounded to whole instructions.

| Scene | sp16.20 mean | sp16.21 mean | sp16.20 max | sp16.21 max |
| --- | ---: | ---: | ---: | ---: |
| One default pad | 163,704 | 123,822 | 164,012 | 124,025 |
| Five layered default pads | 586,843 | 368,592 | 587,784 | 369,233 |
| Sustained 4+4 unison, LP24, wet effects | 803,805 | 471,828 | 825,808 | 476,505 |
| Repeated mid-tick steals | 811,876 | 479,744 | 894,571 | 548,068 |
| Five chords replaced on one sample | 804,419 | 475,607 | 1,104,126 | 651,682 |
| Oscillator, filter and width automation | 804,595 | 520,066 | 943,161 | 607,172 |

This pass interpolates four consecutive samples of the same oscillator stream together with ARMv7 NEON. Each sample keeps the original order of stream additions. Spans shorter than eight samples use the paired-stream path. Fixed loop bounds cover ordinary 16-sample ticks and one- to four-sample event fragments. The control path calculates stereo pan and two-, three- or four-stream tuning in parallel while retaining unused increments that can still be read by a stolen voice. [Renderer and control paths](../src/engine.h)

A separate stress test held the 4+4 patch and sent an unchanged resonance value every 1, 2, 3, 4, 7 or 15 samples, within 64-frame callbacks. Each run matched the bundled stereo hash. At one event per sample the maximum fell from 1,544,835 instructions in sp16.20 to 994,526 in sp16.21. At two samples it fell from 1,181,955 to 741,438. The executable code section grew by 20,568 bytes between these releases. Instruction counts do not model Cortex-A9 cache behavior or establish whether the full host graph meets its deadline on hardware.

The final ARM binary matched all 74 audio hashes generated from sp16.20, ten captured screens and 240 animated panel frames across the six sections. The frame comparison checked pixels and v2 dirty rectangles while voices were playing, retriggering and changing unison. The standalone ARM host probe confirmed the new version, the existing plug-in ID and the same ports. The AArch64 host suite, its 52 reference hashes, and ASan/UBSan checks also passed. Physical-unit timing remains unmeasured.

### Further reductions against sp16.22

The sp16.23 release binary was compared with the published sp16.22 ARM binary in the same 44.1 kHz, 64-frame Cortex-A9 fixture. Both the mean and maximum instruction counts fell in all twelve workloads. The measurements cover Reverie’s process call. The unit’s real audio deadline also depends on the sampler and other tracks.

| Scene | sp16.22 mean | sp16.23 mean | sp16.22 max | sp16.23 max |
|---|---:|---:|---:|---:|
| One default pad | 124,162 | 114,066 | 124,365 | 114,252 |
| Five layered default pads | 370,998 | 344,095 | 371,641 | 344,696 |
| Sustained 24 voices with 4+4 unison, LP24 and wet effects | 474,234 | 442,429 | 478,913 | 447,144 |
| Repeated mid-tick steals | 482,145 | 452,145 | 550,531 | 528,010 |
| Five chords replaced on one sample | 478,009 | 450,236 | 653,595 | 620,535 |
| Oscillator, filter and width automation | 522,727 | 495,382 | 609,761 | 582,950 |
| One parameter event per sample | 981,885 | 915,504 | 996,933 | 929,872 |

The ARMv7 renderer loads four successive wavetable positions in pairs. Event fragments reuse each stream’s stereo gain until the next voice control update. Voices at the same position on a free-running Motion path reuse the four modulation route sums. Reverb advances its feedback lines and diffusers with one cursor, and processes four feedback lanes together when the audio thread uses round-to-nearest and flushes subnormal values. The scalar path handles the other floating-point modes.

The ARM comparison covers all 74 reference audio hashes, ten panel captures and 240 animated frames with dirty rectangles. Run `make test-sp16-reverb` in the unit toolchain image to check the first reflections of a very quiet impulse with gradual underflow and with subnormal flushing. The sp16.22 and sp16.23 plug-in SHA-256 values are `5c2cb7b00a5a6d961e0a667e9ca14d64f70f0cc191457817d1bf3637da99a39a` and `334db341025a13235e75bc294024fe49a2bc9adbb3a66b7d4789ad4d2dc27bc3`.

### Panel paints after sp16.23

The panel draws a frame into its own buffer and copies the rows that differ from the host's surface, which sets the dirty rectangle. Those rows were found with `memcmp`. The unit's glibc 2.13 compares a byte at a time, and that was 64% of a live frame: 585,247 of 913,433 guest instructions. `rowDiffers` in `src/screen_sp16.cpp` compares sixteen pixels a step with NEON and gives the same answer.

| Paint | sp16.23 | Current |
|---|---:|---:|
| Live frame, a key struck twice a second | 913,433 | 577,556 |
| Frame after a selector turn | 2,429,058 | 1,894,329 |
| Frame while a touch drags | 1,102,561 | 756,366 |

The counts are guest instructions for one `render` call of the unit object under qemu-arm as a Cortex-A9, a paint every 40 ms. All 76 paints of the comparison matched pixel for pixel, with the same dirty rectangles. They are not times on a unit.

### Reproduce the comparison

Run these commands inside the unit toolchain image after generating the artwork as described in the [build instructions](../README.md#build-and-check-the-sp-16-clap). `tests/fingerprint-sp16.txt` was generated from the exact bundled binary, SHA-256 `18bf21a66f12e5f8d268a213ff180598735171fd0b467ec486bb4a2f41d40893`. The sp16.21 binary measured above has SHA-256 `94b90b2ee797bb89007ffa8755a27a87705ba7d69ff31a6f3a7b749bf0c76c8c`.

```sh
make sp16 build/sp16-test-arm build/sp16-fingerprint-arm
sp16-check-glibc build/Reverie-sp16.clap
qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot build/sp16-test-arm build/Reverie-sp16.clap
qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot build/sp16-fingerprint-arm \
    build/Reverie-sp16.clap tests/fingerprint-sp16.txt
```

For a quick polyphony-only audio check, prefix the last command with `FINGERPRINT_ONLY=unit-`. It covers the six table scenes, the six event spacings and the five block sizes for unison changes during voice stealing. The complete run prints 74 reference hashes, including all 25 factory sounds. It also checks block-size equivalence within the run. [Fixture source](../tests/fingerprint.cpp) · [ARM reference](../tests/fingerprint-sp16.txt)

To reproduce the mean and maximum counts, supply a directory containing the matching QEMU 7.x `qemu-plugin.h` and the baseline CLAP as the first file (sp16.22 for the latest comparison). The script checks for 297 measured calls per table scene and 56 per event-spacing scene. The counter runs on the build machine and brackets the guest callback. Audio hashing, event-list construction and painting are outside the counted region. [Benchmark driver](../tools/bench-sp16.sh) · [Instruction counter](../tools/qemu-callback-count.c)

```sh
QEMU_PLUGIN_INCLUDE=/path/to/qemu/include/qemu \
    tools/bench-sp16.sh /path/to/released/Reverie.clap build/Reverie-sp16.clap
```

For a unit comparison, replay the same project passage with the same host revision, track effects, voice settings, buffer geometry and open panel. Identify each plug-in file by digest. Count audible gaps and compare callback peaks and reported xruns where available. This separates the bench result for Reverie from the deadline of the full playback system.
