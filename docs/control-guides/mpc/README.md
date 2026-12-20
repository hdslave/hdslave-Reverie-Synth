# Reverie controls on MPC Sample

Play voiced chords on sixteen pads and use X/Y Motion to animate a two-oscillator wavetable patch.

These controls apply to **0.6.12**. The illustrations show 0.6.8. Use Minus and Plus for pages. Turn the wheel to select a control. K1–K3 follow the selection. Push and turn for wheel editing.

[![Reverie on MPC Sample with labeled controls](overview.webp)](overview.webp)

<details>
<summary>Read the image labels as text</summary>

**Play a chord and change its voicing**

| Control | What it does |
| --- | --- |
| Pad grid | Play A01–A08 for progression chords. A09–A16 play their higher Lift voicings. |
| Sounding notes | The keyboard lights the voiced notes. Gold identifies the bass. |
| Progression | With Mood off, use the selected progression bank to choose a chord sequence. |
| Chord settings | Voice spacing, key and octave change the notes played by the pads. |
| Feel controls | Strum staggers note entries. Humanize varies timing and velocity. |
| Mood and bank | Select a Mood to replace the progression with a 16-pad chord set. |

</details>

## Input mode

On **Chords**, turn the wheel to **Input** below the pad grid and push to switch between **Pad Mode** and **Key Mode**.
Pad Mode plays the saved chords and lifts. Key Mode plays incoming MIDI notes at their own pitch and disables the pad controls.
The setting is saved with the plug-in. Choose Pad Mode again to recall the pad settings.

## Parameter sheets

[Chords through Motion](#controls-01) · [Oscillators through Filter](#controls-02) · [Amplitude and LFO through Effects](#controls-03)

<a id="controls-01"></a>

## Chords through Motion

[![Reverie control assignments for Chords, Motion](controls-01.webp)](controls-01.webp)

<details>
<summary>Read the image labels as text</summary>

**Chords**

| Control | What it does |
| --- | --- |
| How to use it | With Mood off, Bank selects Original (46 progressions) or Factory (208). With Mood on, each pad plays a chord from its 16-pad set. |
| K1 · Original Prog | Choose one of the 46 Original progressions for the chord pads. |
| K2 · Voicing | Choose how chord tones are spread across registers. |
| K3 · Key | Transpose the progression to a new key. |
| K1 · Octave | Transpose by whole octaves. |
| K2 · Strum | Stagger the chord’s notes in time, starting with the bass. Let go early and the notes still waiting fade with the chord. |
| K3 · Humanize | Vary the timing and velocity of individual notes. |
| K1 · Bass | Set the level of the chord’s bass note. |
| K2 · Velocity | Set how much pad velocity affects note level. |
| K3 · Latch | Keep a chord sounding after you release the pad. |
| K1 · Chord Glide | Slide shared voices to their new pitches on overlapping chords. |
| K2 · Mood | Choose a 16-pad chord set. Off returns to progression controls. |
| K3 · Mood Transpose | Shift every chord in the Mood set by semitones. |
| K3 · Prog Bank | Switch between the Original and Factory progression libraries. |
| K1 · Progression | Choose the eight-chord progression assigned to the pads. |

**Motion**

| Control | What it does |
| --- | --- |
| How to use it | Use Minus and Plus for pages. Turn the wheel to select a control. K1–K3 follow the selection. Push and turn for wheel editing. |
| K1 · Motion X | Move the horizontal center of the modulation path. |
| K2 · Motion Y | Move the vertical center of the modulation path. |
| K3 · Motion Depth | Change the size of the path around its center. |
| K1 · Motion | Choose a path such as Orbit or Figure 8, or turn motion off. |
| K2 · Motion Rate | Set how fast the path repeats when Sync is off. |
| K3 · Motion Spread | Space a chord’s voices at different points along the path. |
| K1 · Motion Sync | Lock the path’s cycle to the song tempo. |
| K2 · Motion Div | Choose the musical duration of one synced path cycle. |
| K3 · Motion Retrig | Restart the path when a new chord strikes. |
| K1 · X Dest 1 | Choose the destination for X route 1. |
| K2 · X Amount 1 | Set the depth and direction of X route 1. |
| K3 · X Dest 2 | Choose the destination for X route 2. |
| K1 · X Amount 2 | Set the depth and direction of X route 2. |
| K2 · Y Dest 1 | Choose the destination for Y route 1. |
| K3 · Y Amount 1 | Set the depth and direction of Y route 1. |
| K2 · Y Dest 2 | Choose the destination for Y route 2. |
| K3 · Y Amount 2 | Set the depth and direction of Y route 2. |

</details>

<a id="controls-02"></a>

## Oscillators through Filter

[![Reverie control assignments for Oscillators, Filter](controls-02.webp)](controls-02.webp)

<details>
<summary>Read the image labels as text</summary>

**Oscillators**

| Control | What it does |
| --- | --- |
| How to use it | Use Minus and Plus for pages. Turn the wheel to select a control. K1–K3 follow the selection. Push and turn for wheel editing. |
| K1 · Osc1 Wave | Choose the wavetable for this oscillator. |
| K2 · Osc1 Position | Move between the four frames of the chosen wavetable. |
| K3 · Osc1 Level | Set this oscillator’s contribution to the mix. |
| K1 · Osc1 Octave | Transpose this oscillator by whole octaves. |
| K2 · Osc1 Semi | Offset the oscillator in semitones. |
| K3 · Osc1 Fine | Fine-tune the oscillator in cents. |
| K1 · Osc1 Unison | Stack up to four voices for this oscillator. |
| K2 · Osc1 Detune | Spread the pitch of the stacked voices. |
| K3 · Osc2 Wave | Choose the wavetable for this oscillator. |
| K1 · Osc2 Position | Move between the four frames of the chosen wavetable. |
| K2 · Osc2 Level | Set this oscillator’s contribution to the mix. |
| K3 · Osc2 Octave | Transpose this oscillator by whole octaves. |
| K1 · Osc2 Semi | Offset the oscillator in semitones. |
| K2 · Osc2 Fine | Fine-tune the oscillator in cents. |
| K3 · Osc2 Unison | Stack up to four voices for this oscillator. |
| K1 · Osc2 Detune | Spread the pitch of the stacked voices. |
| K2 · Width | Spread the unison voices across the stereo field. |
| K3 · Air | Mix breath-like noise into each note. |
| K2 · Air Tone | Move the frequency band of the breath noise. |
| K3 · Drift | Let each oscillator wander slightly in pitch. |

**Filter**

| Control | What it does |
| --- | --- |
| How to use it | Use Minus and Plus for pages. Turn the wheel to select a control. K1–K3 follow the selection. Push and turn for wheel editing. |
| K1 · Filter | Choose low-pass, band-pass or high-pass filtering. |
| K2 · Cutoff | Move the filter’s cutoff frequency. |
| K3 · Resonance | Emphasize frequencies around the cutoff. |
| K1 · Filter Env | Set the amount and direction of envelope modulation on cutoff. |
| K2 · Key Track | Make cutoff follow the pitch of a note. |
| K3 · Vel > Cutoff | Open the filter further on harder strikes. |
| K1 · Flt Attack | Set how quickly the filter envelope opens. |
| K2 · Flt Decay | Set the time from peak to the held filter level. |
| K3 · Flt Sustain | Set the filter-envelope level held with the note. |
| K3 · Flt Release | Set how long the filter envelope falls after release. |

</details>

<a id="controls-03"></a>

## Amplitude and LFO through Effects

[![Reverie control assignments for Amplitude and LFO, Effects](controls-03.webp)](controls-03.webp)

<details>
<summary>Read the image labels as text</summary>

**Amplitude and LFO**

| Control | What it does |
| --- | --- |
| How to use it | Use Minus and Plus for pages. Turn the wheel to select a control. K1–K3 follow the selection. Push and turn for wheel editing. |
| K1 · Attack | Set how gradually a chord reaches its peak level. |
| K2 · Decay | Set how long the volume falls from peak to sustain. |
| K3 · Sustain | Set the level held while the chord is down. |
| K1 · Release | Set how long the chord fades after you let go. |
| K2 · LFO Shape | Choose the waveform that drives modulation. |
| K3 · LFO Rate | Set how fast the LFO cycles. |
| K1 · LFO Delay | Fade the modulation in after the note starts. |
| K2 · LFO > Pitch | Set the strength and direction of LFO modulation on pitch. |
| K3 · LFO > Cutoff | Set the strength and direction of LFO modulation on cutoff. |
| K3 · LFO > Wave | Modulate the oscillator wavetable positions. |

**Effects**

| Control | What it does |
| --- | --- |
| How to use it | Use Minus and Plus for pages. Turn the wheel to select a control. K1–K3 follow the selection. Push and turn for wheel editing. |
| K1 · Ensemble | Blend in the stereo ensemble voices. |
| K2 · Ens Depth | Change the depth of the ensemble’s moving delays. |
| K3 · Ens Rate | Set how fast the ensemble modulation cycles. |
| K1 · Delay | Blend in tempo-synced ping-pong echoes. |
| K2 · Delay Time | Choose the musical spacing between echoes. |
| K3 · Delay Feedback | Feed the echo back to increase its repeats. |
| K1 · Reverb | Blend the reverberant tail into the dry signal. |
| K2 · Rev Size | Change the apparent size of the reverberant space. |
| K3 · Rev Decay | Set how long the reverb tail rings. |
| K1 · Rev Tone | Adjust high-frequency damping in the reverb tail. |
| K2 · Pre-Delay | Set the gap before the reverberation begins. |
| K3 · Shimmer | Feed an octave-up layer into the reverb tail. |
| K1 · Volume | Set the final output level. |
| K2 · Phaser Mix | Blend the sweeping notches into the dry sound. |
| K3 · Phaser Rate | Set the phaser sweep speed. Zero leaves the sweep to the envelope. |
| K2 · Phaser Feedback | Feed the phaser back into itself for sharper notches. |
| K3 · Phaser Filter Env | Use the newest chord’s filter envelope to sweep the phaser. |

</details>

[Back to the project README](../../../README.md)
