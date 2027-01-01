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
4. **Finish the block.** `PresetFade::apply` applies the 3 ms preset-boundary correction after the engine output. The wrapper requests a redraw when displayed state changes and returns a CLAP process status. Once releases finish and the effect output has stayed under -96 dBFS for half a second plus the delay time, the engine fades the rest out, resets the tails and sleeps. The host has its own sleep checks. [CLAP wrapper](../src/reverie.cpp) · [Voice engine](../src/engine.h)

## From a pad to sounding voices

| Decision | Implementation and behavior |
|---|---|
| Which chord? | `padOf` maps SP-16 chromatic notes 60–75 and legacy notes 36–51 onto the same 16 slots. The internal touch keys 128–143 have independent ownership. Other MIDI banks select octave shifts. `performanceChord` selects a Mood or the progression, voicing, key and slot. There are 46 Original progressions, 208 Factory progressions, six voicings and 18 Mood sets. [Pad mapping](../src/chords.h) · [Progressions](../src/progressions.h) · [Voicing lookup](../src/voicings.h) · [Mood lookup](../src/mood.h) |
| Where do the pitches come from? | The factory voice-leading search runs at build time. Playback reads a packed chord from the generated Factory table or the historical Original table. Mood data supplies the original bass and upper intervals. Bass level, transposition, velocity, humanize and strum determine which notes start, how loudly and on which tick. [Generator](../tools/voicings.cpp) · [Original table](../mac-clap/src/voicings.inc) · [Mood data](../src/mood_data.h) · [Engine::noteOn](../src/engine.h) |
| Who owns a note? | A voice carries channel, key, CLAP note ID, strike group, birth time and chord position. Repeats on the same key and channel at the same sample keep the louder strike and its original jitter. An intervening release permits a fresh strike. Glide can reuse held notes in pitch order. Release, choke, latch, sustain, CC 84 ties, and notes released before their strum turn have distinct paths. Channel silence clears shared effect returns once all their contributing channels are silenced. [Note and controller handling](../src/engine.h) |
| What happens at capacity? | There are 16 active voice slots. Allocation prefers free slots, then releasing voices, then the oldest held voices, with protection for the incoming chord. An audible stolen voice can occupy one of 32 separate fade slots, for up to 384 samples. While its new note waits in a strum it can fade for up to 1,536, until that note begins. Past eight fades beside their new notes, further ones take up to 32. A simultaneous chord replacement can temporarily render **32 voice states**, at most eight of the fades for longer than 32 samples. Each has up to two oscillators with four unison streams apiece. [Engine::allocate and Engine::fadeOut](../src/engine.h) |

## Where DSP time goes

| Cadence | Work and state |
|---|---|
| Library initialization / instance activation | The immutable `WaveBank` is shared across instances of the loaded library and built from harmonic spectra. Construction works out each sine, power and exponential that frames or pitch bands share once, because the unit's math library is slow. Its 12 waves each have four morph frames and ten band-limit levels. Values and frame differences are stored together, including an interpolation endpoint. Each instance owns its voices, fade slots, effects rings, control grids and telemetry. [Wave generation](../src/waves.h) · [Instance ownership](../src/reverie.cpp) |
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

### SP-16 .25 release comparison

The baseline here is the binary extracted from the published .24 ZIP. Its SHA-256 is
`6e02dd761e53bd09173b35c8f77f9c094294e00eb3dea040cdd850c440156220`. The .25 binary is
`ab108348a031172122a9cd99e7ec15041c9dc153b850cee04680d72a8a19ef2e`. Both used the same guest
path at 44.1 kHz and 64 frames per callback for the cache and passage comparisons.

| Callback 128, short stack | Distinct 32-byte data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacement chords | 3,337 → 2,954 | 8,702 → 7,052 | 364 → 239 | 620,535 → 375,616 |
| Second strike 12 samples later | 3,399 → 2,994 | 9,177 → 6,967 | 567 → 273 | 706,330 → 420,047 |
| Replacement seven samples into the callback | 3,331 → 2,993 | 8,716 → 6,910 | 464 → 313 | 639,050 → 384,629 |

Both stack layouts showed reductions on all four measures for all three chord hits. On the longer
stack the second strike recorded 9,180 → 6,977 L1 data misses. Across 64 follow-up strikes in the
192-chord passage, the 95th percentile fell from 763,382 to 457,946 guest instructions and the peak
from 770,168 to 462,051. The complete stereo passage matched bit for bit. The peak fell in all
17 benchmark scenes. Repeating an unchanged parameter every 1, 2, 3, 4, 7 or 15 samples reduced
the respective peaks by 32.0%, 35.5%, 35.1%, 34.0%, 38.5% and 43.8%. These are QEMU guest
instruction counts and modeled cache misses. Physical callback timing and audible crackling
remain unmeasured.

The .24 and .25 release binaries produced identical hashes for all 81 reference audio renders.
All 88 parameter descriptors matched. States for all 25 factory sounds loaded and saved byte for
byte in both directions. Ten static panel captures and 480 animated frames matched, including the
dirty rectangles. The hdslaveOS-SP16 loader reported the same plug-in ID and ports. The unit SDK
checker passed 42 checks and reported the existing advisory about free-running modulation after wake.

### Earlier polyphony changes after sp16.24

The baseline is the Reverie plug-in bundled with hdslaveOS-SP16 as sp16.24. Its SHA-256 is
`6e02dd761e53bd09173b35c8f77f9c094294e00eb3dea040cdd850c440156220`.
The Cortex-A9 fixture sends 64 frames per callback at 44.1 kHz.

| Scene | sp16.24 mean | Updated mean | sp16.24 peak | Updated peak |
|---|---:|---:|---:|---:|
| Five layered default pads | 344,095 | 324,093 | 344,696 | 324,669 |
| 24 sustained voices with 4+4 unison, LP24 and wet effects | 442,429 | 407,189 | 447,144 | 411,853 |
| Five chords replaced on one sample | 450,236 | 414,874 | 620,535 | 570,971 |
| Oscillator, filter and width automation | 495,382 | 369,380 | 582,950 | 437,790 |

The ARM renderer packs both channels of each filter state together, reuses the first LP24 stage's coefficients across
event fragments, and calculates the two oscillator pitches together when the scalar and NEON floating-point modes
match. It keeps the derived values of unchanged controls as other knobs move. The ensemble and ping-pong delay
share each stereo ring's write position, and a settled ping-pong delay reuses its tap offset and fraction. Voice
allocation checks for free slots while looking for voices in release.

All 74 ARM audio fingerprints matched. Another 40 polyphonic automation scenes matched across four floating-point
rounding modes and a run that changed modes between callbacks. Ten panel captures and 240 animated frames,
including their dirty rectangles, matched pixel for pixel.

These are guest instruction counts from Reverie's callback. The whole sampler graph's deadline and audible
crackles on a physical SP-16 still need a unit comparison.

### Earlier pass for chords landing in the same callback

The previous local polyphony test build has SHA-256
`375830d2e9d8ea854acb1ee9afb4bd6f72fbedb37f158722f1de7a4dd579c24f`.
The table shows peak Cortex-A9 guest instructions in the same 44.1 kHz, 64-frame fixture.

| Scene | Bundled sp16.24 | Previous test build | Current test build |
|---|---:|---:|---:|
| Five chords replaced on one sample | 620,535 | 570,971 | 542,066 |
| Replacement with the default sound | 354,469 | 334,340 | 326,389 |
| Five heavy chords starting from silence | 521,864 | 488,564 | 473,403 |
| Five chords added while the earlier keys are still held | 628,005 | 578,608 | 546,630 |
| Replacement seven samples into the callback | 639,050 | 590,721 | 570,012 |
| Second simultaneous hit before the first steal fades have finished | 706,330 | 650,845 | 616,079 |

The unit allocator reuses one slot scan per incoming chord when possible, selecting from the same free, releasing
and held voices in the original priority and tie order. Dense full ticks and longer fragments with steal fades combine pairs
of low-pass filters and keep the output interleaved until the voices are mixed. The additions follow the original
voice order. Full ticks reuse a steal fade's constant morph position, and voices with the same panning inputs reuse
stereo gains. In a 32 KiB four-way cache model, the five-chord replacement callback went from 186 to 495 modeled
instruction misses and from 8,975 to 9,173 data L1 misses. Modeled data L2 misses went from 532 to 529.
Physical-unit timing and underruns remain unmeasured.

### Cache layout and chord-hit peaks

The comparison starts from the chord-hit test build, SHA-256
`35bad9269ee9c94278af1325961e2380b2910e6a61206a8d27d69ffeb05fad83`. Both binaries ran the same 64-frame,
44.1 kHz fixtures under Cortex-A9 QEMU. The cache model used 32 KiB four-way L1 caches with 32-byte lines.
The misses below are modeled from guest addresses during block 128, which contains the chord attack.

| Chord-hit callback | Peak instructions, before → after | Instruction L1 misses, before → after | Data L1 misses, before → after |
|---|---:|---:|---:|
| Five chords replaced on one sample | 542,066 → 529,333 | 495 → 397 | 9,199 → 8,353 |
| Second hit while the first set of steals is still fading | 616,079 → 604,301 | 899 → 557 | 9,747 → 8,840 |
| Replacement seven samples into the callback | 570,012 → 558,903 | 850 → 522 | 9,325 → 8,427 |

Regular full ticks and paired mixing share the long oscillator render code. Paired filter mixing uses one
implementation for full and partial ticks, and the executable's code section shrank from 263,532 to 254,564 bytes.
Steal fades copy only the voice's render state. The ARM wavetable bank groups equal pitch bands on 32-byte
boundaries while preserving the sample pairs. Peak counts rose by 0.7–1.1% in the separate event-spacing fixtures
that repeatedly send an unchanged parameter. Physical-unit timing and underruns remain unmeasured.

### Repeated unchanged parameter events

The cache-tuned test build, SHA-256
`213f2ffb3ad90dcc2e03d335925dedce30a2395da36753cee0df484716382b83`, is the baseline for this pass.
Both builds process the same resonance value repeatedly while a dense chord sustains. The callbacks use 64 frames
at 44.1 kHz under Cortex-A9 QEMU.

| Spacing between events | Cache-tuned build peak | Event-span build peak |
|---|---:|---:|
| 1 sample | 888,911 | 790,607 |
| 2 samples | 683,343 | 626,511 |
| 3 samples | 619,397 | 577,685 |
| 4 samples | 563,967 | 553,599 |
| 7 samples | 592,446 | 585,222 |
| 15 samples | 534,672 | 519,949 |

All six peaks are also below the earlier chord-hit build. Fixed short spans reserve and clear scratch for their own
samples. The paired mixer handles partial spans of at least eight samples when at least 16 voices are active,
using the same floating-point and channel-overlap checks. Events still split rendering at the same positions.
A separate 240-frame panel run cycled through all six event spacings and matched audio, pixels and dirty rectangles.

The five-chord replacement peak held at about 529,000 instructions. In a paired cache-model run, its L1
instruction and data misses moved from 397 and 8,384 to 394 and 8,360. The dense second-hit callback moved
from 557 and 8,883 to 568 and 8,837. Physical-unit timing and underruns remain unmeasured.

### Voice state and oscillator cache cost

The previous event-span build has SHA-256 `7973d2d1252d0cc6b41e2e3d20b1452503166b35cf35f6390a48c8770550a79c`.
Both plug-ins ran the same 44.1 kHz, 64-frame fixtures under Cortex-A9 QEMU. The cache counts cover the callback
containing the hit, using separate 32 KiB four-way instruction and data caches with 32-byte lines and LRU replacement.

| Chord hit | Peak guest instructions, before → after | L1 instruction misses, before → after | L1 data misses, before → after |
|---|---:|---:|---:|
| Five chords replaced on one sample | 529,329 → 521,082 | 394 → 359 | 8,405 → 7,888 |
| Second hit during the steal fades | 603,244 → 593,541 | 568 → 569 | 8,871 → 8,462 |
| Replacement seven samples into the callback | 558,899 → 549,447 | 517 → 503 | 8,478 → 8,001 |

Mean and peak guest instructions fell across all 17 callback benchmarks. The six repeated-parameter peaks fell
a further 1.1–3.1% from the event-span build. The executable code section shrank from 254,548 to 243,292 bytes.

The ARM renderer keeps short-span pan gains outside the voice records. A stolen voice retains its gain slot
while it fades. Two bit masks track which fades survive the next two tick boundaries. The planar and paired
mixers share the oscillator code for spans of eight samples or more. A second run with a different guest stack
layout showed the same direction of change for each cache count. Hardware callback timing and crackles remain
unmeasured.

### Shared Motion and chord-hit cache misses

The comparison uses 64-frame callbacks at 44.1 kHz under Cortex-A9 QEMU. The previous voice-cache build has
SHA-256 `b29b4babbe832337733235b8f745cb31a1458290046a45fa0e7d80cdb94bd1d7`. The new build has SHA-256
`1cba4be99cc2b527c319dae6f60d0728852369c5d1d0808403c4adc95ccf6402`.

| Chord hit | Peak guest instructions, before → after | L1 instruction misses, before → after | L1 data misses, before → after |
|---|---:|---:|---:|
| Five chords replaced on one sample | 521,082 → 515,796 | 359 → 310 | 7,888 → 7,677 |
| Second hit during the steal fades | 593,541 → 585,611 | 569 → 515 | 8,462 → 8,256 |
| Replacement seven samples into the callback | 549,447 → 542,721 | 503 → 431 | 8,001 → 7,786 |

The ARM engine now shares the calculated modulation values among voices at the same Motion point. It keeps one
sum per assigned destination, adds duplicate routes in their original order, and recalculates the voice controls
if the scalar floating-point mode changes. The LP24 first stage stores each stereo coefficient once. Voice records
also use smaller fields for bounded note and oscillator indices. Bipolar random draws use one exact power-of-two
scale and advance the same generator.

Mean and peak guest instructions fell in all 17 fixtures. When the host repeated an unchanged parameter every
1 to 15 samples, the six peaks fell by 0.3–1.3%. The executable code section grew from 243,292 to 246,340 bytes.

The cache counts cover block 128 in each scene. Both binaries ran from the same guest path with separate 32 KiB,
four-way L1 caches and 32-byte lines. A second guest stack layout also showed lower instruction and data misses
on all three hits. The new five-chord callback touched 3,154 distinct data lines in the first layout. With room for
1,024 lines, even an ideal starting cache would need at least 2,130 fills during that callback. Physical-unit
callback timing and underruns remain unmeasured.

### Chord-hit working set

The six input diffusers now share one allocation. Each stage overwrites the sample it has just read.
At 44.1 kHz their delay storage totals 7,004 bytes, down from 10,240. The renderer advances all six
stages together until a ring wraps. Resets rewind the cursors and clear the needed samples as audio resumes.

The preceding test build has SHA-256 `1cba4be99cc2b527c319dae6f60d0728852369c5d1d0808403c4adc95ccf6402`.
The diffuser build has SHA-256 `d528f6024d107ffd51f14b822ccb92c61cca83bcb5ee3c004220eb402bcf8c4f`. Both ran from the same
guest path at 44.1 kHz with 64-frame callbacks. The table counts distinct 32-byte data lines and modeled
L1 misses in the hit callback, alongside the peak guest instruction count for each scene.

| Chord hit | Distinct data lines | L1 data misses | L1 instruction misses | Peak guest instructions |
|---|---:|---:|---:|---:|
| Five chords replaced on one sample | 3,152 → 3,108 | 7,667 → 7,611 | 310 → 272 | 515,796 → 514,166 |
| Second hit during the steal fades | 3,275 → 3,230 | 8,256 → 8,150 | 515 → 459 | 585,611 → 584,117 |
| Replacement seven samples into the callback | 3,192 → 3,147 | 7,786 → 7,664 | 431 → 421 | 542,721 → 541,153 |

A second guest stack layout reproduced the reductions in all three cache measures. Mean and peak guest
instructions fell in all 17 fixtures. Repeated-parameter peaks fell by 0.23–0.44% across the six event
spacings. The five-chord callback still touched 3,108 distinct lines in the first layout. A 32 KiB cache
holds 1,024 such lines, leaving a minimum of 2,084 fills for that callback even with ideal preloading.

A separate 5.1-second run replaced five chords every 1,103 samples, adding a second strike 12 samples
later on every third replacement. All 3,467 measured callbacks used fewer guest instructions. Among the
204 callbacks that contained a hit, the 99th percentile fell from 652,795 to 651,686 and the maximum
fell from 658,810 to 657,092. The two renders had identical audio hashes.

All 79 SP-16 reference audio fingerprints matched. The reverb also matched the previous build across
four sample rates and eight ARM floating-point modes with resets, changing pre-delay, shimmer, bypass and
split calls. Add `make test-sp16-reverb` to the commands below to check the first reflections and the
tail across diffuser wraps and resets. The static panels, 480 animated panel frames and their dirty
rectangles matched. Physical-unit callback time and crackles remain unmeasured.

### Chord-hit oscillator and delay costs

Each SP-16 oscillator stores its wavetable address and phase shift in one 32-bit word. The bank's existing
32-byte alignment leaves five bits available for the shift. The paired mixer advances two Air envelopes together
and adds them to the noise gain in the original voice order. The compiled live voice occupies 432 bytes, down
from 440. Its steal-fade render state occupies 256 bytes, down from 264. Each long-span oscillator kernel keeps one copy of the loop that renders four samples
per iteration. After a reset, the ping-pong delay can write just
the mono input until its first repeat is due. A time glide or a change to an incompatible floating-point mode
takes the ordinary feedback path.

The baseline is the preceding diffuser test build, SHA-256 `d528f6024d107ffd51f14b822ccb92c61cca83bcb5ee3c004220eb402bcf8c4f`.
The new plug-in has SHA-256 `4068b9d76cd6b95dce8fd3c974831d9d8b313ae9e24057dc8f00043ae83c561e`. Both ran from the same guest path at 44.1 kHz with
64-frame callbacks. Block 128 contains the chord hit. The model uses separate 32 KiB, four-way L1 caches
with 32-byte lines and counts both lines when a Thumb-2 instruction straddles a boundary.

| Chord hit | Distinct data lines | L1 data misses | L1 instruction misses | Peak guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous chord replacements | 3,109 → 3,071 | 7,613 → 7,469 | 272 → 255 | 514,166 → 505,319 |
| Second strike during the steal fades | 3,230 → 3,193 | 8,150 → 8,062 | 459 → 437 | 584,117 → 571,345 |
| Replacement seven samples into the callback | 3,147 → 3,109 | 7,664 → 7,526 | 424 → 402 | 541,153 → 531,020 |

Both guest stack layouts showed fewer distinct data lines and fewer misses in both L1 caches
on all three hits. Mean callback instructions fell in 17 of 17 fixtures and peaks fell in 17 of 17.
With the same parameter value delivered every 1, 2, 3, 4, 7 or 15 samples, peak instructions fell by
0.16–2.52% relative to the diffuser build. The five-chord fixture still touches 3,071 distinct lines in one callback.

Across 192 successive chord replacements, the 99th percentile among the 204 hit callbacks went from
651,686 to 644,339 guest instructions. The maximum across all 3,467 measured callbacks went from 657,092 to 649,734.
The stereo render matched the baseline. All 79 SP-16 audio fingerprints, 200 floating-point stress renders,
10 static panels and 480 animated panel frames and their redraw rectangles also matched. A direct delay
comparison covered fractional taps, bypass, dirty resets, split calls and changes of rounding mode at
8, 44.1 and 96 kHz. The ARM regression test now checks the first fractional echo at four event splits after a
reset. The hdslaveOS-SP16 plug-in probe matched the baseline. The unit SDK reported 42 passes and its existing
advisory about free-running modulation phase after sleep. Physical playback and hardware cache counters remain unmeasured.

### Second strike during voice stealing

The dense fixture plays five replacement chords, then strikes five more 12 samples later while the old voices
are fading. On the SP-16, voices with the same stereo placement now share a fixed row of pan gains.
A stolen voice passes its reference to the fade, so a width or unison change on the incoming chord can use
a different row immediately. The ARM live voice shrank from 432 to 376 bytes and its fade state from
256 to 200 bytes. Including the shared rows, the engine itself shrank from 26,560 to 26,128 bytes.

For oscillators at four-way unison, one NEON lane advances each stream at its original phase and morph position.
The mixer adds the four streams in their original order. Four-sample spans during steals can use the paired
stereo filter. With a settled master volume, groups of four samples below the limiter knee use the same gain
and peak calculation in parallel. Volume ramps, overlapping channels and samples reaching the limiter still
follow the existing sample-by-sample calculation.

The baseline is the preceding chord-hit build, SHA-256 `4068b9d76cd6b95dce8fd3c974831d9d8b313ae9e24057dc8f00043ae83c561e`.
The candidate is `21cd7e8310685aa3ac3b5ea366e0d03d69cbffad6fa4abb31eb9cfe538b2f3f2`. Both ran at 44.1 kHz with 64-frame callbacks. Each binary was loaded from the
same guest path before measuring block 128. The model used separate 32 KiB, four-way L1 caches with
32-byte lines. The table shows the first of two guest stack layouts.

| Chord hit | Distinct data lines | L1 data misses | L1 instruction misses | Peak guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous chord replacements | 3,067 → 3,018 | 7,448 → 7,420 | 255 → 356 | 505,319 → 443,198 |
| Second strike 12 samples later | 3,191 → 3,139 | 8,070 → 7,717 | 437 → 422 | 571,345 → 492,324 |
| Replacement seven samples into the callback | 3,106 → 3,053 | 7,579 → 7,369 | 402 → 411 | 531,020 → 449,006 |

The second strike improved on all four measures in both layouts. The simultaneous replacement and the
seven-sample-offset replacement also touched fewer data lines, but instruction misses on those two hits
rose by 101 and 9 respectively in the first layout. With only 1,024
data lines resident at once, the 3,139-line second strike needs at least 2,115 fills even with an optimally prewarmed L1.
Mean callback instructions fell in 17 of 17 fixtures and peaks fell in 17 of 17. Repeating an unchanged
parameter every 1, 2, 3, 4, 7 or 15 samples reduced peaks by 4.70–23.11% compared with the preceding build.

A separate passage played 192 chord replacements, with a follow-up strike on every third one. Across the 64
callbacks containing follow-up strikes, the 95th percentile went from 642,503 to 527,882 guest instructions.
The worst follow-up fell from 649,734 to 529,617, also the maximum across all 3,467 callbacks. The stereo render
matched bit for bit. All 80 audio references, including a width and unison change across steals, and 200
floating-point stress renders matched. Another 18 renders varied the block size and floating-point mode during
width and unison changes. A direct ARM comparison matched all 91,200 limiter outputs, gain ramps and peak readings
across the limiter knee, subnormals, nonfinite inputs and overlapping stereo buffers. The panel comparisons matched 10 static screens, 480 animated frames
and their redraw rectangles. The hdslaveOS-SP16 CLAP probe returned the same metadata. These counts come from
Cortex-A9 emulation. Physical callback time, hardware cache counters and audible crackles remain unmeasured.

### Cache and voice-steal review

Compared with the preceding second-strike build (`21cd7e8310685aa3ac3b5ea366e0d03d69cbffad6fa4abb31eb9cfe538b2f3f2`), the ARM voice now occupies 360 bytes
(previously 376), and a steal fade occupies 184 bytes (previously 200). Four bytes ahead of the stereo
filter hold the filter mode, floating-point mode and short-span pan metadata. Four-way oscillators can multiply
and interleave their left and right pan gains in registers. Other rounding modes use the original scalar products.
Short event spans use their previously prepared stereo gains directly.
Voices that share a Motion point also share the unison gain and filter damping calculations. The engine checks
for latched notes at the original tick boundary after a latched strike. The paired mixer overwrites both output
channels in full, so it can skip clearing those buffers first. The scalar limiter and volume ramp share a
separate loop, leaving less code in the common output path.

The candidate is `323d6d9dd488ab15400a80ec44957e38ec3fc3d98d59b93c7710779e0f109ae6`. Both builds ran on the same Cortex-A9 QEMU fixture at 44.1 kHz with 64-frame
callbacks. The tracked cache benchmark starts with empty 32 KiB, four-way L1 caches, warms them on callbacks
48–127 and measures callback 128. The table uses its short stack layout. Both layouts showed fewer distinct
data lines, fewer misses in each cache and fewer guest instructions on all three hits.

| Chord hit | Distinct data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 3,021 → 2,990 | 7,476 → 7,183 | 356 → 299 | 443,198 → 435,883 |
| Second strike 12 samples later | 3,141 → 3,110 | 7,792 → 7,534 | 422 → 364 | 492,324 → 484,833 |
| Replacement seven samples into the callback | 3,056 → 3,026 | 7,410 → 7,139 | 411 → 389 | 449,006 → 441,437 |

The second strike touched 3,110 distinct lines. A 32 KiB L1 data cache holds 1,024 lines, so at least
2,086 data fills are unavoidable for this access pattern, even if the cache starts with the best possible contents.

Mean callback instructions fell in 17 of 17 fixtures and peaks fell in 17 of 17. With an unchanged
parameter every 1, 2, 3, 4, 7 or 15 samples, peak instructions fell a further 1.60–3.62%.
Across 64 follow-up strikes in the longer 192-chord passage, the worst callback went from 529,617 to 521,024
guest instructions. All 3,467 measured callbacks used fewer instructions, and the full stereo render matched the baseline.

The 81 reference audio fingerprints include a latch-off/on within one control tick, a stronger same-sample
retrigger, chord glide and steals during a strum. The released SP-16 binary and preceding test build gave
the same reference for that fixture. All 200 floating-point stress renders, 144 additional ARM comparisons,
10 static panels and 480 animated panel frames matched. Three additional 48 kHz patches spent over 11,500
frames each above the limiter knee. All three matched the previous stereo hashes and used fewer mean and
peak callback instructions. The hdslaveOS-SP16 host probe returned the same metadata. Playback on a physical
SP-16 is still needed to measure callback time, hardware cache misses and audible crackles.

### Second-strike pan gains and wavetable reads

On a four-sample steal fragment, both four-stream oscillators can keep their scaled stereo gains in
registers. A voice records the rounding mode used for those gains. If a later fragment needs the stored
row, it recreates the same products even if the host has changed rounding mode. Already prepared rows stay
with the voice through a steal. The four unison streams calculate their wavetable addresses together and
transfer them to ARM address registers in pairs. Interpolation, stream addition order and fade timing are preserved.

The LFO fade and the sounding voice share one tick count. A strummed voice resets that count when its
wait ends. The ARM live voice shrank from 360 to 344 bytes. Across 24 voices this saves 384 bytes per
instance. The steal fade still occupies 184 bytes.

The comparison uses the preceding reviewed build (`323d6d9dd488ab15400a80ec44957e38ec3fc3d98d59b93c7710779e0f109ae6`) and the candidate
(`1930db890bff5b7b74805812dfec42d6e5cda6689dc41fe0ad0c061c94833c37`). Both ran at 44.1 kHz in 64-frame callbacks on the Cortex-A9 QEMU fixture.
The short-stack results below cover callback 128. Both guest stack layouts showed decreases on all four
measures for each chord timing.

| Chord hit | Distinct data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 2,990 → 2,978 | 7,183 → 7,115 | 299 → 293 | 435,883 → 417,391 |
| Second strike 12 samples later | 3,110 → 3,020 | 7,534 → 7,336 | 364 → 338 | 484,833 → 467,046 |
| Replacement seven samples into the callback | 3,026 → 3,015 | 7,139 → 7,099 | 389 → 360 | 441,437 → 424,747 |

The second strike touched 90 fewer 32-byte lines. Mean and peak callback instructions fell
in all 17 workloads. Repeating an unchanged parameter every 1, 2, 3, 4, 7 or 15 samples lowered peaks
by 1.14–3.34%. Across 64 follow-up strikes in the 192-chord passage, the 95th percentile went
from 519,947 to 503,079 instructions and the maximum from 521,024 to 504,789. All 3,467 measured
callbacks used fewer instructions and the complete stereo render matched bit for bit.

The ARM contract test now checks a four-frame steal followed by a change in host rounding mode while the
same voices are still fading. Its stereo hash comes from the preceding build. All 81 reference audio
fingerprints, the 200 floating-point stress renders, and 10 static screens and 480 animated panel frames
matched. The hdslaveOS-SP16 plug-in probe also matched. Hardware callback time and audible gaps still
require playback on a physical SP-16.

### Compact filter state during a second strike

The SP-16 now uses eight fewer bytes for each live voice (344 → 336 bytes) and each steal fade
(184 → 176 bytes), saving 384 bytes per instance. LP24 stores two Butterworth coefficients and
reconstructs the third with the original scalar multiply. If the host changes rounding modes during
a fade, the renderer recalculates all three from the saved cutoff coefficient. Band-pass and high-pass
filters use the same storage for damping.

The four unison streams load their wavetable points directly into the lanes used for interpolation.
The Air mixer filters the left and right noise samples together when the output buffers are disjoint
and scalar and NEON rounding agree. It consumes the same noise draw per stereo sample.

Both builds used the 44.1 kHz, 64-frame Cortex-A9 QEMU fixture. The preceding test build was
`1930db890bff5b7b74805812dfec42d6e5cda6689dc41fe0ad0c061c94833c37` and the candidate was `efa29625342559fce8cd81c4e768d8eb1dc0514e8b497b7865becd6b02ea7593`. In callback 128 the second strike
arrives 12 samples after the first while stolen voices are fading. Both guest stack layouts showed
reductions on all four measures in all three chord scenes. These are the short-stack results.

| Chord hit | Distinct 32-byte data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 2,978 → 2,971 | 7,115 → 7,070 | 293 → 290 | 417,391 → 398,582 |
| Second strike 12 samples later | 3,020 → 3,011 | 7,336 → 7,184 | 338 → 316 | 467,046 → 448,392 |
| Replacement seven samples into the callback | 3,015 → 3,007 | 7,099 → 7,091 | 360 → 350 | 424,747 → 407,705 |

For the second strike the working set fell by 288 bytes. All 17 workloads had lower mean and peak
callback instructions. Repeating an unchanged parameter every 1, 2, 3, 4, 7 or 15 samples reduced the
peaks a further 1.76–4.72%. Across 64 follow-up strikes in the 192-chord passage,
the 95th percentile fell from 503,079 to 484,651 guest instructions and the maximum from 504,789 to
488,025. All 3,467 measured callbacks used fewer instructions. The complete stereo renders matched bit for bit.

The ARM contract fixture now changes the filter type during repeated steals while varying rounding and
callback length. The preceding binary supplied the stereo reference. Disabling the coefficient rebuild in
a test copy changed this fixture’s audio hash. A separate direct engine comparison exercised all 64 pairs
of incoming and rendering rounding/flush modes at 8, 44.1 and 192 kHz, with matching audio at each rate.
All 81 reference audio fingerprints
(including the 25 factory presets), 200 floating-point stress renders, 10 static panel images and 480
animated panel frames matched. The hdslaveOS-SP16 host probe matched as well. Physical SP-16 cache
counters, callback times and audible crackles remain unmeasured.

### Voice selection and wavetable lookup during a second strike

On ARMv7 the voice allocator scans a chord’s release candidates by level or its held candidates by age.
It carries the best level or age through the scan and preserves the original slot order for ties.
Paired voices share a contiguous stereo scratch buffer and clear only the samples they render before the
next event. Cached pan gains bypass the code that constructs a new row.

The oscillator uses the last active unison stream to select its wavetable band. Its detune position
remains outermost even at maximum wobble. The nine transition frequencies are powers of two apart,
so the lookup compares float bits and accounts for the host rounding mode. All nine boundaries and
the four adjacent floats on either side matched the reference divide in each of the eight ARM rounding
and flush modes. Run `make test-sp16-wave-level` in the unit toolchain to repeat the comparison.

The shared wavetable bank allows exactly the padding needed for 32-byte segment alignment and
leaves four cache lines between pitch bands to reduce conflicts. Its sample buffer requests 1,756
fewer bytes. Each instance requests an extra 32 bytes for each of its eight feedback delay buffers,
also to reduce conflicts. Together those changes request 1,500 fewer bytes for a single instance.
The delay taps, ring masks and tail-reset behavior use the original ring sizes. All 599,760
wavetable sample and interpolation words, including the wrap points, matched before and after packing.

The following short-stack results compare the preceding local build
`efa29625342559fce8cd81c4e768d8eb1dc0514e8b497b7865becd6b02ea7593` with `c56b03f8ccfdba530668c990f4407032f66f1130428793d0c04cb6308df6d0d1` in 64-frame callbacks at 44.1 kHz. Both guest stack
layouts had fewer modeled L1 data misses, instruction misses and guest instructions on all three hits.

| Chord hit | Distinct 32-byte data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 2,971 → 2,970 | 7,070 → 7,036 | 290 → 255 | 398,582 → 391,681 |
| Second strike 12 samples later | 3,011 → 3,009 | 7,184 → 7,088 | 316 → 296 | 448,392 → 436,578 |
| Replacement seven samples into the callback | 3,007 → 3,007 | 7,091 → 6,904 | 350 → 316 | 407,705 → 399,617 |

The second strike arrives 12 samples after the first while stolen voices are fading. It touched
64 fewer bytes of distinct data in each layout. All 17 benchmark scenes used fewer instructions on
average and at their peak. Sending an unchanged parameter every 1, 2, 3, 4, 7 or 15 samples lowered
peak instructions a further 0.54–2.38%. In the 192-chord passage the 64 measured follow-up hits
fell from 484,651 to 473,618 instructions at the 95th percentile and from 488,025 to
477,319 at the maximum. All 3,467 callbacks used fewer instructions and the full stereo render matched.

All 81 reference audio fingerprints, including the 25 factory sounds, and 200 additional floating-point
stress renders matched bit for bit. Ten static panel images, 480 animated panel frames and their repaint
regions matched. The hdslaveOS-SP16 plug-in probe passed. These are Cortex-A9 QEMU instruction counts
and cache simulations. Physical SP-16 callback times, cache counters and audible crackling remain unverified.

### Wavetable reads and voice state during a second strike

On ARMv7 the four-stream oscillator keeps its eight stereo gains in two NEON registers and reads
the morph value directly from its scalar register. The oscillator still interpolates the same
wavetable samples and adds the four streams in the same order. The note-on handler places the
less common stronger same-sample retrigger in a separate function.

Live voices reuse the width from their immutable pan-gain row. Strum waits and pending releases fit
in 16 bits even at 192 kHz with maximum strum and humanization. Together these changes reduce each
live voice from 336 to 328 bytes, saving 192 bytes per 24-voice instance. A stolen voice keeps its
original stereo gains for the rest of its fade.

The comparison uses 64-frame callbacks at 44.1 kHz. The preceding local build has SHA-256
`c56b03f8ccfdba530668c990f4407032f66f1130428793d0c04cb6308df6d0d1` and the new build has `77a7f3daf39f2333c8195488a614f5b57777be18954daa3fbe4ef66b291899b2`. The table shows the short guest stack layout.

| Chord hit | Distinct 32-byte data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 2,970 → 2,958 | 7,036 → 7,013 | 255 → 241 | 391,681 → 377,674 |
| Second strike 12 samples later | 3,009 → 2,999 | 7,088 → 6,985 | 296 → 292 | 436,578 → 422,559 |
| Replacement seven samples into the callback | 3,007 → 2,997 | 6,904 → 6,876 | 316 → 293 | 399,617 → 386,640 |

When the second chord struck 12 samples after the first, the callback touched 320 fewer bytes of
distinct data in both guest stack layouts. With the longer stack, L1 data misses fell from 7,091 to
6,978. Both layouts improved on all four measures for each of the three chord hits.

In the 192-chord passage, the 64 follow-up callbacks fell from 473,618 to 459,703 instructions
at the 95th percentile and from 477,319 to 463,830 at the maximum. Each of the 3,467 callbacks used
fewer instructions and the stereo output matched. Sending an unchanged parameter every 1, 2, 3, 4, 7
or 15 samples reduced peak instructions a further 3.04–4.45%. All 17 benchmark scenes used fewer
instructions on average and at their peak.

All 81 reference audio fingerprints, including the 25 factory sounds, and 200 floating-point stress
renders matched bit for bit. Ten static panel images, 480 animated frames and their repaint regions
matched. The hdslaveOS-SP16 host probe passed. These measurements use Cortex-A9 QEMU and a cache
model. Physical callback times, L1 counters and audible crackling on the instrument remain unverified.

### Motion storage and the first filter stage during voice stealing

The ARMv7 engine now stores the raw X/Y coordinates only for the Motion point drawn on the panel.
Voices still share the four routed values at each chord position. An LP24 voice keeps the first
stage's normalization and cutoff. When two voices render together under nearest rounding with
flush-to-zero, they form the two remaining coefficients with the same two multiplies in parallel.
A change in the host's floating-point mode still triggers a scalar rebuild. The note-on handler
stores its eight octave-folded pitches in eight bytes. The ARMv7 engine object shrank from
24,400 to 24,112 bytes per instance.

These measurements compare local build `77a7f3daf39f2333c8195488a614f5b57777be18954daa3fbe4ef66b291899b2`
with `c3a9c521639bfd34f41688ede7b811c63306687117bf0ba3fc2a5a0403462341` at 44.1 kHz with
64-frame callbacks. The table shows the short guest stack layout.

| Chord hit | Distinct 32-byte data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 2,958 → 2,955 | 7,013 → 7,053 | 241 → 241 | 377,674 → 376,673 |
| Second strike 12 samples later | 2,999 → 2,995 | 6,985 → 6,969 | 292 → 272 | 422,559 → 421,572 |
| Replacement seven samples into the callback | 2,997 → 2,994 | 6,876 → 6,921 | 293 → 311 | 386,640 → 385,642 |

The second strike touched four fewer data lines (128 bytes) in both stack layouts. With the longer
stack, it recorded 6,978 L1 data misses in both builds and 20 fewer instruction misses in the new
build. The simultaneous and seven-sample hits used fewer instructions in both layouts, although
their L1 data misses rose. In the longer layout the increases were 52 and 23 misses respectively.

In the 192-chord passage all 3,467 callbacks used fewer guest instructions, and the stereo audio
matched bit for bit. Across the 64 follow-up strikes, the 95th percentile fell from 459,703 to
458,930 instructions and the maximum fell from 463,830 to 462,992. Sending an unchanged parameter
every 1, 2, 3, 4, 7 or 15 samples reduced the respective peaks by 325, 1,093, 359, 325, 128 and
673 instructions. All 17 benchmark scenes also used fewer instructions on average and at their peak.

A separate baseline comparison covered all nine Motion shapes across 864 Perform-page frames.
The stereo output and every pixel matched. Across 4,500 renders with uneven block lengths, the
Motion coordinates, sounding pitches, strike and release state also matched. The fixture measures
emulated instructions and models cache traffic. Callback time, cache counters and audible crackling
on a physical SP-16 still need measurement.

### Rendering paired voices by oscillator

The ARMv7 NEON mixer now renders oscillator 1 for both voices in a pair before moving to oscillator 2
when both oscillators are audible and use four unison streams. Each voice still accumulates its streams in
the original order, and its filter and stereo mix run in the original voice order. The engine stores the
full voicing snapshot requested by the host tests after the live mixer data.

The table compares local builds `c3a9c521639bfd34f41688ede7b811c63306687117bf0ba3fc2a5a0403462341`
and `30e0c5fa0a4114993a8dbc1715f45037ac0576d277bfa71a6d2502245ddb6909` under Cortex-A9 QEMU
at 44.1 kHz with 64-frame callbacks and the short guest stack.

| Chord hit | Distinct 32-byte data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 2,955 → 2,954 | 7,053 → 7,052 | 241 → 239 | 376,673 → 375,616 |
| Second strike 12 samples later | 2,995 → 2,994 | 6,969 → 6,967 | 272 → 273 | 421,572 → 420,047 |
| Replacement seven samples into the callback | 2,994 → 2,993 | 6,921 → 6,910 | 311 → 313 | 385,642 → 384,629 |

All three hits touched one fewer data line in both guest stack layouts. On the longer stack, the
second strike's L1 data misses fell from 6,978 to 6,977 and its instruction misses rose from 272 to
273. The simultaneous replacement had 25 fewer data misses and two fewer instruction misses.
The offset replacement had six more data misses and two more instruction misses.

All 3,467 measured callbacks in the 192-chord passage used fewer guest instructions and the complete
stereo render matched bit for bit. Across its 64 follow-up strikes, the 95th percentile fell from
458,930 to 457,946 instructions and the maximum fell from 462,992 to 462,051. With unchanged parameter
events every 1, 2, 3, 4, 7 or 15 samples, peak costs fell by 21, 21, 19, 21, 12 and 921 instructions
respectively. The mean for the 1-, 2-, 3- and 7-sample spacings rose by 0.1 guest instruction
at the fixture’s reporting precision. The pad, layered and default-chord peak costs rose by 16, 20
and 52 instructions respectively. Physical SP-16 callback timing and audible crackling remain
unmeasured.

### Effect control, vector comparisons and code placement

This pass changes no sound. Each vector path keeps the scalar code's operations in their order and runs only
where the scalar unit rounds to nearest and flushes subnormals, as NEON does. Elsewhere the scalar loops remain.

- **Voice steals.** A search for the quietest releasing voice, or the oldest held one, also returns the voices
  tied with its choice. The chord's next steals take those in slot order without searching again.
- **Scratch buffers.** The voice mixers zero their short stereo scratch with NEON stores in line. Each used a
  libc call, about 100 calls in a dense callback.
- **Ensemble.** The wet loop handles one channel a lane and loads each tap's two neighbouring samples at once. One
  slot past each ring mirrors the ring's first sample for the pair across the wrap. The control tick forms the
  six taps' twelve LFO sines in three vectors.
- **Reverb.** With Size at rest the eight lines' modulation runs four lanes at a time. The lines' length and gain
  updates, which run only while Size or Decay moves, are separate functions.
- **Comparisons.** The unit toolchain's `arm_neon.h` writes float comparisons and negation with C operators,
  and the compiler turned each into a scalar operation a lane. The pitch exponent, the pan gains and the new
  sines now use the single NEON instructions.
- **Lookups.** The Motion clock's floor no longer calls libm for a positive phase. The delay reads its beat
  division from its table when the choice moves. The reverb's line tables moved to namespace scope: as class
  members they were reached through the clap's offset table, one more cache line a tick.
- **Code placement.** The functions the audio thread runs carry `REVERIE_AUDIO_CODE` and sit together in the
  clap, in the order of the `REVERIE_PLACE_*` numbers in [fx.h](../src/fx.h): the link sorts their sections by
  name. A callback with a chord strike runs 730 to 800 of the instruction cache's 1,024 lines, so a set that
  receives more than its four lines reloads them every span. [tools/sp16-code-order.sh](../tools/sp16-code-order.sh) lists the code
  that callback 128 of ten benchmark scenes runs and searches for the order with the fewest lines past four a
  set. A marker function closes the group on a 64-byte boundary, so the code after it stays in place whatever
  the order. Functions made from templates cannot be placed and follow the group.

The table compares the .27 build, SHA-256
`66519b3109ec39bfbd8f2e16adf0485559539128e9abbe788e5fde75c3718892`, with
`b7a32d49bc546aedcb63348e2e61e0203ece86b8a911a78886c4292d39305e87` under Cortex-A9 QEMU at 44.1 kHz with
64-frame callbacks and the short guest stack.

| Chord hit | Distinct 32-byte data lines | L1 data misses | L1 instruction misses | Guest instructions |
|---|---:|---:|---:|---:|
| Five simultaneous replacements | 2,947 → 2,945 | 7,006 → 6,901 | 213 → 198 | 369,238 → 349,815 |
| Second strike 12 samples later | 2,989 → 2,984 | 6,915 → 6,877 | 238 → 219 | 413,251 → 384,820 |
| Replacement seven samples into the callback | 2,987 → 2,983 | 6,897 → 6,744 | 288 → 274 | 377,719 → 357,080 |

With the longer stack the three hits recorded 6,893, 6,883 and 6,747 L1 data misses, down from 7,011, 6,919
and 6,880, with the same instruction misses as above. All four measures fell for each hit in both layouts.

All 17 benchmark scenes used fewer guest instructions on average and at their peak. A held default pad fell
from 93,242 to 84,370 on average (9.5%), five layered pads from 270,962 to 258,514, and the sustained 4+4
unison patch from 264,302 to 251,406. With an unchanged parameter every 1, 2, 3, 4, 7 or 15 samples the peaks
fell by 2.1%, 3.2%, 2.9%, 7.5%, 5.9% and 5.7%. In the 192-chord passage all 3,467 callbacks used fewer
instructions and the stereo render matched bit for bit. Its 64 follow-up strikes fell from 450,391 to 421,050
instructions at the 95th percentile and from 454,626 to 423,533 at the maximum.

All 81 reference audio fingerprints, including the 25 factory sounds, matched bit for bit, and the SP-16
contract test and the glibc 2.13 check passed. `make test-sp16-reverb` now also renders the ensemble with and
without flush-to-zero, which selects its vector or scalar paths, and requires identical output. Five
deliberately broken copies of the vector code each failed that check. The reverb's reference hashes for both
modes are unchanged. A DriftOS host comparison of the two builds matched the stereo audio, all 25 factory
preset renders, 14 panel draws and the plug-in probe apart from the version. The AArch64 host suite and its
reference hashes passed with the shared sources. These are Cortex-A9 QEMU instruction counts and a cache
model. Physical SP-16 callback times, cache counters and audible crackling remain unverified.

### Unison streams in registers and paired filters

This pass changes no sound. It covers the sounds that use fewer than four unison streams or the band-pass and high-pass filters.

- **One to three streams.** `renderStreams` renders one oscillator for a voice pair, four samples at a time. The stereo
  mix, the wave morph and each stream's four phases stay in NEON registers while the streams add to the mix in their
  order. The kernel is assembly with fixed registers, because three streams take all sixteen and the compiler spilled
  them. The gains and the morph stay scalar products and ordered scalar sums, as in the code they replace. A span's
  last one to three samples go through the short-span kernels.
- **Filters.** `renderPairIntoMix` now takes voice pairs with any filter. Band-pass and high-pass pairs run in
  `filterOtherPair`, outside the placed group. The LP24 pair runs both stages in one assembly block without spills.
- **Code order.** The [fx.h](../src/fx.h) table comes from a search over the ten scenes' instruction traces and
  thirteen data traces: a function's literal pool moves with its code and competes with the audio data for cache
  sets. The search kept an order whose predicted data misses did not rise, and the rebuilt clap matched the
  prediction in the `--cache` comparison.

The `unit-streams` fingerprint plays all 16 pairs of stream counts at full polyphony, each with one of the four filters,
while Motion silences one oscillator or the other and events split the control ticks. Its hash comes from the build before this
pass. The [README](../README.md#callback-performance-in-044-sp1631) has the counts for all 25 factory sounds.

### Strikes between control ticks and the paired low-pass

This pass changes no sound. A strike between two control ticks splits a tick into short spans for every voice, on top of the
stolen voices' fades, so it sets the peak of the heaviest sounds.

- **Groups of four for every span from four samples.** `renderStreams` rounds a span up to whole groups. It renders
  the samples left over with one more group whose last samples nothing reads, and takes the ramp and the phases from
  before it. Only spans of one to three samples use the short-span kernels. The first oscillator of a pair writes a fresh
  buffer when both voices sound, so the buffer needs no clearing.
- **Low-pass pairs.** `lowPassPairIntoMix` renders two samples a turn for LP12 and LP24. It works out a next state as
  `s1 - 2 * v1`, one instruction, in place of `2 * v1 - s1`. The state comes out negated, and the second sample of the turn
  takes it that way and turns it back. Only the sign of a zero can differ, and the mix drops it.
- **Parameter events.** With one path for all spans from four samples, `pluginProcess` can hold every parameter event
  inside a tick until the next note or tick. The gains keep the rounding mode of the tick's first span.

Peak guest instructions in a 64-frame callback at 44.1 kHz, both builds from Ubuntu's GCC 13 and not the unit toolchain:

| Scene | sp16.31 | This pass | Change |
|---|---:|---:|---:|
| Velvet Nebula | 353,233 | 307,499 | -12.9% |
| Cloud Loom | 304,857 | 285,477 | -6.4% |
| Cinder Cello | 277,670 | 261,178 | -5.9% |
| Five chords replaced on one sample | 322,257 | 315,074 | -2.2% |
| Second hit during the steal fades | 355,841 | 347,608 | -2.3% |
| An event every 7 samples | 288,418 | 276,446 | -4.2% |

The code order in fx.h was not searched again after `renderPairIntoMix` changed size. Cache misses and unit timing are
unmeasured.

### Sixteen voices

This pass changes the sound where more than 16 voices would ring. Every voice costs the same, heard or not, and the long
releases kept all 24 busy during ordinary playing. `maxVoices` is 16 in this build and stays 24 in the MPC edition. The order in
which notes are taken is the same: free slots, the quietest releasing voice, then the oldest held one.

- **Steal fades.** With fewer voices a tail is taken while it is louder. `fadeTicksLeft` counts each fade slot's control
  ticks, more than the two before, so the tail leaves without a click.
  [How a voice is taken over](#how-a-voice-is-taken-over) has the rules.
- **Reverb Size.** A line's length glided towards its target until the step was smaller than half of the float's last
  place, up to 0.08 samples short. It never settled, and every control tick recomputed the eight feedback gains with `pow`. A
  step that no longer moves the length now ends the glide. All fingerprints kept their hashes with this change alone. After
  a move of Rev Size it does change samples, so the MPC edition does not have it.

The renders of all scenes were compared with those of 24 voices sample by sample. None differs before the 24-voice
build starts a 17th voice. `make test-sp16-voices` checks the limit, which chord keeps sounding, the fades' smoothness and the
reverb's rest. It fails when the limit, the longer fade or the end of the glide is taken out.

### Notes and effects that end

Two rules in the SP-16 build stop work on sound that nobody can hear. The MPC edition has none of them and keeps its
samples.

- **`Voice::silent`.** At a Sustain of 0 the held envelope goes to exact zero below 3e-5. The voice keeps its slot, its pad
  light and its clocks, and `control` still runs. The mix leaves it out,
  and the effects sleep as if it were not there. `mayBeSilent` keeps the test out of the mixing loops while no such voice exists.
- **`tailEnded`.** Without a voice to hear, the effects sleep after 0.5 s under -96 dBFS, plus the delay time when Dly Mix is above
  0, and after a 64-tick fade. While Volume is under 0.1 the earlier rule holds: four seconds under -114 dBFS.
  `tailHidden` starts the count again when Volume crosses 0.1. Otherwise the silence of a turned-down Volume would count against
  a delay that is still between two echoes.

A third rule was tried and left out: a releasing voice 38 dB under the loudest one faded out within a tenth of a second. A
tail rings until it has faded by itself or a new note needs its voice.

**Fewer voices must cost less.** The paired mixer and `renderByVoice` used to run with 16 voices only. When the 16th voice
ended, the other 15 went back to the slower paths, and Satin Keys cost up to 6.6% more with fewer voices. `pairMinimum` is now 2 and
`byVoiceMinimum` 4. Neither changes a sample: the fingerprints stay as they are, and `checkTicksAhead` in `tests/sp16.cpp`
compares one, two and seven pads in blocks of 16, 32, 37, 48 and 64.

### How a voice is taken over

With all 16 voices in use, a new note takes the quietest releasing voice, then the oldest held one. The choice is the same as
before. `fadeOut` now decides how long the old sound stays, in control ticks of 0.36 ms:

- **By loudness.** `fadeTicks` gives 24 ticks (8.7 ms) to a note as loud as the loudest voice, two and a half fewer for each 6 dB
  below it, and at least 2. The loudest level is read once per strike. On ARMv7 the chord allocator collects it in the same pass as the slots.
- **By the strum.** Strum starts the notes of a chord one after another. A note that begins later than the fade would end leaves
  its voice's old sound up to 96 ticks (35 ms), until it begins. The two never sound together, so this adds no voice to a block.
  `strumFades` marks these fades.
- **At most eight long fades beside their new notes** (`longFades`). Further ones end within 2 ticks, as all fades did before
  0.4.4-sp16.32, so a very fast run of chords cannot pile them up.
- **No longer than the note itself** (`ownTicks`). A choked voice, one in a short release or a short pluck (Sustain at 0) fades over
  the ticks it would have sounded by itself. A choke of every note and All Sound Off cut the running fades of their channel to 2 ticks (`chokeFades`).
- **With its own Unison.** A fade renders the streams its voice had. When Unison moves while fades run, `keepFadeUnison` keeps the
  old counts for them in `fadeUnison`, and `mixOwnUnison` renders those fades last. No other tick pays for it.

There are 32 fade slots (`fadeSlots`). Pads struck a few milliseconds apart with a long strum use more than 16, and a voice that
found none was cut dead. From the 17th fade on, a voice that has barely begun (`barelyBegun`, 54 dB below full level) stops at once:
two strikes within a millisecond would otherwise render the first one's notes, unheard, in the most expensive block there is.

`make test-sp16-voices` checks the rules, the takeover, and equal samples in blocks of 1, 37, 64, 128 and 4096.

### What shipped in 0.4.4-sp16.36

The [release comparison](../README.md#cost) uses the versioned ARM binary and the published
0.4.4-sp16.35 plug-in. The following sections record intermediate builds and their individual
tradeoffs. The version string itself can change the placement of read-only data when the
linker merges identical string suffixes. The last development build and the final binary
had identical instruction counts in the standard probe, but a few cache counts moved by
one miss. Gains vary with placement. For example, Sunrise Bloom used fewer instructions
while incurring more modeled data misses across the placements tested.

### ARMv7 voice and reverb costs (first pass for 0.4.4-sp16.36)

Each voice needs two oscillator frequencies and a filter cutoff per tick. With round-to-nearest and
flush-to-zero enabled, `control` evaluates their powers of two together. Each lane uses the same
coefficients, polynomial order and exponent bits as the scalar calculation. The six coefficients and
two bounds fit in one 32-byte line. Other floating-point modes keep the scalar calculation.
`test-sp16-wave-level` compares the lanes to the scalar result around integer exponents and the clamp limits.

The paired mixer starts a fresh buffer only when oscillator zero has positive gain on both voices.
The one- to three-stream paths use that check directly. They scale the first two pan gains by the oscillator
level in parallel, and the two-stream loop transfers just the two strides it needs. At four streams,
`renderFourWide` transposes four frames of interpolated samples before adding the streams in order.
It finishes any remaining frames with the same phase and morph registers. Short single-voice spans
can still use prepared stereo gains. The two active rows of unison positions come from a constant
table so other host rounding modes preserve the exact inner positions. Each tick of the Motion cache
starts on a 32-byte boundary.

The vector reverb splits its work at the next diffuser or feedback wrap. The feedback rings have
power-of-two lengths, so every wrap coincides with a wrap of the shortest ring. Each span sets up
its write addresses once. The left and right sums use the same sequence of scalar additions and
subtractions. The shimmer heads read relative to the newest sample before advancing the write position.
The audio function order in `fx.h` was searched again and the rebuilt binary checked on both stack layouts.

On ARMv7 with round-to-nearest and flush-to-zero, `routeMotion` evaluates the four amounts together
when their destinations are distinct. Routes that share a destination still add to it one at a time
in slot order. In either case, `vectorModulation` selects the sums for the eight voice controls with
byte lookups. The tick keeps the sums so a change of rounding mode can rebuild the controls.
The Star path uses five strokes computed from the original polynomial. Each stroke retains its own
rounded start and displacement. `test-sp16-voices` compares 8,224 phases to the scalar path,
including either side of each corner. The filter cutoff stays in the vector register through both
limits, and the four-stream loop tests for a complete group while updating its frame count.

The four-stream loop keeps each interpolated frame in the register used by the transpose.
When both oscillators have four streams, the paired mixer can start directly in its one- to
three-frame tail. Other stream counts retain the short single-voice path. The voice test
compares both channels in 1-, 2-, 3- and 37-frame blocks with 64-frame blocks while unison
changes across repeated strikes.

The ARMv7 smoother tracks pending continuous controls in a bit set. A ramp that stops moving
outside the tolerance stays eligible on the next edit. The mask clears whenever all controls
snap to their targets. With retriggered Motion, voices at the same chord position may share
a point within the tick only when the phase bits and floating-point mode agree. The panel's
free-running origin has its own row.

Compared with 0.4.4-sp16.35, the factory preset stress test gave matching stereo sample hashes for all
25 sounds. At 44.1 kHz with 64-frame callbacks, mean guest instructions fell 4.92–12.98% per preset
and peaks fell 4.21–12.09%. The five highest mean counts in the release were also the five highest peaks.
Each test sets Strum to zero, starts five chords, then replaces them nine times, alternating between
the block boundary and seven samples into a block. Counts cover 642 callbacks after the first 48.

| Preset | Mean, release | Mean, new | Peak, release | Peak, new |
| --- | ---: | ---: | ---: | ---: |
| Velvet Nebula | 162,939 | 152,878 | 249,312 | 237,698 |
| Polar Lights | 161,566 | 148,265 | 244,146 | 229,879 |
| Silk Strings | 156,938 | 146,911 | 238,971 | 227,420 |
| Velour Swell | 156,905 | 146,878 | 238,950 | 227,399 |
| Sunrise Bloom | 155,041 | 140,457 | 243,424 | 218,973 |

The extended chord test's peak fell from 311,435 to 287,978. The most expensive eight consecutive
callbacks fell from 1,750,954 to 1,609,275 instructions. All 18 standard scenes, including parameter events
spaced 1, 2, 3, 4, 7 and 15 frames apart, had lower means and peaks. The additional double-strike
test with Motion X events every three samples reached 353,687 instructions at its peak, down from
384,662. These are Cortex-A9 QEMU instruction counts. In the cache model, the three standard
chord hits had fewer L1 data and instruction misses on both stack layouts than the release.
Sunrise Bloom's peak had 89–92 more data misses and 11 more instruction misses despite the lower
instruction count. Timing on a physical unit is unverified.

### ARMv7 filter state and cache layout (0.4.4-sp16.36)

The paired low-pass loads each voice's stereo state directly into one half of a NEON
register. The 12 dB filter skips the second stage's loads and sign correction on odd
spans. The 24 dB filter still carries both stages across callbacks.

The SP-16 wavetable bank uses the same 89 cache lines of padding in a different order.
The constructor distributes the ten bands and the gaps between wave pairs across
cache sets. The oscillator still indexes by wave, frame and pitch. All 360 segments
matched byte for byte, including their wrap samples. The linker also places the audio
functions in a new order. Neither layout requires extra work inside the sample loop.

The comparison below starts from the preceding development build
(`75433529c27584f3dc628e9b2d2f9cca14cac3a4eaba2c7de6ad42479887f514`).
Each pair gives the previous and current count for block 128. Both stack layouts
used the same CLAP load address. L1 counts use the four-way 32 KiB model for each cache.

| Scene | Guest instructions | L1 data misses, short | L1 data misses, long | L1 instruction misses, both |
| --- | ---: | ---: | ---: | ---: |
| Dense | 264,918 → 264,630 | 4,596 → 4,506 | 4,585 → 4,518 | 302 → 297 |
| Seven-sample offset | 243,259 → 243,007 | 4,419 → 4,205 | 4,406 → 4,226 | 337 → 333 |
| Burst | 232,987 → 232,763 | 3,950 → 3,867 | 4,013 → 3,896 | 253 → 271 |

The burst traded 18 extra instruction misses for 83–117 fewer data misses.
Across its 297 measured callbacks, average data misses rose by 0.63–0.69%.
At the peak of Sunrise Bloom, data misses fell from 2,919 to 2,809 on the short
stack and from 2,913 to 2,820 on the long stack. Instruction misses fell from
246 to 240. These QEMU comparisons do not establish the time saved on hardware.

### ARMv7 repeated strikes and Polar Lights (0.4.4-sp16.36)

Key-specific replacements and releases check the key before the active flag. When clearing
same-sample strikes on a release without a note ID, only a channel wildcard visits every channel.
On ARMv7 the compiler unrolls the voice scans in pairs and can specialize each oscillator
in the two-oscillator control loop. The SP-16 bank maps physical slots to the same logical
waves at initialization. Its 89 lines of padding and all 360 segments are unchanged in size.
The function order places the active paths across the instruction cache sets.

The comparison below starts at the preceding cache build (SHA-256 prefix `cd633843`). These development
`--pressure` runs included 310 full 64-frame callbacks and a final five-frame callback. Each column gives the largest total guest ARM
instruction count over the indicated number of consecutive calls. All stereo hashes matched.

| Scene | One | Two | Four | Eight |
| --- | ---: | ---: | ---: | ---: |
| Motion double strike | 353,009 → 350,963 | 557,338 → 555,170 | 936,150 → 933,726 | 1,627,448 → 1,624,512 |
| Motion retrigger | 302,430 → 300,420 | 501,874 → 499,736 | 908,671 → 906,281 | 1,645,309 → 1,642,407 |
| Rapid preset switch | 472,388 → 471,978 | 923,167 → 922,903 | 1,827,278 → 1,826,798 | 3,635,521 → 3,634,609 |
| Five-pad bursts | 264,980 → 263,890 | 470,669 → 469,451 | 912,580 → 910,142 | 1,745,468 → 1,740,594 |
| Polar Lights bursts | 250,374 → 249,284 | 437,428 → 436,210 | 850,830 → 848,392 | 1,629,747 → 1,624,873 |

At callback 128, `--cache` measured the following counts on two guest stacks. The new
binary loaded one page lower. Replaying both at the same alternate alignment increased
Burst data misses by 118–164. These QEMU counts depend on the build and memory layout.
They cannot predict the SP-16's elapsed time or guarantee a deadline.

| Scene | Guest instructions | Data misses, short | Data misses, long | Instruction misses |
| --- | ---: | ---: | ---: | ---: |
| Dense | 264,630 → 263,120 | 4,506 → 4,427 | 4,518 → 4,419 | 297 → 276 |
| Offset | 243,007 → 241,917 | 4,205 → 4,179 | 4,226 → 4,172 | 333 → 315 |
| Burst | 232,763 → 231,713 | 3,867 → 3,713 | 3,896 → 3,725 | 271 → 243 |

### ARMv7 Motion storage and wave placement (0.4.4-sp16.36)

The paired mixer uses eight-byte alignment for its stereo scratch. The engine owns the three
look-ahead Motion caches. Each tick invalidates its cache before the first lookup. With the
SP-16 toolchain, this adds 7,104 bytes per instance and reduces the static stack frame for
`renderByVoice` from 8,512 to 1,392 bytes. The compiler reports the size of this frame only.

On ARMv7 the wave bank places each pitch band's twelve waves in an independent order at
initialization. Playback still uses the same logical wave, frame and pitch indices. The 89
padding lines and the original sample pairs are retained. The function order also changed.

The table compares the preceding offline binary (`e28b6e9c`) to `497ecdda` with `--pressure`.
Each number is the largest sum of guest instructions over that many consecutive process
calls. The toolchain fixture ran at 44.1 kHz with 310 full 64-frame calls and a final five-frame call.
Both files gave the same stereo hashes.

| Scene | One | Two | Four | Eight |
| --- | ---: | ---: | ---: | ---: |
| Five-pad bursts | 263,890 → 263,693 | 469,451 → 469,075 | 910,142 → 909,404 | 1,740,594 → 1,739,145 |
| Polar Lights bursts | 249,284 → 249,099 | 436,210 → 435,834 | 848,392 → 847,671 | 1,624,873 → 1,623,436 |
| Motion double strike | 350,963 → 350,811 | 555,170 → 554,937 | 933,726 → 933,389 | 1,624,512 → 1,623,999 |
| Motion retrigger | 300,420 → 300,331 | 499,736 → 499,595 | 906,281 → 906,037 | 1,642,407 → 1,641,988 |
| Rapid preset switch | 471,978 → 471,980 | 922,903 → 922,853 | 1,826,798 → 1,826,708 | 3,634,609 → 3,634,439 |

The cache tradeoff varies with placement. In the ordinary `--cache` probe the original Burst
attack at block 128 used fewer instructions but had more data misses on both stacks.
On the short stack they rose from 3,713 to 3,830. Test the whole sequence and compare
several loads on the device before drawing timing conclusions.

### Reproduce the comparison

Run these commands inside the unit toolchain image after generating the artwork as described in the [build instructions](../README.md#build-and-check-the-sp-16-clap). `tests/fingerprint-sp16.txt` uses the original bundled binary with SHA-256 `18bf21a66f12e5f8d268a213ff180598735171fd0b467ec486bb4a2f41d40893` for its original 74 scenes, sp16.24 for the five added chord-hit scenes, and the preceding chord-hit build for the width/unison fade scene. The latch/steal scene was checked against the bundled sp16.24 binary, and the stream-count scene against the build at `88010e2`. The sp16.21 binary measured above has SHA-256 `94b90b2ee797bb89007ffa8755a27a87705ba7d69ff31a6f3a7b749bf0c76c8c`.

```sh
make sp16 build/sp16-test-arm build/sp16-fingerprint-arm
sp16-check-glibc build/Reverie-sp16.clap
qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot build/sp16-test-arm build/Reverie-sp16.clap
qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot build/sp16-fingerprint-arm \
    build/Reverie-sp16.clap tests/fingerprint-sp16.txt
```

For a quick polyphony-only audio check, prefix the last command with `FINGERPRINT_ONLY=unit-`. It covers the six original load scenes, chords over long tails in three block sizes, five chord-hit scenes, six event spacings and five block sizes for unison changes during voice stealing. It also plays every pair of unison stream counts, each with one of the four filters, and changes width and unison across two strikes 12 samples apart. The complete run prints 85 reference hashes, including all 25 factory sounds. It also checks block-size equivalence within the run. [Fixture source](../tests/fingerprint.cpp) · [ARM reference](../tests/fingerprint-sp16.txt)

To reproduce the cache table, use the same toolchain and QEMU 7.x header as the instruction benchmark.
The command checks each stereo hash and the measured callback count, and uses a fixed guest path for
both binaries. It prints two guest stack layouts. Host traffic and hardware prefetch are outside the model.
Use `--passage` with the same two files to reproduce the 192 replacements and the worst of the 64 follow-up callbacks.

```sh
QEMU_PLUGIN_INCLUDE=/path/to/qemu/include/qemu \
    tools/bench-sp16.sh --cache /path/to/prior/Reverie.clap build/Reverie-sp16.clap
```

`--presets` takes the same two files and measures every factory sound with all its voices sounding and nine more
five-chord strikes. It prints the mean and peak instructions of each sound, and fails when the audio of the two files
differs or a run is incomplete. `BENCH_JOBS` sets how many sounds run at once.

```sh
QEMU_PLUGIN_INCLUDE=/path/to/qemu/include/qemu \
    tools/bench-sp16.sh --presets /path/to/prior/Reverie.clap build/Reverie-sp16.clap
```

The release `--pressure` comparison counts 311 full 64-frame calls at 44.1 kHz. It reports the first callback, mean, peak
and largest sums of two, four and eight consecutive callbacks. Eight scenes strike twice 12 frames
apart at each offset in a 16-frame control tick. They vary attack, release, Motion, strum and preset.
The ninth switches through all factory sounds in a running instance. The two burst cases
alternate two five-pad chords four times in each of four clusters. They cover every control
offset on the heavy test patch and on Polar Lights with Strum at zero. The counter covers
only the process calls. The test rejects failed preset loads, processing errors, incomplete runs and mismatched stereo hashes.

```sh
QEMU_PLUGIN_INCLUDE=/path/to/qemu/include/qemu \
    tools/bench-sp16.sh --pressure /path/to/prior/Reverie.clap build/Reverie-sp16.clap
```

To reproduce the mean and maximum counts, supply a directory containing the matching QEMU 7.x `qemu-plugin.h` and the baseline CLAP as the first file (sp16.24, the chord-hit test build, or the cache-tuned test build). The script checks for 297 measured calls per original load scene, 145 per chord-hit scene and 56 per event-spacing scene. The counter runs on the build machine and brackets the guest callback. Audio hashing, event-list construction and painting are outside the counted region. [Benchmark driver](../tools/bench-sp16.sh) · [Instruction counter](../tools/qemu-callback-count.c)

```sh
QEMU_PLUGIN_INCLUDE=/path/to/qemu/include/qemu \
    tools/bench-sp16.sh /path/to/released/Reverie.clap build/Reverie-sp16.clap
```

After a change that grows or shrinks one of the placed functions, propose their order again and paste the
printed `REVERIE_PLACE_*` table into [fx.h](../src/fx.h). The script builds the clap, a copy with its symbol
table and the plug-in's object, runs ten scenes, and prints each scene's code lines past four a set as built
and as proposed. Rebuild and confirm with the `--cache` comparison above: the search only counts lines, and
orders with equal counts can differ by a few misses. [Search](../tools/sp16-code-order.py) ·
[Executed-code listing](../tools/qemu-callback-lines.c)

```sh
QEMU_PLUGIN_INCLUDE=/path/to/qemu/include/qemu tools/sp16-code-order.sh
```

For a unit comparison, replay the same project passage with the same host revision, track effects, voice settings, buffer geometry and open panel. Identify each plug-in file by digest. Count audible gaps and compare callback peaks and reported xruns where available. This separates the bench result for Reverie from the deadline of the full playback system.
