# Reverie controls on macOS & Windows

Play voiced chords on sixteen pads and use X/Y Motion to animate a two-oscillator wavetable patch.

These controls apply to **0.3.15**. The illustrations show 0.3.14. macOS and Windows share this panel in CLAP and VST3.

[![Reverie on macOS & Windows with labeled controls](overview.webp)](overview.webp)

<details>
<summary>Read the image labels as text</summary>

**Play and shape the chord patch**

| Control | What it does |
| --- | --- |
| Chord pads | Click and hold a numbered pad to play its chord. The keyboard shows the sounding notes. |
| Oscillators | Choose a wave and move its Position to morph its spectrum. Set each oscillator’s level separately. |
| Amplitude and LFO | Shape how the chord enters and fades. The LFO adds per-note movement. |
| Presets and MIDI Learn | Browse sounds in the top strip. Learn links a hardware CC to a panel parameter. |
| Motion | Drag the lens to move X and Y. The route amounts set which parameters respond. |
| Effects | Blend ensemble, delay, reverb and phaser into the final output. |

</details>

## Parameter sheets

[Chord pads through Motion](#controls-01) · [Oscillators through Filter and envelope](#controls-02) · [Amplitude and LFO through Effects and output](#controls-03)

<a id="controls-01"></a>

## Chord pads through Motion

[![Reverie control assignments for Chord pads, Motion](controls-01.webp)](controls-01.webp)

<details>
<summary>Read the image labels as text</summary>

**Chord pads**

| Control | What it does |
| --- | --- |
| On the desktop panel | Drag or scroll a value to change it. Shift-drag for fine changes. Click a choice to advance it and double-click a control to restore its default. |
| Progression | Choose the eight-chord progression assigned to the pads. |
| Voicing | Choose how chord tones are spread across registers. |
| Key | Transpose the progression to a new key. |
| Octave | Transpose by whole octaves. |
| Strum | Stagger the chord’s notes in time, starting with the bass. Let go early and the notes still waiting fade with the chord. |
| Humanize | Vary the timing and velocity of individual notes. |
| Bass | Set the level of the chord’s bass note. |
| Velocity | Set how much pad velocity affects note level. |
| Latch | Keep a chord sounding after you release the pad. |
| Chord Glide | Slide shared voices to their new pitches on overlapping chords. |
| Mood | Choose a 16-pad chord set. Off returns to progression controls. |
| Mood Transpose | Shift every chord in the Mood set by semitones. |

**Motion**

| Control | What it does |
| --- | --- |
| On the desktop panel | Drag or scroll a value to change it. Shift-drag for fine changes. Click a choice to advance it and double-click a control to restore its default. |
| Motion X | Move the horizontal center of the modulation path. |
| Motion Y | Move the vertical center of the modulation path. |
| Motion Depth | Change the size of the path around its center. |
| Motion | Choose a path such as Orbit or Figure 8, or turn motion off. |
| Motion Rate | Set how fast the path repeats when Sync is off. |
| Motion Spread | Space a chord’s voices at different points along the path. |
| Motion Sync | Lock the path’s cycle to the song tempo. |
| Motion Div | Choose the musical duration of one synced path cycle. |
| Motion Retrig | Restart the path when a new chord strikes. |
| X Dest 1 | Choose the destination for X route 1. |
| X Amount 1 | Set the depth and direction of X route 1. |
| X Dest 2 | Choose the destination for X route 2. |
| X Amount 2 | Set the depth and direction of X route 2. |
| Y Dest 1 | Choose the destination for Y route 1. |
| Y Amount 1 | Set the depth and direction of Y route 1. |
| Y Dest 2 | Choose the destination for Y route 2. |
| Y Amount 2 | Set the depth and direction of Y route 2. |

</details>

<a id="controls-02"></a>

## Oscillators through Filter and envelope

[![Reverie control assignments for Oscillators, Filter and envelope](controls-02.webp)](controls-02.webp)

<details>
<summary>Read the image labels as text</summary>

**Oscillators**

| Control | What it does |
| --- | --- |
| On the desktop panel | Drag or scroll a value to change it. Shift-drag for fine changes. Click a choice to advance it and double-click a control to restore its default. |
| Osc1 Wave | Choose the wavetable for this oscillator. |
| Osc2 Wave | Choose the wavetable for this oscillator. |
| Osc1 Position | Move between the four frames of the chosen wavetable. |
| Osc1 Level | Set this oscillator’s contribution to the mix. |
| Osc2 Position | Move between the four frames of the chosen wavetable. |
| Osc2 Level | Set this oscillator’s contribution to the mix. |
| Osc1 Octave | Transpose this oscillator by whole octaves. |
| Osc1 Semi | Offset the oscillator in semitones. |
| Osc2 Octave | Transpose this oscillator by whole octaves. |
| Osc2 Semi | Offset the oscillator in semitones. |
| Osc1 Fine | Fine-tune the oscillator in cents. |
| Osc1 Unison | Stack up to four voices for this oscillator. |
| Osc2 Fine | Fine-tune the oscillator in cents. |
| Osc2 Unison | Stack up to four voices for this oscillator. |
| Osc1 Detune | Spread the pitch of the stacked voices. |
| Osc2 Detune | Spread the pitch of the stacked voices. |
| Width | Spread the unison voices across the stereo field. |
| Air | Mix breath-like noise into each note. |
| Air Tone | Move the frequency band of the breath noise. |
| Drift | Let each oscillator wander slightly in pitch. |

**Filter and envelope**

| Control | What it does |
| --- | --- |
| On the desktop panel | Drag or scroll a value to change it. Shift-drag for fine changes. Click a choice to advance it and double-click a control to restore its default. |
| Filter | Choose low-pass, band-pass or high-pass filtering. |
| Cutoff | Move the filter’s cutoff frequency. |
| Resonance | Emphasize frequencies around the cutoff. |
| Filter Env | Set the amount and direction of envelope modulation on cutoff. |
| Key Track | Make cutoff follow the pitch of a note. |
| Vel > Cutoff | Open the filter further on harder strikes. |
| Flt Attack | Set how quickly the filter envelope opens. |
| Flt Decay | Set the time from peak to the held filter level. |
| Flt Sustain | Set the filter-envelope level held with the note. |
| Flt Release | Set how long the filter envelope falls after release. |

</details>

<a id="controls-03"></a>

## Amplitude and LFO through Effects and output

[![Reverie control assignments for Amplitude and LFO, Effects and output](controls-03.webp)](controls-03.webp)

<details>
<summary>Read the image labels as text</summary>

**Amplitude and LFO**

| Control | What it does |
| --- | --- |
| On the desktop panel | Drag or scroll a value to change it. Shift-drag for fine changes. Click a choice to advance it and double-click a control to restore its default. |
| Attack | Set how gradually a chord reaches its peak level. |
| Decay | Set how long the volume falls from peak to sustain. |
| Sustain | Set the level held while the chord is down. |
| Release | Set how long the chord fades after you let go. |
| LFO Shape | Choose the waveform that drives modulation. |
| LFO Rate | Set how fast the LFO cycles. |
| LFO Delay | Fade the modulation in after the note starts. |
| LFO > Pitch | Set the strength and direction of LFO modulation on pitch. |
| LFO > Cutoff | Set the strength and direction of LFO modulation on cutoff. |
| LFO > Wave | Modulate the oscillator wavetable positions. |

**Effects and output**

| Control | What it does |
| --- | --- |
| On the desktop panel | Drag or scroll a value to change it. Shift-drag for fine changes. Click a choice to advance it and double-click a control to restore its default. |
| Ensemble | Blend in the stereo ensemble voices. |
| Ens Depth | Change the depth of the ensemble’s moving delays. |
| Ens Rate | Set how fast the ensemble modulation cycles. |
| Delay | Blend in tempo-synced ping-pong echoes. |
| Delay Time | Choose the musical spacing between echoes. |
| Delay Feedback | Feed the echo back to increase its repeats. |
| Reverb | Blend the reverberant tail into the dry signal. |
| Rev Size | Change the apparent size of the reverberant space. |
| Rev Decay | Set how long the reverb tail rings. |
| Rev Tone | Adjust high-frequency damping in the reverb tail. |
| Pre-Delay | Set the gap before the reverberation begins. |
| Shimmer | Feed an octave-up layer into the reverb tail. |
| Volume | Set the final output level. |
| Phaser Mix | Blend the sweeping notches into the dry sound. |
| Phaser Rate | Set the phaser sweep speed. Zero leaves the sweep to the envelope. |
| Phaser Feedback | Feed the phaser back into itself for sharper notches. |
| Phaser Filter Env | Use the newest chord’s filter envelope to sweep the phaser. |

</details>

[Back to the project README](../../../README.md)
