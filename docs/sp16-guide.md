# hdslave Reverie for SP-16

Reverie plays voiced chord progressions from sixteen pads. A two-oscillator wavetable synth with X/Y Motion, a phaser, ensemble, tempo-synced delay and shimmer reverb makes the sound. This guide is for the SP-16 plug-in, version **0.4.4-sp16.33**.

## Install

Unzip the download on your computer. On the USB stick you start DriftOS from, open the `Plugins` folder (make it at the root of the stick if there is none) and drag `Reverie.clap` and the `Reverie` folder into it. If the computer asks, replace the older copies of these two. This guide and the licences are in `Reverie/docs/`. The older `PluginDocs/hdslave Reverie-docs/` can be deleted. Projects find the plug-in by its ID and keep their settings.

In DriftOS, open the track menu and choose **TRACK TYPE → PLUGIN → SELECT PLUGIN → hdslave Reverie → OPEN UI**.

## Panel

Three tabs hold two sections each. **Perform** has Chords and Motion, **Synth** has Oscillators and Filter, and **Output** has Amplitude and Effects. Tap a section or one of its banks to put its controls on the six encoders. Turn SELECT to step through the banks.

The patch name in the upper right opens the 25 factory sounds. Its arrows load the previous or next one. Choosing a sound keeps your progression, key, voicing and the other chord settings.

[Every encoder, bank by bank, with pictures](control-guides/sp16/README.md)

## Pad Mode

Each pad plays one chord. Reverie starts in this mode.

| Pads | Notes | What they play |
| --- | --- | --- |
| 1 to 8 | 36 to 43 | The eight chords of the progression |
| 9 to 16 | 44 to 51 | The same chords voiced higher, most of them with one more colour tone |

Notes 60 to 75 play all sixteen pads again at the same pitches. Between and around them, 52 to 59 play pads 1 to 8 an octave higher, 76 to 83 play pads 9 to 16 two octaves higher, 20 to 35 play the pads an octave lower and the notes below 20 two octaves lower. In DriftOS, the **SCALE** pad mode with Chromatic, Key Shift 0 and the default window sends notes 60 to 75, so each physical pad plays the onscreen pad with the same number. You can also hold a pad on the panel.

**Prog Bank** switches between 46 Original and 208 Factory progressions. **Key**, **Octave** and **Voicing** move and spread the chords. **Mood** replaces the progression with one of 18 sets of sixteen chords until you turn it off.

**Strum** spreads the notes of a chord in time, bass first. When you let go before the strum is through, the notes still to come fade with the chord. **Latch** holds a chord until the next one. **Chord Glide** slides from a held chord to the next.

## Key Mode

Tap **Pad Mode** on Perform to change to **Key Mode**. Every incoming note then plays at its own pitch, so you can play melodies and your own chords with the same sound. The chord pads and their encoders wait until you switch back.

## Track transpose

In Pad Mode a note chooses a chord, so moving the note would pick another pad. Reverie takes the track's transpose from the host separately: the same pad plays the same chord, moved by that many semitones. In Key Mode the transpose moves each key. Notes that already sound keep their pitch. The keyboard on the panel shows the keys that sound. The chord names stay in the plug-in's own **Key**. The value belongs to the track. Reverie does not store it in its sound or project state.

This needs a host with `org.sixteen.transpose/1`. Other hosts keep doing what they did, and the **Key**, **Octave** and **Mood Transpose** controls work everywhere.

## Demanding sounds

Reverie plays up to 16 voices, one for each note of a chord. That is three to four chords. Long releases keep earlier chords sounding, so a quick progression soon uses them all. A note that is dying away gives up its voice once louder notes hide it. When all 16 are in use, a new chord takes over the quietest notes that are dying away, and after those the oldest notes you hold. If playback becomes crowded, shorten **Release**, or lower **Osc1 Unison** and **Osc2 Unison** on the Synth tab.

## License

You may use Reverie to make, perform, record and sell music without royalties or credit. [Full plug-in license](../LICENSE.txt). The other files in `licenses` cover the font, the CLAP and screen headers, and the compiler's runtime.
