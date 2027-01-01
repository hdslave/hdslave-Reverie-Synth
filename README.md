# hdslave Reverie

**A chord-progression and X/Y Motion pad synthesizer for DriftOS on the TORAIZ SP-16.**

![Dawn chords and the X/Y Motion control on SP-16](https://raw.githubusercontent.com/hdslave/hdslave-Reverie-Synth/main/docs/reverie-sp16.webp)

[SP-16 release downloads](https://github.com/hdslave/hdslave-Reverie-Synth/releases) · [SP-16 guide](docs/sp16-guide.md) · [Illustrated SP-16 control guide](docs/control-guides/sp16/README.md). [MPC and desktop downloads and instructions.](https://github.com/hdslave/hdslave-Reverie-Synth/tree/main)

New tracks start on Velvet Night, the first of 46 Original progressions. The Factory bank adds 208 progressions. Both banks support six voicings and can be transposed to any key. Mood sets replace either bank with sixteen individually voiced chords. The synth layers dual morphing wavetable oscillators with per-note X/Y Motion, a stereo phaser, ensemble chorus, tempo-synced delay and shimmer reverb.

Inspired by Korg's M3 workstation (its X/Y MOTION pad, dual-oscillator programs, and chord-trigger pads), Reverie is an original design, not a model of the M3. Korg and M3 are trademarks of their owner; this plug-in is not made or endorsed by Korg. The Factory progressions are the chords of the M3's factory pad chord sets and of the chord sets of Pioneer DJ's TORAIZ SQUID sequencer (below); their names are Reverie's own. Pioneer DJ, TORAIZ and SQUID are trademarks of their owner, who does not make or endorse this plug-in either.

Hosts list it as **hdslave Reverie** (CLAP id `com.hdslave.reverie`). This branch builds the SP-16 plug-in. Its AArch64 target is used for development checks. The current MPC and desktop builds come from `main`.

For SP-16 installation, see [the SP-16 setup](#sp-16).

## hdslave plug-in license

You may use these plug-ins to make, perform, record and sell music, including paid client work, without royalties or credit to hdslave. You may share complete, unchanged official releases for free with their notices intact. Selling the software, including it in a paid product or subscription, or distributing a modified version requires prior written permission from hdslave. Third-party components keep their own licenses. [Full plug-in license](LICENSE.txt).

## The pads

![Velvet Night chords playing on MPC Sample](https://raw.githubusercontent.com/hdslave/hdslave-Reverie-Synth/main/docs/reverie-chords.webp)

| Pads | What they play |
|---|---|
| A01-A08 (the bottom two rows) | the progression's eight chords, in order |
| A09-A16 (the top two rows) | the same eight chords **lifted**: voiced higher, each above its own chord, with one colour tone more where it fits |
| bank B (notes 52-67) | the sixteen again, an octave up; bank C two octaves up; the notes below 36 an octave down per bank |

A chord sounds while its pad is held. A pad struck again while it still holds its chord (Melodee sends on, on, off
when a step repeats) starts the chord fresh and lets the old one ring out. Two strikes of one pad on the same sample
play once, at the louder velocity; one struck, let go and struck again all on one sample plays its second strike.
A pad released on its strike sample sounds as one released a control tick later: its first notes play that tick, the
first note of a strum too, and the notes yet to strum follow their release (see STRUM below).
A step the sequencer ties (or slides) goes on with no new attack, travelling at Chord Glide's pace — at once while
the legato pedal is down.

### Mood

Choose a set with **Mood** on the Chords page. The 18 SQUID chord sets retain the original bass notes, inversions and octave doublings on all 16 pads. Pad 1 plays database pad 1, through pad 16, following the pad numbers printed on Reverie. For example, in **Dawn**, pad 1 plays A3–C4–E4 and pad 9 plays F3–Ab3–C4. **Mood Shift** transposes the set from −12 to +12 semitones. At zero shift and octave, each pad plays in its original register.

The three Progression, Voicing and Key encoder slots are inactive while a Mood is selected. Choose **Off** to use their stored settings again. Octave, Bass, Strum, Humanize, Velocity, Latch and Glide work in both modes. A sound change keeps the selected Mood. Saving the project remembers both the set and its transposition.

On the SP-16, open **Perform → Chord pads → Mood**. The first encoder selects the set and the second transposes it.

### The chord section

These ten controls belong to the chords, not the sound. **Loading a sound never changes them**, so the progression
and the sound are picked separately: keep a progression and go through the sounds, or keep a sound and go through
the progressions.

| Control | What it does |
|---|---|
| PROG | the progression in the selected bank (46 Original or 208 Factory) |
| BANK | Original or Factory. Each bank remembers its selection. |
| VOICING | how the chords are spread (below) |
| KEY | the key, C to B. The progressions are written in C (major or minor) and move to it; the chord names on the page are spelled in it (G# minor, not Ab minor). KEY itself reads that way too, on the page and in the host: Ab with a major progression, G# with a minor one. Factory bass lines are voice-led between G1 and C3 in every key |
| OCT | the whole chord up or down, -2 to +2 octaves |
| STRUM | the notes enter one after another, bass first, 0 to 150 ms apart. From 0.4.4-sp16.29, let go of the pad before the strum is through and the notes yet to strum join the chord's release at its level: a short amp envelope Release ends the strum there, a long one lets it trail off. LATCH and the sustain pedal hold it open |
| HUMAN | a little velocity and timing jitter per note (up to about 20 ms late) |
| BASS | the bass note's level; at 0 there is no bass note at all |
| VEL | how much velocity sets the level (0: none, 100 %: all of it) |
| LATCH | a struck chord rings on after the pad is up, until the next chord; turning LATCH off lets go of it |
| GLIDE | Chord Glide: a chord struck while another is held (or latched) takes over its notes, and each slides to the new note over this time (0 to 3 s) without striking again; extra notes enter fresh, missing ones let go |

### Original voicings

Original uses the desktop edition’s 46 progressions, with the same bass notes, spacing and Lift chords across all six styles and twelve keys. Velvet Night begins with Fmaj9, Em9, Dm9 and G13. In Neo Soul and C, pad 1 plays F2, G3, C4, E4 and A4.

### Factory voicings

Each chord is a bass note (the root, or a slash chord's bass) and an upper structure: the chord's most telling tones
(third and seventh first, then the colour tones and the fifth; the root left to the bass, except in a triad) placed in
the style's register. Pads A01-A08 play only the chord's own tones, so what the page names is what sounds. The bass
notes are chosen for the whole progression at once, between G1 and C3, so a bass line that steps, slides by a
semitone or stays put does not jump an octave in the middle (only a line that runs further than that range breaks,
once: 46 of the 2,496 progressions in a key). Of every way to place the upper tones, Reverie takes the one
that keeps the low register open (no thirds or seconds crowded down low), has no minor ninths except in b9 chords,
keeps the style's spacing, avoids a third or root on top, and moves least from the chord before it. The progression is
voiced in order twice round, so the eighth chord leads back into the first.

Pads A09-A16 (**Lift**) voice each chord higher, with one colour tone added when the chord has room for one that the
progression itself plays somewhere (a ninth on a triad or a major seventh, an eleventh on a minor chord...), so the
colour stays in the progression's scale; a chord with no such tone is lifted as it is. Rootless never plays the root of a
chord of four tones or more. Every progression is voiced in every style and key when Reverie is built (a table of
14,976 sets of sixteen pads), so picking one, or automating it on the same step as a chord, costs the audio thread
nothing.

| Voicing | Sound |
|---|---|
| Neo Soul | bass, then up to four tones close around middle C (the default) |
| Open | up to five tones spread wide, often in fourths and fifths (cinematic) |
| Close | up to four tones packed within an octave |
| Air | up to four tones high above the bass, a wide gap between |
| Quartal | up to four tones, preferring fourths between them |
| Rootless | no bass note: three to five tones, for playing over a bass line |

A chord plays only the tones its name holds (above the bass, the root only in a triad), so two pads in three play
three tones over the bass and a ninth or an eleventh four or five; the lifted pads add one more where the chord has
room.

For example, the first progression's first four chords in Neo Soul are: C = C2 | C4 E4 G4, D = D2 | D4 F#4 A4,
Fadd9 = F2 | C4 G4 A4, A7sus = A2 | D4 E4 G4; lifted: C2 | C4 G4 D5 E5, D2 | D4 F#4 A4 E5, F2 | C4 G4 A4 D5,
A2 | E4 G4 B4 D5.

### Factory progressions

Each Factory progression is one of two makers' factory chord sets:

- **1-172, the M3's Pad 1-8 chord sets:** the Motion Synth combinations and programs first, then the Pad, SlowSynth
  and Vocal ones, in the order the factory banks hold them.
- **173-208, the SQUID's 18 Chord mode sets:** each set is 16 pads, so it gives two progressions, its pads 1-8 and
  then its pads 9-16, in the set's order. The sets come from the SQUID's own firmware (1.12), since its manual does
  not list them.

Each pad's chord is named from the pad's own notes, with a name whose tones are exactly its pitch classes (a fifth the
pad leaves out may sound), its lowest note as the bass (a slash chord when that is not the root). Each set is moved
so pad 1's root is C (minor when pad 1 is a minor chord), and KEY moves it from there. Sets that come back in other
presets, or in another key, are listed once. Reverie voices the chords in its own six styles, so a pad does not keep
the source's exact spacing and octaves.

`tools/make_progressions.py` makes this table and `src/progressions.h` from the two private chord packs (the M3
pack's `all-progressions.json`, the SQUID pack's `chord-sets.json`). Older projects saved with the 208-choice parameter reopen on Factory, with their selection and automation range preserved. Original-era states recover slots 1–46 in Original. Slots above 46 from the interim expanded bank recall Velvet Night.

<!-- progressions: made by tools/make_progressions.py -->
| # | Progression | From | Key | Pads A01-A08 (in C) |
|---|---|---|---|---|
| 1 | Ringed Orbit | M3 | major | C D Fadd9 A7sus Eb6 Eb7sus/Db Abm/B Bb9sus |
| 2 | Signal Tower | M3 | minor | Cm7 Ebm7 Ab Gb B Ab7 F F9sus |
| 3 | Watchful Horizon | M3 | major | Cmaj7 Fm7 Gm7(11) Fm11/Ab Am7 Cmaj7/E G7sus/F G7sus |
| 4 | Low Cathedral | M3 | major | C Eb Bb F Bb Db Ab Bb |
| 5 | Frost Dawn | M3 | major | C Em/B Am Bm7/A C/G Cm/G D7/F# G9sus |
| 6 | Tender Embrace | M3 | major | C Cmaj7/G Am A7/E Dm F7 Cadd9/E G7/D |
| 7 | Starbound Voyage | M3 | minor | Cm Ab/C Bm7 Gm/Bb F/A Ab7b5 G G7/F |
| 8 | Spectral Prism | M3 | minor | Cm7 Gm7 Dbsus2 Fm7 Eb7sus/Db Abmaj9/C Fm7(11) Ebadd9/G |
| 9 | Neon Boulevard | M3 | minor | Cm Bb Fm Ab/Eb Db Bbm Fm Eb |
| 10 | Hidden Passage | M3 | major | Csus2 Fm7(11) Ebadd9/G Absus2 Dbadd9/F Ebadd11 Dbadd9 Bbm7 |
| 11 | Kinetic Drift | M3 | minor | Cm9 Fm9/Ab Ebmadd9/Gb Ebm7(11) Emaj9#11 Bsus2 Amaj9#11 Gb7sus |
| 12 | Prismatic Turn | M3 | minor | Cm7 Bbadd9/D Ebadd9 Fsus4 Gm F6 Bbadd11/Eb F7sus |
| 13 | Cell Division | M3 | minor | Cm Bb Eb Gm7 Abadd9 Bb Eb Bb |
| 14 | Sugar Village | M3 | minor | Cm Gm Db Eb Ab Bb7/Ab Eb G7/D |
| 15 | Horizon Fade | M3 | minor | Cm Bb/D Eb Ebadd9/G Abadd9 Ebmaj9/G Dbadd9 Absus2 |
| 16 | Chrono Shift | M3 | minor | Cm11 Ebm11 Bmaj9 Gbadd9/Bb Eadd9/G# Badd11/E Ebm11 Dbm11 |
| 17 | Tidal Formant | M3 | minor | Cm Bbm Abmaj7 Gbsus2 Abadd9 Db6/9 Fm9 Dbadd11/Gb |
| 18 | Resonant Pulse | M3 | minor | Cm9 Ab6/9 Gm7 Cm9/Eb F7sus G7sus Ab7sus Bb9sus |
| 19 | Quiet Machinery | M3 | minor | Cmadd11 Dbmaj7 Cm Ebm6 Fmadd9 Gbmaj7 Fm7/Ab Ebadd9/G |
| 20 | Folded Space | M3 | minor | Cmadd11/Eb G9 Ab Bbm/Db Fm/C Db Bbadd9 Cm/G |
| 21 | Mirror Steps | M3 | minor | Cm7 Dm7 Fm7 Gm7 Cm7 Dm7 Fm7 Gm7 |
| 22 | Neon Glyph | M3 | major | C Bbsus2#11 Am7 Fm7 Ebm Ebm7/Db B6 Fsus2/G |
| 23 | Temple Gong | M3 | minor | Cm Csus2 Gmadd11/C Am7/C Ab/C Abadd#11/C Gmadd11/C D7sus/G |
| 24 | Slow Bounce | M3 | minor | Cm Cm7/Bb F/A Fm/Ab Fm Dbmaj9 Dbmaj9/C C |
| 25 | Endless Ring | M3 | major | Csus2 Absus2 Fsus2 Dbsus2 Bbsus2 F#sus2 Ebsus2 Bsus2 |
| 26 | Last Departure | M3 | minor | Cm Ab Bb Gm Ab Fm Eb Bb |
| 27 | Eight Sides | M3 | major | C6 Am Em Dm7 C Bb G9sus A9sus |
| 28 | Voice Lattice | M3 | minor | Cm Db Gb E6 Dbsus2 Badd9 Bbm Ab7sus |
| 29 | Clockwork Lace | M3 | major | Csus2 Ebsus2 Dsus2 Fsus2 D7sus/C F7sus/Eb E7sus/D G7sus/F |
| 30 | Dice and Ivory | M3 | minor | Cm Fm Eb Gm Ab Eb/G Gb6 F7sus |
| 31 | Second Thoughts | M3 | major | Csus#4 C Em/B G/B A9sus Am7 D9sus D |
| 32 | Distant Broadcast | M3 | minor | Cm F/A Bbm Edim7 Bb/F D/F# Gm7 G |
| 33 | Sweeping Choir | M3 | major | Csus2 Fm Bbsus2 Ab F Db Ebadd9 F7sus/Bb |
| 34 | Gated Glow | M3 | minor | Cm7 F Cm/Eb F Bbm Abmadd11/Db Ebm Emaj7 |
| 35 | Phosphor Tide | M3 | minor | Cm Bb Fm7(11) Gm Cm Eb Bb Fm7(11) |
| 36 | Resin Rhythm | M3 | minor | Cmadd9 Dm Ebmaj7 F6 Fm6 Gm7/F Em7(11) G7/F |
| 37 | Light Steps | M3 | minor | Cm Eb Fm7 Bbsus4 Cm Cm7/Eb Fm G |
| 38 | Platform Clock | M3 | minor | Cm Bbadd9/C Dm7/C Cm Cmadd11/F Bb/F Fm Bb |
| 39 | Mischief Broth | M3 | minor | Cm Ebmaj7 Fm7(11) G7 F G Abmaj7 Bb7 |
| 40 | Slow Becoming | M3 | minor | Cm C9sus Cm7/Bb Gm7 Dm Eb Dm7 G |
| 41 | Water Voices | M3 | major | C Am Bbsus2/C Bb/D Csus2/D Cm/Eb Ab Fm |
| 42 | Liquid Ascent | M3 | major | C Em7/G Fmaj9/A Gadd9/B Fadd9/A G7 F Dmadd11/G |
| 43 | Shapeshift Cloud | M3 | major | C Em7/G Cadd9/E A7sus C6/9/G C6/9 C6/9/E C6/9/G |
| 44 | Timeless Expanse | M3 | minor | Cm11 Ebm11 Bbm11 Dbm11 Abm11 Bm11 F#m11 Am11 |
| 45 | Monarch Drift | M3 | minor | Cm Ab Bb/D Eb Abm Gb E Abmaj9/Bb |
| 46 | Fairy Lantern | M3 | major | C Eb/Bb Ebsus#4/Bb Ebmadd11/Ab Ebm7/Gb Bb/F Ab G/B |
| 47 | Freefall | M3 | minor | Cm Ebadd#11 Gm/D Cm/Eb Dbdim/E A/E Dm/F Fdim7 |
| 48 | Seed Pods | M3 | major | C G/B Am7(11) Em11 Dm11 Am11 Cadd11/F Fadd11/Bb |
| 49 | Skyward Glider | M3 | minor | Cm Eb6/9 Abmaj13 Gbmaj13 Ebm11 Gbmaj9sus/B Bbm11 Gm11 |
| 50 | Zephyr Cascade | M3 | minor | Cm11 Ebadd11/Ab Fm11 Abadd11/Db Bbm11 Dbadd11/Gb Ebm11 Gbadd11/B |
| 51 | Metamorphosis | M3 | minor | Cm7(11) F7sus/Eb Abmaj9 Cm7/Bb F7sus Ebadd11/Ab F7sus/Bb Fm7(11) |
| 52 | Moth Wings | M3 | minor | Cm7 Bbsus4 F/A Bb7sus/Ab Amadd11 Bbsus2#11 Gb7/Bb Bb |
| 53 | Circle of Dreams | M3 | major | C7sus F9sus Bb9sus Eb9sus Ab9sus Db9sus F#9sus B9sus |
| 54 | Spiral Stair | M3 | major | C7 C7sus Fadd11/A Bb Gmadd9 C6 Fadd#11 Fadd9 |
| 55 | Night Rotation | M3 | minor | Cm Cm7 Dm7/C Gm Gm7 Cm F9sus G7 |
| 56 | Lunar Capsule | M3 | minor | Cm7 Cmadd11/F Gmadd11 D7sus Ebadd9 C9sus Am7 G |
| 57 | Mirror Lake | M3 | major | C G Am Bbmaj7 Cm7/Bb Bbadd9/C Eb6 D/F# |
| 58 | Hummingbird | M3 | minor | Cm7 Abadd9 Gm/Bb Absus2 Ab Eb/G Fm7 Bb9sus |
| 59 | Sparkle Veil | M3 | minor | Cm6 Abmaj7/Eb Abmaj7#11/D Ebm9/Db Amaj9 Bmaj7#5/A# Abm7 G7 |
| 60 | Scattered Light | M3 | major | Csus2 Bbm7(11) Bb7sus/Ab Fsus2/G Fm7(11) F7sus/Eb Dbsus2 Cm7(11) |
| 61 | Stained Glass | M3 | major | C Bb F/A Ab6 Ebm Bbm/Db Ab G/B |
| 62 | Reed Whisper | M3 | major | C F C/G Fmaj7 F Em C G7 |
| 63 | Delayed Hours | M3 | minor | Cm Gm Bbm7 Fm7 Abm Ebm7 Bmaj7 Abm7 |
| 64 | Old Hymnal | M3 | major | C Csus2#11 Gsus4 G A A/C# G/D D |
| 65 | Stutter Choir | M3 | major | Csus4 Bbadd9/D Ebsus2 Fsus2 Gsus2 Fmadd9/Ab Bbsus4 Csus4 |
| 66 | Torchlight | M3 | minor | Cm Ebadd#11/A Bb Bb6 Cm7 F/C Dm G/D |
| 67 | Silk Ribbon | M3 | major | Csus4 C Dm7/C Edim/Bb F/A Emadd11/A Gmadd11/Bb Gm/Bb |
| 68 | Deep Sea Bloom | M3 | minor | Cm7/Bb Bbm7(11) Bmaj7/A# Bsus4 Bm7/A Am7(11) Asus4 Am7/G |
| 69 | Satellite Blink | M3 | minor | Cm7 Ebmaj7 Abmaj7 Fm7/Eb Dm7b5 Amadd11/D Dbmaj7 Bbm9 |
| 70 | Countdown | M3 | major | Cadd9 Db7sus E9sus Dbm7(11) Amaj9 B Gmaj9 F#m7(11) |
| 71 | Mercury Rain | M3 | minor | Cm Ebm Bb/D Dbadd#11 Ab/C Bmaj7 Eb/Bb Bb |
| 72 | Grid Shimmer | M3 | minor | Cm7 Gm7 Am7 Em7 Amaj7 Am7 Dm7/A G6 |
| 73 | Carefree Sway | M3 | minor | Cm Cm/Eb Fm G/B Fm G Ab6 Bbadd9 |
| 74 | Golden Avenue | M3 | major | Cmaj9 Dm7(11) G9sus G9 Dm9 Em7 Am7/G Am7/G |
| 75 | Bow and Gourd | M3 | minor | Cm7(11) Ab6/9 F9sus Bbm11/Db Cm9 Ebmaj9sus/Ab Cmadd11/F Gm7(11) |
| 76 | High Thermal | M3 | minor | Cmadd9 Gm7(11) Ebadd11/Ab Bb Fm7 C9sus Abadd11/Db G7sus |
| 77 | Spellbound | M3 | major | Cadd9 G/B Em D A Bm G A |
| 78 | Slow Crossfade | M3 | major | C Am6 Abmaj7 F Ebadd9 Dbmaj7 Ab G7 |
| 79 | Rain on Glass | M3 | major | Csus2 Ebsus2 Absus2 F#sus2 B6 Emaj7 Amaj7#11 Dmaj9#11 |
| 80 | Adrift | M3 | minor | Cmadd11/F Bb/F Fm Eb Dbmaj7 Cm7 Fmadd9 Ebadd9 |
| 81 | Vowel Moment | M3 | major | C Am/C Cadd9/D F Am Ddim/Ab C/G F#m7b5 |
| 82 | Cool Meadow | M3 | major | Csus2 Bbsus2 Fadd9 C Abadd9 Bbadd9 G7sus C |
| 83 | Closing Credits | M3 | minor | Cm Fm/C G7/B Eb/Bb Bbaug Bbm Cm7/Bb Adim |
| 84 | Wide Choir | M3 | major | Csus2 Abadd9/C Bbsus2/C Csus4 Bb11/Ab Fm7(11) C7sus/Bb G7sus |
| 85 | Moonlit Sleep | M3 | minor | Cm7(11) Abmaj13 Fm7(11) Abadd11/Db Gbadd9 Ebm7(11) Badd11/E Db7sus |
| 86 | Silicon Lullaby | M3 | minor | Cm7(11) Gm7(11) Abadd9 F Bbsus2 G7sus Eb6 Bbadd9/D |
| 87 | Orchestral Dawn | M3 | major | Cmaj9 D7sus Dm9/F Bbmadd9/Db Dbsus2/Eb F G9/F Ebmaj7#11/G |
| 88 | Warm Front | M3 | major | C Gmadd11/C Fmaj7/C Amadd11/D F6 Em7 Bm7b5/F G |
| 89 | Rising Voices | M3 | minor | Cm7(11) Gm7(11) Dbadd9/F C/Eb Cm/Eb Bbadd9/D Eb7sus/Db Abadd9/C |
| 90 | Velvet Quartet | M3 | major | C13sus F13 Bb13sus A7alt Dm11 Bb13#11 Abmaj13 Db13b9/G |
| 91 | Ripple Field | M3 | minor | Cmadd11/F Cm7 Dbmaj7/Ab Eb6 Dbmaj7/F Cm7 Dbsus2 Fm11 |
| 92 | Monastery | M3 | major | Cadd11 Cm11 Fadd11/C Abmaj9/C Dbmaj7/F F9sus Bbm9 Ebmaj7/Bb |
| 93 | Unending Bow | M3 | major | Cmaj7#11/B AmMaj7 Am7/G Cadd#11/F# E E7sus/D Cmaj7 Am6 |
| 94 | Cloud Bells | M3 | minor | Cmadd9 Abmaj9 Dm7(11) Dbmaj9 Gbmaj9#11 Dbmaj9/F Ebm7(11) Dbadd9/F |
| 95 | Infinite Choir | M3 | major | C Gmaj7/B Em Bm/D Cmaj7 Fmaj7 Bbmaj7 Abmaj7#11 |
| 96 | Dust and Light | M3 | major | C Am Dm Fadd9 F Em Dm Gsus4 |
| 97 | Trembling Air | M3 | major | C7 Fm Cm/Eb Dm7 Cm7/Bb Bb Ebsus4 Eb |
| 98 | Quiet Aside | M3 | minor | Cm F/A Bbadd9 C7/Bb Am A7/C# Dm G/B |
| 99 | Vintage Haze | M3 | minor | Cm9 Badd9/D# Ebadd9/G Ab7sus/Gb Ebsus2/F Amaj7b13/E Dm/G# Bmaj7#11 |
| 100 | Open Sky | M3 | major | Cadd11/F Bb6/9/F D9sus G7sus/C E9sus E9 Cadd9/G Gm7 |
| 101 | Bright Tomorrow | M3 | minor | Cm Am7b5 Abmaj7 Fm7 Ebm B Abm7 Bb |
| 102 | Digital Hearth | M3 | major | Cadd9/D Dm Amadd11/D Gm/D Ebadd9/G Fsus2/G Gm7(11) Ebadd9/G |
| 103 | Old Regrets | M3 | minor | Cm7 Fm7 Dbmaj7 Bb7sus Dm Eb Abmaj9 G9sus |
| 104 | Mellow Haze | M3 | major | Cadd9 Abmaj7 Bbadd9 Am Dm Cadd9 Abmaj7 G9sus |
| 105 | String Garden | M3 | major | C6/9 Ebmaj7#11 Bb6/9 Eb6/9 C7sus/F Fmaj7 Dm7 Fmadd9/Ab |
| 106 | Sine Lullaby | M3 | major | Cmaj9 Cm9 Abmaj7 Am7 Eb Dm7 Bbmaj7 Fmaj7/A |
| 107 | Suspended Hours | M3 | minor | Cmadd11/Eb Bbadd9/D Bbmaj7 Am7 Gm7 Fmaj7 Bbadd11/Eb D7 |
| 108 | Soft Daydream | M3 | minor | Cmadd9 Fm7 Ebmaj7/Bb Abmaj7 Gm7 Ab6/9 Bbadd9/F Gm |
| 109 | Glacier Breath | M3 | minor | Cm Ebm Bb/D Dm Fm Eb7 Abadd9 Eb |
| 110 | Trance State | M3 | minor | Cm Fm7 Eb Bb F Bbm Db6 Gm7 |
| 111 | Fond Memory | M3 | minor | Cm Gm F Cm7 Cadd9 Eb6 Abmaj9 G9sus |
| 112 | Ember Glow | M3 | minor | Cm7 Fm Dm7 G9sus A F Dm G9sus |
| 113 | Long Sweep | M3 | major | Cadd9 F6/9 Bb6/9 A7sus Dmadd9 Bbmaj7 Cm7/Bb G9sus |
| 114 | Closing Filter | M3 | minor | Cm9 Gaddb9/B Cm7/Bb Gm7 Fm Eb/G Db/Ab G |
| 115 | Thinning Air | M3 | minor | Cm Dm7 Eb F Gm Cm7(11) Dm7(11) Gadd9 |
| 116 | Hybrid Strings | M3 | minor | Cm7(11) Dm7(11) Fsus2 D7sus/G Bbm/Db F/C Eb/Bb Bb |
| 117 | Real and Ghost | M3 | minor | Cm Abadd9 Bb Cmadd11 Fm Cmadd9 Ab G7 |
| 118 | Honeyed Pad | M3 | minor | Cm7 Ebmaj7 Dm Gm Eb Ab Abadd11/Db Gm7(11) |
| 119 | Brass Clouds | M3 | major | C7/Bb Bb6/9 Am7 F/A Dm7 C F6 Gadd9 |
| 120 | Sea Breeze | M3 | minor | Cm Em7 Am9 Bm7 Eadd9 Badd9 Gsus2 B7sus |
| 121 | Comet Tails | M3 | minor | Cm Gm Bbm7 Fm7 Abm7 Bbm7 Db11/B G7b13 |
| 122 | Evocation | M3 | minor | Cm Bb Ab Fm Bb Cm Bb/D G/B |
| 123 | Ghost Voices | M3 | minor | Cm7(11) Bbadd9 Ab Gadd9 Amadd9 Gmaj7 Am7 Dadd9 |
| 124 | Whale Song | M3 | major | C6/9/E Gadd9/D D11/C Gmaj7/B Am11 Gmaj7 Cm13 D7sus |
| 125 | Angel Wings | M3 | minor | Cm9 Gadd11 Ebadd9 G9sus C Dm7(11) Am G |
| 126 | After Midnight | M3 | major | C7sus Bbm7(11) Ebmadd9/Gb Dbadd9/F Bmaj9/D# Dbadd11 Emaj9/G# Bbm7(11) |
| 127 | Easy Glow | M3 | minor | Cm F Bbm7 Fm7 G9sus A9sus Bb9sus G9sus |
| 128 | Hiss and Hum | M3 | minor | Cm Fm/C G/B Cm/Eb Fm D7/F# D7sus G/D |
| 129 | Molten Iron | M3 | minor | Cm Ebm Bbm/F Fm Db/Ab Abadd9 Bmaj7/D# Bbsus4 |
| 130 | Reed Organ | M3 | major | C Cm Csus4 Abm Fm7 Gm7 Bbm7 Cm7 |
| 131 | Brass Horizon | M3 | minor | Cm Abmaj7/C Eb/Bb Bb Fm7 Bb7sus/Ab Bbsus4 Bb |
| 132 | Slow Sine | M3 | minor | Cm Dm Gm Ebmaj9 Cm Bbmaj7 Am A7/C# |
| 133 | Vector Field | M3 | minor | Cm11 Dm11 Gm7 A7/G F/C Gmadd9/Bb Abmaj7 Gm7 |
| 134 | Ripple Tank | M3 | minor | Cm7 Gm7 Dbsus2 Fm7 Abm7(11) Ebm7 Bb7sus C7sus |
| 135 | Gentle Bowing | M3 | minor | Cm7 Bb6/9/D Fm7(11) Cm7(11) Gm7 Ebadd11/Ab Bbadd9 Bbm11/Db |
| 136 | Silent Hours | M3 | major | C7/Bb F/A B7/A E/G# A7/G D/F# G7 C |
| 137 | Sealed Letter | M3 | minor | Cm Cm7/Bb Fm/Ab Fsus2/G Ab Ddim/Ab Eb Dm7(11) |
| 138 | Stillness | M3 | minor | Cm Ab Fm Db Bbm Gb Ebm B |
| 139 | Old Photographs | M3 | minor | Cm7 Eb9sus Fm7(11) G7sus Absus2#11 Dbmaj9sus/Gb Gb9/E Bb9/Ab |
| 140 | Simple Sweep | M3 | minor | Cm11 Fm11 Dm11 G13b9 Cadd9 Dm7/C Abmaj9 Dbmaj9 |
| 141 | Wide Vista | M3 | minor | Cmadd11/F Bbm9 Ebm11 Absus2 Dbm11 Emaj9sus/A Ab7sus Dbmaj13/Gb |
| 142 | Scat Cafe | M3 | major | C7/6 B13b9 Bbmaj7 A13b9 Amadd11/D G11 C9sus Bbm6/9/A |
| 143 | Baritone Lounge | M3 | major | Cmaj13 Cm11/Eb Am9 D13b9 Gadd9 Bb13 Cm11/Eb D9sus |
| 144 | Soprano Smoke | M3 | minor | Cm7b5 F13b9 E13sus Amaj13 Ebm7b5 Ab13b9 Gb13sus B13b9 |
| 145 | Chapel Choir | M3 | major | C Bbadd9/D Ebsus2 D/F# Am7b5/G Gm Eb Bbmaj7/F |
| 146 | Circle of Fourths | M3 | minor | Cm11 Fm11 Bbm11 Ebm11 Abm11 Dbm11 F#m11 Bm11 |
| 147 | Breathing Aahs | M3 | minor | Cm9/Bb Dmaj7/A Bbmaj9/A Abmaj9#11 Cmaj7/G Cm7b5/Gb Gm9/F Dbmaj7/Ab |
| 148 | Soft Aahs | M3 | major | C Gmaj7/B Em Bm/D Cmaj7 Fmaj7 Bbmaj7 Ebmaj7 |
| 149 | Twin Oohs | M3 | major | Cadd9 Bbmaj13 Bb11/Ab Bbadd9/F Ebmaj7#11 Bbmaj7/D Ebmaj9/Ab Gm11 |
| 150 | Gentle Oohs | M3 | major | C Em F Am Bb Dm Eb Absus2 |
| 151 | Choral Mist | M3 | minor | Cdim/Eb Ab7 Db6 Abadd9/C Bbm Bbm7/Ab Gb6/9 Dbadd9/F |
| 152 | Steppe Voice | M3 | minor | Cm7(11) Bbm7(11) Fm7(11) Gm7(11) Gm/D F#m/C# Gm Bm11 |
| 153 | Birdsong Dawn | M3 | major | C/E Em Bm/D D Dm Am/C Am G |
| 154 | Tape Choir | M3 | major | C Cmaj7 F/C Fm/C Dm7 G7/D Dm7 G7 |
| 155 | Vowel Shift | M3 | minor | Cm Bb Ab Eb Ab Bb Bdim7 Cm |
| 156 | Highland Voices | M3 | minor | Cm9 Abmaj9 Fm9 Bbm9/Db Abmaj7/C Gbadd9/Bb Abadd9 Gbmaj7 |
| 157 | Alpine Echo | M3 | major | Cmaj7/B AmMaj7 Am7/G Cadd#11/F# E E7sus/D Cmaj7 Am6 |
| 158 | Dream Chorus | M3 | minor | Cm9 Am11 Gm9 Fmaj9 F#m9 Abm9 Gmaj9 Cmaj9 |
| 159 | Polar Night | M3 | minor | Cm Ab/C G/B Gm/Bb F/A Fm/Ab Dm7b5 G7 |
| 160 | Listening Post | M3 | minor | Cm Eb Gm Bdim Ab Fmadd11 Bbadd9/D G7 |
| 161 | Robot Hymn | M3 | minor | Cm7 Gm7 Ab Ebadd9 Ab/C Bb/D Eb Abadd11/Db |
| 162 | Machine Psalm | M3 | major | Cmaj7 Dm7 Ebm7 Em7 Fm Eb Dbmaj7 F#13 |
| 163 | Chrome Ballad | M3 | minor | Cm9 B7alt Bbm9 A7alt Abmaj7 Dbmaj9 Gm7b5 C7sus |
| 164 | Wired Dusk | M3 | minor | Cm C9sus Abmaj7/C C9sus Fm7 Gm7 Abmaj7 Bb |
| 165 | Steel Anthem | M3 | minor | Cm Ab Bb Gm Ab Fm7 Cm/G G7 |
| 166 | Synthetic Soul | M3 | minor | Cm Ebmaj7/Bb Abmaj7 G7sus Fm9 Dm7b5/Ab Cm/G G7 |
| 167 | Digital Gospel | M3 | major | Cmaj7 Fm9 Abmaj9 G9sus Fmaj9 Em7 Dm7(11) Cadd11/G |
| 168 | Neon Sermon | M3 | major | Cmaj9 Bbmaj9 Am7 Gm9 Fmaj9 Em7(11) Dm7(11) Dsus2/E |
| 169 | Static Prayer | M3 | minor | Cm Dm7/C Ab Absus2#11 Fm9 Dm/F Ab Bb |
| 170 | Carrier Wave | M3 | major | C7sus F/C Abadd9/C C9sus F9sus Fsus4 F7sus Fsus4 |
| 171 | Modulated Calm | M3 | major | Csus4 Cm Bbsus2 Bb Fm/Ab Ab6 Fsus2/G Gsus4 |
| 172 | Iron Lullaby | M3 | minor | Cm7 Fm9 Gaug C9sus Fm7 Gm7 Ab6 G7b13 |
| 173 | First Light | SQUID | minor | Cm Ab Bb Eb Abmaj7 G7 Cm7/Bb Fm7 |
| 174 | Early Hours | SQUID | minor | Cm Bm7 E7/D A7 F#m7b5 D6 Gmaj7 B7sus |
| 175 | Brooding Sky | SQUID | major | Cmaj9 Fmaj9 Em7 A7alt Dm7 Em/G A7/6 F#addb9/G |
| 176 | Overcast | SQUID | major | C9sus Bbm6 C13sus C7/6 Fadd9 Dbmaj9 Cm9 Bbm6/9/C |
| 177 | Amber Hour | SQUID | major | Cmaj7 Bm7 Em9 A7 Cmaj9 B7 Em7 A7 |
| 178 | Fading Sun | SQUID | major | Cmaj7 Bm7 Em7/D A7 Cmaj9 B7 Em9 A9sus |
| 179 | Last Goodbye | SQUID | minor | Cm7 Fm9 Bb9sus Ebmaj9 Abmaj7#11/D Bmaj7#5/G Bb7b9 F#dim7 |
| 180 | Empty Platform | SQUID | major | C7sus/Bb Am7b5 G7sus G7 Abmaj7 Bb7/Ab Gm7 C9sus |
| 181 | Flint Strike | SQUID | minor | Cm9 Am7b5 Fm9 Gm7 Cm9 Am7(11) Fm7 Gm7 |
| 182 | Live Wire | SQUID | minor | Cm7(11) Am7b5 Fm9 G7alt Cm7(11) Gsus2/A F9 G7b9b13 |
| 183 | Summit Path | SQUID | major | Cmaj7 B7 Em7 F#m7 Cmaj7 B7 Em11 Gmaj7 |
| 184 | Upward Spiral | SQUID | major | Cmaj9 B7b13 E9sus Eb9sus Cmaj9 B7b13 Em7(11) F#m7 |
| 185 | Open Road | SQUID | minor | Cm7 F9 Bb13sus C7sus Abmaj9 Gm7 Cadd9 Ebmaj9 |
| 186 | Far Shore | SQUID | minor | Cm7 Cadd9 C9sus Gm9 Ebmaj9 Ab13sus D7b13 D7b13 |
| 187 | Kind Hands | SQUID | major | Cmaj9 Amadd11/D Bm9 F#m7(11) Am9 D13b9 Gmaj9 Esus2/F# |
| 188 | Gentle Mercy | SQUID | major | Cmaj9 Asus2/B Abm7(11) Abm7(11) Em7 F#m7(11) B7sus Emaj7 |
| 189 | Light Wind | SQUID | major | Cmaj9 Gadd9/B Am7 Gmaj9 Dsus4 Bm7 Bbdim7 Fmaj9 |
| 190 | Paper Kites | SQUID | major | Cmaj7 B7alt Em7(11) D9sus Cmaj9 D13sus Em11 G7 |
| 191 | Schoolyard | SQUID | minor | Cm7 Fm7 Gm7 Abmaj7 Cm7 Fm7 Gm7 Ebadd11/Ab |
| 192 | Old Toybox | SQUID | minor | Cm9 Fm9 Gm7 Abmaj7 Cm11 Fm13 Gm7 Abmaj9 |
| 193 | Held High | SQUID | minor | Cm7 Bmaj7 B6 B6/9 Cm9 Bmaj9 Bmaj13 Bmaj13 |
| 194 | Victory Lap | SQUID | minor | Cm7(11) Bmaj7#11 Abm9/B Emaj7 Bbm9 Ebm9 Fm7 F7alt |
| 195 | Morning Prayer | SQUID | major | Cmaj7 Gadd11/B Am7(11) C7 Fmaj9 Cadd9/E Dm7 G13sus |
| 196 | Open Palms | SQUID | major | Cmaj7 F#7#9 Bbmaj7 C13sus Dadd9 Cadd9 Bbmaj7 Am7 |
| 197 | Lemon Sun | SQUID | major | Cmaj7 Fmaj7 Gadd11/C Fmaj9 Em7 Ebmaj7 Dm9 G13sus |
| 198 | Clear Skies | SQUID | major | Cmaj9 Bbmaj7 C9sus C7 Fmaj9 Cadd9/E Dm11 Cadd11/G |
| 199 | Snowfield | SQUID | major | Cmaj9 Gadd9/B Em7(11) Dbm7(11) Am11 D9sus Fsus2/G G7 |
| 200 | Frozen Lake | SQUID | major | Cmaj9 B7b13 Em7 A7 Am7 D7b9 G7sus G7 |
| 201 | Old Stones | SQUID | minor | Cm Abmaj7 Fm7 G7 Bbsus4 Bb Bb7sus Bb7 |
| 202 | Sunken City | SQUID | major | Cmaj9 B7b13 Em7 Am9 D9sus D7b9 Gmaj7 F#m7(11) |
| 203 | Thank You Note | SQUID | major | Cadd9 G/B Am7 Gm7 Fmaj7 Cadd9/E Dm9 G9sus |
| 204 | Warm Welcome | SQUID | major | C9 Cm7 D7 Bb7 Abmaj9 G9sus G Bbmaj9 |
| 205 | Zero Gravity | SQUID | minor | Cm7 Gm7 Fm7 G7b13 Ebm9 Bbm9 Abm9 Emaj9 |
| 206 | Soap Bubbles | SQUID | major | Cmaj9 Fm7 Bb9sus Ebm7 Abmaj9 D9sus G7b13 Cm9 |
| 207 | Full Steam | SQUID | minor | Cm9 F13sus Bbmaj9 Bbmaj9 Cm9 F13sus Bbmaj9 Gadd9 |
| 208 | Onward | SQUID | minor | Cm9 F9sus Bbmaj9 Eb13 E9sus A7alt D9sus Eb7b13/Db |

Left out (45 M3 sets): 1 with a cluster no chord name fits; 44 with power chords, octaves or single notes. Every SQUID set is in.
<!-- end of progressions -->

## Sound and parameters

![Notes following the orbit on the MPC Motion page](https://raw.githubusercontent.com/hdslave/hdslave-Reverie-Synth/main/docs/reverie-motion.webp)

**Oscillators.** Two, each with a WAVE (twelve sources made for pads), a POS (Position: each wave has four frames
and POS morphs across them), OCT, SEMI, FINE, UNISON (1-4 voices), DETUNE (the outer unison voices' spread, up to 50
cents) and LEVEL.

| Wave | Its four frames |
|---|---|
| Velvet Saw | soft, full, bright, and a glowing band |
| Hollow Pulse | square to a narrow pulse |
| Choir | the vowels Oo, Oh, Ah, Eh |
| Strings | a bowed string, the bow at four places, with a body |
| Drawbar | organ registrations: flute, jazz, full, gospel |
| Crystal | sparse high partials (glass) |
| Spectra | a resonant band swept up the harmonics |
| Octaves | octave stacks, then fifths among them |
| Warm | triangle to a soft square |
| Breath | dense, airy, formant-shaped |
| Reed | clarinet to oboe |
| Sine | pure, then gentle organ partials |

The frames share their harmonics' phases, so the morph is a smooth change of the spectrum, never a phasey dip.
Every frame is band-limited for each octave of pitch (no aliasing; images of the interpolation below -45 dB).

**Voice.** WIDTH spreads the unison across the stereo field (the upper notes of a chord also alternate sides; the
bass stays near the middle). AIR adds breath: a band of noise under each note's envelope (A.TONE moves the band).
DRIFT makes each oscillator wander in pitch, slowly, as analog ones do (up to 20 cents).

**Filter.** LP 12, LP 24, BP or HP (a state-variable filter, stereo), CUTOFF, RESO, ENV (the filter envelope's
depth, up to 6 octaves either way), KEYTRK and VEL (soft notes darker). **Envelopes:** amplitude and filter, each
ATTACK, DECAY, SUSTAIN, RELEASE (up to 20 s).

**LFO.** One a note, each starting at its own phase (so a chord shimmers rather than wobbles together): SHAPE (Sine,
Triangle, Drift: a smooth random walk), RATE (0.05-20 Hz), DELAY (fades in over up to 5 s), and its depths to PITCH
(up to 50 cents), CUTOFF and WAVE (Position).

**Motion.** The X / Y pad, as the M3's MOTION records and plays a path on its X / Y pad. PATH picks the path (Orbit,
Figure 8, Pendulum, Spiral, Wander, Tide, Star, Lissajous; Off for none), RATE its speed (0.01-4 Hz; or SYNC to
the song, one turn every DIV), DEPTH its size, X and Y its centre (on the MOTION page K1 and K2: turn them by hand
and Melodee's motion recording keeps your gestures). SPREAD places each note of a chord at its own point of the
path, so the notes move apart and together; RETRIG starts the path again with each chord. The mod wheel moves Y. X
and Y each move two destinations (X>1, X>2, Y>1, Y>2, each with an amount): Wave 1, Wave 2, Waves (both), Osc Mix,
Cutoff, Resonance, Detune, Width, Air, Pitch (up to two semitones), Level, LFO Depth.

**Effects.** ENSEMBLE (three modulated delays a side with a slow and a quick LFO, as string machines did: mix, depth,
rate), DELAY (ping-pong, its time a division of the tempo, its repeats darkening; mix, time, feedback), REVERB (an
eight-line feedback delay network, slowly modulated, with diffusion, a pre-delay and a high-pass ahead of it so the
low end stays clear: mix, size, decay up to 40 s, tone, pre-delay) and SHIMMER (the reverb an octave up, fed back
into it). VOLUME sets the level; a soft limiter keeps the output under 0 dBFS.

## The page

Use Minus and Plus to move through the six pages. [Watch the screen tour in hdslaveOS](docs/reverie-pages.gif). The wheel moves between controls. Push edits one; turn the
wheel to change it (Shift + wheel for fine steps, Minus and Plus for coarse) and Push again when done. On a switch,
Push flips it at once. K1-K3 hold the control picked and the next two. Hold Shift to see the controls.

The skyline shows the progression, voicing and key on every page. A green tab marks the page.
Blue glass marks the selected control and amber marks a control being edited. Each knob has a value marker.
A hollow amber marker shows where a physical knob sits while it waits for pickup.

| Page | What it holds |
|---|---|
| CHORDS | sixteen numbered pads in MPC order, blue for chords and green for lifts, amber while held, with the last strike underlined; PROG, VOICING, KEY, OCT, STRUM, HUMAN, BASS, VEL, LATCH, GLIDE; a keyboard with the notes that sound (the bass in gold), or the last chord's |
| MOTION | a glass globe with the X / Y path, its centre and a light for every sounding note; X, Y, DEPTH (K1-K3), PATH, RATE, SPREAD, SYNC, DIV, RETRIG and the four destinations |
| OSC | both oscillators, each drawn as its Position (and Motion) has it now; their controls; WIDTH, AIR, A.TONE, DRIFT |
| FILTER | the response, with the cutoff where the newest note has it, and the filter envelope |
| AMP | the amplitude envelope and the LFO |
| FX | ensemble, tempo delay and shimmer reverb grouped beside an aquarium with a live output peak meter |

The page draws nothing while nothing changes; while notes sound it moves at 25 frames a second.

![Wavetable position changing on the MPC oscillator page](https://raw.githubusercontent.com/hdslave/hdslave-Reverie-Synth/main/docs/reverie-osc.webp)

## SP-16

The [SP-16 software map](docs/sp16-software-map.md) traces a pad strike through the host, voices, effects and panel, and gives the ARM audio comparison commands.

The SP-16 source build, version **0.4.4-sp16.37**, implements `sp16plugins` 0.2: `org.sixteen.screen/2` (dirty rectangles, coalesced `request_redraw`, and optional `clap.timer-support`), `clap.remote-controls` across all 18 six-encoder banks with `suggest_page`, and paired Motion X/Y touch-drag gestures, while keeping `org.sixteen.screen/1` beside it for v1 hosts. It also has `org.sixteen.transpose/1` for the host's track transpose. The page and the pad map for the MPC edition's host are left out of this build. The 780 × 285 Reverie panel sits between the
host's track header and its six-encoder strip on the 800 × 480 display.

In the track menu, choose **TRACK TYPE → PLUGIN → SELECT PLUGIN → hdslave
Reverie → OPEN UI**. The three tabs beneath the upper-right patch selector show
the desktop panel in pairs. **Perform** opens Chords and Motion, **Synth** opens
Oscillators and Filter, and **Output** opens Amplitude and Effects. Tap a section
heading to focus its six encoders, or tap a bank to select it directly. Turning
the selector steps through banks. Pressing it advances to the next section.

| Page | Banks |
| --- | --- |
| Chords | Progression, Feel, Mood |
| Motion | Path, Clock, X Routes, Y Routes |
| Osc | Morph, Osc 1, Osc 2, Voice |
| Filter | Response, Envelope |
| Amp | Envelope (with output volume), LFO |
| FX | Ensemble / Delay, Reverb, Phaser |

On **Perform → Chord pads → Progression**, encoder 1 selects a progression and encoder 6 selects **Prog Bank**. New tracks use **Original**, beginning with Velvet Night, Moonlit Two-Five and Sunday Sanctuary. Older SP-16 projects reopen on **Factory**. Latch is on the **Feel** bank. An active Mood overrides either bank with its sixteen chords and transposition. Set **Mood** to **Off** to return to the selected Prog.

**Pad Mode** plays a chord from each pad. Tap it to change to **Key Mode**, where every incoming note plays at its own
pitch and the chord pads wait. A host with `org.sixteen.transpose/1` can hand over the track's transpose. It moves the
chord's notes in Pad Mode, so the same pad keeps the same chord, and the key itself in Key Mode, by octaves back into the
MIDI range past either end. Notes that already sound keep their pitch, and the chord names stay in the plug-in's own
**Key**. A project or a sound does not store the value.

Touch and hold a chord or lift to audition it. The pad goes amber and the
keyboard highlights the sounding notes. Drag the globe on Motion to set X/Y.
Tap the patch name in the upper right to browse all 25 factory sounds. Its
arrows load the previous or next sound. An asterisk marks edits to a known factory sound. A recalled patch with no
matching factory sound is labeled **Custom sound**. Choosing a sound keeps the
progression, key, voicing and other chord settings. On a sound change old chord
gates release and their effects can ring out. A short output fade smooths the
change. Play the pad again to hear the new sound.

The bottom row contains Undertow Wah, Opal Rain, Lantern Ferry, Cinder Cello
and Cloud Loom. These sounds also appear in the host’s **PRESETS** list. Tap
**Output → Phaser** to edit the stereo phaser.
Undertow Wah sweeps a low Choir and Hollow Pulse through an envelope-driven phaser.
For its reference chord, select the Factory bank and Bow and Gourd in D with Quartal voicing, a 30 ms
strum, 5% Humanize and 70% Bass, then hold pad 3 for about 0.7 seconds.

Use DriftOS's **SCALE** pad mode with Chromatic, Key Shift 0 and the default
window to play Reverie from the physical pads. This sends notes 60–75. Each
physical pad plays the onscreen chord or lift with the same number and the same
octave. Direct CLAP notes 36–51 also address chords 1–8 and lifts 1–8 at their
programmed octave. In standard Play mode the physical pads play their corresponding tracks.

### Build and check the SP-16 CLAP

Generate the art on the Mac and run `make sp16` in the SP-16 toolchain
image. The voicing generator uses the MPC build's AArch64 flags to preserve
the table across the two builds.

```sh
PYTHONDONTWRITEBYTECODE=1 uv run --script tools/bake_sp16_art.py
docker --context colima run --rm -v "$PWD:/work" -w /work --ulimit stack=268435456 \
    sp16-toolchain:gcc11-egl sh -ec '
        make sp16 build/sp16-test-arm
        sp16-check-glibc build/Reverie-sp16.clap
        qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot build/sp16-test-arm build/Reverie-sp16.clap
    '
```

The build output is `build/Reverie-sp16.clap`. On the USB
stick it is `Plugins/Reverie.clap`, in the plug-in folder every app on the stick
shares. The ARMv7
candidate passed the screen and audio smoke test under QEMU and the glibc
2.13 check. freesp16's Linux host opened the native preview build on
`40747ce` and exercised the touchscreen, encoders and sound selection. Unit
playback and real-time CPU load remain unverified.

The 0.4.4-sp16.22 source build tracks overlapping strikes of the same pad by CLAP note ID, so either strike can be released or choked independently.

To create a stick ZIP after building, use a local [sp16plugins checkout](https://github.com/hdslave/sp16plugins).
The ZIP holds what is dragged into the stick's `Plugins` folder: `Reverie.clap`, and the `Reverie` folder with the [SP-16 guide](docs/sp16-guide.md), the illustrated controls and the licenses in `docs/`.

```sh
tools/package-sp16.sh /path/to/sp16plugins build/Reverie-sp16.clap build/Reverie-0.4.4-sp16.37-SP-16.zip
```

## Sounds

The AArch64 development build exposes the first 20 sounds. The SP-16 build adds Undertow Wah, Opal Rain, Lantern Ferry, Cinder Cello and Cloud Loom for 25 total. Each sound keeps the chord settings. Factory sounds are levelled to about -19 dBFS RMS for a held chord (Crystal Harp, a pluck, lower).

Reverie (the default), Velvet Nebula, Glass Cathedral, Choir of Moons, Silk Strings, Aurora Drift, Celestial Keys,
Deep Ocean, Starfield, Lo-Fi Dream, Gospel Glow, Breath of Angels, Velour Swell, Crystal Harp, Dark Matter, Sunrise
Bloom, Ethereal Vox, Mystic Reed, Polar Lights, Satin Keys.

## Cost

### Loading on the SP-16 in 0.4.4-sp16.37

The plug-in builds its wavetables when a host first creates it. On the SP-16 that was nearly all of its loading time:
the unit's math library (glibc 2.13) takes thousands of instructions for many sines, powers and exponentials, and the
construction asked for the same ones again at every frame and pitch band. Each is now worked out once. The FFT also
shares one table of factors, skips the passes over empty bins and joins the others two at a time.

| Under Cortex-A9 QEMU | 0.4.4-sp16.36 | 0.4.4-sp16.37 |
| --- | ---: | ---: |
| Guest instructions for the wavetables | 1,261.8 million | 108.9 million |
| DriftOS checks the plug-in (one process, emulated time) | 2.6 s | 0.3 s |
| First DriftOS start, which checks all 22 plug-ins (emulated time) | 4.9–5.2 s | 2.5–3.0 s |

Every wavetable sample and its place in memory are the same, which `make test-sp16-wave-level` now checks. All 85
reference audio hashes, the panel pictures and the guest instructions of every measured callback are unchanged.
The table code changed size and moved some of the audio code behind it, so the placed audio functions have a new order.
In the cache model block 128 of the burst, dense and offset strikes now has 244, 291 and 315 instruction misses, against
253, 284 and 311 before, and no more data misses.

The emulated times come from a model of the unit's processor and stick, not from an SP-16.

The SHA-256 of the 0.4.4-sp16.37 CLAP is `c0deea351a50b329d62a615ce1fecc0879c76c2ab0087657ad1f663ccde4cd59`.

### Chord changes and sustained load in 0.4.4-sp16.36

The SP-16 build keeps the 16 voices, note fades and presets from 0.4.4-sp16.35.
It reuses Motion calculations across voices, mixes four unison streams at a time and
reads the same wavetable samples from a new layout. It also does less work when a
chord replaces existing notes and when the reverb crosses a delay buffer boundary.

Under Cortex-A9 QEMU, all 25 factory presets used fewer guest ARM instructions in
the five-pad test with Strum at zero. The average fell by 5.2–13.2% and the
peak by 4.9–12.7%. The table shows the five presets with the highest previous average.

| Preset | Mean in .35 | Mean in .36 | Peak in .35 | Peak in .36 |
| --- | ---: | ---: | ---: | ---: |
| Velvet Nebula | 162,939 | 152,444 | 249,312 | 236,161 |
| Polar Lights | 161,566 | 147,830 | 244,146 | 228,342 |
| Silk Strings | 156,938 | 146,454 | 238,971 | 225,856 |
| Velour Swell | 156,905 | 146,444 | 238,950 | 225,862 |
| Sunrise Bloom | 155,041 | 139,825 | 243,424 | 217,052 |

All 18 standard workloads improved in both average and peak count. On the extended
chord passage, the peak of the 64 follow-up callbacks fell from 311,435 to 285,926.
The stress test below counts 311 full callbacks per scene, including the first.
The eight-call column is the highest sum over eight consecutive callbacks.

| Scene | Peak in .35 | Peak in .36 | Eight calls in .35 | Eight calls in .36 |
| --- | ---: | ---: | ---: | ---: |
| Repeated five-pad changes | 285,677 | 263,693 | 1,886,440 | 1,739,145 |
| Polar Lights, repeated changes | 266,718 | 249,099 | 1,754,468 | 1,623,436 |
| Motion double strike | 384,662 | 350,811 | 1,787,382 | 1,623,999 |
| Motion retrigger | 353,434 | 300,331 | 1,924,637 | 1,641,988 |
| Rapid preset changes | 477,994 | 471,980 | 3,693,632 | 3,648,756 |

The cache model below counts distinct data lines, L1 data misses, L1 instruction
misses and guest instructions in block 128, in that order. Each row compares the
same stack placement. The model uses separate 32 KiB, four-way caches with 32-byte lines.

| Scene and stack | 0.4.4-sp16.35 | 0.4.4-sp16.36 |
| --- | ---: | ---: |
| Burst, short | 2,828 / 3,982 / 287 / 252,493 | 2,818 / 3,838 / 253 / 231,538 |
| Dense strike, short | 2,758 / 4,644 / 340 / 283,389 | 2,746 / 4,586 / 284 / 262,925 |
| Offset strike, short | 2,733 / 4,473 / 356 / 261,694 | 2,719 / 4,235 / 311 / 241,731 |
| Burst, long | 2,828 / 3,988 / 287 / 252,493 | 2,818 / 3,819 / 253 / 231,538 |
| Dense strike, long | 2,758 / 4,632 / 340 / 283,389 | 2,746 / 4,586 / 284 / 262,925 |
| Offset strike, long | 2,733 / 4,429 / 356 / 261,694 | 2,719 / 4,229 / 311 / 241,731 |

The fixtures process up to 64 frames at 44.1 kHz. The preset comparison excludes the first 48 callbacks.
All 85 reference audio hashes matched, as did the stereo output of each paired
stress test. Saved state matched in both directions for all 25 presets.
These offline counts cannot establish playback headroom or freedom from dropouts
on a physical SP-16. [Test commands and implementation notes](docs/sp16-software-map.md#reproduce-the-comparison)

| ARMv7 build | SHA-256 of the CLAP |
| --- | --- |
| 0.4.4-sp16.35 | `4719381e27cd76222e8a96b8264f968f15a2a421de06964f62e8be6f4fd1dc08` |
| 0.4.4-sp16.36 | `2ea4daa822e6f8bd9bd428538d8db0f745bd99fe472eec268d9bc0f4ba5bbff9` |

### Voices that make room for each other in 0.4.4-sp16.35

With all 16 voices in use, a new note takes one over. Which one goes has not changed: the quietest note that is dying away, then the oldest one held. How it goes has.

- **The old notes leave as the new ones come.** Strum starts the notes of a chord one after another. Each old note now fades until the note that takes its voice begins, for up to 35 ms. The two never sound together, so this costs nothing extra.
- **By loudness.** With Strum at 0, a note as loud as the loudest one fades out in 8.7 ms, a quieter one faster. 0.4.4-sp16.32 faded every note in 5.8 ms, and the released 0.4.4-sp16.29 in 0.7 ms. When 16 notes are fading already, one that has barely begun, 54 dB below full level, stops at once.
- **An old note never outlasts itself.** A choke, All Sound Off, a short Release or a short pluck ends it as fast as if nothing had taken its voice. It also keeps its own Unison when the new chord comes with another setting.
- **Tails ring out.** A tail ends when it has faded by itself, or when a new note needs its voice.
- **Held notes with nothing left.** With Sustain at 0 (Crystal Harp) a held note ends up silent. It stays held and comes back when Sustain is raised, but the audio thread no longer renders it, and the effects can sleep under it.
- **Effects.** Once no note is left to hear and the output is under -96 dBFS, Reverie waits half a second, plus the delay time when the delay is on, fades the rest out over 23 ms and sleeps. It used to wait four seconds below -114 dBFS. With Volume under a tenth it still does, so a tail hidden by the knob is there when it comes back up. The wait then starts afresh, so echoes further apart than that are not lost.
- **Faster mixing from a chord on.** Voices share a filter in pairs from two voices on, and whole control ticks are mixed voice by voice from four. Both used to need 16. The samples are the same.
- **A new order of the audio functions in memory.** Three chord strikes take 19 to 25% fewer modeled instruction-cache misses with it, and about as many data misses.

The MPC edition is unchanged.

| Playing | Mean, .29 | Mean, .32 | Mean, .35 | Peak, .29 | Peak, .32 | Peak, .35 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| One chord held (Crystal Harp) | 90,882 | 78,751 | 67,076 | 91,708 | 79,498 | 74,737 |
| One chord let go and left to ring (Reverie) | 50,197 | 45,459 | 31,369 | 99,267 | 82,815 | 77,763 |
| Three pads, a change every second (Reverie) | 224,554 | 142,377 | 138,615 | 261,771 | 153,629 | 153,860 |
| Three pads, a change every half second (Velvet Nebula) | 292,125 | 157,438 | 156,783 | 336,131 | 176,325 | 174,526 |
| Three pads, a change every quarter second (Velvet Nebula) | 304,705 | 155,338 | 157,033 | 331,971 | 171,666 | 172,853 |
| Three pads, short stabs (Velvet Nebula) | 302,523 | 156,356 | 157,214 | 337,350 | 172,681 | 173,977 |

These are guest instructions for each 64-frame callback at 44.1 kHz under Cortex-A9 QEMU, without the first third of each run. The longer fades cost up to 1.1% in fast changes. In the 192 strikes of five chords (`--passage`) the mean rises by 2.7% to 187,515 and the peak by 1.3% to 311,435, and in the dense second strike (`hit-dense`) by 0.6% and 1.3%. The counts are not time, and this build has not run on an SP-16.

Of the 85 fingerprints 26 differ from 0.4.4-sp16.32. 25 of them play more than 16 voices. The other one, `sleep-wake`, renders the moment the effects go to sleep. All 25 factory sounds in the test give the same samples as in 0.4.4-sp16.29.

### Sixteen voices in 0.4.4-sp16.32

The SP-16 edition plays 16 voices in all, three to four chords. It had 24. The sounds release for seconds, so after about five chords all 24 were busy, most of them with tails, and every voice costs the same whether it is loud or nearly silent. The MPC edition keeps 24.

- **What stays the same.** Anything that needs no more than 16 voices gives the same samples as before, among them all 25 factory sounds in the fingerprint test. Notes are still taken in the same order: the quietest one dying away first, then the oldest one held.
- **What sounds different.** From the 17th voice on, a tail or a held note ends sooner than it did. 32 of the 82 earlier fingerprints play more than 16 voices and changed for that reason. No render differs before its 17th voice.
- **Notes leave without a click.** A note that is taken over fades out in 5.8 ms instead of 0.7 ms, because it is now louder when it goes. 0.4.4-sp16.35 replaces this fade.
- **The reverb comes to rest.** After Rev Size moved, also by picking another sound, the length of the reverb's lines stopped just short of its target. The feedback gains were then worked out again 2,756 times a second until the plug-in slept. The MPC edition does the same and keeps it, so that its samples stay as they are.

| Scene | Mean at `7e8af20` | Mean, .32 | Peak at `7e8af20` | Peak, .32 |
| --- | ---: | ---: | ---: | ---: |
| Chords over long releases (`tails-64`) | 178,652 | 138,046 | 226,973 | 190,101 |
| Five chords held, everything up (`worst`) | 223,695 | 161,797 | 226,395 | 163,458 |
| Dense second strike (`hit-dense`) | 224,868 | 163,592 | 343,096 | 279,886 |
| One held pad (`pad`) | 72,088 | 70,584 | 72,695 | 71,202 |
| 192 strikes of five chords (`--passage`) | 238,750 | 182,661 | 383,652 | 307,538 |

These are guest instructions for each 64-frame callback at 44.1 kHz under Cortex-A9 QEMU. In the last release, 0.4.4-sp16.29, `tails-64` takes 241,594 and peaks at 317,508. All 18 workloads and all 25 factory sounds under full load (`--presets`) use fewer instructions in the mean and at the peak. For the factory sounds the means fall by 24% to 29% and the peaks by 18% to 21%. The counts are not time, and this build has not run on an SP-16.

### Callback performance in 0.4.4-sp16.31

Every factory sound costs less, and every sample stays the same.

- Oscillators with one, two or three unison streams render four samples at a time with the stereo mix and the wave morph in registers. Each stream used to load and store the mix, and the morph went through a buffer.
- Band-pass and high-pass voices are filtered in pairs, as the low-pass ones already were.
- The paired LP24 filter keeps all its coefficients in registers.
- The audio functions have a new order in memory. Twelve candidates from a search over recorded instruction and data traces were built and measured.

Oscillators with four streams keep their kernel.

The table is the output of `tools/bench-sp16.sh --presets`. Each sound fills its 24 voices with five chords, then takes nine more five-chord strikes, every other one off the control grid. The bench counts the 642 callbacks after the warm-up and fails when the two builds differ in one sample. It ran at 44.1 kHz with 64-frame blocks under Cortex-A9 QEMU. The builds are the released 0.4.4-sp16.29 (`c709565ba14be4410090e5bd5b84f3392781994c750b457cb2a66b4f11cf37f2`), the last .30 source at `88010e2` (`37051f5e1e39141b1b7e7c65f1dc78fdf6282a3dd03feba7e1afc926aba1845e`) and this version (`b65d202c2dc356042ef5cce0e7c7779187f9a12df90acf6f3dfbb81dfd3ec4d4`). The columns give guest instructions per callback.

| Sound | Peak, .29 | Peak, .30 | Peak, .31 | Mean, .30 | Mean, .31 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Velvet Nebula | 448,265 | 362,525 | 347,100 | 241,472 | 227,764 |
| Polar Lights | 426,598 | 349,419 | 337,728 | 235,561 | 224,266 |
| Silk Strings | 419,014 | 342,703 | 331,012 | 230,364 | 219,069 |
| Velour Swell | 418,972 | 342,674 | 330,983 | 230,304 | 219,056 |
| Sunrise Bloom | 417,969 | 340,614 | 328,495 | 230,456 | 217,820 |
| Aurora Drift | 411,513 | 328,596 | 313,499 | 218,855 | 205,058 |
| Dark Matter | 399,961 | 324,178 | 312,147 | 219,590 | 207,049 |
| Lantern Ferry | 363,805 | 309,281 | 304,628 | 209,570 | 203,620 |
| Ethereal Vox | 374,127 | 310,295 | 301,285 | 209,703 | 201,053 |
| Deep Ocean | 376,850 | 309,733 | 299,967 | 213,304 | 203,119 |
| Cloud Loom | 389,321 | 333,158 | 299,544 | 231,559 | 204,509 |
| Breath of Angels | 384,440 | 309,547 | 297,428 | 209,025 | 196,389 |
| Reverie | 384,337 | 309,446 | 297,327 | 208,918 | 196,282 |
| Choir of Moons | 382,083 | 308,373 | 296,758 | 207,619 | 195,553 |
| Starfield | 369,357 | 303,035 | 294,663 | 208,774 | 198,805 |
| Undertow Wah | 351,039 | 297,163 | 292,674 | 204,651 | 198,791 |
| Gospel Glow | 378,067 | 303,646 | 291,531 | 203,627 | 190,991 |
| Glass Cathedral | 355,016 | 289,676 | 281,291 | 197,896 | 187,674 |
| Mystic Reed | 353,177 | 289,271 | 280,884 | 197,898 | 187,675 |
| Satin Keys | 348,524 | 283,489 | 275,082 | 191,758 | 181,534 |
| Opal Rain | 330,880 | 279,310 | 274,821 | 199,083 | 193,224 |
| Cinder Cello | 352,571 | 306,555 | 270,859 | 212,965 | 182,630 |
| Crystal Harp | 327,243 | 273,381 | 267,480 | 188,377 | 180,702 |
| Celestial Keys | 324,543 | 270,557 | 264,656 | 186,423 | 178,749 |
| Lo-Fi Dream | 318,792 | 266,403 | 260,529 | 181,203 | 173,528 |

Against .30 the means fall by 2.8% to 14.2% and the peaks by 1.5% to 11.6%. Against .29 the peaks fall by 16% to 24%. Cinder Cello and Cloud Loom gain the most because they use the band-pass and high-pass filters. Mean and peak also fall in all 17 workloads, by 0.2% to 6.3%, and the peak of the separate 192-chord passage falls from 390,710 to 389,789.

At callback 128 the cache model of `--cache` reports:

| Chord | Guest instructions | Data misses, short stack | Data misses, long stack | Instruction misses |
| --- | ---: | ---: | ---: | ---: |
| Burst | 321,025 → 320,146 | 5,035 → 5,022 | 5,047 → 5,039 | 335 → 257 |
| Dense second strike | 353,304 → 352,115 | 6,150 → 6,128 | 6,129 → 6,110 | 404 → 309 |
| Offset strike | 324,662 → 323,619 | 5,630 → 5,628 | 5,633 → 5,629 | 382 → 324 |

These are instruction counts and a cache model, not time. No build of .31 has run on an SP-16. Callback duration and the crackle reported with some sounds still need testing there.

The 81 earlier fingerprints kept their hashes, and the new `unit-streams` scene took its hash from the .30 build. The static panel pictures are the same too.

Version .30 was not released. Three builds carry that number, `f4e6a85dd808333549abf0097c9c1f07faac1e64805d625d7da63e78ac51110e`, `68f8e68e1f18bcf3c3e8eb45c9ca3101ce3ef38e74dde97de655ca9a0f903144` and `37051f5e1e39141b1b7e7c65f1dc78fdf6282a3dd03feba7e1afc926aba1845e`, so check a file by its digest.

### Callback performance in 0.4.4-sp16.30

The ARMv7 build reuses pan gains across short parameter spans, advances reverb modulation in groups of four when dry, and staggers the reverb buffers and wavetable bands in memory. The buffers are laid out during preparation. Their usable lengths, oscillator samples and delay taps stay the same.

The table compares the earlier .30 source build at `8453318` with the .30 release candidate (`68f8e68e1f18bcf3c3e8eb45c9ca3101ce3ef38e74dde97de655ca9a0f903144`). The repository’s `tools/bench-sp16.sh` benchmark uses Cortex-A9 QEMU at 44.1 kHz with 64-frame blocks. All 17 workloads kept their audio hashes and used fewer guest instructions at the peak.

| Workload | Peak guest instructions at `8453318` | Release candidate |
| --- | ---: | ---: |
| Repeated parameter every frame | 597,712 | 273,851 |
| Repeated parameter every two frames | 426,928 | 270,492 |
| Dense second strike | 360,817 | 353,260 |
| Offset strike | 336,688 | 324,638 |
| Burst | 327,351 | 321,001 |
| Separate 192-chord passage | 401,805 | 390,666 |

The split tests repeat the same parameter value. Use `--passage` for the 3,467-block chord sequence and `--cache` for the two stack layouts at callback 128. Compared with `8453318`, modeled data misses fell on the dense and offset strikes in both layouts. Burst misses rose from 5,020 to 5,024 and 5,044. These counts vary with memory placement. Actual callback duration and playback under load still need testing on the SP-16.

### Wavetable placement in the earlier .30 source build

The ARMv7 build interleaves short and long pitch bands in memory so that busy oscillators compete for fewer of the same Cortex-A9 cache sets. This costs 768 extra bytes once for the shared bank. The 360 segments still contain the same samples and wrap pairs. The audio thread looks them up in pitch order and does the same arithmetic.

The table compares the last local build before the reverb and mixer changes (`5dcdfebc35e626fe329b4ead52f22c7a45ea78d5205b39d9a34594a24c83111c`) with the earlier .30 source build (`f4e6a85dd808333549abf0097c9c1f07faac1e64805d625d7da63e78ac51110e`). It shows Cortex-A9 QEMU guest instructions and modeled L1 misses at callback 128 after 80 warm-up callbacks. The instruction savings come from the audio changes in the next section. The new layout keeps those counts and reduces data misses on both test stacks.

| Chord | Guest instructions | Data misses, short stack | Data misses, long stack | Instruction misses |
| --- | ---: | ---: | ---: | ---: |
| Burst | 339,565 → 327,351 | 5,283 → 5,020 | 5,344 → 5,020 | 283 → 256 |
| Dense second strike | 373,846 → 360,817 | 6,197 → 6,147 | 6,218 → 6,156 | 332 → 330 |
| Offset strike | 348,698 → 336,688 | 5,792 → 5,700 | 5,803 → 5,711 | 388 → 377 |

The dense strike touched 3,034 distinct data lines, up one. The extra line came from read-only constants. With 1,024 lines in the model, at least 2,010 of those lines must miss. All three chords still improved when the traces were replayed at both matching 4 KiB page positions against the stack. Results vary with placement. At one position the held pad, layered patch and storm had 81, 45 and 11 more data misses respectively.

In 24 pad replays using DriftOS note events, stereo samples matched exactly and all 19,290 callbacks used fewer instructions. Over the separate 3,467-block chord passage, the peak fell from 414,172 to 401,805. For comparison, the packaged 0.4.4-sp16.29 peaked at 423,594. After warm-up the passage averaged 3,751 modeled data misses per callback, down from 3,786, though individual blocks went up or down. A physical SP-16 has not been timed or checked for audible crackle.

The full change since `sp16-screen` commit `a5485f8` has a different instruction-cache trade-off. Against that build (`f0d193422e6202f6e2481754bff8c8e46908c4b30df05b471ece827d091344b6`), mean and peak guest instructions fell in all 17 workloads. The passage peak fell from 417,020 to 401,805. Across the 3,387 warmed callbacks, average data misses fell from 4,933 to 3,751 while instruction misses rose from 14.8 to 17.9. On the burst, dense and offset strikes, instruction misses rose from 201 to 256, 246 to 330 and 293 to 377 respectively.

The ARM test compares dense strummed chords, releases and voice steals at 32, 37, 48 and 64 frames per callback against a 16-frame reference. The 16-frame calls force the engine to mix one control tick at a time. Both channels must match bit for bit at every sample.

### SP-16 reverb, Motion, control tick and pair-mixer instruction trims

Seven bit-exact trims to the ARMv7 audio path, none of which changes a parameter, a sound or the panel. The reverb's feedback writes compute their four addresses in one vector and keep the line-modulation and tap registers resident across the span instead of through a stack array, and its shimmer test is hoisted out of the sample loop. Motion shapes and the phaser's LFO use the short sine reduction (their phases are never negative), which also shrinks `sharedMotionPoint` by about 2 KiB. In `Engine::control`, both oscillators' wave position, frame and morph step are worked out in one 2-lane NEON pass; the band level reads the highest unison increment's bits directly; the filter coefficients no longer bounce through the stack; and the two newest-voice telemetry blocks are one. The paired low-pass mixer builds its coefficient vectors from duplicated loads and reads both voices' samples straight into one register, and the paired air ramp does the same. The first oscillator of a paired four-stream voice stores its product instead of adding to a cleared buffer, which moved that clear into the other branch. A new note draws its eight phases and wobbles in two four-lane batches. The 26 placed audio functions then received a new order from 21,759 orders replayed through the 13 recorded data and instruction traces.

Against the previous local build (`5dcdfebc35e626fe329b4ead52f22c7a45ea78d5205b39d9a34594a24c83111c`), this candidate (`56b3b9d7bffd7cff32b8b118a01672f2431a29d360c5d6ab353453785b8805f0`) rendered identical stereo samples across all 81 fingerprints and all 123 A/B scenes (beat-synced retrigger, LFO wrap, strum, phaser and release at block sizes 16–256 included). The reverb tests with flush-to-zero off and on, the wave-level tests in all eight ARM floating-point modes, `sp16-check-glibc` (`<= 2.13`), ten static panel captures and the `sp16plugins-check --unit` conformance report all matched. Five mutations of the new fast paths (reverb write shift, Motion orbit, NEON wave position, paired-oscillator store, NEON wobble draw) each failed the fingerprints.

Mean and peak Cortex-A9 QEMU guest instructions fell on all 17 workloads: means by 1.20% (`split-1f`) to 3.96% (`burst`) and peaks by 1.19% to 3.91%. In the burst the peak fell from 339,565 to 327,351, in the dense second strike from 373,846 to 360,817, in the offset strike from 348,698 to 336,688, and the held default pad from 76,882.9 to 75,051.7 on average. Every one of the 3,467 blocks of the 192-chord passage fell (the worst by 2,068); the mean fell from 260,108.9 to 250,065.7 and the 64 follow-up strikes peaked at 401,805 instead of 414,172 (p95 397,919 against 410,266).

At callback 128, this intermediate build raised modeled data misses in nine of ten scenes on the short stack layout. The burst went from 5,283 to 5,539 misses, the dense second strike from 6,197 to 6,261 and the offset strike from 5,792 to 5,796. The smaller binary also changed where QEMU mapped the data. Replaying both traces at matching 4 KiB page positions against the stack gave mixed results. At one position the three counts rose by 47, 49 and 52. At the other the burst rose by 5 while the dense and offset strikes fell by 49 and 26. The wavetable change above addresses those conflicts.

### SP-16 voice-major rendering and code order

When at least 16 voices (four since 0.4.4-sp16.35) hold steady across two to four whole 16-sample ticks (no moving knobs, no voice that may end or let go early, and nearest-rounding NEON active), the ARMv7 renderer mixes those ticks one voice pair at a time instead of tick by tick. Each tick still reads the samples it needs. Processing consecutive ticks for the same voices helps their state and wavetable rows stay in cache. The effects then run in tick order. Clocks, steal fades (at most two ticks, up to 96 since 0.4.4-sp16.35), newest-voice tracking, random draws and per-tick Motion caches are resolved in tick order so every sample adds the exact same floats in the exact same order. Keeping the control tick's tail inside `tick()`, using 32-bit Motion readiness words, storing active voice indices densely, and moving `advanceClocks()` out of line keep the `.clap` at 3,730,316 bytes and eliminate the light-patch and split-callback regressions of the initial voice-major trial. The 26 placed audio functions received a new order chosen from 10,509 evaluated orders by replaying 13 recorded data and instruction traces through the cache model; the rebuilt binary matched every predicted count on all 13 runs.

Against the previous build (`565b011d6e44a56025c5c948c7588faf84b407bb5a8152981757dbb8d9790967`), this candidate (`5dcdfebc35e626fe329b4ead52f22c7a45ea78d5205b39d9a34594a24c83111c`) rendered identical stereo samples across all 81 fingerprints (factory presets and block sizes included) and 123 A/B scenes (including beat-synced retrigger, LFO wrap, strum, phaser and release across block sizes 16–256). The reverb and wave-level tests, `sp16-check-glibc` (`<= 2.13`), ten static panel captures and the `sp16plugins-check --unit` conformance report all matched. Mean Cortex-A9 QEMU guest instructions fell on all 17 workloads (−0.09% to −0.70%, including `pad` and all six unchanged-parameter splits `split-1f` through `split-15f`), and peaks fell on 15 of 17; `hit-offset` peak rose by 432 (+0.12%, 348,266 → 348,698) and `hit-dense` peak rose by 710 (+0.19%, 373,136 → 373,846). On the 3,467-block 192-chord passage, 3,325 callbacks fell, the mean fell from 261,413.0 to 260,108.9, the 64-follow-up p95 fell from 410,310 to 410,266, and the follow-up peak rose by 81 from 414,091 to 414,172.

Modeled L1 data misses fell across all ten unit scenes at callback 128. On the dense second strike, data misses fell from 6,758 to 6,197 on the short stack layout and from 6,762 to 6,218 on the long one (−8.3% / −8.0%), instruction misses rose from 211 to 332, and distinct data lines rose from 2,963 to 3,033 (minimum 2,009 fills in a 1,024-line cache). In the burst, instructions fell from 340,361 to 339,565, data misses fell from 6,769 to 5,283 (short) and from 6,755 to 5,344 (long, −22.0% / −20.9%), instruction misses rose from 186 to 283, and distinct data lines rose from 2,925/2,927 to 3,064/3,066. In the offset strike, data misses fell from 6,681 to 5,792 (short) and from 6,677 to 5,803 (long, −13.3% / −13.1%), instruction misses rose from 270 to 388, and distinct data lines rose from 2,974 to 3,077. On `pad` and `automation`, data misses fell (772 → 711 and 2,751 → 2,708) with 0 instruction misses on both. A physical SP-16 has not been timed, and the crackle has not been listened to on one.

### SP-16 note-on copies and code order

The ARMv7 note-on handler no longer clears its Chord Glide list through libc. Every entry is written before it is read, so the list starts uninitialized. A stolen voice's 176-byte render state now moves to its steal fade with two NEON block transfers instead of a call to `memcpy`. Both edits change the size of the note-on handler, so the order of the placed audio functions was chosen again. Recorded data and instruction traces of 13 measured callbacks were replayed through the same cache model. Every order that was rebuilt matched its replay exactly.

Against the previous build (`2d1cc0f94c3c5750b60ef28a6d6edab26417d30d8a9165dd309a6fb074b340e8`), this candidate (`565b011d6e44a56025c5c948c7588faf84b407bb5a8152981757dbb8d9790967`) rendered the same stereo samples in every scene. The full fingerprint list (factory presets included), the reverb and wave-level tests, the ten panel captures and the conformance report all matched. Mean guest instructions fell in 7 of the 17 benchmarks and peaks fell in 6. The other workloads stayed level and none rose. In the passage, the 64 follow-up strikes peaked at 414,091 instead of 415,970. 204 of the 3,467 blocks fell, and the other 3,263, which start no notes, stayed level.

On the dense second strike, instructions fell from 375,065 to 373,136. Modeled L1 data misses fell from 6,769 to 6,758 on the short stack layout and from 6,772 to 6,762 on the long one. Instruction misses fell from 242 to 211. In the burst, data misses fell from 6,778 to 6,769 and from 6,763 to 6,755. In the offset strike they fell from 6,700 to 6,681 and from 6,696 to 6,677. At callback 128 of ten unit scenes, no data-miss or instruction-miss count rose. `hit-default` touches one more data line: the handler's constants now occupy two lines, where the shared libc stub took one. Its data misses still fell, by 11. A glide list filled with a nonzero pattern left all 81 fingerprints unchanged, while copying 21 or 16 of the 22 doublewords failed 13. A physical SP-16 has not been timed, and the change has not been listened to on one.

### SP-16 pan rows, gain interleave and diffuser coefficient

The ARMv7 renderer doubled the stereo pan lookup cache from 16 entries to 32. It still has storage for 48 rows. On dense chord hits the smaller cache evicted rows that the next voices needed again, and those rows were rebuilt in new slots. The four-stream renderer now interleaves its left and right stream gains with one in-place VZIP. The reverb diffusers read their coefficient from padding in the reverb object, set when the effect is prepared. As a literal in the code, it sat on a line in the same cache set as the wavetables, so it was fetched again every callback.

Against the previous build (`f0d193422e6202f6e2481754bff8c8e46908c4b30df05b471ece827d091344b6`), this candidate (`2d1cc0f94c3c5750b60ef28a6d6edab26417d30d8a9165dd309a6fb074b340e8`) lowers mean and peak Cortex-A9 QEMU guest instructions in 13 of the 17 benchmarks. `pad`, `layered` and `hit-default` stay level, and `split-7f` keeps its 350,730 peak while its mean falls. No count rose, and every scene rendered the same stereo samples. Every block of the 3,467-block passage improved, by at least 144 instructions, with the 64 follow-up strikes peaking at 415,970 instead of 417,020. The full fingerprint list, factory presets included, and the ten panel captures matched the previous build. The 24 pad replays were not run for this build.

On both stack layouts the dense second strike fell from 378,137 to 375,065 instructions and from 246 to 242 modeled L1 instruction misses. Data misses fell from 6,835 to 6,769 on the short layout and from 6,836 to 6,772 on the long one. Distinct data lines fell from 2,977 to 2,963, so at least 1,939 fills are needed with 1,024 resident lines. In the burst, data misses fell from 6,866 to 6,778 and from 6,851 to 6,763, and in the offset strike from 6,710 to 6,700 and from 6,706 to 6,696. A physical SP-16 has not been timed, and the change has not been listened to on one.

### SP-16 paired voice buffers

When two voices share the low-pass mixer, the ARMv7 renderer now clears their temporary stereo buffer eight frames at a time using 32-byte NEON stores. When an event splits a tick, the second voice still starts immediately after the first voice's samples. The final store can extend into unused space in the buffer. A check at every span length from 1 through 16 found both guard regions intact.

At eight pad strikes per second, the peak fell from 216,792 Cortex-A9 QEMU guest instructions in the previous build (`4fa93fd5ef46e8bde59ef963172f8147761bbb49b3028148c06330d56db11402`) to 215,208 in this candidate (`f0d193422e6202f6e2481754bff8c8e46908c4b30df05b471ece827d091344b6`). All 19,290 blocks in the 24 pad replays produced identical stereo samples. Counts fell on 10,597 blocks and stayed level on 8,693. Mean and peak counts fell in 11 of 17 benchmarks and stayed level in six. Every block of the 3,467-block passage improved. The peak over 64 follow-up strikes fell from 418,352 to 417,020.

On the dense second strike, instructions fell from 380,280 to 378,137. Modeled L1 data misses held at 6,835 on the short stack layout and fell from 6,838 to 6,836 on the long one. Both builds touched 2,977 data lines, requiring at least 1,953 fills with 1,024 resident lines. Instruction misses rose from 241 to 246. At the repeated pad peak, data misses rose from 2,625 to 2,631 and from 2,621 to 2,636. Device timing and listening still need a hardware run.

### SP-16 oscillator interpolation and detuning

The ARMv7 oscillator keeps interpolation in the same NEON register through the morph multiply, reads spread and frequency from scalar lanes and loads the detuning coefficients in one vector. The four-stream fallback no longer realigns the stack for its scalar gain buffer. Hardware pads skip the screen audition routine when no touch is pending or held.

At eight strikes per second the peak fell from 222,181 Cortex-A9 QEMU guest instructions in the previous build (`1e539b0d7f76fa508316d24c7f40a89c1745885798a5fab85e517385cc7fdd9b`) to 216,792 in this candidate (`4fa93fd5ef46e8bde59ef963172f8147761bbb49b3028148c06330d56db11402`). All 19,290 blocks of the 24 pad replays used fewer instructions with identical stereo output. Mean and peak counts fell on all 17 benchmarks. Each of the 3,467 blocks in the extended passage improved, with the peak over 64 follow-up strikes down from 420,639 to 418,352.

On both stack layouts the dense second strike fell from 382,339 to 380,280 instructions and from 254 to 241 modeled L1 instruction misses. Data misses went from 6,836 to 6,835 on the short layout and held at 6,838 on the long layout. Both builds touched 2,977 data lines, requiring at least 1,953 fills with 1,024 resident lines. At the repeated pad peak, data misses fell from 2,646 to 2,625 on the short layout and from 2,631 to 2,621 on the long layout. These figures measure emulated work. The hardware deadline and listening test remain open.

### SP-16 oscillator ramps and LFO phase

The ARMv7 oscillator writes each full 16-sample morph ramp directly to its buffer in sample order. Each stereo store advances the output pointer by four frames. A voice's LFO can wrap at most once per control tick, so it can subtract one turn and use a shorter sine range reduction. The other sine inputs retain the general reduction.

Against the preceding build (`3b756b6af028d93718f15a006af2971ab05b90b92f8258e5e0273fc8df1774a7`), this candidate (`1e539b0d7f76fa508316d24c7f40a89c1745885798a5fab85e517385cc7fdd9b`) lowers the peak at eight pad strikes per second from 228,397 to 222,181 Cortex-A9 QEMU guest instructions. All 19,290 blocks in 24 pad replays used fewer instructions and rendered identical stereo samples. All 17 benchmarks improved in mean and peak. Every block of the 3,467-block passage improved, with the 64 follow-up strikes peaking at 420,639 instead of 422,601.

The dense second strike fell from 383,947 to 382,339 instructions on both stack layouts. Distinct data lines fell from 2,978 to 2,977, with a minimum of 1,953 fills in a 1,024-line cache. Modeled L1 data misses fell from 6,866 to 6,836 on the short layout and 6,838 on the long one. Instruction misses rose from 229 to 254. At the repeated pad peak, data misses rose from 2,635 to 2,646 on the short layout and fell from 2,645 to 2,631 on the long one. Hardware timing and listening remain open.

### SP-16 stereo mixing and Motion indexing

The ARMv7 oscillator now accumulates four frames in the registers used for the stereo load and store. The Motion table uses unsigned arithmetic for its triangular index. The Perform page draws its two-digit pad numbers without sixteen formatting calls per repaint.

Against the previous test build (`2aedb2d4219da4edb7261fb57999498ec8373dac4de11a5a3e731617d702cf63`), this local candidate (`3b756b6af028d93718f15a006af2971ab05b90b92f8258e5e0273fc8df1774a7`) cuts the peak at eight pad strikes per second from 230,965 to 228,397 Cortex-A9 QEMU guest instructions. All 17 benchmarks have lower average and peak counts. All 3,467 blocks of the 192-chord passage improve, with the 64 follow-up strikes peaking at 422,601 instead of 422,708.

The dense second strike falls from 384,036 to 383,947 instructions on both stack layouts. Both builds touch 2,978 distinct data lines and model 6,866 L1 data misses and 229 instruction misses on each layout. The minimum possible data fills are 1,954 with a 1,024-line cache. At the repeated pad peak, data misses change from 2,634 to 2,635 on the short layout and from 2,649 to 2,645 on the long one. Stereo samples matched throughout 24 replays. Timing and listening on a physical SP-16 remain open.

### SP-16 editor queue and oscillator drift

The next local build reserves room for both final Motion values and gesture ends. If a host stalls, the page can combine intermediate changes. If a new gesture cannot fit, it reports the latest values without opening a partial gesture. The ARM and native screen tests cover a stalled host, a one-event retry, closing mid-drag and another drag while the queue is full.

The empty callback skips queue writes and checks for page edits before exchanging flags. The oscillator pair reads drift depth from a scalar register. Against the first test build below, this build (`2aedb2d4219da4edb7261fb57999498ec8373dac4de11a5a3e731617d702cf63`) reduces the repeated pad peak from 231,076 to 230,965 guest instructions. The 64 follow-up strikes peak at 422,708, down from 422,854.

The dense second strike uses 384,036 instructions and 2,978 distinct data lines. Modeled L1 data misses fall from 6,870 to 6,866 on both stack layouts. Instruction misses rise from 226 to 229. The offset strike adds five data misses on each layout compared with the first pass. This remains a local test build pending timing and listening on the SP-16.

### First SP-16 oscillator and voice test build

On ARMv7 the oscillator computes four successive phases and their wavetable addresses together. Its stereo mix uses the existing gain registers. Four-stream voices and short event spans share one gain load between left and right. The default sound still uses 24 voices, 3 + 2 unison and the original release.

Against the .29 binary (`c709565ba14be4410090e5bd5b84f3392781994c750b457cb2a66b4f11cf37f2`), the test build (`6537e7baf989afe55786eff0f8600d52149f5c6bb0d14a4759eafe816ebf2cc5`) takes 231,076 guest instructions at the peak of eight repeated pad strikes, down from 261,316. The ARM regression in `tests/sp16.cpp` checks both channels at 44.1 kHz, 64 frames, with 86 blocks between presses and 52 blocks to release. Average and peak guest instructions fell in all 17 benchmark scenes. The peak across the 64 follow-up strikes fell from 423,594 to 422,854.

The dense second strike fell from 384,886 to 384,158 instructions. Both stack layouts still touch 2,979 distinct data lines. Modeled L1 data misses fell from 6,876 and 6,878 to 6,870 each. Instruction misses rose from 225 to 226. In the burst, data misses remained at 6,876 on the first layout and rose from 6,868 to 6,869 on the second. This is an unversioned test change. A physical SP-16 has not been timed or auditioned.

### Previous measurements

The SP-16 .29 source build adds the strum release described under STRUM. A note struck with Strum on is marked in a value the voice already keeps, and the notes let go before their turn fall with their chord in a pass of their own that runs only while there are any. That pass and the release's search stay out of line, outside the audio thread's placed code, whose order was searched again with `tools/sp16-code-order.sh`. Against .28 (`b7a32d49…`), 15 of the 17 benchmark scenes use 12 more guest instructions per 64-frame callback on average, and the default and cold chord hits 4 and 6 more: the control tick's test for such notes. Peaks rise by 12 to 66 instructions. The dense second strike uses 384,886 instructions, up from 384,820. It touches 2,979 distinct data lines, down from 2,984, with 6,876 and 6,878 modeled L1 data misses on the two stack layouts, down from 6,877 and 6,883, and 225 instruction misses, up from 219. Across the burst, dense-hit and offset-hit callbacks, data misses fall by 1 to 29 on both layouts and instruction misses rise by 1 to 6. Over 64 follow-up strikes the peak callback rises from 423,533 to 423,594 instructions. A physical SP-16 has not been timed, and the change has not been listened to on one.

The SP-16 .28 source build runs the ensemble's taps and the effects' control-tick sines in Cortex-A9 NEON, uses single NEON instructions where the compiler had emitted a scalar comparison a lane, clears short scratch buffers in line, takes the voices tied for a steal without searching again, and keeps the audio thread's functions together in an order that spreads one callback's code over the instruction cache. Against .27, the dense second-strike callback used 384,820 guest instructions, down from 413,251, and a held default pad averaged 84,370, down from 93,242. The second strike touched 2,984 distinct data lines, down from 2,989. Across two stack layouts its modeled L1 data misses fell by 36–38 and its instruction misses fell from 238 to 219. Average and peak guest instructions fell in all 17 benchmark scenes, and the peak across 64 follow-up strikes fell from 454,626 to 423,533. Physical SP-16 callback timing and audible crackling remain unmeasured. The tests use the emulated setup below. [What changed and how it was measured](docs/sp16-software-map.md#effect-control-vector-comparisons-and-code-placement)

The SP-16 .27 source build aligns the reverb feedback rings to Cortex-A9 cache lines and loads and stores each tap directly in a NEON lane. Against .26, the dense second-strike callback used 413,251 guest instructions, down from 416,770. It touched 2,989 distinct data lines, down from 2,996. Across two stack layouts, modeled L1 data misses fell by 63–68 and instruction misses rose by four. Peak guest instructions fell in all six unchanged-parameter workloads, and the peak across 64 follow-up strikes fell from 458,222 to 454,626. The tests use the emulated setup below.

The SP-16 .26 source build uses Cortex-A9 NEON to update the two oscillators' pitch drift together. It also caches the selected wavetable rows, reuses the rendered morph positions for the panel, and derives the reverb's individual ring cursors only when clearing unwritten samples.

Against the published .25, the dense two-strike callback fell from 420,047 to 416,770 guest instructions and a single replacement strike seven samples into the callback fell from 384,629 to 381,375. Modeled L1 instruction misses fell from 273 to 234 and from 313 to 288, respectively. L1 data misses shifted by at most 11 in the two chord-hit fixtures across two stack layouts. Peak instructions also fell across all six unchanged-parameter workloads and the 64-follow-up passage. The measurements use 44.1 kHz, 64-frame callbacks, Cortex-A9 QEMU, and separate 32 KiB four-way L1 caches with 32-byte lines.

Compared with the published SP-16 .24 binary, .25 used **40.5% fewer emulated Cortex-A9 instructions**
on a second five-chord strike during voice stealing (706,330 → 420,047). The callback touched 405 fewer
32-byte data lines and recorded 24.1% fewer modeled L1 data misses and 51.9% fewer instruction misses
in the short-stack test. All six unchanged-parameter workloads had lower peaks. On a 192-chord passage
the follow-up strike peak fell from 770,168 to 462,051 instructions. Physical SP-16 callback timing
and audible crackling remain unmeasured. [Release comparison](docs/sp16-software-map.md#sp-16-25-release-comparison)

Against the published sp16.22 build, sp16.23 used 6.7% fewer ARM instructions on a sustained 24-voice chord and 5.1% fewer in the peak callback when replacing five chords at once. The comparisons used 64-frame callbacks under Cortex-A9 emulation. [Benchmark and audio comparison](docs/sp16-software-map.md#further-reductions-against-sp1622)

After sp16.23, a moving panel frame costs about a third less. In a Cortex-A9 paint fixture (a key struck twice a second, a paint every 40 ms) live frames averaged 577,556 guest instructions, down from 913,433, and a frame after a selector turn 1,894,329, down from 2,429,058. All 76 paints of the comparison matched pixel for pixel, with the same dirty rectangles. The panel finds its changed rows sixteen pixels at a time instead of through the unit's byte-wise `memcmp`.

The SP-16 polyphony benchmark runs at 44.1 kHz in 64-frame callbacks. Against sp16.20, sp16.21 used 41% fewer Cortex-A9 guest instructions with 24 sustained voices and 41% fewer in the peak callback when five chords were replaced together. Hardware underrun rates for this release still need a unit comparison. [Measurements and reproduction steps](docs/sp16-software-map.md#measured-polyphony-cost)

Moving Perform frames in the Cortex-A9 renderer fixture averaged 842,629 guest instructions in 0.4.4-sp16.16, down from 1,616,041. All 421 reference frames matched pixel for pixel.

The sp16.18 ARMv7 build used 3,237 guest instructions per silent 128-frame block in the Cortex-A9 QEMU fixture, compared with 3,598 in 0.4.4-sp16.17. The fixture runs at 48 kHz.

Earlier AArch64 development fixture counts from `tools/bench.sh` use 128-frame blocks at 48 kHz. Estimated core share assumes one instruction per cycle on a 1.8 GHz Cortex-A55.

| Scene | Instructions | Share of one core |
|---|---|---|
| silent | 3,838 | 0.08 % |
| one chord held, default sound | 224,452 | 4.7 % |
| the progression played, releases overlapping | 284,996 | 5.9 % |
| worst: all 24 voices (five lifted Open chords), unison 4 + 4, LP 24, every effect up | 1,033,044 | 21.5 % |
| the same, its pads rotating every block so stolen voices keep fading beside the 24 | 1,076,805 | 22.4 % |

The page costs about 86,000 instructions a frame on CHORDS and 111,000 on MOTION while it moves (25 frames a
second, on Melodee's screen thread, not the audio one). The oscillators read each morph as one 128-bit load a sample
(the frame and its difference to the next, interleaved) and mix in stereo pairs with NEON; the filter runs both
channels in one register; air is one noise for every voice; the control work (envelopes, LFOs, Motion, the knobs'
smoothing) runs every 16 samples and only while something moves; silent, Reverie sleeps. Clearing the effects (All
Sound Off, which Melodee sends on all 16 channels at once, the host's reset, falling asleep) does no work on their
lines: a cleared line only forgets what it held, and until it has been written through again the few places each
block reads that were not written since are zeroed first.

## Building and testing

`./build.sh` builds `build/Reverie.clap` and runs the tests in a Linux arm64 container (Melodee's `melodee-builder`
image in the `colima-melodee` Docker context; start it with `colima start melodee`).

- `tests/host.cpp` loads the plug-in as a host does: ports, every parameter and its text, state, the sounds (and
  that they leave the chord section alone), every progression in every voicing and key (239,616 chords: each a sound
  chord, the third there, only the chord's own tones on pads 1-8 and one colour tone more on 9-16, no root in Rootless,
  no stray minor ninths, a bass line that does not jump), every chord name fitting its pad, the pad map Melodee reads, chords from the pads and banks,
  Melodee's on-on-off and same-sample strikes, strum, latch, sustain, Chord Glide, chokes and the channel modes
  (Reset All Controllers lifts the pedal), note-offs and chokes by note id, stolen voices fading without a step
  (at a block's start, twelve at once, a chord never taking its own notes, five chords on one sample taking the
  earliest one's), state recall across the Original, Factory and Mood banks, the effects cleared sounding exactly as
  wiped ones (and All Sound Off on 16 channels costing what one does), tuning at 44.1, 48 and 96 kHz, bounded output
  at every extreme, short notes, the first chord after reset, LP 24 mode changes, sleeping, and the page (it writes `build/screen-*.png`). It also checks the voicing table
  against the search, set by set.
- `tests/fingerprint.cpp` hashes every output sample over 52 scenes (`tests/fingerprint.txt`), including one in
  blocks of 1, 37, 128 and 4096 frames that must hash the same: the output does not depend on the host's blocks. A
  change meant to keep the sound must keep the hashes. Use `make fingerprint-update` for an intended sound change.
  The stored hashes are for AArch64. Compare ARMv7 hashes against a baseline built with the same ARMv7 toolchain and flags.
- `./build.sh sanitize`: the host tests against an AddressSanitizer and UBSan build.
- `tools/bench.sh`: the cost table above.
- `./build.sh render` then `build/render build/Reverie.clap OUT.wav PLAYLIST`: renders progressions and sounds for
  listening (see `tests/render.cpp` for the playlist's lines).

## Licence

The page uses Barlow SemiBold (SIL Open Font License, `licenses/OFL-barlow.txt`);
the CLAP headers are MIT (`third_party/clap/LICENSE`); `src/melodee_screen.h` is MIT;
the transpose extension header (`third_party/sp16plugins/sixteen/transpose.h`) is MIT (`licenses/MIT-sp16plugins.txt`).
