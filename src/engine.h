// Reverie's sound: chords from the pads, voiced (chords.h), each note a voice of two morphing wavetable oscillators
// (waves.h) with unison, drift and air, a stereo filter and two envelopes, an LFO, and Motion: an X / Y path that
// moves four destinations, each note of a chord at its own place on it. The voices sum into the effects (fx.h)
// and a soft limiter.
//
// Timing: everything that changes over time (envelopes, glides, LFOs, Motion, the smoothed knobs, the effects'
// controls) moves on a grid of 16-sample control ticks counted from activation, and a note starts on its own sample;
// so the output is the same whatever the host's block size. Strum and Humanize delay notes by whole ticks.
#pragma once

#include "chords.h"
#include "fx.h"
#include "params.h"
#include "voicings.h"
#include "waves.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(__aarch64__) || (defined(REVERIE_SP16) && defined(__ARM_NEON))
#include <arm_neon.h>
#endif

namespace reverie
{
#ifdef REVERIE_SP16
// Every voice costs the unit's audio thread the same, heard or not, and the long releases kept 24 of them busy.
constexpr int maxVoices = 16;
// With fewer voices, tails are taken while they are louder. As loud as the loudest voice, one fades over `stealTicks`
// control ticks (8.7 ms at 44.1 kHz); a quieter one takes fewer. One whose new note waits for its turn in a strum fades
// until then, `strumFade` (35 ms) at most: the two are never computed together. The other fades cost a voice each on
// top, so past `longFades` of them at once the next ones are short.
constexpr int stealTicks = 24, shortStealTicks = 2, strumFade = 96, longFades = 8;
constexpr int fadeSlots = 32; // pads struck a few milliseconds apart take more than one set of voices within a strum's fades
// With a fade for every voice already running, a note that has barely begun stops at once: 54 dB below full level.
constexpr float barelyBegun = 2e-3f;
#else
constexpr int maxVoices = 24;
constexpr int stealTicks = 2;
constexpr int fadeSlots = maxVoices;
#endif
constexpr int maxUnison = 4;
constexpr int maxStreams = 2 * maxUnison;
constexpr float outputGain = 2.15f; // a note's level before the chord's 1 / sqrt (notes): a full chord near -19 dBFS RMS

// What the page shows, written by the audio thread (relaxed atomics: a picture may mix two blocks).
struct Telemetry
{
    std::atomic<uint32_t> sounding { 0 };   // a bit a voice
    std::atomic<uint32_t> padsHeld { 0 };   // a bit a pad slot whose chord is held (or latched)
    std::atomic<int> lastSlot { -1 };       // the pad slot played last
    std::atomic<uint32_t> strikes { 0 };    // chords played (the page repaints when it moves)
    std::atomic<int> notes[maxVoices];
    std::atomic<float> levels[maxVoices], x[maxVoices], y[maxVoices];
    std::atomic<float> pathX { 0 }, pathY { 0 }; // where the path's own point is (index 0, no spread)
    std::atomic<float> morph[2];             // the newest voice's wave positions after modulation
    std::atomic<float> cutoff { 1000 };      // and its cutoff (Hz)
    std::atomic<float> ampEnv { 0 }, fltEnv { 0 };
    std::atomic<float> peak { 0 }; // the loudest sample since the tick before (post-limiter; the meter and tail lamp)
#ifdef REVERIE_SP16
    std::atomic<int> lastTranspose { 0 };    // the track transpose of the chord played last
#endif
    Telemetry()
    {
        for (int i = 0; i < maxVoices; ++i)
        {
            notes[i].store (-1, std::memory_order_relaxed);
            levels[i].store (0.0f, std::memory_order_relaxed);
            x[i].store (0.0f, std::memory_order_relaxed);
            y[i].store (0.0f, std::memory_order_relaxed);
        }
        morph[0].store (0.0f), morph[1].store (0.0f);
    }
};

struct Rng
{
    uint32_t s = 0x2545f491u;
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float unit() { return (float) (next() >> 8) * (1.0f / 16777216.0f); }
    // The top 24 bits are exactly representable. Scale them directly to [0, 2).
    float bipolar() { return (float) (next() >> 8) * (1.0f / 8388608.0f) - 1.0f; }
};

// The path a Motion shape draws, at phase t (cycles), in -1..1 each way.
inline void motionPoint (int shape, float t, float& px, float& py, [[maybe_unused]] uint32_t mode = 0)
{
    constexpr float tau = 6.2831853f;
    t -= fast::floorPhase (t);
    const float a = tau * t;
    switch (shape)
    {
        case Motion::orbit: px = fast::cos<true> (a), py = fast::sin<true> (a); break;
        case Motion::figure8: px = fast::sin<true> (a), py = 0.75f * fast::sin<true> (2.0f * a); break;
        case Motion::pendulum: px = fast::sin<true> (a), py = 1.25f * px * px - 0.65f; break;
        case Motion::spiral:
        {
            const float r = 0.15f + 0.85f * (1.0f - std::fabs (2.0f * t - 1.0f));
            px = r * fast::cos<true> (4.0f * a), py = r * fast::sin<true> (4.0f * a);
            break;
        }
        case Motion::wander:
            px = 0.55f * fast::sin<true> (a) + 0.3f * fast::sin<true> (3.0f * a + 1.3f) + 0.15f * fast::sin<true> (7.0f * a + 2.1f);
            py = 0.5f * fast::sin<true> (2.0f * a + 0.7f) + 0.35f * fast::sin<true> (5.0f * a + 2.9f) + 0.15f * fast::sin<true> (9.0f * a + 0.4f);
            break;
        case Motion::tide: px = 0.35f * fast::sin<true> (3.0f * a), py = fast::sin<true> (a); break;
        case Motion::star:
        {
            // a pentagram's five strokes, each eased
            const float s = t * 5.0f;
            const int k = (int) s;
            float f = s - (float) k;
            f = f * f * (3.0f - 2.0f * f);
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            if (static_cast<unsigned> (k) < 5 && fast::neonMatchesScalar (mode))
            {
                // Each stroke has its own rounded start and end angles. Use
                // the original polynomial and store the rounded displacement.
                struct Stroke { float x, y, dx, dy; };
                constexpr auto stroke = [] (int i)
                {
                    const float a0 = 1.5707963f + tau * 0.4f * (float) i, a1 = a0 + tau * 0.4f;
                    const float x = fast::cos<true> (a0), y = fast::sin<true> (a0);
                    return Stroke { x, y, fast::cos<true> (a1) - x, fast::sin<true> (a1) - y };
                };
                static constexpr Stroke strokes[] { stroke (0), stroke (1), stroke (2), stroke (3), stroke (4) };
                const Stroke& line = strokes[k];
                px = line.x + line.dx * f;
                py = line.y + line.dy * f;
                break;
            }
#endif
            const float a0 = 1.5707963f + tau * 0.4f * (float) k, a1 = a0 + tau * 0.4f;
            px = fast::cos<true> (a0) + (fast::cos<true> (a1) - fast::cos<true> (a0)) * f;
            py = fast::sin<true> (a0) + (fast::sin<true> (a1) - fast::sin<true> (a0)) * f;
            break;
        }
        case Motion::lissajous: px = fast::sin<true> (3.0f * a), py = fast::sin<true> (2.0f * a); break;
        default: px = py = 0.0f; break;
    }
}

struct Envelope
{
    enum Stage : uint8_t { idle, attack, decay, release };
    Stage stage = idle;
    float level = 0.0f;
    struct Coefs
    {
        float attack = 0.0f, decay = 0.0f, sustain = 0.0f, release = 0.0f;

        void update (float a, float d, float s, float r, float tickMs)
        {
            auto coefficient = [tickMs] (float ms, float shape) {
                return ms <= tickMs * 0.5f ? 1.0f : 1.0f - std::exp (-tickMs * shape / ms);
            };
            if (a != attackKnob) attack = coefficient (envMs (a), 1.609f), attackKnob = a;
            if (d != decayKnob) decay = coefficient (envMs (d), 4.6f), decayKnob = d;
            if (r != releaseKnob) release = coefficient (envMs (r), 6.9f), releaseKnob = r;
            sustain = s;
        }

    private:
        float attackKnob = -1.0f, decayKnob = -1.0f, releaseKnob = -1.0f;
    };

    void trigger() { stage = attack; }
    void off() { if (stage != idle) stage = release; }
    // One control tick.
    float step (const Coefs& c)
    {
        switch (stage)
        {
            case attack:
                level += (1.25f - level) * c.attack;
                if (level >= 1.0f) level = 1.0f, stage = decay;
                break;
            case decay: level += (c.sustain - level) * c.decay; break;
            case release:
                level -= level * c.release;
                if (level < 1e-4f) level = 0.0f, stage = idle;
                break;
            default: break;
        }
        return level;
    }
};

// A stereo state-variable filter (Zavalishin's TPT form).
struct Svf
{
    float s1 = 0.0f, s2 = 0.0f;
    void clear() { s1 = s2 = 0.0f; }
};

class Engine
{
public:
    explicit Engine (Telemetry* t) : tel (t)
    {
        for (int i = 0; i < engineParamCount; ++i) target[i] = smooth[i] = paramTable[i].def;
        rng.s = 0x9e3779b9u;
    }

    void set (uint32_t index, float v)
    {
        if (index >= (uint32_t) engineParamCount) return;
        // The host may repeat the same value every tick. Compare its bits to preserve signed zero.
        if (running && std::memcmp (&target[index], &v, sizeof (v)) == 0) return;
        target[index] = v;
        if (paramTable[index].kind != Kind::continuous || ! running) smooth[index] = v;
#if defined(REVERIE_SP16) && defined(__arm__)
        else pendingKnobs[index / 32] |= 1u << (index % 32);
#endif
        dirty = true;
    }

    void prepare (double sampleRate)
    {
        rate = (float) sampleRate;
        tickRate = rate / (float) tickSize;
        smoothCoef = 1.0f - std::exp (-1.0f / (0.02f * tickRate)); // about 20 ms
#if defined(REVERIE_SP16) && defined(__arm__)
        // Avoid the ARMv7 singleton guard and its memory barrier on every oscillator control tick.
        waveBank = &WaveBank::get();
        curveInputs = {};
#else
        (void) WaveBank::get();
#endif
#ifdef REVERIE_SP16
        phaser.prepare (rate);
#endif
        ensemble.prepare (rate);
        delay.prepare (rate);
        reverb.prepare (rate);
        reset();
    }

    void reset()
    {
        for (auto& v : voices) v = Voice {};
        snapKnobs();
        resetEffects();
        for (auto& input : channels) input = {};
        fxChannels = 0;
        tickPos = 0;
        now = 0;
        motionPhase = 0.0;
        groups = 0;
        fxAwake = false;
        mayHaveLatchedVoices = false;
        mayHaveFollowers = false;
        activeCount = 0;
        tickPeak = 0.0f;
        noise = 0x1234567u;
        airLp[0] = airLp[1] = airHp[0] = airHp[1] = 0.0f;
        silentTicks = ending = 0;
        bend = 0.0f;
        wheel = 0.0f;
        beatClock = hostBeats = 0.0, hostAt = 0;
        glideCoefAt = -1.0f, motionHzAt = -1.0f;
        publishedAt = ~0ull;
        volumePrimed = false;
        publishedQuiet = false;
        sh.amp = {};
        sh.flt = {};
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        for (int i = 0; i < maxVoices; ++i) voices[i].shortPanSlot = (uint8_t) i;
        for (int i = 0; i < fadeSlots; ++i) fading[i].pan = nullptr, fading[i].shortPanSlot = (uint8_t) (maxVoices + i);
        std::fill_n (panRefs, panSlots, uint8_t (0));
        freePans = ~uint64_t (0) >> (64 - panSlots);
#endif
        fadingSlots = 0;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        aheadLeft = 0, byVoiceAfter = 0;
#endif
        wokeAt = ~0ull;
        dirty = true, smoothing = false;
        derive();
        running = true;
        tel->peak.store (0.0f, std::memory_order_relaxed);
        tel->sounding.store (0, std::memory_order_relaxed);
        tel->padsHeld.store (0, std::memory_order_relaxed);
    }

    void deactivate() { running = false; }

#ifdef REVERIE_SP16
    // The host's track transpose in semitones, for the notes that start from now on. A reset leaves it as it is.
    // Any value is allowed: past twenty octaves it stands for the same note name twenty octaves away.
    void setTranspose (int semitones)
    {
        if (semitones > 240) semitones = 229 + (semitones - 229) % 12;
        else if (semitones < -240) semitones = -229 - (-229 - semitones) % 12;
        trackTranspose = semitones;
    }
#endif

    // The host's transport, at the start of a block: where the song is at this sample.
    void transport (bool playing, double beats, double bpm)
    {
        tempo = bpm;
        if (playing) hostBeats = beats, hostAt = now;
        songPlaying = playing;
    }

    // --- Notes ------------------------------------------------------------------------------------------------------
#if defined(REVERIE_SP16) && defined(__arm__)
    // Start chord dispatch on a Cortex-A9 instruction-cache line.
    __attribute__((aligned (32)))
#endif
    REVERIE_AUDIO_CODE (noteOn) void noteOn (int key, float velocity, int channel = 0, int32_t noteId = -1)
    {
        if (key < 0 || key >= noteKeyCount || channel < 0 || channel >= 16) return;
        auto& input = channels[channel];
        velocity = std::clamp (velocity, 0.0f, 1.0f);
        // A touch audition leaves the channel's pending MIDI tie intact.
        const int slideFrom = key < 128 ? input.portamentoFrom : -1;
        if (key < 128) input.portamentoFrom = -1;
        // Asleep (or woken on this sample, nothing yet heard), a value sent with the note is the note's from its
        // first sample: no glide in from the one before.
        if ((dirty || smoothing) && ((! fxAwake && activeCount == 0) || wokeAt == now))
        {
            snapKnobs();
            dirty = smoothing = false;
            stale = true;
            volumeNow = target[ParamId::volume], volumeStep = 0.0f;
        }
        if (stale) derive(), stale = false; // asleep, the ticks only kept the knobs
        // Coalesce legacy, unaddressed retriggers on the same sample. Explicit CLAP IDs each own a strike.
        // The louder legacy velocity uses the original chord's jitter.
        if (input.strikeSample != now)
        {
            input.struck.reset();
            input.strikeSample = now;
        }
        if (noteId < 0 && input.struck.test (key))
        {
            replayStrike (key, channel, velocity);
            return;
        }
        const PadKey pad = padOf (key);
        const float* chordSet = target; // the chord section as set: a value sent with the note applies to it
        const ChordNotes chord = performanceChord (selectedProgression (chordSet), (int) chordSet[ParamId::voicing], (int) chordSet[ParamId::key],
                                                 pad.slot, (int) chordSet[ParamId::mood], (int) chordSet[ParamId::moodShift]);
        if (chord.count == 0) return;
        const bool latching = chordSet[ParamId::latch] >= 0.5f;
        const float glideTime = glideMs (chordSet[ParamId::glide]);

        // An unaddressed key retriggers its old chord. Explicit IDs on the same key
        // keep their own voices, even if chord glide could reuse one of them.
        auto separateStrike = [key, channel, noteId] (const Voice& v) {
            return v.key == key && (noteId >= 0 || v.noteId >= 0)
                && (v.channel != channel || v.noteId != noteId);
        };
        bool slideHeld = false;
        if (slideFrom >= 0)
            for (auto& v : voices)
                slideHeld |= v.active && v.gated && v.waitTicks == 0 && v.releaseIn < 0 && v.channel == channel
                    && v.key == slideFrom && ! separateStrike (v);
        if (noteId < 0 && ! (slideHeld && slideFrom == key)) replaceKey (key, channel);

        int8_t notes[maxChordNotes];
        int count = 0;
#ifdef REVERIE_SP16
        const int shift = 12 * (int) chordSet[ParamId::octave] + pad.shift + trackTranspose;
#else
        const int shift = 12 * (int) chordSet[ParamId::octave] + pad.shift;
#endif
        for (int i = 0; i < chord.count; ++i)
        {
            if (i == 0 && chord.hasBass && chordSet[ParamId::bass] <= 0.001f) continue; // no bass wanted: not played
            int n = chord.note[i] + shift;
            while (n > 115) n -= 12;
            while (n < 12) n += 12;
            notes[count++] = n;
        }
        if (count == 0) return;
        const bool bassFirst = chord.hasBass && chordSet[ParamId::bass] > 0.001f;
        const uint32_t group = ++groups;

        // Chord Glide: the chord held before (or latched) slides into this one, note by note, without striking again.
        // Only its notes that sound and are still held slide; the rest of it (notes yet to strum, notes let go) is
        // replaced. With Latch, every other latched chord lets go.
        int reused = 0;
#if defined(REVERIE_SP16) && defined(__arm__)
        // Every read below follows a write, so the list needs no clearing call on the unit.
        Voice* glideFrom[maxChordNotes];
#else
        Voice* glideFrom[maxChordNotes] {};
#endif
        if (glideTime > 0.0f || slideHeld)
        {
            uint32_t held = 0;
            if (slideHeld) // a tie or slide takes the pad CC 84 named, at Chord Glide's pace even when it is off
                for (auto& v : voices)
                    if (v.active && v.gated && v.waitTicks == 0 && v.releaseIn < 0 && v.channel == channel && v.key == slideFrom && ! separateStrike (v) && v.group > held) held = v.group;
            if (held == 0)
                for (auto& v : voices)
                    if (v.active && v.gated && v.waitTicks == 0 && v.releaseIn < 0 && ! separateStrike (v) && v.group > held) held = v.group;
            if (held != 0)
            {
                int n = 0;
                for (auto& v : voices)
                    if (v.active && v.group == held)
                    {
                        if (v.gated && v.waitTicks == 0 && v.releaseIn < 0 && n < maxChordNotes) glideFrom[n++] = &v;
                        else v.replaceNow();
                    }
                for (int i = 1; i < n; ++i) // by pitch (insertion: at most eight)
                    for (int j = i; j > 0 && glideFrom[j - 1]->target > glideFrom[j]->target; --j) std::swap (glideFrom[j - 1], glideFrom[j]);
                reused = std::min (n, count);
                for (int i = reused; i < n; ++i) glideFrom[i]->letGoNow(); // replaced, as the rest
                for (int i = 0; i < reused; ++i) glideFrom[i]->group = group; // kept when the older latched chords are released
            }
        }
        if (latching)
        {
            mayHaveLatchedVoices = true;
            for (auto& v : voices)
                if (v.active && v.gated && v.latched && v.group != group && ! separateStrike (v)) v.replaceNow();
        }

        const float strumTicks = strumMs (chordSet[ParamId::strum]) * 0.001f * tickRate;
        const int notLetGo = strumTicks > 0.0f ? strumHeld : -1; // each new note's releaseIn
        const float human = chordSet[ParamId::humanize];
        const float norm = 1.0f / std::sqrt ((float) std::max (count, 1));
#if defined(REVERIE_SP16) && defined(__arm__)
        NewNote next;
        ChordSlots slots;
        if (reused < count) slots = chordSlots (group, next);
#else
        NewNote next = newNote();
#endif
        for (int i = 0; i < count; ++i)
        {
            const bool isBass = bassFirst && i == 0;
            const float jitter = 1.0f + human * 0.18f * rng.bipolar();
            const float vel = std::clamp (velocity * jitter, 0.02f, 1.0f);
            const float level = norm * outputGain * (isBass ? chordSet[ParamId::bass] : 1.0f);
            const float gain = velocityGain (vel, chordSet[ParamId::velocity]) * level;
            if (i < reused)
            {
                Voice& v = *glideFrom[i];
                v.pressed = true, v.channel = channel, v.noteId = noteId, v.strikeVelocity = velocity;
                v.key = key, v.group = group, v.index = i, v.size = count, v.isBass = isBass;
                v.target = (float) notes[i];
                if (slideHeld && input.legato) v.pitch = v.target; // the legato pedal (CC 68): there at once
                v.velocity = vel, v.gain = gain, v.jitter = jitter, v.level = level;
                v.latched = latching, v.sustained = false;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
                v.panUnison[0] = 0; // its place in the chord moved
#else
                v.panAt = -9.0f;
#endif
                continue;
            }
            int wait = strumTicks == 0.0f ? 0 : (int) std::lround (strumTicks * (float) i);
            if (human > 0.0f) wait += (int) (human * human * 0.02f * tickRate * rng.unit()); // up to 20 ms late
            next.wait = wait;
#if defined(REVERIE_SP16) && defined(__arm__)
            Voice& v = allocate (group, next, slots);
#else
            Voice& v = allocate (group, next);
#endif
            start (v, key, group, notes[i], vel, gain, i, count, isBass, wait, latching, notLetGo);
            v.jitter = jitter, v.level = level;
            v.pressed = true, v.channel = channel, v.noteId = noteId, v.strikeVelocity = velocity;
        }
        if (noteId < 0) input.struck.set (key);
        fxChannels |= 1u << channel;
        tel->lastSlot.store (pad.slot, std::memory_order_relaxed);
#ifdef REVERIE_SP16
        tel->lastTranspose.store (trackTranspose, std::memory_order_relaxed);
#endif
        tel->strikes.fetch_add (1, std::memory_order_relaxed);
        if (! fxAwake && activeCount == 0) wokeAt = now;
        fxAwake = true;
        silentTicks = ending = 0;
    }

    // The note a key plays in Key Mode: its own, moved by the track transpose and kept in the MIDI range by octaves.
    int keyNote (int key) const
    {
#ifdef REVERIE_SP16
        key += trackTranspose;
        while (key > 127) key -= 12;
        while (key < 0) key += 12;
#endif
        return key;
    }

    // Key Mode starts one voice with the incoming pitch and uses the ordinary release and render paths.
    __attribute__((noinline)) void keyOn (int key, float velocity, int channel, int32_t noteId = -1)
    {
        auto& input = channels[channel];
        input.portamentoFrom = -1;
        velocity = std::clamp (velocity, 0.0f, 1.0f);
        if ((dirty || smoothing) && ((! fxAwake && activeCount == 0) || wokeAt == now))
        {
            snapKnobs();
            dirty = smoothing = false;
            stale = true;
            volumeNow = target[ParamId::volume], volumeStep = 0.0f;
        }
        if (stale) derive(), stale = false;
        if (input.strikeSample != now)
        {
            input.struck.reset();
            input.strikeSample = now;
        }
        if (noteId < 0)
        {
            if (input.struck.test (key))
            {
                for (auto& voice : voices)
                    if (voice.active && voice.pressed && voice.key == key && voice.channel == channel && voice.noteId < 0
                        && velocity > voice.strikeVelocity)
                    {
                        voice.velocity = voice.strikeVelocity = velocity;
                        voice.gain = velocity * outputGain;
                        if (tickPos != 0 && voice.born == now)
                        {
                            const Rng next = rng;
                            rng.s = voice.birthSeed;
                            start (voice, key, voice.group, keyNote (key), velocity, voice.gain, 0, 1, false, 0, false);
                            rng = next;
                        }
                    }
                return;
            }
            for (auto& voice : voices)
                if (voice.active && voice.key == key && voice.channel == channel && voice.noteId < 0)
                {
                    voice.pressed = false;
                    if (voice.gated) voice.replaceNow();
                }
            input.struck.set (key);
        }
        const uint32_t group = ++groups;
        Voice& voice = allocate (group, newNote());
        start (voice, key, group, keyNote (key), velocity, velocity * outputGain, 0, 1, false, 0, false);
        voice.jitter = 1.0f;
        voice.level = outputGain;
        voice.pressed = true;
        voice.channel = channel;
        voice.noteId = noteId;
        voice.strikeVelocity = velocity;
        fxChannels |= 1u << channel;
        if (! fxAwake && activeCount == 0) wokeAt = now;
        fxAwake = true;
        silentTicks = ending = 0;
    }

    void inputModeChanged()
    {
        // Release the previous mode's notes while preserving a physically held pedal.
        allNotesOff<false>();
        for (auto& input : channels) input.portamentoFrom = -1;
        tel->padsHeld.store (0, std::memory_order_relaxed);
        tel->lastSlot.store (-1, std::memory_order_relaxed);
    }

    void noteOff (int key, int channel = -1, int32_t noteId = -1)
    {
        if (key < 0 && noteId < 0) allNotesOff (channel);
        else releaseNotes (key, channel, noteId, false);
    }

    void choke (int key, int channel = -1, int32_t noteId = -1)
    {
        releaseNotes (key, channel, noteId, true);
#ifdef REVERIE_SP16
        if (fadingSlots != 0 && noteId < 0) chokeFades (key, channel);
#endif
    }

    // All Sound Off (CC 120): every voice choked and the effects' tails gone. The effects' resets do no work on their
    // lines, and none at all when they are already silent (Melodee sends it on all 16 channels at once).
    void silence (int channel = -1)
    {
        choke (-1, channel);
        if (channel >= 0) fxChannels &= ~(1u << channel);
        else fxChannels = 0;
        // Effect returns are shared. Clear them once every contributing channel is silenced.
        if (fxChannels == 0) { resetEffects(); }
    }
    // The effects' resets that had something to clear (for the tests).
    uint32_t fxResets() const { return ensemble.resets + delay.resets + reverb.resets; }

    template<bool clearSustain = true>
    void allNotesOff (int channel = -1)
    {
        for (auto& v : voices)
            if (v.active && (channel < 0 || channel == v.channel))
            {
                v.pressed = false;
                if (v.waitTicks > 0) v.active = false, v.gated = false, v.waitTicks = 0;
                else if (v.gated) v.letGoNow(); // at once: struck on this sample, it never sounds (as one yet to strum)
            }
        for (int i = 0; i < 16; ++i)
            if (channel < 0 || channel == i)
            {
                channels[i].struck.reset();
                if constexpr (clearSustain) channels[i].sustain = false;
            }
    }

    void controller (int cc, int value, int channel = 0)
    {
        auto& input = channels[channel];
        switch (cc)
        {
            case 1: wheel = (float) value / 127.0f, dirty = true; break;
            case 64:
                if (value >= 64) input.sustain = true;
                else liftSustain (channel);
                break;
            case 68: input.legato = value >= 64; break;
            case 84: input.portamentoFrom = std::clamp (value, 0, 127); break;
            case 120: if (value == 0) silence (channel); break;
            case 121:
                if (value == 0)
                {
                    bend = 0.0f, wheel = 0.0f, dirty = true;
                    input.legato = false, input.portamentoFrom = -1;
                    liftSustain (channel);
                }
                break;
            case 123: if (value == 0) allNotesOff (channel); break;
            default: break;
        }
    }
    void pitchBend (float amount) { bend = std::clamp (amount, -1.0f, 1.0f) * 2.0f; } // two semitones

    // --- Rendering -------------------------------------------------------------------------------------------------
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // Spans of at least this many samples render the oscillators in groups of four samples. Shorter ones, and those of a
    // tick with another rounding mode, use cached pan products.
    static constexpr int groupFrames = 4;

    // Once a tick has started, its render coefficients and ramps are fixed. set() only
    // changes inputs for the next tick or note. Keep every publish() that would update
    // the panel, even if the events are closer together than one control tick.
    bool canBatchParameter (uint32_t frames) const
    {
        return tickPos != 0 && frames <= (uint32_t) (tickSize - tickPos)
            && now + frames - publishedAt < tickSize && fast::neonMatchesScalar();
    }
#endif

    REVERIE_AUDIO_CODE (render) void render (float* left, float* right, uint32_t frames)
    {
        while (frames > 0)
        {
            const int n = (int) std::min<uint32_t> (frames, (uint32_t) (tickSize - tickPos));
            if (tickPos == 0 && tick (left, right, frames))
                goto run_fx; // its voices were mixed ahead
            // The clocks and output ramp still run while the synth sleeps.
            if (!quiet() || fadingSlots != 0)
                renderVoices (left, right, n);
            else
            {
                std::fill (left, left + n, 0.0f);
                std::fill (right, right + n, 0.0f);
            }
        run_fx:
            if (fxAwake)
            {
#ifdef REVERIE_SP16
                phaser.process (left, right, n);
#endif
                ensemble.process (left, right, n);
                delay.process (left, right, n);
                reverb.process (left, right, n);
                int i = 0;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
                const uintptr_t l = (uintptr_t) left, r = (uintptr_t) right;
                if (n >= 4 && volumeStep == 0.0f && volumeNow > 0.0f
                    && (l < r ? r - l : l - r) >= n * sizeof (float) && fast::neonMatchesScalar())
                {
                    // Below the limiter knee a settled gain needs only one multiply per sample.
                    for (; i + 4 <= n; i += 4)
                    {
                        const float32x4_t a = vmulq_n_f32 (vld1q_f32 (left + i), volumeNow);
                        const float32x4_t b = vmulq_n_f32 (vld1q_f32 (right + i), volumeNow);
                        const float32x4_t peak = vmaxq_f32 (vabsq_f32 (a), vabsq_f32 (b));
                        const float32x2_t pair = vmax_f32 (vget_low_f32 (peak), vget_high_f32 (peak));
                        const float high = vget_lane_f32 (vpmax_f32 (pair, pair), 0);
                        if (! (high <= limiterKnee)) break;
                        vst1q_f32 (left + i, a);
                        vst1q_f32 (right + i, b);
                        tickPeak = std::max (tickPeak, high);
                    }
                }
#endif
                if (i < n) finishOutput (left, right, i, n);
#ifdef REVERIE_SP16
                if (__builtin_expect (ending != 0, false)) fadeEnding (left, right, n);
#endif
            }
            else
                for (int i = 0; i < n; ++i) volumeNow += volumeStep;
            left += n, right += n, frames -= (uint32_t) n;
            tickPos = (tickPos + n) & (tickSize - 1);
            now += (uint64_t) n;
        }
        publish();
    }

    bool quiet() const { return ! fxAwake && activeCount == 0; }

    // The voices the last control tick mixed, those that fade out for a new note too (for the tests).
    int mixedVoices() const
    {
        int mixed = __builtin_popcount (fadingSlots);
        for (const auto& v : voices) mixed += v.active && v.waitTicks == 0 && ! v.silent();
        return mixed;
    }

    // The chords the pads play now (for the tests).
    const VoicingSet& voicings()
    {
        for (int slot = 0; slot < padSlots; ++slot)
            shown.slot[slot] = performanceChord (selectedProgression (target), (int) target[ParamId::voicing],
                                                (int) target[ParamId::key], slot, (int) target[ParamId::mood], (int) target[ParamId::moodShift]);
        return shown;
    }

private:
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    struct StereoSvf
    {
        float32x2_t s1 {}, s2 {}; // the left and right channels stay paired between spans
        void clear() { s1 = s2 = vdup_n_f32 (0.0f); }

        struct Coefficients
        {
            float32x2_t a1, a2, a3;
            Coefficients (float a1, float a2, float a3)
                : a1 (vdup_n_f32 (a1)), a2 (vdup_n_f32 (a2)), a3 (vdup_n_f32 (a3)) {}
        };

        void step (float32x2_t x, const Coefficients& c, float32x2_t& v1, float32x2_t& v2)
        {
            const float32x2_t v3 = vsub_f32 (x, s2);
            // Cortex-A9 VMLA rounds the product before adding.
            v1 = vmla_f32 (vmul_f32 (s1, c.a1), v3, c.a2);
            v2 = vmla_f32 (vmla_f32 (s2, s1, c.a2), v3, c.a3);
            s1 = vsub_f32 (vadd_f32 (v1, v1), s1);
            s2 = vsub_f32 (vadd_f32 (v2, v2), s2);
        }
    };
#endif

    static uint32_t scalarFpMode()
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        return fast::armScalarFpMode();
#else
        return 0;
#endif
    }

    struct MixOptions
    {
        uint32_t fpMode;
        bool vectorGain;
    };

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // Voices with identical stereo placement can share the same immutable row.
    // Each live voice and each steal fade can own at most one reference.
    struct PanGains
    {
        float left[maxStreams] {}, right[maxStreams] {};
        float width = -1.0f, home = 0.0f;
    };
    static constexpr uint8_t noPan = 0xff;
    // A tick's stream gains keep the rounding mode of its first span, also after the host changes it.
    enum class ShortPan : uint8_t { empty, deferredNearest, nearest, otherMode };
    static constexpr int panSlots = maxVoices + fadeSlots; // a row an owner at most
    static_assert (panSlots <= 64);
#endif
    // Steal fades keep the last render state without carrying the old
    // voice's note, allocation, envelope and modulation bookkeeping.
    struct VoiceRenderState
    {
        uint32_t phase[maxStreams] {}, inc[maxStreams] {};
#if defined(REVERIE_SP16) && defined(__arm__)
        WaveBank::Segment table[2] {};
#else
        const float* seg[2] {}; // each oscillator's segment (waves.h): its unison share it
        uint32_t shift[2] {};
#endif
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        const PanGains* pan = nullptr;
#else
        float panL[maxStreams] {}, panR[maxStreams] {};
#endif
        float oscGain[2] {};
        float morphNow[2] {}, morphStep[2] {};
        float ampNow = 0.0f, ampStep = 0.0f, airNow = 0.0f, airStep = 0.0f;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // These four bytes fit ahead of the aligned stereo filter state.
        uint8_t filterMode = 0, filterFpMode = 0xff;
        // Consecutive short event spans share the stereo stream gains until control() runs again.
        uint8_t shortPanSlot = 0;
        ShortPan shortPan = ShortPan::empty;
        StereoSvf filterState[2];
        float firstA1 = 0.0f;
        // LP24 needs g to rebuild the Butterworth stage. BP and HP need damping.
        float cutoffOrDamping = 0.5f;
#else
        Svf fl[2], fr[2]; // the left and right states of each stage
        float g = 0.5f, k = 2.0f;
#endif
        float a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
#if ! (defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON))
        int filterMode = 0;
#endif
    };

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    __attribute__((noinline)) static StereoSvf::Coefficients firstStageForMode (float g)
    {
        const float a1 = 1.0f / (1.0f + g * (g + 1.4142136f));
        const float a2 = g * a1;
        return { a1, a2, g * a2 };
    }

    static StereoSvf::Coefficients firstStage (const VoiceRenderState& v, uint32_t fpMode)
    {
        // Rebuild from g if the host changed rounding or flush mode after
        // control() or during the steal fade.
        if (__builtin_expect (v.filterFpMode != fpMode, false)) return firstStageForMode (v.cutoffOrDamping);
        const float a2 = v.cutoffOrDamping * v.firstA1;
        return { v.firstA1, a2, v.cutoffOrDamping * a2 };
    }
#endif

    struct Voice : VoiceRenderState
    {
        static_assert (noteKeyCount <= 32768 && maxChordNotes <= 255 && maxUnison <= 127 && waveFrames <= 128);
        bool active = false, gated = false, latched = false, sustained = false, isBass = false, choking = false;
        int16_t key = -1;
        uint64_t born = 0;
        uint8_t channel = 0;
        bool pressed = false;
        uint8_t index = 0, size = 1;
        int32_t noteId = -1;
        float strikeVelocity = 0.0f;
        uint32_t group = 0, birthGroup = 0, birthSeed = 0;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // At the 192 kHz ceiling, seven strum intervals plus humanize wait at most
        // 12,840 ticks. A release queued before the note starts cannot wait longer.
        int16_t waitTicks = 0, releaseIn = -1;
#else
        int waitTicks = 0;
#endif
        float velocity = 1.0f, gain = 1.0f, jitter = 1.0f, level = 1.0f;
        float pitch = 60.0f, target = 60.0f;
        float wobble[maxStreams] {};
#if ! (defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON))
        float panAt = -9.0f;
#endif
        int8_t panUnison[2] {}, frame[2] { -1, -1 };
        Envelope amp, flt;
        float lfoPhase = 0.0f, lfoRandom = 0.0f, lfoRandomTarget = 0.0f;
#if ! (defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON))
        int releaseIn = -1;
#endif
        uint32_t ticks = 0; // reset when the strum starts, also clocks the LFO fade
        float drift[2] {};
        double startBeat = 0.0;

        // Held at a Sustain of 0 with nothing left to hear: it keeps its voice, since Sustain can bring it back, but
        // needs no samples, and the effects can sleep. Its envelope is at 0 on the SP-16 alone.
        bool silent() const
        {
#ifdef REVERIE_SP16
            return ampNow == 0.0f && ampStep == 0.0f && amp.level == 0.0f && airNow == 0.0f && airStep == 0.0f;
#else
            return false;
#endif
        }

        // releaseIn: a note let go before it was heard plays this many ticks from its turn, then lets go. Below zero
        // it has not been let go: -1, or strumHeld when it was struck with Strum on (let go before its turn, it joins
        // the chord's release). The voice has no byte to spare for a flag of its own.

        // Let go (its pad up, the pedal up, Latch off). A note not heard yet plays as long as the pad was held, at
        // least its first tick: one Humanize delays, or one let go on the sample it struck, before its first tick
        // (hdslaveOS sends a note shorter than its 128-frame block so, its on and off both at frame 0). A strummed
        // note yet to sound goes through releaseVoice() instead.
        void releaseNow()
        {
            latched = false, sustained = false;
            if (waitTicks > 0 || ticks == 0)
            {
                if (releaseIn < 0) releaseIn = std::max (1, (int) (ticks)); // as long as the pad was held
                return;
            }
            letGoNow();
        }
        // Lets go at once, heard yet or not.
        void letGoNow()
        {
            latched = false, sustained = false;
            gated = false, releaseIn = -1;
            amp.off(), flt.off();
        }
        // Replaced by another chord: a note yet to strum never starts; one sounding lets go.
        void replaceNow()
        {
            if (waitTicks > 0) { active = false, gated = false, waitTicks = 0; return; }
            letGoNow();
        }
        void chokeNow()
        {
            if (waitTicks > 0) { active = false, gated = false, waitTicks = 0; return; } // never sounded
            letGoNow();
            choking = true;
        }
    };

    void resetEffects()
    {
#ifdef REVERIE_SP16
        phaser.reset();
#endif
        ensemble.reset();
        delay.reset();
        reverb.reset();
    }

    Telemetry* tel;
    Voice voices[maxVoices];
#ifdef REVERIE_SP16
    Phaser phaser;
#endif
    Ensemble ensemble;
    PingPong delay;
    Reverb reverb;
    Rng rng;
    static constexpr int engineParamCount = ParamId::inputMode;
    float target[engineParamCount] {}, smooth[engineParamCount] {};
#if defined(REVERIE_SP16) && defined(__arm__)
    // Only continuous targets can lag. A ramp stalled one ULP away must
    // remain eligible when the next edit wakes the smoother.
    static constexpr int knobWords = (engineParamCount + 31) / 32;
    uint32_t pendingKnobs[knobWords] {};
#endif

    void snapKnobs()
    {
        std::memcpy (smooth, target, sizeof (smooth));
#if defined(REVERIE_SP16) && defined(__arm__)
        std::fill_n (pendingKnobs, knobWords, 0u);
#endif
    }
    float rate = 48000.0f, tickRate = 3000.0f, smoothCoef = 0.016f;
    bool running = false, dirty = true, smoothing = false, stale = true;
    int tickPos = 0;
    uint64_t now = 0;
    double motionPhase = 0.0, tempo = 120.0, beatClock = 0.0, hostBeats = 0.0;
    // The delay's division in beats, read from its table when the choice moves and kept beside the clocks.
    double delayDivision = delayBeats[0];
    int delayDivisionAt = 0;
    uint64_t hostAt = 0;
    bool songPlaying = false;
    uint32_t groups = 0;
    struct ChannelInput
    {
        uint64_t strikeSample = ~0ull;
        std::bitset<noteKeyCount> struck;
        bool sustain = false;
        bool legato = false;
        int portamentoFrom = -1;
    };
    ChannelInput channels[16] {};
    uint32_t fxChannels = 0;
    float bend = 0.0f, wheel = 0.0f;
    uint64_t publishedAt = ~0ull; // the sample the page's picture was last published at (publish())
    float glideCoefAt = -1.0f, glideCoef = 1.0f; // the glide coefficient at an exact knob value (control())
    float motionHzAt = -1.0f, motionHzFor = 0.0f; // Motion's rate at an exact smoothed value (advanceClocks())
    bool fxAwake = false;
    // Only a latched strike can leave voices for the latch-off scan.
    bool mayHaveLatchedVoices = false;
    // Only a strummed note let go before its turn leaves voices for followChords().
    bool mayHaveFollowers = false;
#ifdef REVERIE_SP16
    int trackTranspose = 0; // semitones, setTranspose()
#endif
    uint64_t wokeAt = ~0ull; // the sample a note woke the engine on
    uint32_t silentTicks = 0, ending = 0; // the ticks the output has been silent, then those of its last fade
    float tickPeak = 0.0f;
    int activeCount = 0;
    float volumeNow = 0.0f, volumeStep = 0.0f;
    bool volumePrimed = false;
    bool publishedQuiet = false;
    const Voice* newestVoice = nullptr;
    VoiceRenderState fading[fadeSlots];
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // Only short event fragments need these gains. Full ticks scan the compact voice state.
    alignas (16) float shortPanStorage[panSlots][2 * maxStreams] {};
#endif
    uint32_t fadingSlots = 0;
    // The control ticks each busy slot has yet to start. Its fade ends with the last of them.
    uint8_t fadeTicksLeft[fadeSlots] {};
#ifdef REVERIE_SP16
    uint32_t strumFades = 0; // the fades that end before the note they make room for begins
    uint32_t ownUnison = 0; // the fades whose voice had other unison counts (fadeUnison) than the voices have now
    uint8_t fadeUnison[fadeSlots][2] {}, fadeChannel[fadeSlots] {}, fadeKey[fadeSlots] {};
    bool tailHidden = false; // Volume was too low for tailEnded() to tell a tail from silence
    bool mayBeSilent = false; // a held note's envelope is at 0: only then do the mixers look for silent voices, tick by tick
#endif
    static_assert (maxVoices <= 32 && fadeSlots <= 32, "a bit a slot");
    uint32_t noise = 0x1234567u;
    float airLp[2] {}, airHp[2] {};

    static constexpr int motionRouteCount = 4;

    // What every voice reads each tick (from the smoothed knobs).
    struct Shared
    {
#if defined(REVERIE_SP16) && defined(__arm__)
        const WaveBank::Segment* tables[2] {};
        int unison[2] { 1, 1 };
#else
        int wave[2] {}, unison[2] { 1, 1 };
#endif
        float pos[2] {}, offset[2] {}, detune[2] {}, level[2] {};
        float width = 0.7f, air = 0.0f, airCoef = 0.5f, airHigh = 0.1f, drift = 0.0f;
        int filter = 0;
        float cutoffOct = 10.0f, reso = 0.0f, envAmt = 0.0f, keyTrack = 0.0f, velCut = 0.0f;
        Envelope::Coefs amp {}, flt {};
        int lfoShape = 0;
        float lfoInc = 0.0f, lfoFadeTicks = 1.0f, lfoPitch = 0.0f, lfoCutoff = 0.0f, lfoWave = 0.0f;
        int motion = 0;
        bool retrig = false, sync = false;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        bool distinctRoutes = false;
#endif
        float depth = 0.0f, spreadPath = 0.0f, mx = 0.0f, my = 0.0f, motionRate = 0.0f;
        double divBeats = 16.0;
        uint8_t routeSlot[motionRouteCount] {}, routeIndex[Dest::count] {};
        float amt[motionRouteCount] {};
        float unisonGain[2] { 1.0f, 1.0f };
        // Controls only read the current oscillator counts. Fades can temporarily
        // restore older counts during mixing, after all positions have been used.
        float at[2][maxUnison] {};
        float volume = 0.7f, ensHz = 0.35f, decay = 5.0f, damp = 5500.0f, predelay = 20.0f;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        uint8_t routeBytes[32] {};
#endif
    } sh;

    // Voices at a shared Motion point use the same knob and route calculations.
    struct VoiceModulation
    {
        float lfoDepth, detune, width, damping, level, air, oscGain[2];
    };

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    __attribute__((always_inline)) VoiceModulation vectorModulation (float32x4_t routed) const
    {
        const uint8x16_t values = vreinterpretq_u8_f32 (routed);
        const uint8x8x2_t table = { vget_low_u8 (values), vget_high_u8 (values) };
        const auto lookup = [&] (int offset)
        {
            const uint8_t* order = sh.routeBytes + offset;
            return vreinterpretq_f32_u8 (vcombine_u8 (vtbl2_u8 (table, vld1_u8 (order)),
                                                    vtbl2_u8 (table, vld1_u8 (order + 8))));
        };
        const float32x4_t offsets = lookup (0);
        float32x4_t origin = vld1q_lane_f32 (&sh.width, vdupq_n_f32 (1.0f), 2);
        origin = vld1q_lane_f32 (&sh.reso, origin, 3);
        const float32x4_t limits = { 2.0f, 3.0f, 1.0f, 1.0f };
        const float32x4_t zero = vdupq_n_f32 (0.0f);
        const float32x4_t depths = vminq_f32 (limits, vmaxq_f32 (zero, vaddq_f32 (origin, offsets)));

        // A positive mix attenuates the first oscillator, a negative one the second.
        // Clamping 1 +/- mix to [0, 1] keeps the same rounded subtraction on the active side.
        const float32x4_t changes = lookup (16);
        const float32x4_t scale = { 0.5f, 0.15f, -1.0f, 1.0f };
        const float32x4_t levels = vld1q_lane_f32 (&sh.air, vdupq_n_f32 (1.0f), 1);
        const float32x4_t ceiling = { 1.5f, 0.5f, 1.0f, 1.0f };
        const float32x4_t gains = vminq_f32 (ceiling, vmaxq_f32 (zero, vmlaq_f32 (levels, changes, scale)));
        const float32x2_t osc = vmul_f32 (vmul_f32 (vld1_f32 (sh.level), vget_high_f32 (gains)), vld1_f32 (sh.unisonGain));
        return { vgetq_lane_f32 (depths, 0), vgetq_lane_f32 (depths, 1), vgetq_lane_f32 (depths, 2),
                 2.0f - 1.94f * vgetq_lane_f32 (depths, 3), vgetq_lane_f32 (gains, 0), vgetq_lane_f32 (gains, 1),
                 { vget_lane_f32 (osc, 0), vget_lane_f32 (osc, 1) } };
    }
#endif

#if defined(REVERIE_SP16) && defined(__arm__)
    __attribute__((noinline))
#endif
    REVERIE_AUDIO_CODE (voiceModulation) VoiceModulation voiceModulation (const float* mod) const
    {
        const float mix = std::clamp (mod[sh.routeIndex[Dest::oscMix]], -1.0f, 1.0f);
        return {
            std::clamp (1.0f + mod[sh.routeIndex[Dest::lfoDepth]], 0.0f, 2.0f),
            std::clamp (1.0f + mod[sh.routeIndex[Dest::detune]], 0.0f, 3.0f),
            std::clamp (sh.width + mod[sh.routeIndex[Dest::width]], 0.0f, 1.0f),
            2.0f - 1.94f * std::clamp (sh.reso + mod[sh.routeIndex[Dest::resonance]], 0.0f, 1.0f),
            std::clamp (1.0f + mod[sh.routeIndex[Dest::level]] * 0.5f, 0.0f, 1.5f),
            std::clamp (sh.air + mod[sh.routeIndex[Dest::air]] * 0.15f, 0.0f, 0.5f),
            { (sh.level[0] * (1.0f - std::max (0.0f, mix))) * sh.unisonGain[0],
              (sh.level[1] * (1.0f + std::min (0.0f, mix))) * sh.unisonGain[1] }
        };
    }

    struct MotionRoutes
    {
        float x, y;
        float amount[motionRouteCount + 1]; // slot zero supplies every unmapped destination
#if defined(REVERIE_SP16) && defined(__arm__)
        VoiceModulation voice;
        uint32_t fpMode;
#endif
    };

#if defined(REVERIE_SP16) && defined(__arm__)
    __attribute__((noinline))
#endif
    REVERIE_AUDIO_CODE (routeMotion) void routeMotion (MotionRoutes& routes, float px, float py, [[maybe_unused]] uint32_t mode = 0) const
    {
        routes.x = sh.mx;
        routes.y = sh.my;
        if (sh.depth > 0.0f)
        {
            routes.x = std::clamp (sh.mx + sh.depth * px, -1.0f, 1.0f);
            routes.y = std::clamp (sh.my + sh.depth * py, -1.0f, 1.0f);
        }
        // For repeated destinations preserve both the order and rounding of the sums.
        const auto accumulate = [&]
        {
            std::fill_n (routes.amount, motionRouteCount + 1, 0.0f);
            for (int i = 0; i < motionRouteCount; ++i)
                routes.amount[sh.routeSlot[i]] += sh.amt[i] * (i < 2 ? routes.x : routes.y);
        };
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (__builtin_expect (fast::neonMatchesScalar (mode), true))
        {
            float32x4_t values;
            if (__builtin_expect (sh.distinctRoutes, true))
            {
                // Each destination owns its numbered slot, with a single term.
                const auto xy = vcombine_f32 (vdup_n_f32 (routes.x), vdup_n_f32 (routes.y));
                values = vmlaq_f32 (vdupq_n_f32 (0.0f), vld1q_f32 (sh.amt), xy);
                routes.amount[0] = 0.0f;
                vst1q_f32 (routes.amount + 1, values);
            }
            else
            {
                accumulate();
                values = vld1q_f32 (routes.amount + 1);
            }
            routes.voice = vectorModulation (values);
            routes.fpMode = mode;
            return;
        }
#endif
        accumulate();
#if defined(REVERIE_SP16) && defined(__arm__)
        routes.fpMode = ~0u;
#endif
    }

#if defined(REVERIE_SP16) && defined(__arm__)
    const WaveBank* waveBank = nullptr;
    float motionPathX = 0.0f, motionPathY = 0.0f;
    // One tick's Motion routes for each chord position. Rendering voice by voice keeps one of these for each tick.
    // Align each tick, including every element of the look-ahead array.
    // A chord position then fits into two consecutive 32-byte cache lines.
    struct alignas (32) MotionCache
    {
        MotionRoutes points[maxChordNotes * (maxChordNotes + 1) / 2];
        uint32_t ready[2];
        float tickPhase;
        // In retrigger mode only slot zero is used by the free-running panel.
        // Keep one row per chord position for identical phases in this tick.
        uint32_t phases[maxChordNotes];
    };
    static_assert (sizeof (MotionCache::points) / sizeof (MotionCache::points[0]) <= 64, "one bit per chord position");
    MotionCache motionCache {};
    MotionCache* motionNow = &motionCache; // the tick the controls run for

    __attribute__((noinline))
    REVERIE_AUDIO_CODE (sharedMotionPoint) MotionRoutes& sharedMotionPoint (int size, int index, uint32_t mode)
    {
        // Free-running Motion has one point for each position in a chord of a given size.
        // Sizes are 1 through maxChordNotes. Unsigned division by two needs no sign correction.
        const int slot = index == 0 || sh.spreadPath == 0.0f ? 0 : unsigned (size) * (size - 1) / 2 + index;
        MotionCache& cache = *motionNow;
        const uint32_t bit = 1u << (slot & 31);
        uint32_t& word = cache.ready[slot >> 5];
        MotionRoutes& point = cache.points[slot];
        if ((word & bit) == 0)
        {
            if ((cache.ready[0] | cache.ready[1]) == 0)
                cache.tickPhase = (float) (motionPhase - fast::floorPhase (motionPhase));
            const float place = slot == 0 ? 0.0f : sh.spreadPath * (float) index / (float) size;
            float x, y;
            motionPoint (sh.motion, cache.tickPhase + place, x, y, mode);
            routeMotion (point, x, y, mode);
            // The Motion panel follows the origin of the path.
            if (slot == 0)
            {
                motionPathX = x;
                motionPathY = y;
            }
            word |= bit;
        }
        return point;
    }
#endif

#if defined(REVERIE_SP16) && defined(__arm__)
    __attribute__((noinline))
#endif
    void replayStrike (int key, int channel, float velocity)
    {
        for (auto& v : voices)
            if (v.active && v.pressed && v.key == key && v.channel == channel && v.noteId < 0)
            {
                if (velocity <= v.strikeVelocity) continue;
                v.strikeVelocity = velocity;
                v.velocity = std::clamp (velocity * v.jitter, 0.02f, 1.0f);
                v.gain = velocityGain (v.velocity, target[ParamId::velocity]) * v.level;
                // A voice born between ticks already has its first filter and gain ramps.
                // Recreate only that unheard attack, with exactly its original random draws.
                if (tickPos != 0 && v.born == now && v.group == v.birthGroup && v.waitTicks == 0)
                {
                    const Rng next = rng;
                    rng.s = v.birthSeed;
                    start (v, key, v.group, (int) v.target, v.velocity, v.gain, v.index, v.size, v.isBass, 0, v.latched);
                    rng = next;
                }
            }
    }

    void replaceKey (int key, int channel)
    {
        // A replacement usually skips most of the voice pool on key alone.
#if defined(REVERIE_SP16) && defined(__arm__)
#pragma GCC unroll 2
#endif
        for (auto& v : voices)
            if (v.key == key && v.active && v.channel == channel && (v.noteId < 0 || ! v.pressed))
            {
                v.pressed = false;
                v.noteId = -1;
                if (v.gated || v.waitTicks > 0) v.replaceNow();
            }
    }

    static constexpr int strumHeld = -2; // a Voice's releaseIn: struck with Strum on, not let go yet

    // A strummed note let go before its turn joins its chord's release. It takes the envelopes of the chord's loudest
    // sounding note, now letting go, and they fall together while it waits, so it enters the tail with no attack of
    // its own: a short Release ends the strum early, a long one lets it trail off. Let go before any of the chord has
    // sounded (on the tick it struck), it follows the first note, which plays that tick and lets go at the next, so the
    // chord sounds as one let go a tick later. If Humanize delays the first note too, that note plays as long as the
    // pad was held and the rest never start.
    void releaseVoice (Voice& v)
    {
        if (v.waitTicks == 0 || v.releaseIn != strumHeld) v.releaseNow();
        else joinRelease (v);
    }
    // (Out of line on the unit, as followChords(): rare, and kept out of the event handler and the control tick.)
#if defined(REVERIE_SP16) && defined(__arm__)
    __attribute__((noinline))
#endif
    void joinRelease (Voice& v)
    {
        const Voice* source = nullptr;
        const Voice* first = &v;
        for (const auto& other : voices)
        {
            if (!other.active || other.group != v.group) continue;
            if (other.waitTicks < first->waitTicks || (other.waitTicks == first->waitTicks && other.index < first->index))
                first = &other;
            if (other.waitTicks == 0 && other.amp.level > 0.0f && (!source || other.amp.level > source->amp.level))
                source = &other;
        }
        if (source)
        {
            v.letGoNow();
            v.amp = { Envelope::release, source->amp.level };
            v.flt = { Envelope::release, source->flt.level };
            mayHaveFollowers = true;
        }
        else if (first == &v) v.releaseNow();
        else if (first->waitTicks > 0) v.replaceNow();
        else
        {
            v.letGoNow();
            v.amp = first->amp, v.flt = first->flt;
            v.releaseIn = 2; // followChords() counts this one down: off with the first note, after its first tick
            mayHaveFollowers = true;
        }
    }

    // Notes let go while they wait for their strum turn: their envelopes fall with their chords' until the turn, where
    // control() takes them over. One whose chord's tail ends first never sounds. A pass of its own before the voices'
    // controls, run only while there are any, keeps the control tick's voice loop as it was.
#if defined(REVERIE_SP16) && defined(__arm__)
    __attribute__((noinline))
#endif
    void followChords()
    {
        bool waiting = false;
        for (auto& v : voices)
        {
            if (!v.active || v.waitTicks == 0 || v.gated) continue;
            if (v.releaseIn > 0 && --v.releaseIn == 0) v.amp.off(), v.flt.off();
            if (v.waitTicks == 1) continue; // its turn: control() takes its envelopes over this tick
            v.amp.step (sh.amp);
            v.flt.step (sh.flt);
            if (v.amp.stage == Envelope::idle) v.active = false;
            else waiting = true;
        }
        mayHaveFollowers = waiting;
    }

    // Match the full CLAP note address. An ID-only release can find its sounding chord even
    // after other pads have been retriggered or its delayed strum has started.
    void releaseNotes (int key, int channel, int32_t noteId, bool choking)
    {
#if defined(REVERIE_SP16) && defined(__arm__)
#pragma GCC unroll 2
#endif
        for (auto& v : voices)
        {
            if ((key >= 0 && key != v.key) || !v.active || (channel >= 0 && channel != v.channel)
                || (noteId >= 0 && noteId != v.noteId)) continue;
            v.pressed = false;
            if (choking) v.chokeNow();
            else if (v.gated && !v.latched)
            {
                if (channels[v.channel].sustain) v.sustained = true;
                else releaseVoice (v);
            }
        }
        // An identified release cannot clear the same-frame marker for an unaddressed strike.
        if (noteId >= 0 || channel >= 16) return;
        // Only a wildcard release has to visit every channel.
        const int end = channel < 0 ? 16 : channel + 1;
        for (int i = std::max (0, channel); i < end; ++i)
        {
            auto& input = channels[i];
            if (input.strikeSample != now) continue;
            if (key < 0)
                input.struck.reset();
            else if (key < int (input.struck.size()))
                input.struck.reset (key);
        }
    }

    void liftSustain (int channel)
    {
        channels[channel].sustain = false;
        for (auto& v : voices)
            if (v.active && v.channel == channel && v.sustained) releaseVoice (v);
    }

    // A voice the mixers leave out. A note that waits for its turn in a strum is none: its first samples are to come.
    bool silent ([[maybe_unused]] const Voice& v) const
    {
#ifdef REVERIE_SP16
        return __builtin_expect (mayBeSilent, false) && v.silent();
#else
        return false;
#endif
    }

    // What a voice that makes room must know of the note that takes it.
    struct NewNote
    {
        int wait = 0; // the ticks until it begins
        int32_t loudest = 0; // loudestVoice() at the strike
    };

    NewNote newNote() const
    {
#ifdef REVERIE_SP16
        return { 0, loudestVoice() };
#else
        return {};
#endif
    }

    // A voice for a note of chord `group`: a free one, else the quietest letting go, else the oldest held, each
    // taken from another chord first (a chord struck when every voice began on this sample never takes its own
    // notes). Of voices born on one sample the earliest chord's go first (chords count up), so a fifth chord struck
    // with four others takes the first one's notes, not the fourth's. The stolen voice's sound fades out apart (no
    // click) and it starts clean.
    Voice& allocate (uint32_t group, NewNote next)
    {
        const auto rather = [group] (const Voice& v, const Voice* best, bool quieter) {
            if (best == nullptr) return true;
            if ((v.group == group) != (best->group == group)) return best->group == group;
            if (quieter) return v.amp.level < best->amp.level;
            return v.born < best->born || (v.born == best->born && (int32_t) (v.group - best->group) < 0);
        };
        Voice* best = nullptr;
        for (auto& v : voices)
        {
            if (! v.active) return v;
            if (! v.gated && rather (v, best, true)) best = &v;
        }
        if (best == nullptr)
            for (auto& v : voices)
                if (rather (v, best, false)) best = &v;
        fadeOut (*best, next);
        best->active = false;
        return *best;
    }

#if defined(REVERIE_SP16) && defined(__arm__)
    struct ChordSlots
    {
        static_assert (maxChordNotes <= maxVoices, "every chord note has an original slot candidate");
        static_assert (maxVoices < 32, "the top bit of tied is not a voice");
        static constexpr uint32_t overlaps = 1u << 31;
        uint32_t free = 0, releasing = 0, held = 0;
        // The candidates still tied with the last steal, or `overlaps` when glide already gave this chord voices.
        uint32_t tied = 0;
    };

    ChordSlots chordSlots (uint32_t group, NewNote& next) const
    {
        // Steal fades use the loudest gain at the strike, before the first
        // allocation. Read it in the same pass that finds the slots.
        ChordSlots slots;
        // Positive float bits sort by level. Negative values lose to the
        // initial zero and subnormals cannot start an audible fade.
        int32_t loudest = 0;
        for (int i = 0; i < maxVoices; ++i)
        {
            const Voice& voice = voices[i];
            int32_t level;
            std::memcpy (&level, &voice.ampNow, sizeof (level));
            loudest = std::max (loudest, level);
            const uint32_t bit = 1u << i;
            if (! voice.active) slots.free |= bit;
            else
            {
                if (voice.group == group) slots.tied = ChordSlots::overlaps;
                if (voice.gated) slots.held |= bit;
                else slots.releasing |= bit;
            }
        }
        next.loudest = loudest;
        return slots;
    }

    // Each search returns every candidate tied for its choice. The scan runs in slot order and keeps the first of
    // equals, so the lowest of them is the choice. Rescans would take the rest next, in slot order: nothing between
    // a chord's allocations moves another voice's level or age.
    uint32_t selectReleasing (uint32_t candidates) const
    {
        const int first = __builtin_ctz (candidates);
        uint32_t same = 1u << first;
        float level = voices[first].amp.level;
        for (uint32_t rest = candidates & (candidates - 1); rest != 0; rest &= rest - 1)
        {
            const int index = __builtin_ctz (rest);
            const float other = voices[index].amp.level;
            if (other <= level)
            {
                if (other < level) level = other, same = 1u << index;
                else same |= 1u << index;
            }
        }
        return same;
    }

    uint32_t selectHeld (uint32_t candidates) const
    {
        const int first = __builtin_ctz (candidates);
        uint32_t same = 1u << first;
        uint64_t born = voices[first].born;
        uint32_t group = voices[first].group;
        for (uint32_t rest = candidates & (candidates - 1); rest != 0; rest &= rest - 1)
        {
            const int index = __builtin_ctz (rest);
            const Voice& v = voices[index];
            if (v.born < born || (v.born == born && (int32_t) (v.group - group) < 0))
                born = v.born, group = v.group, same = 1u << index;
            else if (v.born == born && v.group == group) same |= 1u << index;
        }
        return same;
    }

    Voice& allocate (uint32_t group, NewNote next, ChordSlots& slots)
    {
        // Glide can put existing voices in this chord before the first
        // allocation. Keep the per-voice group preference in that case.
        if ((int32_t) slots.tied < 0) return allocate (group, next);
        if (__builtin_expect (slots.tied == 0, 1))
        {
            if (slots.free != 0)
            {
                const int index = __builtin_ctz (slots.free);
                slots.free &= slots.free - 1;
                return voices[index];
            }
            // The incoming chord uses fewer than maxVoices slots. Its new held
            // voices cannot outrank any untouched voice from a different chord.
            uint32_t& candidates = slots.releasing != 0 ? slots.releasing : slots.held;
            slots.tied = slots.releasing != 0 ? selectReleasing (candidates) : selectHeld (candidates);
            candidates &= ~slots.tied;
        }
        const int best = __builtin_ctz (slots.tied);
        slots.tied &= slots.tied - 1;
        Voice& voice = voices[best];
        voice.active = false; // fadeOut copies only the render state
        fadeOut (voice, next);
        return voice;
    }
#endif

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // The render state is 22 doublewords. Two block transfers copy it in line; the struct
    // assignment called libc's memcpy.
    static void copyRenderState (VoiceRenderState& to, const VoiceRenderState& from)
    {
        static_assert (sizeof (VoiceRenderState) == 176 && alignof (VoiceRenderState) >= 8);
        using Bytes = char[sizeof (VoiceRenderState)];
        const char* source = reinterpret_cast<const char*> (&from);
        char* target = reinterpret_cast<char*> (&to);
        asm ("vldmia %0!, {d16-d31}\n\t"
             "vstmia %1!, {d16-d31}\n\t"
             "vldmia %0, {d16-d21}\n\t"
             "vstmia %1, {d16-d21}"
             : "+r" (source), "+r" (target), "=m" (*reinterpret_cast<Bytes*> (&to))
             : "m" (*reinterpret_cast<const Bytes*> (&from))
             : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23",
               "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31");
    }
#endif

#ifdef REVERIE_SP16
    // The loudest voice when a key is struck, as the bits of its gain: those of a positive float are close to its logarithm.
    int32_t loudestVoice() const
    {
        float loudest = 0.0f;
        for (const auto& v : voices) loudest = std::max (loudest, v.ampNow);
        int32_t bits;
        std::memcpy (&bits, &loudest, sizeof (bits));
        return bits;
    }

    // The control ticks a stolen voice fades over by its loudness: `stealTicks` for the loudest voice, two and a half
    // fewer for each halving (6 dB) below it.
    static int fadeTicks (const Voice& taken, int32_t loudest)
    {
        int32_t bits;
        std::memcpy (&bits, &taken.ampNow, sizeof (bits));
        return std::max (stealTicks - (((loudest - bits) >> 20) * 5 >> 4), shortStealTicks);
    }

    // The ticks a stolen voice may fade over at most: `strumFade`, or as long as it would have sounded by itself where
    // it is choked, in a short release or a pluck that decays to nothing (a straight line of 2 / c ticks holds as much as
    // losing the share c a tick).
    int ownTicks (const Voice& taken) const
    {
        const bool plucked = taken.amp.stage == Envelope::decay && sh.amp.sustain <= 0.0f;
        const float lost = taken.choking ? 0.4f : ! taken.gated ? sh.amp.release : plucked ? sh.amp.decay : 0.0f;
        return lost * (float) strumFade <= 2.0f ? strumFade : std::max ((int) (2.0f / lost), shortStealTicks);
    }

    // A choke (All Sound Off too) ends the fades of its notes as fast as the voices it chokes.
    __attribute__((noinline, cold)) void chokeFades (int key, int channel)
    {
        for (uint32_t m = fadingSlots; m != 0; m &= m - 1)
        {
            const int slot = __builtin_ctz (m);
            if ((channel < 0 || channel == fadeChannel[slot]) && (key < 0 || key == fadeKey[slot]) && fadeTicksLeft[slot] > shortStealTicks)
                rampOut (slot, shortStealTicks);
        }
    }

    // The unison counts changed. The fades keep the streams and the gains they had.
    __attribute__((noinline, cold)) void keepFadeUnison (const int (&before)[2])
    {
        for (uint32_t m = fadingSlots; m != 0; m &= m - 1)
        {
            const uint32_t bit = m & -m;
            uint8_t (&own)[2] = fadeUnison[__builtin_ctz (m)];
            if ((ownUnison & bit) == 0) own[0] = (uint8_t) before[0], own[1] = (uint8_t) before[1];
            const bool differs = own[0] != sh.unison[0] || own[1] != sh.unison[1];
            ownUnison = differs ? ownUnison | bit : ownUnison & ~bit;
        }
    }

    // Mix the fades that kept their own unison counts, one by one, after all others.
    template <typename Mix>
    __attribute__((noinline, cold)) void mixOwnUnison (Mix&& mix)
    {
        const int now[2] = { sh.unison[0], sh.unison[1] };
        for (uint32_t m = fadingSlots & ownUnison; m != 0; m &= m - 1)
        {
            const int slot = __builtin_ctz (m);
            sh.unison[0] = fadeUnison[slot][0], sh.unison[1] = fadeUnison[slot][1];
            mix (fading[slot]);
        }
        sh.unison[0] = now[0], sh.unison[1] = now[1];
    }
#endif

    // The fades that share the voices' unison counts.
    uint32_t plainFades() const
    {
#ifdef REVERIE_SP16
        return fadingSlots & ~ownUnison;
#else
        return fadingSlots;
#endif
    }

    // The fade in a slot goes to silence in a straight line that ends with a control tick: this one counts as the first,
    // also on its first sample, where it has yet to run and count down.
    void rampOut (int slot, int ticks)
    {
        VoiceRenderState& f = fading[slot];
        const float samples = (float) (ticks * tickSize - tickPos);
        f.ampStep = -f.ampNow / samples;
        f.airStep = -f.airNow / samples;
        fadeTicksLeft[slot] = (uint8_t) (tickPos == 0 ? ticks : ticks - 1);
    }

    // A stolen voice's sound fades in a free slot. A busy one is never taken: with all of them fading, the voice stops
    // at once. Two strikes within a millisecond take the first one's notes too, before anyone has heard them: a fade
    // each would add half as many voices again to the most expensive block there is.
    void fadeOut (Voice& v, [[maybe_unused]] NewNote next)
    {
        constexpr uint32_t all = ~0u >> (32 - fadeSlots);
        if (v.waitTicks > 0 || (v.ampNow <= 1e-6f && v.airNow <= 1e-6f) || fadingSlots == all) return;
        const int slot = __builtin_ctz (~fadingSlots);
#ifdef REVERIE_SP16
        if (slot >= maxVoices && v.ampNow < barelyBegun && v.airNow < barelyBegun) return;
#endif
        VoiceRenderState& f = fading[slot];
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // Transfer the live pan row and its short-span gains to the new fade.
        // The incoming note can use the old fade slot's short-span storage.
        const uint8_t spare = f.shortPanSlot;
        releasePan (f.pan);
        copyRenderState (f, v);
        v.pan = nullptr;
        v.shortPanSlot = spare;
        v.shortPan = ShortPan::empty;
#else
        f = v;
#endif
        const uint32_t bit = 1u << slot;
#ifdef REVERIE_SP16
        const int own = ownTicks (v);
        int ticks = std::min (fadeTicks (v, next.loudest), own);
        const int room = tickPos == 0 ? next.wait - 1 : next.wait; // the ticks that end before the new note begins
        strumFades &= ~bit, ownUnison &= ~bit;
        fadeChannel[slot] = (uint8_t) v.channel, fadeKey[slot] = (uint8_t) v.key;
        if (room >= ticks) ticks = std::min (room, own), strumFades |= bit;
        else if (__builtin_popcount (fadingSlots & ~strumFades) >= longFades) ticks = std::max (room, shortStealTicks);
#else
        constexpr int ticks = stealTicks;
#endif
        f.morphStep[0] = f.morphStep[1] = 0.0f;
        fadingSlots |= bit;
        rampOut (slot, ticks);
    }

    void start (Voice& v, int key, uint32_t group, int note, float vel, float gain, int index, int size, bool isBass, int wait, bool latching,
                int notLetGo = -1)
    {
        v.active = true, v.gated = true, v.latched = latching, v.sustained = false, v.choking = false;
        v.key = key, v.group = group, v.index = index, v.size = size, v.isBass = isBass;
        v.birthGroup = group, v.birthSeed = rng.s;
        v.waitTicks = wait;
        v.releaseIn = notLetGo; // -1, or strumHeld
        v.velocity = vel, v.gain = gain;
        v.pitch = v.target = (float) note;
        v.born = now;
        v.amp = Envelope {}, v.flt = Envelope {};
        v.ampNow = 0.0f, v.airNow = 0.0f, v.airStep = 0.0f;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        for (auto& f : v.filterState) f.clear();
#else
        for (auto& f : v.fl) f.clear();
        for (auto& f : v.fr) f.clear();
#endif
        v.ampStep = 0.0f;
        v.amp.level = 0.0f;
        v.frame[0] = v.frame[1] = -1;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        v.panUnison[0] = 0;
#else
        v.panAt = -9.0f;
#endif
        v.lfoPhase = rng.unit();
        v.lfoRandom = v.lfoRandomTarget = rng.bipolar();
        v.ticks = 0;
        v.drift[0] = rng.bipolar() * 0.5f, v.drift[1] = rng.bipolar() * 0.5f;
        v.startBeat = beatClock;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        static_assert (maxStreams == 8, "two four-lane batches");
        if (fast::neonMatchesScalar())
        {
            const float32x4_t one = vdupq_n_f32 (1.0f);
            for (int c = 0; c < 2; ++c)
            {
                const int base = 4 * c;
                v.phase[base + 0] = rng.next();
                const uint32_t w0 = rng.next();
                v.phase[base + 1] = rng.next();
                const uint32_t w1 = rng.next();
                v.phase[base + 2] = rng.next();
                const uint32_t w2 = rng.next();
                v.phase[base + 3] = rng.next();
                const uint32_t w3 = rng.next();
                const uint32x2_t lo = vset_lane_u32 (w1, vdup_n_u32 (w0), 1);
                const uint32x2_t hi = vset_lane_u32 (w3, vdup_n_u32 (w2), 1);
                const uint32x4_t draws = vcombine_u32 (lo, hi);
                vst1q_f32 (v.wobble + base, vsubq_f32 (vcvtq_n_f32_u32 (vshrq_n_u32 (draws, 8), 23), one));
            }
        }
        else
#endif
        for (int s = 0; s < maxStreams; ++s)
        {
            v.phase[s] = rng.next();
            v.wobble[s] = rng.bipolar();
        }
        if (wait == 0)
        {
            begin (v);
            if (tickPos != 0) control (v, true); // on a tick's first sample the tick works it out
        }
    }

    // The voice sounds from now: its envelopes start.
    static void begin (Voice& v)
    {
        v.amp.trigger();
        v.flt.trigger();
    }

    // --- The control tick ------------------------------------------------------------------------------------------
    // Returns true when this tick's voices are already in left and right: mixed ahead, a whole tick of them.
    REVERIE_AUDIO_CODE (tick) __attribute__((noinline)) bool tick ([[maybe_unused]] float* left,
                                                                   [[maybe_unused]] float* right,
                                                                   [[maybe_unused]] uint32_t frames)
    {
        int active = 0;
        bool heard = true; // a voice that is not silent()
        [[maybe_unused]] float newestFilter = 0.0f;
        bool mixed = false;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (__builtin_expect (aheadLeft > 0, false))
        {
            --aheadLeft;
            active = ahead.active;
            newestFilter = ahead.newestFilter[aheadAt++];
            mixed = true;
            goto tick_end;
        }
        if (frames >= 2 * tickSize && activeCount >= byVoiceMinimum && ! mayBeSilent && now >= byVoiceAfter)
        {
            const int ticks = renderByVoice (left, right, (int) std::min<uint32_t> (frames / tickSize, byVoiceTicks), ahead);
            if (ticks > 0)
            {
                aheadLeft = ticks - 1, aheadAt = 1;
                active = ahead.active;
                newestFilter = ahead.newestFilter[0];
                mixed = true;
                goto tick_end;
            }
            if (ticks < 0) byVoiceAfter = now + frames; // a voice may end: tick by tick for the rest of this span
        }
#endif
        for (uint32_t m = fadingSlots; m != 0; m &= m - 1)
        {
            uint8_t& ticksLeft = fadeTicksLeft[__builtin_ctz (m)];
            if (ticksLeft == 0) fadingSlots &= ~(m & -m);
            else --ticksLeft;
        }
        // Asleep (nothing sounds, the tails are gone): the knobs go straight to their values and the clocks run on.
        if (! fxAwake && activeCount == 0)
        {
            if (dirty || smoothing)
            {
                snapKnobs();
                dirty = smoothing = false;
                stale = true;
            }
            volumeNow = target[ParamId::volume], volumeStep = 0.0f;
            advanceClocks();
            return false;
        }
        // The knobs, smoothed (about 20 ms), and what they mean worked out again while any moves.
        if (dirty || smoothing)
        {
            bool moving = false;
            const auto advance = [&] (int i)
            {
                const float previous = smooth[i];
                smooth[i] += (target[i] - smooth[i]) * smoothCoef;
                if (std::fabs (target[i] - smooth[i]) <= 1e-6f * (1.0f + std::fabs (target[i])))
                {
                    smooth[i] = target[i];
                    return true;
                }
                // At high rates a float may stop changing just outside the tolerance. Keep
                // its settled value: later ticks would calculate exactly the same coefficients.
                if (smooth[i] != previous) moving = true;
                return false;
            };
#if defined(REVERIE_SP16) && defined(__arm__)
            for (int word = 0; word < knobWords; ++word)
                for (uint32_t bits = pendingKnobs[word]; bits; bits &= bits - 1)
                {
                    const int i = 32 * word + __builtin_ctz (bits);
                    if (smooth[i] == target[i] || advance (i)) pendingKnobs[word] &= ~(bits & -bits);
                }
#else
            for (int i = 0; i < engineParamCount; ++i)
            {
                if (smooth[i] == target[i]) continue;
                if (paramTable[i].kind != Kind::continuous) { smooth[i] = target[i]; continue; }
                advance (i);
            }
#endif
            dirty = false, smoothing = moving;
            derive();
            stale = false;
        }
        else if (stale)
            derive(), stale = false;
        tickClocks();

        // Latch turned off: latched chords whose pads are up let go.
        if (mayHaveLatchedVoices && target[ParamId::latch] < 0.5f)
        {
            mayHaveLatchedVoices = false;
            for (auto& v : voices)
                if (v.active && v.latched)
                {
                    v.latched = false;
                    if (!v.pressed) releaseVoice (v);
                }
        }
        newestVoice = nullptr;
        for (const auto& v : voices)
            if (v.active && (v.waitTicks == 0 || v.waitTicks == 1)
                && (newestVoice == nullptr || v.born > newestVoice->born || (v.born == newestVoice->born && v.index < newestVoice->index)))
                newestVoice = &v;
        if (mayHaveFollowers) followChords();
        heard = false;
#ifdef REVERIE_SP16
        mayBeSilent = false;
#endif
        {
            const uint32_t fpMode = scalarFpMode();
            for (auto& v : voices)
            {
                if (! v.active) continue;
                if (v.waitTicks > 0)
                {
                    ++active;
                    heard = true;
                    ++v.ticks;
                    if (--v.waitTicks != 0) continue;
                    v.ticks = 0;
                    if (v.gated) begin (v); // one let go while it waited is already falling with its chord
                    control (v, true, fpMode);
                    continue;
                }
                // (A note let go on the sample it struck, on this tick's, waits for this first tick before counting.)
                if (v.releaseIn > 0 && v.ticks > 0 && --v.releaseIn == 0) v.releaseNow();
                control (v, false, fpMode);
                if (v.active) ++active, heard = heard || ! v.silent();
            }
        }
        newestFilter = newestVoice != nullptr ? newestVoice->flt.level : 0.0f;

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    tick_end:
#endif
        activeCount = active;

        // Effects
        const float vol = sh.volume;
        if (! volumePrimed) volumeNow = vol, volumePrimed = true;
        volumeStep = (vol - volumeNow) / (float) tickSize;
        ensemble.control (smooth[ParamId::ensMix], smooth[ParamId::ensDepth], sh.ensHz);
        const double beat = 60.0 / tempo; // the delay line limits the selected duration to its capacity
        const int dlyAt = std::clamp ((int) smooth[ParamId::dlyTime], 0, (int) (sizeof (delayBeats) / sizeof (delayBeats[0])) - 1);
        if (dlyAt != delayDivisionAt) delayDivisionAt = dlyAt, delayDivision = delayBeats[dlyAt];
        delay.control (smooth[ParamId::dlyMix], (float) (delayDivision * beat), smooth[ParamId::dlyFeedback]);
        reverb.control (smooth[ParamId::revMix], smooth[ParamId::revSize], sh.decay, sh.damp, sh.predelay, smooth[ParamId::shimmer]);
#ifdef REVERIE_SP16
        if (heard && ! fxAwake) // Sustain brought a silent held note back
        {
            fxAwake = true, silentTicks = ending = 0;
            for (const auto& v : voices)
                if (v.active) fxChannels |= 1u << v.channel;
        }
#endif
        // Asleep once nothing sounds and the tails have ended.
        if (fxAwake)
        {
#ifdef REVERIE_SP16
            phaser.control (smooth[ParamId::phaserMix], smooth[ParamId::phaserRate], smooth[ParamId::phaserFeedback],
                            smooth[ParamId::phaserEnv], newestFilter);
#endif
            if (heard)
                silentTicks = ending = 0;
            else if (! tailEnded())
                ending = 0;
#ifdef REVERIE_SP16
            else if (ending == 0)
                ending = endingTicks;
            else if (--ending == 0)
#else
            else
#endif
            {
                fxAwake = false;
                fxChannels = 0;
                resetEffects();
            }
        }
        tel->peak.store (tickPeak, std::memory_order_relaxed);
        tickPeak = 0.0f;
        return mixed;
    }

    // Once a tick without a voice to hear: the output has been silent for so long that no echo can follow.
    bool tailEnded()
    {
        float silence = 2e-6f, seconds = 4.0f; // the longest delay fits in it
#ifdef REVERIE_SP16
        // Silence under a Volume that hides the tail says nothing about it: what follows is counted from the start.
        if (tailHidden != (volumeNow < 0.1f)) tailHidden = ! tailHidden, silentTicks = 0;
        // -96 dBFS, for as long as this delay takes to come round and the reverb's lines after it. Turned down to less
        // than a tenth, Volume hides a tail that it could bring back, so that keeps the long wait.
        if (! tailHidden)
        {
            silence = silentPeak, seconds = 0.5f;
            if (smooth[ParamId::dlyMix] > 0.0f) seconds += std::min ((float) (delayDivision * 60.0 / tempo), PingPong::longest);
        }
#endif
        if (! (tickPeak < silence))
        {
            silentTicks = 0;
            return false;
        }
        return ++silentTicks > (uint32_t) (seconds * tickRate);
    }

#ifdef REVERIE_SP16
    static constexpr float silentPeak = 1.5e-5f, silentLevel = 3e-5f; // of the output, and of a held note's envelope
    static constexpr uint32_t endingTicks = 64; // 23 ms at 44.1 kHz

    // The last of a tail nobody hears goes to silence in a straight line, over `ending` ticks.
    __attribute__((noinline, cold)) void fadeEnding (float* left, float* right, int n) const
    {
        for (int j = 0; j < n; ++j)
        {
            const float gain = ((float) ending - (float) (tickPos + j) / (float) tickSize) / (float) endingTicks;
            left[j] *= gain, right[j] *= gain;
        }
    }
#endif

    // The clocks for a new tick, and the Motion path's own point for the page.
    void tickClocks ([[maybe_unused]] uint32_t mode = scalarFpMode())
    {
        advanceClocks();
        float px = 0.0f, py = 0.0f;
#if defined(REVERIE_SP16) && defined(__arm__)
        sharedMotionPoint (1, 0, mode);
        px = motionPathX, py = motionPathY;
#else
        motionPoint (sh.motion, (float) (motionPhase - fast::floorPhase (motionPhase)), px, py);
#endif
        tel->pathX.store (std::clamp (sh.mx + sh.depth * px, -1.0f, 1.0f), std::memory_order_relaxed);
        tel->pathY.store (std::clamp (sh.my + sh.depth * py, -1.0f, 1.0f), std::memory_order_relaxed);
    }

    // The beat clock (the song's place while it plays, worked out for this tick's sample from the host's last
    // position; running on at the tempo while it is stopped) and Motion's own (free, or the beats when synced).
    __attribute__((noinline)) void advanceClocks()
    {
        if (songPlaying) beatClock = hostBeats + (double) (now - hostAt) * tempo / 60.0 / (double) rate;
        else beatClock += tempo / 60.0 * (double) tickSize / (double) rate;
        const bool sync = target[ParamId::motionSync] >= 0.5f;
        if (sync) motionPhase = beatClock / motionDivBeats[std::clamp ((int) target[ParamId::motionDiv], 0, 6)];
        else
        {
            // The rate at the knob's exact smoothed value, worked out once a value (the derived snapshot's copy
            // lags it while asleep, when derive() waits for the next note).
            const float k = smooth[ParamId::motionRate];
            if (k != motionHzAt) motionHzFor = motionHz (k), motionHzAt = k;
            motionPhase += (double) (motionHzFor / tickRate);
        }
        if (motionPhase > 1e6) motionPhase -= fast::floorPhase (motionPhase);
#if defined(REVERIE_SP16) && defined(__arm__)
        motionNow->ready[0] = motionNow->ready[1] = 0;
#endif
    }

#if defined(REVERIE_SP16) && defined(__arm__)
    struct CurveInputs
    {
        uint32_t mode = ~0u;
        float airTone = -1.0f, cutoff = -1.0f, lfoRate = -1.0f, motionRate = -1.0f,
              ensRate = -1.0f, decay = -1.0f, damp = -1.0f;
    } curveInputs;
#endif

    void deriveCurves (const float* p)
    {
        using namespace ParamId;
#if defined(REVERIE_SP16) && defined(__arm__)
        const uint32_t mode = fast::armScalarFpMode();
        const bool refresh = mode != curveInputs.mode;
        curveInputs.mode = mode;
        // Most edits leave these nonlinear curves alone. Match the scalar FP mode
        // as well as the knob value when reusing a result.
        const auto changed = [refresh] (float value, float& previous)
        {
            const bool update = refresh || value != previous;
            previous = value;
            return update;
        };
        if (changed (p[airTone], curveInputs.airTone))
            sh.airCoef = onePoleCoef (900.0f * std::pow (18.0f, p[airTone]), rate);
        if (refresh) sh.airHigh = onePoleCoef (350.0f, rate);
        if (changed (p[cutoff], curveInputs.cutoff)) sh.cutoffOct = std::log2 (cutoffHz (p[cutoff]));
        if (changed (p[lfoRate], curveInputs.lfoRate)) sh.lfoInc = lfoHz (p[lfoRate]) / tickRate;
        if (changed (p[motionRate], curveInputs.motionRate)) sh.motionRate = motionHz (p[motionRate]);
        if (changed (p[ensRate], curveInputs.ensRate)) sh.ensHz = ensHz (p[ensRate]);
        if (changed (p[revDecay], curveInputs.decay)) sh.decay = decaySeconds (p[revDecay]);
        if (changed (p[revDamp], curveInputs.damp)) sh.damp = dampHz (p[revDamp]);
#else
        sh.airCoef = onePoleCoef (900.0f * std::pow (18.0f, p[airTone]), rate);
        sh.airHigh = onePoleCoef (350.0f, rate);
        sh.cutoffOct = std::log2 (cutoffHz (p[cutoff]));
        sh.lfoInc = lfoHz (p[lfoRate]) / tickRate;
        sh.motionRate = motionHz (p[motionRate]);
        sh.ensHz = ensHz (p[ensRate]);
        sh.decay = decaySeconds (p[revDecay]);
        sh.damp = dampHz (p[revDamp]);
#endif
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // Thirty-two entries hold the rows a chord replacement keeps live at once. With sixteen they evicted each
    // other, and the evicted rows were built again as duplicates. The sixteen spare bytes after the cache keep
    // every later member, and the plug-in's fields after the engine, at the same place within a 32-byte cache
    // line. Nothing reads them, so they have no initializer: one would lengthen the plug-in's constructor and
    // move the oscillator code that follows it.
    static constexpr int panCacheSize = 32;
    alignas (16) PanGains pans[panSlots];
    uint8_t panCache[panCacheSize] {}, lineSpacing[16], panRefs[panSlots] {};
    uint64_t freePans = 0;

    void releasePan (const PanGains* pan)
    {
        if (pan == nullptr) return;
        const unsigned slot = (unsigned) (pan - pans);
        if (--panRefs[slot] == 0) freePans |= uint64_t (1) << slot;
    }

    void retainPan (uint8_t index)
    {
        if (panRefs[index]++ == 0) freePans &= ~(uint64_t (1) << index);
    }
#endif

    REVERIE_AUDIO_CODE (derive) void derive()
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // Unison counts and positions are derived here as well.
        std::fill_n (panCache, panCacheSize, noPan);
#endif
#if defined(REVERIE_SP16) && defined(__arm__)
        // A note can wake the engine between ticks, with a freshly derived shape or spread.
        motionNow->ready[0] = motionNow->ready[1] = 0;
#endif
        using namespace ParamId;
        const float* p = smooth;
        deriveCurves (p);
#ifdef REVERIE_SP16
        const int unisonBefore[2] = { sh.unison[0], sh.unison[1] };
#endif
        for (int o = 0; o < 2; ++o)
        {
            const uint32_t b = ParamId::osc (o, 0);
            const int wave = std::clamp ((int) p[b], 0, waveCount - 1);
#if defined(REVERIE_SP16) && defined(__arm__)
            sh.tables[o] = waveBank ? waveBank->bandTable (wave) : nullptr;
#else
            sh.wave[o] = wave;
#endif
            sh.pos[o] = p[b + 1];
            sh.offset[o] = 12.0f * p[b + 2] + p[b + 3] + p[b + 4] * 0.01f;
            sh.unison[o] = std::clamp ((int) p[b + 5], 1, maxUnison);
            sh.detune[o] = detuneCents (p[b + 6]) * 0.01f;
            sh.level[o] = p[b + 7];
        }
#ifdef REVERIE_SP16
        if (fadingSlots != 0 && (sh.unison[0] != unisonBefore[0] || sh.unison[1] != unisonBefore[1])) keepFadeUnison (unisonBefore);
#endif
        sh.width = p[width];
        sh.air = p[air] * p[air] * 0.35f;
        sh.drift = driftCents (p[drift]) * 0.01f;
        sh.filter = (int) p[filterType];
        sh.reso = p[resonance];
        sh.envAmt = p[filterEnv] * 6.0f;
        sh.keyTrack = p[keyTrack];
        sh.velCut = p[velCutoff];
        const float tickMs = 1000.0f / tickRate;
        sh.amp.update (p[ampAttack], p[ampDecay], p[ampSustain], p[ampRelease], tickMs);
        sh.flt.update (p[fltAttack], p[fltDecay], p[fltSustain], p[fltRelease], tickMs);
        sh.lfoShape = (int) p[lfoShape];
        sh.lfoFadeTicks = std::max (1.0f, lfoDelayMs (p[lfoDelay]) * 0.001f * tickRate);
        sh.lfoPitch = p[lfoPitch] * 0.5f; // up to 50 cents
        sh.lfoCutoff = p[lfoCutoff] * 2.0f;
        sh.lfoWave = p[lfoWave] * 0.5f;
        sh.motion = (int) p[motionShape];
        sh.sync = p[motionSync] >= 0.5f;
        sh.divBeats = motionDivBeats[std::clamp ((int) p[motionDiv], 0, 6)];
        sh.depth = sh.motion == Motion::off ? 0.0f : p[motionDepth];
        sh.spreadPath = p[motionSpread];
        sh.retrig = p[motionRetrig] >= 0.5f;
        sh.mx = p[motionX];
        sh.my = std::clamp (p[motionY] + wheel, -1.0f, 1.0f);
        const uint32_t dests[motionRouteCount] = { xDest1, xDest2, yDest1, yDest2 };
        std::fill_n (sh.routeIndex, Dest::count, uint8_t (0));
        // Routes assigned to the same destination accumulate in their original order.
        for (int i = 0; i < motionRouteCount; ++i)
        {
            const int dest = std::clamp ((int) p[dests[i]], 0, Dest::count - 1);
            uint8_t& index = sh.routeIndex[dest];
            if (index == 0) index = (uint8_t) (i + 1);
            sh.routeSlot[i] = index;
            sh.amt[i] = p[dests[i] + 1];
        }
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // The four accumulated routes occupy 16 bytes. Slot zero maps outside
        // this table, so an unmapped destination reads four zero bytes.
        const int fields[] = { Dest::lfoDepth, Dest::detune, Dest::width, Dest::resonance,
                               Dest::level, Dest::air, Dest::oscMix, Dest::oscMix };
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j)
                sh.routeBytes[4 * i + j] = uint8_t (4 * (sh.routeIndex[fields[i]] - 1) + j);
        static_assert (motionRouteCount == 4);
        sh.distinctRoutes = sh.routeSlot[1] == 2 && sh.routeSlot[2] == 3 && sh.routeSlot[3] == 4;
#endif
        for (int o = 0; o < 2; ++o) sh.unisonGain[o] = 1.0f / std::sqrt ((float) sh.unison[o]);
        // Preserve the original constant-folded positions under every host
        // rounding mode. In particular the two inner lanes are asymmetric.
        static_assert (maxUnison == 4);
        static constexpr float positions[maxUnison][maxUnison] {
            { 0.0f },
            { -1.0f, 1.0f },
            { -1.0f, 0.0f, 1.0f },
            { -1.0f, -1.0f + 2.0f / 3.0f, -1.0f + 4.0f / 3.0f, 1.0f }
        };
        static_assert (positions[3][1] == -0x1.555554p-2f && positions[3][2] == 0x1.555558p-2f,
                       "four-stream positions retain the original rounded divisions");
        for (int o = 0; o < 2; ++o)
            std::copy_n (positions[sh.unison[o] - 1], maxUnison, sh.at[o]);
        sh.volume = p[ParamId::volume];
        sh.predelay = predelayMs (p[ParamId::revPredelay]);
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // The right pan angle is already in [0, pi/2], the reduced range of fast::sin.
    static float32x4_t panPolynomial (float32x4_t x)
    {
        const auto& c = fast::sineCoefficients;
        const float32x4_t x2 = vmulq_f32 (x, x);
        const float32x4_t inner = vmlaq_n_f32 (vdupq_n_f32 (c[1]), x2, c[2]);
        return vmulq_f32 (x, vmlaq_f32 (vdupq_n_f32 (c[0]), x2, inner));
    }

    static float32x4_t panCosine (float32x4_t angle)
    {
        // Use the same offset and reduction as fast::cos, including the wrap near pi.
        const float32x4_t pi = vdupq_n_f32 (3.14159265f), halfPi = vmulq_n_f32 (pi, 0.5f);
        angle = vaddq_f32 (angle, vdupq_n_f32 (1.5707963f));
        const float32x4_t turns = vmlaq_n_f32 (vdupq_n_f32 (0.5f), angle, 0.15915494f);
        float32x4_t x = vmlsq_n_f32 (angle, vcvtq_f32_s32 (vcvtq_s32_f32 (turns)), 6.2831853f);
        x = vbslq_f32 (fast::greaterThan (x, halfPi), vsubq_f32 (pi, x), x);
        x = vbslq_f32 (fast::greaterThan (fast::negated (halfPi), x), vsubq_f32 (fast::negated (pi), x), x);
        return panPolynomial (x);
    }

    void setVoicePan (Voice& voice, float width, float home)
    {
        uint32_t bits;
        std::memcpy (&bits, &width, sizeof (bits));
        const unsigned side = voice.isBass ? 2u : (unsigned) voice.index & 1u;
        const unsigned index = ((bits >> 8) ^ (bits >> 15) ^ side) & (panCacheSize - 1);
        const uint8_t cached = panCache[index];
        // Use the exact inputs: the per-voice pan threshold is still applied
        // before looking here, even when a different voice reused the cache.
        if (cached != noPan && std::memcmp (&pans[cached].width, &width, sizeof (width)) == 0
            && std::memcmp (&pans[cached].home, &home, sizeof (home)) == 0)
        {
            if (voice.pan != &pans[cached])
            {
                releasePan (voice.pan);
                retainPan (cached);
                voice.pan = &pans[cached];
            }
            return;
        }
        // Release this voice's old row before claiming one. Even with all
        // fade slots occupied, at most panSlots - 1 owners remain here.
        releasePan (voice.pan);
        const uint8_t slot = (uint8_t) __builtin_ctzll (freePans);
        panCache[index] = slot;
        retainPan (slot);
        PanGains& pan = pans[slot];
        voice.pan = &pan;
        pan.width = width;
        pan.home = home;
        fillVoicePan (pan, width, home);
    }

    // Keep construction of a new row out of the common pan-cache hit path.
    REVERIE_AUDIO_CODE (fillVoicePan) __attribute__((noinline)) void fillVoicePan (PanGains& pan, float width, float home) const
    {
        for (int o = 0; o < 2; ++o)
        {
            const int n = sh.unison[o], stream = o * maxUnison;
            const float32x4_t spread = vmulq_n_f32 (vld1q_f32 (sh.at[o]), width);
            float32x4_t position = vmlaq_n_f32 (vdupq_n_f32 (home), spread, o == 0 ? 0.8f : -0.8f);
            position = vminq_f32 (vmaxq_f32 (position, vdupq_n_f32 (-1.0f)), vdupq_n_f32 (1.0f));
            const float32x4_t angle = vmulq_n_f32 (vaddq_f32 (position, vdupq_n_f32 (1.0f)), 0.78539816f);
            vst1q_f32 (pan.left + stream, panCosine (angle));
            vst1q_f32 (pan.right + stream, panPolynomial (angle));
            // A fade can still use these lanes when unison increases.
            for (int j = n; j < maxUnison; ++j)
            {
                pan.left[stream + j] = pan.left[stream + n - 1];
                pan.right[stream + j] = pan.right[stream + n - 1];
            }
        }
    }

#endif

    MotionRoutes& voiceMotion (const Voice& v, MotionRoutes& local, uint32_t mode)
    {
#if defined(REVERIE_SP16) && defined(__arm__)
        // Free-running voices at the same chord position share all four route sums.
        if (sh.depth == 0.0f) return sharedMotionPoint (1, 0, mode);
        if (!sh.retrig) return sharedMotionPoint (v.size, v.index, mode);
#endif
        float px = 0.0f, py = 0.0f;
        if (sh.depth > 0.0f)
        {
            const double t = sh.retrig
                ? (sh.sync ? (beatClock - v.startBeat) / sh.divBeats : (double) v.ticks * (double) sh.motionRate / (double) tickRate)
                : motionPhase;
            const float place = v.size > 1 ? sh.spreadPath * (float) v.index / (float) v.size : 0.0f;
            const float phase = (float) (t - fast::floorPhase (t)) + place;
#if defined(REVERIE_SP16) && defined(__arm__)
            // Strums and releases can give two voices at the same chord
            // position different clocks. Only reuse an exact match, including
            // the scalar mode. A collision replaces a row, never a phase.
            MotionCache& cache = *motionNow;
            static_assert (maxChordNotes < 32 && sizeof (cache.points) / sizeof (*cache.points) > maxChordNotes);
            uint32_t key;
            std::memcpy (&key, &phase, sizeof (key));
            const uint32_t row = v.index;
            const uint32_t bit = 2u << row;
            MotionRoutes& point = cache.points[1 + row];
            if ((cache.ready[0] & bit) && cache.phases[row] == key && point.fpMode == mode) return point;
            motionPoint (sh.motion, phase, px, py, mode);
            routeMotion (point, px, py, mode);
            cache.phases[row] = key;
            cache.ready[0] |= bit;
            return point;
#else
            motionPoint (sh.motion, phase, px, py, mode);
#endif
        }
        routeMotion (local, px, py, mode);
        return local;
    }

    // A voice's controls for the coming tick (or, `starting`, the rest of this one).
    REVERIE_AUDIO_CODE (control) void control (Voice& v, bool starting, [[maybe_unused]] uint32_t fpMode = scalarFpMode())
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        v.shortPan = ShortPan::empty;
#endif
        const int left = starting ? tickSize - tickPos : tickSize; // samples until the next tick
#ifdef REVERIE_SP16
        float amp = v.amp.step (sh.amp);
        if (amp < silentLevel && v.amp.stage == Envelope::decay && sh.amp.sustain <= 0.0f)
            amp = v.amp.level = 0.0f, mayBeSilent = true; // Voice::silent()
#else
        const float amp = v.amp.step (sh.amp);
#endif
        const float flt = v.flt.step (sh.flt);
        if (v.choking) v.amp.level *= 0.6f; // gone within a few milliseconds
        ++v.ticks;

        // Glide (Chord Glide: about 95 % of the way in the glide time). The coefficient is every gliding voice's
        // alike: worked out once for each exact value of the knob as set (never from the smoothed snapshot,
        // which lags it while it moves).
        if (v.pitch != v.target)
        {
            const float g = target[ParamId::glide];
            if (g != glideCoefAt)
            {
                const float gms = glideMs (g);
                glideCoef = gms <= 0.0f ? 1.0f : 1.0f - std::exp (-3.0f * 1000.0f / (gms * tickRate));
                glideCoefAt = g;
            }
            v.pitch += (v.target - v.pitch) * glideCoef;
            if (std::fabs (v.target - v.pitch) < 1e-4f) v.pitch = v.target;
        }

        // LFO (its own phase a voice, faded in after the note starts)
        v.lfoPhase += sh.lfoInc;
        if (v.lfoPhase >= 1.0f)
        {
#if defined(REVERIE_SP16) && defined(__arm__)
            // 20 Hz maximum at a control rate of at least 8000 / 16 Hz. At most one wrap per tick.
            v.lfoPhase -= 1.0f;
#else
            v.lfoPhase -= fast::floorPhase (v.lfoPhase);
#endif
            v.lfoRandomTarget = rng.bipolar();
        }
        float lfo;
        switch (sh.lfoShape)
        {
            case LfoShape::triangle: lfo = 1.0f - 4.0f * std::fabs (v.lfoPhase - 0.5f); break;
            case LfoShape::drift:
                v.lfoRandom += (v.lfoRandomTarget - v.lfoRandom) * std::min (1.0f, sh.lfoInc * 4.0f);
                lfo = v.lfoRandom;
                break;
#if defined(REVERIE_SP16) && defined(__arm__)
            default: lfo = fast::sinOfUnitPhase (v.lfoPhase); break;
#else
            default: lfo = fast::sin (6.2831853f * v.lfoPhase); break;
#endif
        }
#if defined(REVERIE_SP16) && defined(__arm__)
        const float lfoTicks = (float) v.ticks;
        if (lfoTicks < sh.lfoFadeTicks) lfo *= lfoTicks / sh.lfoFadeTicks;
#else
        lfo *= std::min (1.0f, (float) v.ticks / sh.lfoFadeTicks);
#endif

        // Drift: each oscillator's own slow wander (an Ornstein-Uhlenbeck walk, about half a hertz)
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (__builtin_expect (fast::neonMatchesScalar (fpMode), true))
        {
            // Consume the same two random values in oscillator order.
            const uint32_t raw0 = rng.next(), raw1 = rng.next();
            uint32x2_t draws = vdup_n_u32 (raw0);
            draws = vset_lane_u32 (raw1, draws, 1);
            const float32x2_t random = vsub_f32 (vcvt_n_f32_u32 (vshr_n_u32 (draws, 8), 23), vdup_n_f32 (1.0f));
            const float32x2_t previous = vld1_f32 (v.drift);
            const float32x2_t change = vmls_n_f32 (vmul_n_f32 (random, 0.0775f), previous, 0.001f);
            vst1_f32 (v.drift, vadd_f32 (previous, change));
        }
        else
#endif
            for (int o = 0; o < 2; ++o) v.drift[o] += 0.0775f * rng.bipolar() - 0.001f * v.drift[o];

        MotionRoutes localRoutes;
        MotionRoutes& routes = voiceMotion (v, localRoutes, fpMode);
        const int slot = (int) (&v - voices);
        tel->x[slot].store (routes.x, std::memory_order_relaxed);
        tel->y[slot].store (routes.y, std::memory_order_relaxed);
        const float* mod = routes.amount;
#if defined(REVERIE_SP16) && defined(__arm__)
        // A host can change its scalar rounding mode between events within one tick.
        if (routes.fpMode != fpMode)
        {
            routes.voice = voiceModulation (mod);
            routes.fpMode = fpMode;
        }
        const VoiceModulation& voiceMod = routes.voice;
#else
        const VoiceModulation voiceMod = voiceModulation (mod);
#endif
        lfo *= voiceMod.lfoDepth;

        // Oscillators
        const float detuneScale = voiceMod.detune * (v.isBass ? 0.4f : 1.0f);
        const float pitchMod = v.pitch + bend + lfo * sh.lfoPitch + mod[sh.routeIndex[Dest::pitch]] * 2.0f;
        float width = voiceMod.width * (v.isBass ? 0.2f : 1.0f);
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // A zero unison count marks a new or moved voice until it owns a pan row.
        if (v.panUnison[0] != sh.unison[0] || v.panUnison[1] != sh.unison[1] || std::fabs (width - v.pan->width) > 1e-4f)
#else
        if (std::fabs (width - v.panAt) > 1e-4f || v.panUnison[0] != sh.unison[0] || v.panUnison[1] != sh.unison[1])
#endif
        {
#if ! (defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON))
            v.panAt = width;
#endif
            v.panUnison[0] = sh.unison[0], v.panUnison[1] = sh.unison[1];
            // the voice's own place (upper notes alternate sides), then its unison across the width
            const float home = v.isBass ? 0.0f : 0.3f * width * ((v.index & 1) ? 1.0f : -1.0f);
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            setVoicePan (v, width, home);
#else
            for (int o = 0; o < 2; ++o)
            {
                const int n = sh.unison[o], stream = o * maxUnison;
                for (int s = 0; s < n; ++s)
                {
                    const float at = sh.at[o][s];
                    const float pan = std::clamp (home + width * at * (o == 0 ? 0.8f : -0.8f), -1.0f, 1.0f);
                    const float angle = (pan + 1.0f) * 0.78539816f;
                    v.panL[stream + s] = fast::cos (angle);
                    v.panR[stream + s] = fast::sin (angle);
                }
                // A stolen voice can still read these lanes if unison changes during its fade.
                for (int s = n; s < maxUnison; ++s)
                {
                    v.panL[stream + s] = v.panL[stream + n - 1];
                    v.panR[stream + s] = v.panR[stream + n - 1];
                }
            }
#endif
        }
        const float oct = sh.cutoffOct + sh.envAmt * flt + sh.keyTrack * (v.pitch - 60.0f) / 12.0f + sh.velCut * (v.velocity - 1.0f) * 3.0f
                    + lfo * sh.lfoCutoff + mod[sh.routeIndex[Dest::cutoff]] * 4.0f;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        float frequencies[2], cutoffHz;
        if (__builtin_expect (fast::neonMatchesScalar (fpMode), true))
        {
            float32x2_t pitch = vadd_f32 (vld1_f32 (sh.offset), vdup_n_f32 (pitchMod));
            // Read drift depth directly from its scalar register for both oscillators.
            asm ("vmla.f32 %P0, %P1, %y2" : "+w" (pitch) : "w" (vld1_f32 (v.drift)), "t" (sh.drift));
            const float32x2_t exponent = vmul_n_f32 (vsub_f32 (pitch, vdup_n_f32 (69.0f)), 1.0f / 12.0f);
            // The cutoff uses the same power of two as the two pitches. Calculate all three
            // with one polynomial, keeping the scalar operation order in every lane.
            const float32x4_t hz = fast::exp2 (vcombine_f32 (exponent, vdup_n_f32 (oct)));
            vst1_f32 (frequencies, vmul_n_f32 (vget_low_f32 (hz), 440.0f));
            // Keep the cutoff in the NEON register through both limits.
            const float32x2_t upper = vmin_f32 (vdup_n_f32 (20000.0f), vdup_n_f32 (0.45f * rate));
            cutoffHz = vget_lane_f32 (vmin_f32 (upper, vmax_f32 (vdup_n_f32 (16.0f), vget_high_f32 (hz))), 0);
        }
        else
        {
            cutoffHz = std::clamp (fast::exp2 (oct), 16.0f, std::min (20000.0f, 0.45f * rate));
            for (int o = 0; o < 2; ++o)
                frequencies[o] = 440.0f * fast::exp2 ((pitchMod + sh.offset[o] + v.drift[o] * sh.drift - 69.0f) * (1.0f / 12.0f));
        }
#else
        const float cutoffHz = fast::exp2 (oct);
#endif
#if defined(REVERIE_SP16) && defined(__arm__)
        static_assert (Dest::wave2 == Dest::wave1 + 1);
        const float waveLfo = lfo * sh.lfoWave;
        const float commonRoute = mod[sh.routeIndex[Dest::waves]];
        float wavePosition[2];
        int waveFrame[2];
#if defined(__ARM_NEON)
        if (__builtin_expect (fast::neonMatchesScalar (fpMode), true))
        {
            const float32x2_t waveMods = vset_lane_f32 (mod[sh.routeIndex[Dest::wave2]],
                                                        vld1_dup_f32 (&mod[sh.routeIndex[Dest::wave1]]), 1);
            float32x2_t pos = vadd_f32 (vld1_f32 (sh.pos), vdup_n_f32 (waveLfo));
            pos = vadd_f32 (vadd_f32 (pos, vdup_n_f32 (commonRoute)), waveMods);
            pos = vmin_f32 (vmax_f32 (pos, vdup_n_f32 (0.0f)), vdup_n_f32 (1.0f));
            vst1_f32 (wavePosition, pos);
            const float32x2_t x = vmul_n_f32 (pos, (float) (waveFrames - 1));
            const int32x2_t frames = vmin_s32 (vcvt_s32_f32 (x), vdup_n_s32 (waveFrames - 2));
            const float32x2_t fracs = vsub_f32 (x, vcvt_f32_s32 (frames));
            const int f0 = vget_lane_s32 (frames, 0), f1 = vget_lane_s32 (frames, 1);
            waveFrame[0] = f0;
            waveFrame[1] = f1;
            if (__builtin_expect (! starting && f0 == v.frame[0] && f1 == v.frame[1], true))
                vst1_f32 (v.morphStep, vmul_n_f32 (vsub_f32 (fracs, vld1_f32 (v.morphNow)), 1.0f / (float) tickSize));
            else if (starting || (f0 != v.frame[0] && f1 != v.frame[1]))
            {
                v.frame[0] = f0, v.frame[1] = f1;
                vst1_f32 (v.morphNow, fracs);
                vst1_f32 (v.morphStep, vdup_n_f32 (0.0f));
            }
            else
            {
                float waveFrac[2];
                vst1_f32 (waveFrac, fracs);
                for (int o = 0; o < 2; ++o)
                {
                    if (waveFrame[o] != v.frame[o] || starting)
                    {
                        v.frame[o] = waveFrame[o];
                        v.morphNow[o] = waveFrac[o], v.morphStep[o] = 0.0f;
                    }
                    else
                        v.morphStep[o] = (waveFrac[o] - v.morphNow[o]) / (float) tickSize;
                }
            }
        }
        else
#endif
        {
            for (int o = 0; o < 2; ++o)
            {
                float pos = sh.pos[o] + waveLfo + commonRoute + mod[sh.routeIndex[Dest::wave1 + o]];
                pos = std::clamp (pos, 0.0f, 1.0f);
                wavePosition[o] = pos;
                const float x = pos * (float) (waveFrames - 1);
                const int frame = std::min ((int) x, waveFrames - 2);
                const float frac = x - (float) frame;
                waveFrame[o] = frame;
                if (frame != v.frame[o] || starting)
                {
                    v.frame[o] = frame;
                    v.morphNow[o] = frac, v.morphStep[o] = 0.0f;
                }
                else
                    v.morphStep[o] = (frac - v.morphNow[o]) / (float) tickSize;
            }
        }
#endif
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
#pragma GCC unroll 2
#endif
        for (int o = 0; o < 2; ++o)
        {
            const int n = sh.unison[o];
#if ! (defined(REVERIE_SP16) && defined(__arm__))
            float pos = sh.pos[o] + lfo * sh.lfoWave + mod[sh.routeIndex[Dest::waves]] + mod[sh.routeIndex[o == 0 ? Dest::wave1 : Dest::wave2]];
            pos = std::clamp (pos, 0.0f, 1.0f);
            const float x = pos * (float) (waveFrames - 1);
            const int frame = std::min ((int) x, waveFrames - 2);
            const float frac = x - (float) frame;
            if (frame != v.frame[o] || starting)
            {
                v.frame[o] = frame;
                v.morphNow[o] = frac, v.morphStep[o] = 0.0f;
            }
            else
                v.morphStep[o] = (frac - v.morphNow[o]) / (float) tickSize;
#else
            const int frame = waveFrame[o];
#endif
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            const float noteHz = frequencies[o];
#else
            const float noteHz = 440.0f * fast::exp2 ((pitchMod + sh.offset[o] + v.drift[o] * sh.drift - 69.0f) * (1.0f / 12.0f));
#endif
            const float base = noteHz / rate;
            const float spread = sh.detune[o] * detuneScale;
            int level;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            static_assert (maxUnison == 4, "one vector per oscillator");
            if (n >= 2)
            {
                const float32x4_t wobble = vld1q_f32 (v.wobble + o * maxUnison);
                const float32x4_t positions = vmlaq_n_f32 (vld1q_f32 (sh.at[o]), wobble, 0.08f);
                // Use the existing scalar registers as NEON lanes for spread and base frequency.
                float32x4_t semis;
                asm ("vmul.f32 %q0, %q1, %y2" : "=w" (semis) : "w" (positions), "t" (spread));
                const float32x4_t ratio = fast::exp2Small (vmulq_n_f32 (semis, 1.0f / 12.0f));
                float32x4_t scaled;
                asm ("vmul.f32 %q0, %q1, %y2" : "=w" (scaled) : "w" (ratio), "t" (base));
                const float32x4_t cycles = vminq_f32 (scaled, vdupq_n_f32 (0.49f));
                const uint32x4_t increments = vcvtq_n_u32_f32 (cycles, 32);
                uint32_t* dst = v.inc + o * maxUnison;
                // The ordered unison positions are at least 2/3 apart; wobble adds at
                // most 0.08 either way. Nonnegative spread puts the highest frequency
                // in the last active lane. Above the clamp both pick the last band.
                // Preserve inactive increments for a steal across a unison change.
                uint32_t edgeBits;
                if (n == maxUnison)
                {
                    vst1q_u32 (dst, increments);
                    edgeBits = vgetq_lane_u32 (vreinterpretq_u32_f32 (cycles), 3);
                }
                else
                {
                    vst1_u32 (dst, vget_low_u32 (increments));
                    if (n == 3)
                    {
                        dst[2] = vgetq_lane_u32 (increments, 2);
                        edgeBits = vgetq_lane_u32 (vreinterpretq_u32_f32 (cycles), 2);
                    }
                    else edgeBits = vgetq_lane_u32 (vreinterpretq_u32_f32 (cycles), 1);
                }
                level = WaveBank::levelForOscillatorBits (edgeBits, fpMode);
            }
            else
#endif
            {
                float top = base;
                for (int s = 0; s < n; ++s)
                {
                    const float at = sh.at[o][s];
                    const float semis = spread * (at + 0.08f * v.wobble[o * maxUnison + s]);
                    const float cycles = std::min (base * fast::exp2Small (semis * (1.0f / 12.0f)), 0.49f);
                    v.inc[o * maxUnison + s] = (uint32_t) (cycles * 4294967296.0f);
                    top = std::max (top, cycles);
                }
                // one band limit for the unison: the highest of them
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
                level = WaveBank::levelForOscillator (top, fpMode);
#else
                level = WaveBank::levelFor (top);
#endif
            }
#if defined(REVERIE_SP16) && defined(__arm__)
            v.table[o] = sh.tables[o][frame * waveLevels + level];
#else
            const WaveBank& bank = WaveBank::get();
            v.seg[o] = bank.segment (sh.wave[o], frame, level);
            v.shift[o] = WaveBank::shiftAt (level);
#endif
            v.oscGain[o] = voiceMod.oscGain[o];
        }

        // Filter
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        const float hz = cutoffHz;
#else
        const float hz = std::clamp (cutoffHz, 16.0f, std::min (20000.0f, 0.45f * rate));
#endif
        // LP 24's second stage runs only in LP 24. Coming back to it, the stage starts clean, as on a first switch
        // (the voice's start cleared it), not from where it stopped when the filter left LP 24.
        if (sh.filter == Filter::lp24 && v.filterMode != Filter::lp24)
        {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            v.filterState[1].clear();
#else
            v.fl[1].clear(), v.fr[1].clear();
#endif
        }
        v.filterMode = sh.filter;
        const float g = fast::tan (3.14159265f * hz / rate);
        const float k = voiceMod.damping;
        const float a1 = 1.0f / (1.0f + g * (g + k));
        const float a2 = g * a1;
        v.a1 = a1;
        v.a2 = a2;
        v.a3 = g * a2;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (v.filterMode == Filter::lp24)
        {
            // The normalization is shared by event fragments and the steal fade.
            v.firstA1 = 1.0f / (1.0f + g * (g + 1.4142136f));
            v.filterFpMode = fpMode;
            v.cutoffOrDamping = g;
        }
        else
            v.cutoffOrDamping = k;
#else
        v.g = g, v.k = k;
#endif
        if (&v == newestVoice)
        {
#if defined(REVERIE_SP16) && defined(__arm__)
            tel->morph[0].store (wavePosition[0], std::memory_order_relaxed);
            tel->morph[1].store (wavePosition[1], std::memory_order_relaxed);
#else
            tel->morph[0].store (std::clamp (sh.pos[0] + lfo * sh.lfoWave + mod[sh.routeIndex[Dest::waves]] + mod[sh.routeIndex[Dest::wave1]], 0.0f, 1.0f), std::memory_order_relaxed);
            tel->morph[1].store (std::clamp (sh.pos[1] + lfo * sh.lfoWave + mod[sh.routeIndex[Dest::waves]] + mod[sh.routeIndex[Dest::wave2]], 0.0f, 1.0f), std::memory_order_relaxed);
#endif
            tel->cutoff.store (hz, std::memory_order_relaxed);
            tel->ampEnv.store (amp, std::memory_order_relaxed);
            tel->fltEnv.store (flt, std::memory_order_relaxed);
        }

        // Amplitude and air
        const float level = voiceMod.level;
        const float goal = amp * v.gain * level;
        if (starting) v.ampStep = (goal - v.ampNow) / (float) left;
        else v.ampStep = (goal - v.ampNow) / (float) tickSize;
        const float airGoal = voiceMod.air * goal;
        const float airChange = airGoal - v.airNow;
        v.airStep = starting ? airChange / (float) left : airChange / (float) tickSize;

        if (v.amp.stage == Envelope::idle && v.ampNow <= 1e-6f && ! v.gated)
        {
            v.active = false;
            v.ampNow = 0.0f;
        }
    }

    // --- A voice's samples -----------------------------------------------------------------------------------------
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // The two channels have independent filter histories and share one noise draw.
    REVERIE_AUDIO_CODE (addStereoAir) __attribute__((noinline)) void addStereoAir (float* left, float* right, const float* air, int n)
    {
        const float32x2_t c = vld1_dup_f32 (&sh.airCoef), hc = vld1_dup_f32 (&sh.airHigh);
        uint32_t x = noise;
        float32x2_t low = vld1_f32 (airLp), high = vld1_f32 (airHp);
        for (int j = 0; j < n; ++j)
        {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            // Sign-extend both halves of the same draw in place, low half on the left.
            const int16x4_t packed = vreinterpret_s16_u32 (vdup_n_u32 (x));
            const float32x2_t input = vcvt_n_f32_s32 (vget_low_s32 (vmovl_s16 (packed)), 15);
            low = vmla_f32 (low, vsub_f32 (input, low), c);
            high = vmla_f32 (high, vsub_f32 (low, high), hc);
            const float32x2_t dry = vld1_lane_f32 (right + j, vld1_dup_f32 (left + j), 1);
            const auto wet = vmla_f32 (dry, vsub_f32 (low, high), vld1_dup_f32 (air + j));
            vst1_lane_f32 (left + j, wet, 0);
            vst1_lane_f32 (right + j, wet, 1);
        }
        vst1_f32 (airLp, low);
        vst1_f32 (airHp, high);
        noise = x;
    }
#endif

    void renderVoices (float* left, float* right, int n)
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        float air[tickSize];
        fast::clear (air, tickSize);
#else
        float air[tickSize] {};
#endif
        bool breathing = false;
        const uint32_t fpMode = scalarFpMode();
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // Four samples can be mixed together when the channels do not overlap
        // and NEON has the same rounding and subnormal behavior as the scalar mix.
        const uintptr_t l = reinterpret_cast<uintptr_t> (left), r = reinterpret_cast<uintptr_t> (right);
        // The four-stream oscillator has a one-sample tail loop and can start
        // there. The other paired kernels require at least one full group.
        // A fade with its own unison count can still use the single-voice path.
        const bool canPair = n >= groupFrames || (sh.unison[0] == 4 && sh.unison[1] == 4);
        const bool vectorMix = canPair && (l < r ? r - l : l - r) >= n * sizeof (float) && fast::neonMatchesScalar (fpMode);
#else
        constexpr bool vectorMix = false;
#endif
        const MixOptions mix { fpMode, vectorMix };
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (vectorMix && (fadingSlots != 0 || activeCount >= pairMinimum))
            breathing = renderStereoMix (left, right, air, fpMode, n);
        else
#endif
        {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            fast::clear (left, n);
            fast::clear (right, n);
#else
            std::fill (left, left + n, 0.0f);
            std::fill (right, right + n, 0.0f);
#endif
            for (auto& v : voices)
                if (v.active && v.waitTicks == 0 && ! silent (v))
                {
                    breathing |= v.airNow > 0.0f || v.airStep > 0.0f;
                    renderVoice (v, left, right, air, n, mix);
                }
            const auto fade = [&] (VoiceRenderState& f)
            {
                breathing |= f.airNow > 0.0f;
                renderVoice (f, left, right, air, n, mix);
            };
            for (uint32_t m = plainFades(); m != 0; m &= m - 1) fade (fading[__builtin_ctz (m)]);
#ifdef REVERIE_SP16
            if (__builtin_expect ((fadingSlots & ownUnison) != 0, false)) mixOwnUnison (fade);
#endif
        }
        // Air: one stereo noise in its band, under the sum of the voices' air envelopes (the same sound as a noise
        // a voice, for a twentieth of the work).
        if (breathing)
        {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            if (vectorMix) return addStereoAir (left, right, air, n);
#endif
            const float c = sh.airCoef, hc = sh.airHigh;
            uint32_t x = noise;
            for (int j = 0; j < n; ++j)
            {
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                const float nl = (float) (int16_t) (x & 0xffff) * (1.0f / 32768.0f);
                const float nr = (float) (int16_t) (x >> 16) * (1.0f / 32768.0f);
                airLp[0] += (nl - airLp[0]) * c;
                airLp[1] += (nr - airLp[1]) * c;
                airHp[0] += (airLp[0] - airHp[0]) * hc;
                airHp[1] += (airLp[1] - airHp[1]) * hc;
                left[j] += (airLp[0] - airHp[0]) * air[j];
                right[j] += (airLp[1] - airHp[1]) * air[j];
            }
            noise = x;
        }
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    static float32x2_t oscillatorSample (const float* segment, uint32_t phase, uint32_t shift, uint32_t fracShift, float32x2_t morph)
    {
        const float32x4_t points = vld1q_f32 (segment + 2 * (phase >> shift));
        const float32x2_t lo = vget_low_f32 (points);
        const float32x2_t frac = vcvt_n_f32_u32 (vdup_n_u32 (phase << fracShift), 32);
        const float32x2_t interpolated = vmla_f32 (lo, vsub_f32 (vget_high_f32 (points), lo), frac);
        return vmla_lane_f32 (vdup_lane_f32 (interpolated, 0), morph, interpolated, 1);
    }

    REVERIE_AUDIO_CODE (prepareShortPan) __attribute__((noinline)) static void prepareShortPan (VoiceRenderState& v, float* panStorage, uint32_t fpMode)
    {
        const auto& raw = *v.pan;
        // The unit normally renders with nearest rounding and subnormals flushed.
        if (__builtin_expect (v.shortPan == ShortPan::deferredNearest || fast::neonMatchesScalar (fpMode), true))
        {
            for (int o = 0; o < 2; ++o)
            {
                const int first = o * maxUnison;
                // Both channels share one gain load per oscillator.
                const float32x2_t gain = vld1_dup_f32 (v.oscGain + o);
                const float32x4x2_t pan = { vmulq_lane_f32 (vld1q_f32 (raw.left + first), gain, 0),
                                            vmulq_lane_f32 (vld1q_f32 (raw.right + first), gain, 0) };
                vst2q_f32 (panStorage + 2 * first, pan);
            }
            v.shortPan = ShortPan::nearest;
        }
        else
        {
            for (int i = 0; i < maxStreams; ++i)
            {
                const float gain = v.oscGain[i / maxUnison];
                panStorage[2 * i] = raw.left[i] * gain;
                panStorage[2 * i + 1] = raw.right[i] * gain;
            }
            v.shortPan = ShortPan::otherMode;
        }
    }

    struct Interpolation { float32x4_t value, difference; };

    // The four phases can be four unison streams or four consecutive samples of one stream.
    __attribute__((always_inline)) static inline Interpolation fourTaps (const float* seg, uint32x4_t phase,
        int32x4_t indexShift, int32x4_t fractionShift)
    {
        // Each table point is two floats. Transfer four byte addresses in two register pairs.
        const uint32x4_t index = vshlq_u32 (phase, indexShift);
        const uint32x4_t addr = vaddq_u32 (vdupq_n_u32 (reinterpret_cast<uintptr_t> (seg)), vshlq_n_u32 (index, 3));
        const float32x4_t f = vcvtq_n_f32_u32 (vshlq_u32 (phase, fractionShift), 32);
        uint32_t addr0, addr1, addr2, addr3;
        asm ("vmov %0, %1, %P2" : "=r" (addr0), "=r" (addr1) : "w" (vget_low_u32 (addr)));
        asm ("vmov %0, %1, %P2" : "=r" (addr2), "=r" (addr3) : "w" (vget_high_u32 (addr)));
        // Each load puts one phase's four neighboring floats directly into
        // their interpolation lanes. VLD4 needs four evenly spaced D registers.
        using Tap = float[4];
        register float32x4_t v0 asm ("q2");
        register float32x4_t d0 asm ("q3");
        register float32x4_t v1 asm ("q4");
        register float32x4_t d1 asm ("q5");
        asm ("vld4.32 {%e0[0], %e1[0], %e2[0], %e3[0]}, %4\n\t"
             "vld4.32 {%e0[1], %e1[1], %e2[1], %e3[1]}, %5\n\t"
             "vld4.32 {%f0[0], %f1[0], %f2[0], %f3[0]}, %6\n\t"
             "vld4.32 {%f0[1], %f1[1], %f2[1], %f3[1]}, %7\n\t"
             : "=w" (v0), "=w" (d0), "=w" (v1), "=w" (d1)
             : "Q" (*reinterpret_cast<const Tap*> (addr0)), "Q" (*reinterpret_cast<const Tap*> (addr1)),
               "Q" (*reinterpret_cast<const Tap*> (addr2)), "Q" (*reinterpret_cast<const Tap*> (addr3)));
        return { vmlaq_f32 (v0, vsubq_f32 (v1, v0), f),
                 vmlaq_f32 (d0, vsubq_f32 (d1, d0), f) };
    }

    // Four consecutive frames. Each tap vector carries one lane per unison stream.
    // q11 advances by q12. q13-q15 address the table. Each load starts
    // one register later, keeping the previous results in q4, q5 and q6
    // without a copy. q8 becomes scratch again after the address transfer.
    // Transpose the four results before mixing so every frame still sums in stream order.
    REVERIE_AUDIO_CODE (renderFourWide) __attribute__((noinline, noclone)) static void renderFourWide (VoiceRenderState& v, int o, float* lr, int n, bool fresh)
    {
        const auto table = v.table[o];
        const int first = o * maxUnison;
        uint32_t* phases = v.phase + first;
        register uint32x4_t phase asm ("q11") = vld1q_u32 (phases);
        register uint32x4_t increment asm ("q12") = vld1q_u32 (v.inc + first);
        register int32x4_t rightShift asm ("q13") = vdupq_n_s32 (-int (table.shift()));
        register int32x4_t leftShift asm ("q14") = vdupq_n_s32 (32 - int (table.shift()));
        register uint32x4_t segment asm ("q15") = vdupq_n_u32 (reinterpret_cast<uintptr_t> (table.data()));
        register float32x4_t left asm ("q1") = vld1q_f32 (v.pan->left + first);
        register float32x4_t right asm ("q2") = vld1q_f32 (v.pan->right + first);
        // Read the gain once into the free scalar next to the morph ramp.
        asm ("vmul.f32 q1, q1, %y2\n\t"
             "vmul.f32 q2, q2, %y2"
             : "+&w" (left), "+w" (right) : "t" (v.oscGain[o]));
        register float morph asm ("s12") = v.morphNow[o];
        register float step asm ("s13") = v.morphStep[o];
        uint32_t a, b, c, d;
#define REVERIE_QUAD_FRAME(x, y, z, w, a0, b0, c0, d0, a1, b1, c1, d1) \
        "vshl.u32 q8, q11, q13\n\t" \
        "vshl.u32 q0, q11, q14\n\t" \
        "vshl.i32 q8, q8, #3\n\t" \
        "vadd.i32 q11, q11, q12\n\t" \
        "vadd.i32 q8, q8, q15\n\t" \
        "vcvt.f32.u32 q0, q0, #32\n\t" \
        "vmov %[a], %[b], d16\n\t" \
        "vmov %[c], %[d], d17\n\t" \
        "vld4.32 {" #a0 "[0], " #b0 "[0], " #c0 "[0], " #d0 "[0]}, [%[a]]\n\t" \
        "vld4.32 {" #a0 "[1], " #b0 "[1], " #c0 "[1], " #d0 "[1]}, [%[b]]\n\t" \
        "vld4.32 {" #a1 "[0], " #b1 "[0], " #c1 "[0], " #d1 "[0]}, [%[c]]\n\t" \
        "vld4.32 {" #a1 "[1], " #b1 "[1], " #c1 "[1], " #d1 "[1]}, [%[d]]\n\t" \
        "vsub.f32 " #z ", " #z ", " #x "\n\t" \
        "vsub.f32 " #w ", " #w ", " #y "\n\t" \
        "vmla.f32 " #x ", " #z ", q0\n\t" \
        "vmla.f32 " #y ", " #w ", q0\n\t" \
        "vmla.f32 " #x ", " #y ", d6[0]\n\t" \
        "vadd.f32 s12, s12, s13\n\t"
        // Bias the count by four so each subtraction tests the next group.
        // Only the final one to three frames of a split tick use the
        // stereo lanes below. Keep their phases and morph in the same loop.
        asm volatile ("subs %[n], %[n], #4\n\t"
            "blt 4f\n\t"
            "1:\n\t"
            REVERIE_QUAD_FRAME (q4, q5, q6, q7, d8, d10, d12, d14, d9, d11, d13, d15)
            REVERIE_QUAD_FRAME (q5, q6, q7, q8, d10, d12, d14, d16, d11, d13, d15, d17)
            REVERIE_QUAD_FRAME (q6, q7, q8, q9, d12, d14, d16, d18, d13, d15, d17, d19)
            REVERIE_QUAD_FRAME (q7, q8, q9, q10, d14, d16, d18, d20, d15, d17, d19, d21)
            "vtrn.32 q4, q5\n\t"
            "vtrn.32 q6, q7\n\t"
            "vswp d9, d12\n\t"
            "vswp d11, d14\n\t"
#if defined(__thumb2__)
            "cbz %[fresh], 2f\n\t"
#else
            "cmp %[fresh], #0\n\t"
            "beq 2f\n\t"
#endif
            "vmul.f32 q8, q4, d2[0]\n\t"
            "vmul.f32 q9, q4, d4[0]\n\t"
            "b 3f\n\t"
            "2:\n\t"
            "vld2.32 {d16-d19}, [%[lr]]\n\t"
            "vmla.f32 q8, q4, d2[0]\n\t"
            "vmla.f32 q9, q4, d4[0]\n\t"
            "3:\n\t"
            "vmla.f32 q8, q5, d2[1]\n\t"
            "vmla.f32 q9, q5, d4[1]\n\t"
            "vmla.f32 q8, q6, d3[0]\n\t"
            "vmla.f32 q9, q6, d5[0]\n\t"
            "vmla.f32 q8, q7, d3[1]\n\t"
            "vmla.f32 q9, q7, d5[1]\n\t"
            "subs %[n], %[n], #4\n\t"
            "vst2.32 {d16-d19}, [%[lr]]!\n\t"
            "bge 1b\n\t"
            "4:\n\t"
            "adds %[n], %[n], #4\n\t"
            "beq 8f\n\t"
            "vzip.32 q1, q2\n\t"
            "5:\n\t"
            REVERIE_QUAD_FRAME (q4, q5, q6, q7, d8, d10, d12, d14, d9, d11, d13, d15)
#if defined(__thumb2__)
            "cbz %[fresh], 6f\n\t"
#else
            "cmp %[fresh], #0\n\t"
            "beq 6f\n\t"
#endif
            "vmul.f32 d16, d2, d8[0]\n\t"
            "b 7f\n\t"
            "6:\n\t"
            "vld1.32 {d16}, [%[lr]]\n\t"
            "vmla.f32 d16, d2, d8[0]\n\t"
            "7:\n\t"
            "vmla.f32 d16, d3, d8[1]\n\t"
            "vmla.f32 d16, d4, d9[0]\n\t"
            "vmla.f32 d16, d5, d9[1]\n\t"
            "subs %[n], %[n], #1\n\t"
            "vst1.32 {d16}, [%[lr]]!\n\t"
            "bne 5b\n\t"
            "8:"
            : [lr] "+&r" (lr), [n] "+&r" (n), "+w" (phase), "+w" (left), "+w" (right), "+t" (morph),
              [a] "=&r" (a), [b] "=&r" (b), [c] "=&r" (c), [d] "=&r" (d)
            : "w" (increment), "w" (rightShift), "w" (leftShift), "w" (segment), "t" (step), [fresh] "l" ((int) fresh)
            : "q0", "q4", "q5", "q6", "q7", "q8", "q9", "q10", "cc", "memory");
#undef REVERIE_QUAD_FRAME
        vst1q_u32 (phases, phase);
        v.morphNow[o] = morph;
    }

    // One lane per unison stream. The phase and morph advance once per sample,
    // and the four stereo contributions are still added in stream order.
    // Short spans and alternate floating-point modes use precomputed stereo gains.
    __attribute__((noinline)) static void renderFourStreams (VoiceRenderState& v, int o, float* lr, int n, const float* pan)
    {
        static_assert (maxUnison == 4, "each unison stream occupies one NEON lane");
        const int first = o * maxUnison;
        const auto table = v.table[o];
        const float* seg = table.data();
        const uint32_t shift = table.shift(), fracShift = 32u - shift;
        float morph = v.morphNow[o];
        const float morphStep = v.morphStep[o];
        const float32x4_t firstGains = vld1q_f32 (pan);
        const float32x4_t lastGains = vld1q_f32 (pan + 4);
        uint32x4_t phase = vld1q_u32 (v.phase + first);
        const uint32x4_t increment = vld1q_u32 (v.inc + first);
        const int32x4_t indexShift = vdupq_n_s32 (-int (shift));
        const int32x4_t fractionShift = vdupq_n_s32 (int (fracShift));

        for (; n > 0; --n)
        {
            const Interpolation wave = fourTaps (seg, phase, indexShift, fractionShift);
            float32x4_t samples = wave.value;
            // Use the scalar morph register as a NEON lane on Cortex-A9.
            asm ("vmla.f32 %q0, %q1, %y2" : "+w" (samples) : "w" (wave.difference), "t" (morph));
            float32x2_t sum = vld1_f32 (lr);
            sum = vmla_lane_f32 (sum, vget_low_f32 (firstGains), vget_low_f32 (samples), 0);
            sum = vmla_lane_f32 (sum, vget_high_f32 (firstGains), vget_low_f32 (samples), 1);
            sum = vmla_lane_f32 (sum, vget_low_f32 (lastGains), vget_high_f32 (samples), 0);
            sum = vmla_lane_f32 (sum, vget_high_f32 (lastGains), vget_high_f32 (samples), 1);
            vst1_f32 (lr, sum);
            lr += 2;
            phase = vaddq_u32 (phase, increment);
            morph += morphStep;
        }
        v.morphNow[o] = morph;
        vst1q_u32 (v.phase + first, phase);
    }

    // Short spans with fewer streams use the cached stereo gains.
    static void mixShortOscillator (VoiceRenderState& v, int o, int u, const float* morph, const float* panStorage, float* lr, int n)
    {
        const auto& view = v.table[o];
        const float* seg = view.data();
        const uint32_t shift = view.shift(), fracShift = 32u - shift;
        int s = 0;
        // Two streams can share the morph and mix loads. Add them in the original order.
        for (; s + 1 < u; s += 2)
        {
            const int i = o * maxUnison + s;
            const uint32_t incA = v.inc[i], incB = v.inc[i + 1];
            const float32x2_t panA = vld1_f32 (panStorage + 2 * i);
            const float32x2_t panB = vld1_f32 (panStorage + 2 * (i + 1));
            uint32_t phaseA = v.phase[i], phaseB = v.phase[i + 1];
            for (int j = 0; j < n; ++j)
            {
                const float32x2_t position = vld1_dup_f32 (morph + j);
                const float32x2_t a = oscillatorSample (seg, phaseA, shift, fracShift, position);
                const float32x2_t b = oscillatorSample (seg, phaseB, shift, fracShift, position);
                float* pair = lr + 2 * j;
                const float32x2_t withA = vmla_lane_f32 (vld1_f32 (pair), panA, a, 0);
                vst1_f32 (pair, vmla_lane_f32 (withA, panB, b, 0));
                phaseA += incA, phaseB += incB;
            }
            v.phase[i] = phaseA, v.phase[i + 1] = phaseB;
        }
        if (s < u)
        {
            const int i = o * maxUnison + s;
            uint32_t ph = v.phase[i];
            const float32x2_t pan = vld1_f32 (panStorage + 2 * i);
            for (int j = 0; j < n; ++j)
            {
                const float32x2_t x = oscillatorSample (seg, ph, shift, fracShift, vld1_dup_f32 (morph + j));
                vst1_f32 (lr + 2 * j, vmla_lane_f32 (vld1_f32 (lr + 2 * j), pan, x, 0));
                ph += v.inc[i];
            }
            v.phase[i] = ph;
        }
    }
#endif

    // The oscillators into a stereo buffer (pairs), the filter over it, then the amplitude into the output; the voice's
    // air envelope into `air` (one noise for every voice: Engine::render).
    REVERIE_AUDIO_CODE (renderVoice) void renderVoice (VoiceRenderState& v, float* outL, float* outR, float* air, int n, MixOptions mix)
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // The regular tick and common event fragments have fixed loop bounds on the unit.
        switch (n)
        {
            case tickSize: return renderVoiceSpan<tickSize> (v, outL, outR, air, n, mix);
            case 1: return renderVoiceSpan<1> (v, outL, outR, air, n, mix);
            case 2: return renderVoiceSpan<2> (v, outL, outR, air, n, mix);
            case 3: return renderVoiceSpan<3> (v, outL, outR, air, n, mix);
            case 4: return renderVoiceSpan<4> (v, outL, outR, air, n, mix);
        }
#endif
        renderVoiceSpan<0> (v, outL, outR, air, n, mix);
    }

    template <int fixedFrames>
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    __attribute__((always_inline))
#endif
    inline void renderOscillator (VoiceRenderState& v, int o, float* lr, int frames, [[maybe_unused]] const float* shortPan = nullptr)
    {
        const int n = fixedFrames != 0 ? fixedFrames : frames;
        const int u = sh.unison[o];
        float morph[fixedFrames != 0 ? fixedFrames : tickSize];
        {
            float m = v.morphNow[o];
            const float step = v.morphStep[o];
            for (int j = 0; j < n; ++j) morph[j] = m, m += step;
            v.morphNow[o] = m;
        }
        if (v.oscGain[o] <= 0.0f) return;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        mixShortOscillator (v, o, u, morph, shortPan, lr, n);
#else
#if defined(REVERIE_SP16) && defined(__arm__)
        const auto& view = v.table[o];
        const float* seg = view.data();
        const uint32_t shift = view.shift(), fracShift = 32u - shift;
#else
        const float* seg = v.seg[o];
        const uint32_t shift = v.shift[o], fracShift = 32u - shift;
#endif
        for (int s = 0; s < u; ++s)
        {
            const int i = o * maxUnison + s;
            const uint32_t inc = v.inc[i];
            const float gl = v.panL[i] * v.oscGain[o], gr = v.panR[i] * v.oscGain[o];
            uint32_t ph = v.phase[i];
#if defined(__aarch64__)
            const float32x2_t pan = { gl, gr };
            for (int j = 0; j < n; ++j)
            {
                const uint32_t idx = ph >> shift;
                const float32x4_t q = vld1q_f32 (seg + 2 * idx); // value, difference at idx and idx + 1
                const float32x2_t lo = vget_low_f32 (q);
                const float fr = (float) (ph << fracShift) * 2.3283064e-10f;
                const float32x2_t vd = vfma_n_f32 (lo, vsub_f32 (vget_high_f32 (q), lo), fr);
                const float x = vget_lane_f32 (vd, 0) + morph[j] * vget_lane_f32 (vd, 1);
                vst1_f32 (lr + 2 * j, vfma_n_f32 (vld1_f32 (lr + 2 * j), pan, x));
                ph += inc;
            }
#else
            for (int j = 0; j < n; ++j)
            {
                const uint32_t idx = ph >> shift;
                const float fr = (float) (ph << fracShift) * 2.3283064e-10f;
                const float* q = seg + 2 * idx;
                const float value = q[0] + (q[2] - q[0]) * fr, diff = q[1] + (q[3] - q[1]) * fr;
                const float x = value + morph[j] * diff;
                lr[2 * j] += x * gl;
                lr[2 * j + 1] += x * gr;
                ph += inc;
            }
#endif
            v.phase[i] = ph;
        }
#endif
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    // The samples a grouped oscillator writes for a span of n: whole groups of four.
    static constexpr int groupedFrames (int n) { return (n + 3) & ~3; }

    // A silent oscillator keeps its phases: only its ramp moves.
    static void moveSilentRamp (VoiceRenderState& v, int o, int n)
    {
        for (int j = 0; j < n; ++j) v.morphNow[o] += v.morphStep[o];
    }

    // The grouped kernels round the gains to nearest. Later spans of the tick then do too.
    static bool takesNearestGains (VoiceRenderState& v)
    {
        if (v.shortPan == ShortPan::empty) v.shortPan = ShortPan::deferredNearest;
        return v.shortPan != ShortPan::otherMode;
    }

    static float laneAt (float32x4_t values, int lane)
    {
        alignas (16) float lanes[4];
        vst1q_f32 (lanes, values);
        return lanes[lane];
    }

    // The unison streams of an oscillator over groups of four samples, in the unit's rounding mode. The stereo mix and the
    // morph ramp stay in registers while the streams add to them, in stream order for every sample. The ramp is an ordered
    // scalar sum. The registers are assigned by hand, because three streams take all sixteen and the compiler spilled them:
    //   q0 (s0-s3)   four values of the ramp         q6, q7   the shifts to the table index and to the fraction
    //   q1, q2       left and right gains            q8-q12   the four taps and the fraction
    //   q3, q4, q5   streams' four phases            q13      the table's address
    //                                                q14, q15 the mix
    // Four samples' addresses, then the samples in q8. The next stream's addresses are worked out while the samples before
    // them settle.
#define REVERIE_ADDRESSES(phase) \
    "vshl.u32 q9, " phase ", q6\n\t" \
    "vshl.u32 q12, " phase ", q7\n\t" \
    "vshl.i32 q9, q9, #3\n\t" \
    "vadd.i32 q9, q9, q13\n\t" \
    "vcvt.f32.u32 q12, q12, #32\n\t" \
    "vmov %[tap0], %[tap1], d18\n\t" \
    "vmov %[tap2], %[tap3], d19\n\t"
#define REVERIE_SAMPLES \
    "vld4.32 {d16[0], d18[0], d20[0], d22[0]}, [%[tap0]]\n\t" \
    "vld4.32 {d16[1], d18[1], d20[1], d22[1]}, [%[tap1]]\n\t" \
    "vld4.32 {d17[0], d19[0], d21[0], d23[0]}, [%[tap2]]\n\t" \
    "vld4.32 {d17[1], d19[1], d21[1], d23[1]}, [%[tap3]]\n\t" \
    "vsub.f32 q10, q10, q8\n\t" \
    "vsub.f32 q11, q11, q9\n\t" \
    "vmla.f32 q8, q10, q12\n\t" \
    "vmla.f32 q9, q11, q12\n\t" \
    "vmla.f32 q8, q0, q9\n\t"
#define REVERIE_ADD(left, right) "vmla.f32 q14, q8, " left "\n\tvmla.f32 q15, q8, " right "\n\t"
    // The first stream starts a fresh buffer or adds to the first oscillator.
#define REVERIE_ADD_FIRST \
    ".if %c[fresh]\n\t" \
    "vmul.f32 q14, q8, d2[0]\n\t" \
    "vmul.f32 q15, q8, d4[0]\n\t" \
    ".else\n\t" \
    REVERIE_ADD ("d2[0]", "d4[0]") \
    ".endif\n\t"

    // One to three streams, for voice `a`, then groupedFrames (n) on for voice `b`. The same voice twice renders it once.
    //   s7   the ramp's step     q5   the third stream's phases, or a single stream's stride
    template <int streams, bool fresh>
    __attribute__((noinline, noclone)) static void renderStreams (VoiceRenderState& a, VoiceRenderState& b, int oscillator, float* lr, int n)
    {
        // A fresh buffer always starts with oscillator zero and both gains checked by renderPairIntoMix.
        const int o = fresh ? 0 : oscillator;
        static_assert (streams >= 1 && streams <= 3 && streams <= maxUnison);
        using V = VoiceRenderState;
        const int first = o * maxUnison;
        for (V* v = &a;; v = &b)
        {
            float* const gain = v->oscGain + o; // the ramp and its step are read at their distance from it
            if (! fresh && __builtin_expect (*gain <= 0.0f, false))
            {
                moveSilentRamp (*v, o, n);
                lr += 2 * groupedFrames (n);
            }
            else
            {
                uint32_t* const phases = v->phase + first;
                alignas (8) uint32_t strides[3 * 4];
                register uint32x4_t phase0 asm ("q3");
                register uint32x4_t phase1 asm ("q4");
                register uint32x4_t phase2 asm ("q5");
                // Four consecutive sample phases a stream, and the stride to the next four.
                const uint32x4_t lanes = { 0u, 1u, 2u, 3u };
                asm ("vldr d16, [%[phases]]\n\t"
                     "vldr d4, [%[phases], #%c[inc]]\n\t"
                     ".if %c[streams] > 2\n\t"
                     "vldr d17, [%[phases], #8]\n\t"
                     "vldr d5, [%[phases], #%c[inc] + 8]\n\t"
                     "vdup.32 q5, d17[0]\n\t"
                     "vmla.i32 q5, %q[lanes], d5[0]\n\t"
                     ".endif\n\t"
                     ".if %c[streams] > 1\n\t"
                     "vdup.32 q4, d16[1]\n\t"
                     "vmla.i32 q4, %q[lanes], d4[1]\n\t"
                     ".endif\n\t"
                     "vdup.32 q3, d16[0]\n\t"
                     "vmla.i32 q3, %q[lanes], d4[0]\n\t"
                     "vshl.i32 q2, q2, #2\n\t"
                     ".if %c[streams] == 1\n\t"
                     "vdup.32 q5, d4[0]\n\t"
                     ".else\n\t"
                     "vdup.32 q8, d4[0]\n\t"
                     "vdup.32 q9, d4[1]\n\t"
                     ".if %c[streams] > 2\n\t"
                     "vdup.32 q10, d5[0]\n\t"
                     ".endif\n\t"
                     ".if %c[streams] == 2\n\t"
                     "vstmia %[strides], {d16-d19}\n\t"
                     ".else\n\t"
                     "vstmia %[strides], {d16-d21}\n\t"
                     ".endif\n\t"
                     ".endif"
                     : "=&w" (phase0), "=&w" (phase1), "=&w" (phase2), "=m" (strides)
                     : [phases] "r" (phases), [strides] "r" (strides), [lanes] "w" (lanes), [streams] "i" (streams),
                       [inc] "i" (offsetof (V, inc) - offsetof (V, phase)), "m" (*v)
                     : "q2", "q8", "q9", "q10");
                const auto table = v->table[o];
                register uint32x4_t index asm ("q6") = vdupq_n_u32 (-table.shift());
                register uint32x4_t fraction asm ("q7") = vdupq_n_u32 (32u - table.shift());
                register uint32x4_t seg asm ("q13") = vdupq_n_u32 (reinterpret_cast<uintptr_t> (table.data()));
                register float32x4_t ramp asm ("q0");
                register float32x4_t leftAndStep asm ("q1");
                register float32x4_t right asm ("q2");
                asm ("vldr s11, [%[gain]]\n\t"
                     "vldr s0, [%[gain], #%c[morph]]\n\t"
                     "vldr d2, [%[pan]]\n\t"
                     "vldr s7, [%[gain], #%c[step]]\n\t"
                     "vldr d4, [%[pan], #%c[right]]\n\t"
                     "vmul.f32 d2, d2, d5[1]\n\t"
                     "vmul.f32 d4, d4, d5[1]\n\t"
                     "vadd.f32 s1, s0, s7\n\t"
                     "vadd.f32 s2, s1, s7\n\t"
                     ".if %c[streams] > 2\n\t"
                     "vldr s6, [%[pan], #8]\n\t"
                     "vldr s10, [%[pan], #%c[right] + 8]\n\t"
                     "vmul.f32 s6, s6, s11\n\t"
                     "vmul.f32 s10, s10, s11\n\t"
                     ".endif\n\t"
                     "vadd.f32 s3, s2, s7"
                     : "=&t" (ramp), "=&t" (leftAndStep), "=&t" (right)
                     : [gain] "r" (gain), [pan] "r" (v->pan->left + first), [streams] "i" (streams),
                       [morph] "i" (offsetof (V, morphNow) - offsetof (V, oscGain)), [step] "i" (offsetof (V, morphStep) - offsetof (V, oscGain)),
                       [right] "i" (offsetof (PanGains, right) - offsetof (PanGains, left)), "m" (*v), "m" (*v->pan));
                uint32_t tap0, tap1, tap2, tap3;
                const int rest = n & 3;
                // The whole groups, then one more for the samples left over: nothing reads its last ones.
                for (bool tail = false;; tail = true)
                {
                    int count = tail ? 1 : n >> 2;
                    const float32x4_t values = ramp;
                    asm volatile ("1:\n\t"
                         ".if ! %c[fresh]\n\t"
                         "vld2.32 {d28-d31}, [%[lr]]\n\t"
                         ".endif\n\t"
                         REVERIE_ADDRESSES ("q3") REVERIE_SAMPLES
                         ".if %c[streams] > 1\n\t"
                         REVERIE_ADDRESSES ("q4") REVERIE_ADD_FIRST REVERIE_SAMPLES
                         ".endif\n\t"
                         ".if %c[streams] > 2\n\t"
                         REVERIE_ADDRESSES ("q5") REVERIE_ADD ("d2[1]", "d4[1]") REVERIE_SAMPLES
                         ".endif\n\t"
                         // The ramp and the phases move on while the last stream's samples settle.
                         "vadd.f32 s0, s3, s7\n\t"
                         ".if %c[streams] > 1\n\t"
                         ".if %c[streams] == 2\n\t"
                         "vldmia %[strides], {d18-d21}\n\t"
                         ".else\n\t"
                         "vldmia %[strides], {d18-d23}\n\t"
                         ".endif\n\t"
                         ".endif\n\t"
                         "vadd.f32 s1, s0, s7\n\t"
                         ".if %c[streams] == 1\n\t"
                         "vadd.i32 q3, q3, q5\n\t"
                         ".else\n\t"
                         "vadd.i32 q3, q3, q9\n\t"
                         "vadd.i32 q4, q4, q10\n\t"
                         ".endif\n\t"
                         "vadd.f32 s2, s1, s7\n\t"
                         ".if %c[streams] > 2\n\t"
                         "vadd.i32 q5, q5, q11\n\t"
                         ".endif\n\t"
                         "vadd.f32 s3, s2, s7\n\t"
                         ".if %c[streams] == 1\n\t"
                         REVERIE_ADD_FIRST
                         ".elseif %c[streams] == 2\n\t"
                         REVERIE_ADD ("d2[1]", "d4[1]")
                         ".else\n\t"
                         REVERIE_ADD ("d3[0]", "d5[0]")
                         ".endif\n\t"
                         "subs %[count], %[count], #1\n\t"
                         "vst2.32 {d28-d31}, [%[lr]]!\n\t"
                         "bne 1b"
                         : [lr] "+r" (lr), [count] "+r" (count), "+t" (ramp), "+w" (phase0), "+w" (phase1), "+w" (phase2),
                           [tap0] "=&r" (tap0), [tap1] "=&r" (tap1), [tap2] "=&r" (tap2), [tap3] "=&r" (tap3)
                         : "t" (leftAndStep), "t" (right), "w" (index), "w" (fraction), "w" (seg), [strides] "r" (strides), [streams] "i" (streams), [fresh] "i" (fresh)
                         : "q8", "q9", "q10", "q11", "q12", "q14", "q15", "cc", "memory");
                    if (tail)
                    {
                        v->morphNow[o] = laneAt (values, rest);
                        for (int s = 0; s < streams; ++s) phases[s] += v->inc[first + s] * (uint32_t) rest;
                        break;
                    }
                    // Lane zero is the next span's first sample.
                    uint32_t* next = phases;
                    asm ("vst1.32 {d6[0]}, [%[next]]!\n\t"
                         ".if %c[streams] > 1\n\t"
                         "vst1.32 {d8[0]}, [%[next]]!\n\t"
                         ".endif\n\t"
                         ".if %c[streams] > 2\n\t"
                         "vst1.32 {d10[0]}, [%[next]]!\n\t"
                         ".endif\n\t"
                         "vstr s0, [%[gain], #%c[morph]]"
                         : [next] "+r" (next), "+m" (*v)
                         : "w" (phase0), "w" (phase1), "w" (phase2), "t" (ramp), [gain] "r" (gain), [streams] "i" (streams),
                           [morph] "i" (offsetof (V, morphNow) - offsetof (V, oscGain)));
                    if (rest == 0) break;
                }
            }
            if (v == &b) return;
        }
    }
#undef REVERIE_ADDRESSES
#undef REVERIE_SAMPLES
#undef REVERIE_ADD
#undef REVERIE_ADD_FIRST

    // One oscillator over a span of groupFrames or more, for a voice pair or for the same voice twice. The second voice's
    // samples begin after the first one's last group. A fresh buffer needs no clearing, and both voices have to sound.
    template <bool fresh = false>
    void renderOscillatorPair (VoiceRenderState& a, VoiceRenderState& b, int o, float* lr, int n)
    {
        switch (sh.unison[o])
        {
            case 1: return renderStreams<1, fresh> (a, b, o, lr, n);
            case 2: return renderStreams<2, fresh> (a, b, o, lr, n);
            case 3: return renderStreams<3, fresh> (a, b, o, lr, n);
            default: break;
        }
        for (VoiceRenderState* v = &a;; v = &b, lr += 2 * groupedFrames (n))
        {
            if (fresh || v->oscGain[o] > 0.0f) renderFourWide (*v, o, lr, n, fresh);
            else moveSilentRamp (*v, o, n);
            if (v == &b) return;
        }
    }

    // Both oscillators of one voice over any span, into a cleared buffer.
    template <int fixedFrames>
    void renderVoiceOscillators (VoiceRenderState& v, float* lr, int n, uint32_t fpMode)
    {
        if (n >= groupFrames && fast::neonMatchesScalar (fpMode) && takesNearestGains (v))
            for (int o = 0; o < 2; ++o) renderOscillatorPair (v, v, o, lr, n);
        else
        {
            float* const shortPan = shortPanStorage[v.shortPanSlot];
            if (v.shortPan <= ShortPan::deferredNearest) prepareShortPan (v, shortPan, fpMode);
            for (int o = 0; o < 2; ++o)
            {
                if (sh.unison[o] == maxUnison && v.oscGain[o] > 0.0f)
                    renderFourStreams (v, o, lr, n, shortPan + 2 * o * maxUnison);
                else
                    renderOscillator<fixedFrames> (v, o, lr, n, shortPan);
            }
        }
    }
#endif

    template <int fixedFrames>
    void renderVoiceSpan (VoiceRenderState& v, float* outL, float* outR, float* air, int frames, [[maybe_unused]] MixOptions mix)
    {
        const int n = fixedFrames != 0 ? fixedFrames : frames;
        // Common short event spans only need scratch for their own samples.
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        alignas (16) float lr[2 * (fixedFrames != 0 ? fixedFrames : tickSize)];
        fast::clear (lr, 2 * (fixedFrames != 0 ? fixedFrames : tickSize));
#else
        alignas (16) float lr[2 * (fixedFrames != 0 ? fixedFrames : tickSize)] {};
#endif
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        renderVoiceOscillators<fixedFrames> (v, lr, n, mix.fpMode);
#else
        for (int o = 0; o < 2; ++o) renderOscillator<fixedFrames> (v, o, lr, n);
#endif
        // the filter (two in series for LP 24: the first without resonance)
        if (v.filterMode == Filter::lp24)
        {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            filterLp24 (v, lr, n, mix.fpMode);
#else
            filter (v, 0, lr, n, Filter::lp12, true);
            filter (v, 1, lr, n, Filter::lp12, false);
#endif
        }
        else
            filter (v, 0, lr, n, v.filterMode, false);
        float a = v.ampNow;
        const float da = v.ampStep;
        int j = 0;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (mix.vectorGain)
            for (; j + 4 <= n; j += 4)
            {
                const float a0 = a; a += da;
                const float a1 = a; a += da;
                const float a2 = a; a += da;
                const float a3 = a; a += da;
                const float32x4_t gain = { a0, a1, a2, a3 };
                const float32x4x2_t filtered = vld2q_f32 (lr + 2 * j);
                vst1q_f32 (outL + j, vmlaq_f32 (vld1q_f32 (outL + j), filtered.val[0], gain));
                vst1q_f32 (outR + j, vmlaq_f32 (vld1q_f32 (outR + j), filtered.val[1], gain));
            }
#endif
        for (; j < n; ++j)
        {
            outL[j] += lr[2 * j] * a;
            outR[j] += lr[2 * j + 1] * a;
            a += da;
        }
        v.ampNow = std::max (0.0f, a);
        mixVoiceAir (v, air, n);
    }

    static void mixVoiceAir (VoiceRenderState& v, float* air, int n)
    {
        if (v.airNow > 0.0f || v.airStep > 0.0f)
        {
            float w = v.airNow;
            for (int j = 0; j < n; ++j) air[j] += w, w += v.airStep;
            v.airNow = std::max (0.0f, w);
        }
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    template <int mode>
    static void filterIntoMix (VoiceRenderState& voice, const float* lr, float* output, uint32_t fpMode, int n)
    {
        const StereoSvf::Coefficients resonant (voice.a1, voice.a2, voice.a3);
        auto firstCoefficients = resonant;
        if constexpr (mode == Filter::lp24)
            firstCoefficients = firstStage (voice, fpMode);
        StereoSvf first (voice.filterState[0]), second (voice.filterState[1]);
        float32x2_t gain = vdup_n_f32 (voice.ampNow);
        const float32x2_t gainStep = vdup_n_f32 (voice.ampStep);
        const auto k = vdup_n_f32 (voice.cutoffOrDamping);
        for (int j = 0; j < n; ++j)
        {
            const float32x2_t x = vld1_f32 (lr + 2 * j);
            float32x2_t v1, v2;
            first.step (x, firstCoefficients, v1, v2);
            if constexpr (mode == Filter::lp24) second.step (v2, resonant, v1, v2);
            if constexpr (mode == Filter::bp) v2 = vmul_f32 (v1, k);
            if constexpr (mode == Filter::hp) v2 = vsub_f32 (vsub_f32 (x, vmul_f32 (v1, k)), v2);
            float* pair = output + 2 * j;
            vst1_f32 (pair, vmla_f32 (vld1_f32 (pair), v2, gain));
            gain = vadd_f32 (gain, gainStep);
        }
        voice.filterState[0] = first;
        if constexpr (mode == Filter::lp24) voice.filterState[1] = second;
        voice.ampNow = std::max (0.0f, vget_lane_f32 (gain, 0));
    }

    // Never cloned: a copy specialized for renderByVoice's whole ticks would share this placed section, which GCC refuses.
    REVERIE_AUDIO_CODE (renderIntoMix) __attribute__((noinline, noclone)) void renderIntoMix (VoiceRenderState& voice, float* output, float* air, uint32_t fpMode, int n)
    {
        alignas (16) float lr[2 * tickSize];
        fast::clear (lr, 2 * tickSize);
        renderVoiceOscillators<0> (voice, lr, n, fpMode);
        switch (voice.filterMode)
        {
            case Filter::lp24: filterIntoMix<Filter::lp24> (voice, lr, output, fpMode, n); break;
            case Filter::bp: filterIntoMix<Filter::bp> (voice, lr, output, fpMode, n); break;
            case Filter::hp: filterIntoMix<Filter::hp> (voice, lr, output, fpMode, n); break;
            default: filterIntoMix<Filter::lp12> (voice, lr, output, fpMode, n); break;
        }
        mixVoiceAir (voice, air, n);
    }

    struct PairSvf
    {
        struct Coefficients { float32x4_t a1, a2, a3; };
        float32x4_t s1, s2;

        PairSvf (const StereoSvf& a, const StereoSvf& b)
            : s1 (vcombine_f32 (a.s1, b.s1)), s2 (vcombine_f32 (a.s2, b.s2)) {}

        void store (StereoSvf& a, StereoSvf& b) const
        {
            a = { vget_low_f32 (s1), vget_low_f32 (s2) };
            b = { vget_high_f32 (s1), vget_high_f32 (s2) };
        }

        // The band output in v1, with the low-pass one returned.
        float32x4_t step (float32x4_t x, const Coefficients& c, float32x4_t& v1)
        {
            const float32x4_t v3 = vsubq_f32 (x, s2);
            v1 = vmlaq_f32 (vmulq_f32 (s1, c.a1), v3, c.a2);
            const float32x4_t v2 = vmlaq_f32 (vmlaq_f32 (s2, s1, c.a2), v3, c.a3);
            s1 = vsubq_f32 (vaddq_f32 (v1, v1), s1);
            s2 = vsubq_f32 (vaddq_f32 (v2, v2), s2);
            return v2;
        }
    };

    // LP 12, or both stages of LP 24, over two voices into the mix: PairSvf::step, two samples a turn. A next state is
    // 2 * v1 - s1, a doubling and a subtraction, but s1 - 2 * v1 is one instruction and gives it negated. So the first
    // sample of a turn leaves every state negated. The second one adds s2 to its input in place of subtracting it, and its
    // v1 and output come out negated, which turns the states back. The second stage takes the negated input with its own
    // negated states as it stands. Rounding to nearest is symmetric, so only the sign of a zero can differ, and the mix
    // drops it: it starts at +0 and stays there when a zero of either sign is added.
    // The registers are assigned by hand, because two stages take all sixteen and the compiler spilled them:
    //   d0, d1       the two gains and their steps          q8, q9    the first stage's states
    //   d2           two                                    q10, q11  the second stage's
    //   q2, q4, q3   LP 24's first stage: a1, a2, a3        q12-q14   the input, v1 and v2
    //   q5-q7        the resonant stage                     q15       two samples of the mix
    template <bool twoStages>
    __attribute__((always_inline)) static inline void lowPassPairIntoMix (VoiceRenderState& a, VoiceRenderState& b, const float* lrA, const float* lrB, float* mix, uint32_t fpMode, int n)
    {
        using V = VoiceRenderState;
        if constexpr (twoStages)
        {
            // The host changed its rounding or flush mode after control() or during the steal fade.
            for (V* v : { &a, &b })
                if (__builtin_expect (v->filterFpMode != fpMode, false))
                    v->firstA1 = vget_lane_f32 (firstStageForMode (v->cutoffOrDamping).a1, 0), v->filterFpMode = (uint8_t) fpMode;
        }
        // Each load takes neighbouring members of one voice into its half of their registers.
        static_assert (offsetof (V, ampStep) == offsetof (V, ampNow) + 4 && offsetof (V, cutoffOrDamping) == offsetof (V, firstA1) + 4
                       && offsetof (V, a2) == offsetof (V, a1) + 4 && offsetof (V, a3) == offsetof (V, a1) + 8);
        register float32x4_t gains asm ("q0");
        register float32x4_t a1 asm ("q2");
        register float32x4_t a2 asm ("q4");
        register float32x4_t a3 asm ("q3");
        register float32x4_t b1 asm ("q5");
        register float32x4_t b2 asm ("q6");
        register float32x4_t b3 asm ("q7");
        asm ("vld2.32 {d0[0], d1[0]}, [%[ampA]]\n\t"
             "vld2.32 {d0[1], d1[1]}, [%[ampB]]\n\t"
             "vld3.32 {d10[], d12[], d14[]}, [%[resonantA]]\n\t"
             "vld3.32 {d11[], d13[], d15[]}, [%[resonantB]]\n\t"
             ".if %c[twoStages]\n\t"
             "vld2.32 {d4[], d6[]}, [%[firstA]]\n\t"
             "vld2.32 {d5[], d7[]}, [%[firstB]]\n\t"
             "vmul.f32 q4, q2, q3\n\t"
             "vmul.f32 q3, q4, q3\n\t"
             ".endif"
             : "=&w" (gains), "=&w" (a1), "=&w" (a2), "=&w" (a3), "=&w" (b1), "=&w" (b2), "=&w" (b3)
             : [ampA] "r" (&a.ampNow), [ampB] "r" (&b.ampNow), [resonantA] "r" (&a.a1), [resonantB] "r" (&b.a1),
               [firstA] "r" (&a.firstA1), [firstB] "r" (&b.firstA1), [twoStages] "i" (twoStages), "m" (a), "m" (b));
        // Load each voice into its half of the state registers. LP12
        // needs only the first stage, including on an odd last sample.
        register float32x4_t s1 asm ("q8"), s2 asm ("q9"), t1 asm ("q10"), t2 asm ("q11");
        asm ("vldr d16, %4\n\t"
             "vldr d17, %5\n\t"
             "vldr d18, %6\n\t"
             "vldr d19, %7\n\t"
             ".if %c[twoStages]\n\t"
             "vldr d20, %8\n\t"
             "vldr d21, %9\n\t"
             "vldr d22, %10\n\t"
             "vldr d23, %11\n\t"
             ".endif"
             : "=w" (s1), "=w" (s2), "=w" (t1), "=w" (t2)
             : "Uv" (a.filterState[0].s1), "Uv" (b.filterState[0].s1), "Uv" (a.filterState[0].s2), "Uv" (b.filterState[0].s2),
               "Uv" (a.filterState[1].s1), "Uv" (b.filterState[1].s1), "Uv" (a.filterState[1].s2), "Uv" (b.filterState[1].s2),
               [twoStages] "i" (twoStages));
        register float32x2_t two asm ("d2") = vdup_n_f32 (2.0f);
        // One sample into `out`. `enter` and `add` carry the sign of the first stage's states.
#define REVERIE_LOW_PASS(enter, add, a1, a2, a3) \
    "vld1.32 {d24}, [%[lrA] :64]!\n\t" \
    "vld1.32 {d25}, [%[lrB] :64]!\n\t" \
    "vmul.f32 q13, q8, " a1 "\n\t" \
    enter " q12, q12, q9\n\t" \
    "vmov q14, q9\n\t" \
    add " q13, q12, " a2 "\n\t" \
    "vmla.f32 q14, q8, " a2 "\n\t" \
    add " q14, q12, " a3 "\n\t" \
    "vmls.f32 q8, q13, d2[0]\n\t"
        // The first voice adds to the mix before the second, as in the planar mixer.
#define REVERIE_SAMPLE(enter, add, out) \
    ".if %c[twoStages]\n\t" \
    REVERIE_LOW_PASS (enter, add, "q2", "q4", "q3") \
    "vmul.f32 q13, q10, q5\n\t" \
    "vmls.f32 q9, q14, d2[0]\n\t" \
    "vsub.f32 q14, q14, q11\n\t" \
    "vmov q12, q11\n\t" \
    "vmla.f32 q13, q14, q6\n\t" \
    "vmla.f32 q12, q10, q6\n\t" \
    "vmla.f32 q12, q14, q7\n\t" \
    "vmls.f32 q10, q13, d2[0]\n\t" \
    "vmls.f32 q11, q12, d2[0]\n\t" \
    add " " out ", d24, d0[0]\n\t" \
    add " " out ", d25, d0[1]\n\t" \
    ".else\n\t" \
    REVERIE_LOW_PASS (enter, add, "q5", "q6", "q7") \
    "vmls.f32 q9, q14, d2[0]\n\t" \
    add " " out ", d28, d0[0]\n\t" \
    add " " out ", d29, d0[1]\n\t" \
    ".endif\n\t" \
    "vadd.f32 d0, d0, d1\n\t"
        asm volatile ("subs %[n], %[n], #2\n\t"
             "blt 2f\n\t"
             "1:\n\t"
             "vld1.32 {d30, d31}, [%[mix]]\n\t"
             "subs %[n], %[n], #2\n\t"
             REVERIE_SAMPLE ("vsub.f32", "vmla.f32", "d30")
             REVERIE_SAMPLE ("vadd.f32", "vmls.f32", "d31")
             "vst1.32 {d30, d31}, [%[mix]]!\n\t"
             "bge 1b\n\t"
             "2:\n\t"
             "tst %[n], #1\n\t"
             "beq 3f\n\t"
             // An odd last sample leaves the states negated.
             "vld1.32 {d30}, [%[mix]]\n\t"
             REVERIE_SAMPLE ("vsub.f32", "vmla.f32", "d30")
             "vst1.32 {d30}, [%[mix]]\n\t"
             "vneg.f32 q8, q8\n\t"
             "vneg.f32 q9, q9\n\t"
             ".if %c[twoStages]\n\t"
             "vneg.f32 q10, q10\n\t"
             "vneg.f32 q11, q11\n\t"
             ".endif\n\t"
             "3:"
             : [lrA] "+r" (lrA), [lrB] "+r" (lrB), [mix] "+r" (mix), [n] "+r" (n), "+w" (gains), "+w" (s1), "+w" (s2), "+w" (t1), "+w" (t2)
             : "w" (two), "w" (a1), "w" (a2), "w" (a3), "w" (b1), "w" (b2), "w" (b3), [twoStages] "i" (twoStages)
             : "q12", "q13", "q14", "q15", "cc", "memory");
#undef REVERIE_SAMPLE
#undef REVERIE_LOW_PASS
        a.filterState[0].s1 = vget_low_f32 (s1), a.filterState[0].s2 = vget_low_f32 (s2);
        b.filterState[0].s1 = vget_high_f32 (s1), b.filterState[0].s2 = vget_high_f32 (s2);
        if constexpr (twoStages)
        {
            a.filterState[1].s1 = vget_low_f32 (t1), a.filterState[1].s2 = vget_low_f32 (t2);
            b.filterState[1].s1 = vget_high_f32 (t1), b.filterState[1].s2 = vget_high_f32 (t2);
        }
        // Match max(0, value), including +0 for a negative zero or unordered value.
        const float32x2_t gain = vget_low_f32 (gains), zero = vdup_n_f32 (0.0f);
        const float32x2_t left = vbsl_f32 (fast::greaterThan (gain, zero), gain, zero);
        vst1_lane_f32 (&a.ampNow, left, 0);
        vst1_lane_f32 (&b.ampNow, left, 1);
    }

    template <int mode>
    static void filterPairIntoMix (VoiceRenderState& a, VoiceRenderState& b, const float* lrA, const float* lrB, float* mix, int n)
    {
        const auto pairDup = [] (const float& va, const float& vb)
        {
            // Load directly into the two stereo halves, without a register copy per pair.
            float32x4_t pair;
            asm ("vld1.32 {%e0[]}, %1\n\t"
                 "vld1.32 {%f0[]}, %2" : "=w" (pair) : "Q" (va), "Q" (vb));
            return pair;
        };
        const PairSvf::Coefficients resonant { pairDup (a.a1, b.a1), pairDup (a.a2, b.a2), pairDup (a.a3, b.a3) };
        PairSvf first (a.filterState[0], b.filterState[0]);
        float32x4_t gain = pairDup (a.ampNow, b.ampNow);
        const float32x4_t step = pairDup (a.ampStep, b.ampStep);
        const float32x4_t k = pairDup (a.cutoffOrDamping, b.cutoffOrDamping);
        const float* pA = lrA;
        const float* pB = lrB;
        float* pair = mix;
        using Buffer = float[2 * tickSize];
        for (; n > 0; --n)
        {
            float32x4_t x;
            asm ("vld1.32 {%e0}, [%1 :64]!\n\t"
                 "vld1.32 {%f0}, [%2 :64]!"
                 : "=w" (x), "+r" (pA), "+r" (pB)
                 : "m" (*reinterpret_cast<const Buffer*> (lrA)), "m" (*reinterpret_cast<const Buffer*> (lrB)));
            float32x4_t v1;
            const float32x4_t v2 = first.step (x, resonant, v1);
            const float32x4_t band = vmulq_f32 (v1, k);
            const float32x4_t y = mode == Filter::bp ? band : vsubq_f32 (vsubq_f32 (x, band), v2);
            // Add the first voice before the second, as in the planar mixer.
            const float32x2_t withA = vmla_f32 (vld1_f32 (pair), vget_low_f32 (y), vget_low_f32 (gain));
            vst1_f32 (pair, vmla_f32 (withA, vget_high_f32 (y), vget_high_f32 (gain)));
            pair += 2;
            gain = vaddq_f32 (gain, step);
        }
        first.store (a.filterState[0], b.filterState[0]);
        // Match max(0, value), including +0 for a negative zero or unordered value.
        const float32x4_t zero = vdupq_n_f32 (0.0f);
        gain = vbslq_f32 (fast::greaterThan (gain, zero), gain, zero);
        vst1q_lane_f32 (&a.ampNow, gain, 0);
        vst1q_lane_f32 (&b.ampNow, gain, 2);
    }

    // Outside renderPairIntoMix, whose placed code the two low-pass loops fill.
    __attribute__((noinline)) static void filterOtherPair (VoiceRenderState& a, VoiceRenderState& b, const float* lrA, const float* lrB, float* mix, int n)
    {
        if (a.filterMode == Filter::bp) filterPairIntoMix<Filter::bp> (a, b, lrA, lrB, mix, n);
        else filterPairIntoMix<Filter::hp> (a, b, lrA, lrB, mix, n);
    }

    static void mixPairAir (VoiceRenderState& a, VoiceRenderState& b, float* air, int n)
    {
        if (! (a.airNow > 0.0f || a.airStep > 0.0f))
        {
            mixVoiceAir (b, air, n);
            return;
        }
        if (! (b.airNow > 0.0f || b.airStep > 0.0f))
        {
            mixVoiceAir (a, air, n);
            return;
        }

        // These voices are already paired for nearest-rounding NEON. Advance
        // each ramp sample by sample and preserve the two additions to the mix.
        float32x2_t amount = vset_lane_f32 (b.airNow, vld1_dup_f32 (&a.airNow), 1);
        const float32x2_t step = vset_lane_f32 (b.airStep, vld1_dup_f32 (&a.airStep), 1);
        int vecs = n >> 2;
        if (vecs > 0)
        {
            float* p = air;
            do
            {
                const float32x2_t second = vadd_f32 (amount, step);
                const float32x2_t third = vadd_f32 (second, step);
                const float32x2_t fourth = vadd_f32 (third, step);
                const float32x4x2_t gains = vuzpq_f32 (vcombine_f32 (amount, second), vcombine_f32 (third, fourth));
                vst1q_f32 (p, vaddq_f32 (vaddq_f32 (vld1q_f32 (p), gains.val[0]), gains.val[1]));
                p += 4;
                amount = vadd_f32 (fourth, step);
            } while (--vecs > 0);
        }
        for (int j = n & ~3; j < n; ++j)
        {
            air[j] = (air[j] + vget_lane_f32 (amount, 0)) + vget_lane_f32 (amount, 1);
            amount = vadd_f32 (amount, step);
        }
        const float32x2_t zero = vdup_n_f32 (0.0f);
        amount = vbsl_f32 (fast::greaterThan (amount, zero), amount, zero);
        vst1_lane_f32 (&a.airNow, amount, 0);
        vst1_lane_f32 (&b.airNow, amount, 1);
    }

    REVERIE_AUDIO_CODE (renderPairIntoMix) __attribute__((noinline, noclone)) void renderPairIntoMix (VoiceRenderState& a, VoiceRenderState& b, float* output, float* air, uint32_t fpMode, int n)
    {
        // Both stereo streams use doubleword loads. Grouped spans keep lrB aligned.
        alignas (8) float lrA[4 * tickSize];
        // A chord or automation event can split a tick after any sample. The second voice begins after the first one's
        // last group of four.
        float* const lrB = lrA + 2 * groupedFrames (n);
        // Render each oscillator for both voices while its wavetable data is still warm.
        if (a.oscGain[0] > 0.0f && b.oscGain[0] > 0.0f)
            renderOscillatorPair<true> (a, b, 0, lrA, n);
        else
        {
            fast::clear (lrA, 4 * groupedFrames (n));
            renderOscillatorPair (a, b, 0, lrA, n);
        }
        renderOscillatorPair (a, b, 1, lrA, n);
        if (a.filterMode == Filter::lp24)
            lowPassPairIntoMix<true> (a, b, lrA, lrB, output, fpMode, n);
        else if (a.filterMode == Filter::lp12)
            lowPassPairIntoMix<false> (a, b, lrA, lrB, output, fpMode, n);
        else
            filterOtherPair (a, b, lrA, lrB, output, n);
        mixPairAir (a, b, air, n);
    }

    static constexpr int pairMinimum = 2; // two voices share the paired filter; one alone has nothing to share
    REVERIE_AUDIO_CODE (renderStereoMix) __attribute__((noinline)) bool renderStereoMix (float* left, float* right, float* air, uint32_t fpMode, int n)
    {
        // Mix directly into stereo pairs and split the channels once,
        // after all active and fading voices have been added.
        alignas (16) float output[2 * tickSize];
        fast::clear (output, 2 * tickSize);
        bool breathing = false;
        VoiceRenderState* pending = nullptr;
        const auto add = [&] (VoiceRenderState& voice)
        {
            if (pending != nullptr)
            {
                if (pending->filterMode == voice.filterMode && takesNearestGains (*pending) && takesNearestGains (voice))
                {
                    renderPairIntoMix (*pending, voice, output, air, fpMode, n);
                    pending = nullptr;
                    return;
                }
                renderIntoMix (*pending, output, air, fpMode, n);
            }
            pending = &voice;
        };
        for (auto& v : voices)
            if (v.active && v.waitTicks == 0 && ! silent (v))
            {
                breathing |= v.airNow > 0.0f || v.airStep > 0.0f;
                add (v);
            }
        for (uint32_t mask = plainFades(); mask != 0; mask &= mask - 1)
        {
            VoiceRenderState& v = fading[__builtin_ctz (mask)];
            breathing |= v.airNow > 0.0f;
            add (v);
        }
        if (pending != nullptr) renderIntoMix (*pending, output, air, fpMode, n);
        if (__builtin_expect ((fadingSlots & ownUnison) != 0, false))
            mixOwnUnison ([&] (VoiceRenderState& v) { breathing |= v.airNow > 0.0f, renderIntoMix (v, output, air, fpMode, n); });
        const int vectorFrames = n & ~3;
        for (int j = 0; j < vectorFrames; j += 4)
        {
            const float32x4x2_t channels = vld2q_f32 (output + 2 * j);
            vst1q_f32 (left + j, channels.val[0]);
            vst1q_f32 (right + j, channels.val[1]);
        }
        for (int j = vectorFrames; j < n; ++j)
        {
            left[j] = output[2 * j];
            right[j] = output[2 * j + 1];
        }
        return breathing;
    }

    // From a chord on, up to four whole ticks render voice by voice: one voice's controls and samples for a tick,
    // then for its next tick, then the next voice. Its wavetable lines and its record stay in the data cache from tick
    // to tick; tick by tick, the other voices evicted them in between. Every sample still adds the voices and then
    // the fades in their slot order, each control takes the random draws it would take tick by tick, and the
    // effects then run tick by tick. Anything that could change which voices sound within the ticks (a voice that
    // may end, a note let go early, a moving knob) keeps the tick-by-tick path. Returns the ticks rendered: 0 to
    // try again on a later tick, -1 when a voice may end.
    static constexpr int byVoiceTicks = 4, byVoiceMinimum = 4;
    // What the ticks mixed ahead still need for the rest of their control ticks.
    struct Ahead
    {
        float newestFilter[byVoiceTicks];
        int active;
    };
    Ahead ahead {};
    int aheadAt = 0, aheadLeft = 0; // the ticks mixed ahead that tick() has not finished yet
    uint64_t byVoiceAfter = 0; // tick by tick until this sample, after a voice that may end
    // Reuse aligned look-ahead storage across calls. tickClocks invalidates
    // each active tick before its first lookup, including after reset.
    MotionCache later[byVoiceTicks - 1];

    // A letting-go voice's envelope reaches idle within `ticks` control ticks (the voice would end).
    __attribute__((noinline, cold)) bool endsWithin (Envelope amp, int ticks) const
    {
        for (int t = 0; t < ticks; ++t)
        {
            amp.step (sh.amp);
            if (amp.stage == Envelope::idle) return true;
        }
        return false;
    }

    // A strummed voice's tick while it waits for its turn, as tick() counts it; true on the tick it starts.
    __attribute__((noinline, cold)) static bool wake (Voice& v)
    {
        ++v.ticks;
        if (--v.waitTicks != 0) return false;
        v.ticks = 0;
        if (v.gated) begin (v);
        return true;
    }
    static_assert (byVoiceTicks >= 2 && byVoiceTicks <= 4, "two to four ticks voice by voice");

    REVERIE_AUDIO_CODE (renderByVoice) __attribute__((noinline)) int renderByVoice (float* left, float* right, int ticks, Ahead& ahead)
    {
        const uint32_t fpMode = scalarFpMode();
        const uintptr_t l = reinterpret_cast<uintptr_t> (left), r = reinterpret_cast<uintptr_t> (right);
        if (! fxAwake || dirty || smoothing || stale || mayHaveFollowers || (fadingSlots & ownUnison) != 0
            || (mayHaveLatchedVoices && target[ParamId::latch] < 0.5f) || ! fast::neonMatchesScalar (fpMode)
            || ! (sh.lfoInc >= 0.0f) || (l < r ? r - l : l - r) < (uintptr_t) (ticks * tickSize) * sizeof (float))
            return 0;
        uint32_t waiting = 0;
        int count = 0;
        uint8_t activeSlots[maxVoices];
        // Each tick's voices that take their controls (a strummed voice waits for its turn), and those whose LFO
        // wraps in it and so draws a new target. Bit positions are dense indices 0..count-1.
        uint32_t startsAt[byVoiceTicks] {}, wraps[byVoiceTicks] {};
        uint32_t anyWrap = 0;
        const float lfoInc = sh.lfoInc;
        const float safeLfo = 0.99999f - (float) ticks * lfoInc;
        // What is left of a held note's envelope after the ticks where it falls to a Sustain of 0. The effects count
        // towards their sleep from the very tick it falls silent, so that tick is never one of several.
        float falls = 1.0f;
        if (sh.amp.sustain <= 0.0f)
            for (int t = 0; t < ticks; ++t) falls *= 1.0f - sh.amp.decay;
        const float silentWithin = falls < 1.0f ? silentLevel * 1.01f : 0.0f;
        // The newest voice that sounds from each tick on: the latest born, then the lowest chord position, then the
        // first slot, as tick() picks it.
        const Voice* newestFrom[byVoiceTicks] {};
        const auto newer = [] (const Voice& v, const Voice* best)
        {
            return best == nullptr || v.born > best->born || (v.born == best->born && v.index < best->index)
                   || (v.born == best->born && v.index == best->index && &v < best);
        };
        for (int i = 0; i < maxVoices; ++i)
        {
            const Voice& v = voices[i];
            if (! v.active) continue;
            if (v.choking || v.releaseIn > 0) return -1;
            if (__builtin_expect (! v.gated, false))
            {
                if (v.waitTicks > 0 || endsWithin (v.amp, ticks)) return -1;
            }
            else if ((v.amp.stage == Envelope::decay ? v.amp.level : 1.0f) * falls < silentWithin) return -1;
            const uint32_t bit = 1u << count;
            activeSlots[count++] = (uint8_t) i;
            int from = 0;
            if (__builtin_expect (v.waitTicks > 0, false))
            {
                waiting |= bit;
                from = v.waitTicks > 1 ? v.waitTicks - 1 : 0;
                if (from >= ticks) continue;
            }
            // Visiting voices in ascending slot order means &v > best always.
            const Voice*& best = newestFrom[from];
            if (best == nullptr || v.born > best->born || (v.born == best->born && v.index < best->index))
                best = &v;
            startsAt[from] |= bit;
            if (__builtin_expect (v.lfoPhase >= safeLfo, false))
            {
                float phase = v.lfoPhase;
                for (int t = from; t < ticks; ++t)
                {
                    phase += lfoInc;
                    if (phase >= 1.0f) phase -= 1.0f, wraps[t] |= bit, anyWrap = 1;
                }
            }
        }
        if (count < byVoiceMinimum) return -1;

        // Each tick's clocks, steal fades and newest voice, as tick() works them out.
        double clocks[byVoiceTicks];
        uint32_t fades[byVoiceTicks] {};
        for (uint32_t m = fadingSlots; m != 0; m &= m - 1)
        {
            uint8_t& ticksLeft = fadeTicksLeft[__builtin_ctz (m)];
            const int sounds = std::min<int> (ticksLeft, ticks);
            for (int t = 0; t < sounds; ++t) fades[t] |= m & -m;
            ticksLeft = (uint8_t) (ticksLeft - sounds);
        }
        fadingSlots = fades[ticks - 1];
        const Voice* newest[byVoiceTicks];
        const bool staticMotion = sh.depth == 0.0f;
        MotionCache* motionAt[byVoiceTicks];
        const uint64_t first = now;
        for (int t = 0; t < ticks; ++t)
        {
            now = first + (uint64_t) (t * tickSize); // the beat clock follows the song from this sample
            MotionCache* mc = (t == 0 || staticMotion) ? &motionCache : &later[t - 1];
            motionAt[t] = mc;
            motionNow = mc;
            tickClocks (fpMode);
            clocks[t] = beatClock;
            const Voice* best = t == 0 ? nullptr : newest[t - 1];
            if (newestFrom[t] != nullptr && newer (*newestFrom[t], best)) best = newestFrom[t];
            newest[t] = best;
        }
        now = first;

        // Where each control starts in the random sequence: tick by tick, every sounding voice in slot order takes
        // a new LFO target when its LFO wraps, then two drift values.
        uint32_t seeds[byVoiceTicks][maxVoices];
        Rng draws = rng;
        if (waiting == 0 && anyWrap == 0)
        {
            for (int t = 0; t < ticks; ++t)
                for (int k = 0; k < count; ++k)
                {
                    seeds[t][k] = draws.s;
                    draws.next(), draws.next();
                }
        }
        else
        {
            uint32_t drawing = 0;
            for (int t = 0; t < ticks; ++t)
            {
                drawing |= startsAt[t];
                const uint32_t wrapping = wraps[t];
                if (wrapping == 0)
                {
                    uint32_t m = drawing;
                    for (int k = 0; m != 0; ++k, m >>= 1)
                        if (m & 1u)
                        {
                            seeds[t][k] = draws.s;
                            draws.next(), draws.next();
                        }
                }
                else
                    for (uint32_t m = drawing; m != 0; m &= m - 1)
                    {
                        const int k = __builtin_ctz (m);
                        seeds[t][k] = draws.s;
                        if ((wrapping >> k) & 1u) draws.next();
                        draws.next(), draws.next();
                    }
            }
        }

        alignas (16) float output[2 * byVoiceTicks * tickSize];
        alignas (16) float air[byVoiceTicks * tickSize];
        fast::clear (output, 2 * ticks * tickSize);
        fast::clear (air, ticks * tickSize);
        float* const newestFilter = ahead.newestFilter;
        for (int t = 0; t < ticks; ++t) newestFilter[t] = 0.0f;
        bool breathing[byVoiceTicks] {};
        const int last = ticks - 1;
        const bool sameNewest = newest[0] == newest[last];
        const auto newestTicks = [&] (const Voice* v) -> uint32_t
        {
            if (__builtin_expect (sameNewest, true)) return v == newest[0] ? 0xfu : 0u;
            uint32_t mask = 0;
            for (int t = 0; t < ticks; ++t) mask |= (uint32_t) (newest[t] == v) << t;
            return mask;
        };
        const bool followsBeat = sh.retrig && sh.sync; // retriggered, synced Motion reads the beat clock
        for (int k = 0; k < count; k += 2)
        {
            Voice& a = voices[activeSlots[k]];
            Voice* b = k + 1 < count ? &voices[activeSlots[k + 1]] : nullptr;
            const uint32_t newestA = newestTicks (&a), newestB = newestTicks (b);
            const bool eitherNewest = (newestA | newestB) != 0;
            newestVoice = nullptr; // the page shows the last tick's newest voice
            if (__builtin_expect (b != nullptr && a.waitTicks == 0 && b->waitTicks == 0, true))
            {
                for (int t = 0; t < ticks; ++t)
                {
                    motionNow = motionAt[t];
                    if (__builtin_expect (followsBeat, false)) beatClock = clocks[t];
                    if (__builtin_expect (eitherNewest && t == last, false)) newestVoice = newest[last];
                    rng.s = seeds[t][k];
                    control (a, false, fpMode);
                    rng.s = seeds[t][k + 1];
                    control (*b, false, fpMode);
                    if (__builtin_expect (eitherNewest, false))
                    {
                        if ((newestA >> t) & 1u) newestFilter[t] = a.flt.level;
                        if ((newestB >> t) & 1u) newestFilter[t] = b->flt.level;
                    }
                    breathing[t] |= a.airNow > 0.0f || a.airStep > 0.0f || b->airNow > 0.0f || b->airStep > 0.0f;
                    renderPairIntoMix (a, *b, output + 2 * tickSize * t, air + tickSize * t, fpMode, tickSize);
                }
            }
            else
            {
                for (int t = 0; t < ticks; ++t)
                {
                    motionNow = motionAt[t];
                    if (__builtin_expect (followsBeat, false)) beatClock = clocks[t];
                    if (__builtin_expect (eitherNewest && t == last, false)) newestVoice = newest[last];
                    const bool startA = a.waitTicks > 0;
                    const bool soundsA = ! startA || wake (a);
                    if (soundsA)
                    {
                        rng.s = seeds[t][k];
                        control (a, startA, fpMode);
                        breathing[t] |= a.airNow > 0.0f || a.airStep > 0.0f;
                    }
                    bool soundsB = false;
                    if (b != nullptr)
                    {
                        const bool startB = b->waitTicks > 0;
                        soundsB = ! startB || wake (*b);
                        if (soundsB)
                        {
                            rng.s = seeds[t][k + 1];
                            control (*b, startB, fpMode);
                            breathing[t] |= b->airNow > 0.0f || b->airStep > 0.0f;
                        }
                    }
                    if (__builtin_expect (eitherNewest, false))
                    {
                        if (soundsA && ((newestA >> t) & 1u)) newestFilter[t] = a.flt.level;
                        if (soundsB && ((newestB >> t) & 1u)) newestFilter[t] = b->flt.level;
                    }
                    float* out = output + 2 * tickSize * t;
                    float* breath = air + tickSize * t;
                    if (soundsA && soundsB)
                        renderPairIntoMix (a, *b, out, breath, fpMode, tickSize);
                    else
                    {
                        if (soundsA) renderIntoMix (a, out, breath, fpMode, tickSize);
                        if (soundsB) renderIntoMix (*b, out, breath, fpMode, tickSize);
                    }
                }
            }
        }
        if (fades[0] != 0) // a slot that sounds in a later tick sounds in the first
        {
            int fadeTicks = 1;
            while (fadeTicks < ticks && fades[fadeTicks] != 0) ++fadeTicks;
            for (uint32_t m = fades[0]; m != 0;)
            {
                const uint32_t bitA = m & -m;
                m &= m - 1;
                const uint32_t bitB = m & -m;
                m &= m - 1;
                VoiceRenderState& a = fading[__builtin_ctz (bitA)];
                VoiceRenderState* b = bitB != 0 ? &fading[__builtin_ctz (bitB)] : nullptr;
                for (int t = 0; t < fadeTicks; ++t)
                {
                    const bool soundsA = (fades[t] & bitA) != 0, soundsB = (fades[t] & bitB) != 0;
                    breathing[t] |= (soundsA && a.airNow > 0.0f) || (soundsB && b->airNow > 0.0f);
                    float* out = output + 2 * tickSize * t;
                    float* breath = air + tickSize * t;
                    if (soundsA && soundsB && a.filterMode == b->filterMode && takesNearestGains (a) && takesNearestGains (*b))
                        renderPairIntoMix (a, *b, out, breath, fpMode, tickSize);
                    else
                    {
                        if (soundsA) renderIntoMix (a, out, breath, fpMode, tickSize);
                        if (soundsB) renderIntoMix (*b, out, breath, fpMode, tickSize);
                    }
                }
            }
        }
        motionNow = &motionCache;
        beatClock = clocks[ticks - 1];
        newestVoice = newest[ticks - 1];
        rng = draws;

        // The ticks' channels and air, in order; render() finishes each tick.
        for (int t = 0; t < ticks; ++t)
        {
            float* tickLeft = left + tickSize * t;
            float* tickRight = right + tickSize * t;
            const float* out = output + 2 * tickSize * t;
            for (int j = 0; j < tickSize; j += 4)
            {
                const float32x4x2_t channels = vld2q_f32 (out + 2 * j);
                vst1q_f32 (tickLeft + j, channels.val[0]);
                vst1q_f32 (tickRight + j, channels.val[1]);
            }
            if (breathing[t]) addStereoAir (tickLeft, tickRight, air + tickSize * t, tickSize);
        }
        ahead.active = count;
        return ticks;
    }

    static void filterLp24 (VoiceRenderState& v, float* lr, int n, uint32_t fpMode)
    {
        const auto firstCoefficients = firstStage (v, fpMode);
        const StereoSvf::Coefficients resonant (v.a1, v.a2, v.a3);
        StereoSvf first (v.filterState[0]), second (v.filterState[1]);
        for (int j = 0; j < n; ++j)
        {
            float32x2_t v1, v2;
            first.step (vld1_f32 (lr + 2 * j), firstCoefficients, v1, v2);
            second.step (v2, resonant, v1, v2);
            vst1_f32 (lr + 2 * j, v2);
        }
        v.filterState[0] = first;
        v.filterState[1] = second;
    }
#endif

    // The TPT state-variable filter over a stereo buffer (pairs): mode LP 12, BP or HP; `firstOfTwo` makes LP 24's
    // first stage (Butterworth's damping, no resonance).
    void filter (VoiceRenderState& v, int stage, float* lr, int n, int mode, bool firstOfTwo)
    {
        float a1 = v.a1, a2 = v.a2, a3 = v.a3;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        float k = v.cutoffOrDamping;
        const float g = v.cutoffOrDamping;
#else
        float k = v.k;
        const float g = v.g;
#endif
        if (firstOfTwo)
        {
            k = 1.4142136f;
            a1 = 1.0f / (1.0f + g * (g + k));
            a2 = g * a1;
            a3 = g * a2;
        }
#if !(defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON))
        Svf& L = v.fl[stage];
        Svf& R = v.fr[stage];
#endif
#if defined(__aarch64__)
        float32x2_t s1 = { L.s1, R.s1 }, s2 = { L.s2, R.s2 };
        for (int j = 0; j < n; ++j)
        {
            const float32x2_t x = vld1_f32 (lr + 2 * j);
            const float32x2_t v3 = vsub_f32 (x, s2);
            const float32x2_t v1 = vfma_n_f32 (vmul_n_f32 (s1, a1), v3, a2);
            const float32x2_t v2 = vfma_n_f32 (vfma_n_f32 (s2, s1, a2), v3, a3);
            s1 = vsub_f32 (vadd_f32 (v1, v1), s1);
            s2 = vsub_f32 (vadd_f32 (v2, v2), s2);
            float32x2_t y;
            if (mode == Filter::bp) y = vmul_n_f32 (v1, k);
            else if (mode == Filter::hp) y = vsub_f32 (vsub_f32 (x, vmul_n_f32 (v1, k)), v2);
            else y = v2;
            vst1_f32 (lr + 2 * j, y);
        }
        L.s1 = vget_lane_f32 (s1, 0), R.s1 = vget_lane_f32 (s1, 1);
        L.s2 = vget_lane_f32 (s2, 0), R.s2 = vget_lane_f32 (s2, 1);
#elif defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        StereoSvf state (v.filterState[stage]);
        const StereoSvf::Coefficients coefficients (a1, a2, a3);
        for (int j = 0; j < n; ++j)
        {
            const float32x2_t x = vld1_f32 (lr + 2 * j);
            float32x2_t v1, v2;
            state.step (x, coefficients, v1, v2);
            if (mode == Filter::bp) v2 = vmul_n_f32 (v1, k);
            else if (mode == Filter::hp) v2 = vsub_f32 (vsub_f32 (x, vmul_n_f32 (v1, k)), v2);
            vst1_f32 (lr + 2 * j, v2);
        }
        v.filterState[stage] = state;
#else
        for (int c = 0; c < 2; ++c)
        {
            Svf& f = c == 0 ? L : R;
            float s1 = f.s1, s2 = f.s2;
            for (int j = 0; j < n; ++j)
            {
                const float x = lr[2 * j + c];
                const float v3 = x - s2;
                const float v1 = a1 * s1 + a2 * v3;
                const float v2 = s2 + a2 * s1 + a3 * v3;
                s1 = 2.0f * v1 - s1;
                s2 = 2.0f * v2 - s2;
                lr[2 * j + c] = mode == Filter::bp ? v1 * k : mode == Filter::hp ? x - k * v1 - v2 : v2;
            }
            f.s1 = s1, f.s2 = s2;
        }
#endif
    }

    static constexpr float limiterKnee = 0.8f;

    REVERIE_AUDIO_CODE (limit) static float limit (float x)
    {
        constexpr float t = limiterKnee;
        const float a = std::fabs (x);
        if (a <= t) return x;
        const float y = t + (1.0f - t) * fast::tanh ((a - t) / (1.0f - t));
        return x < 0.0f ? -y : y;
    }

#if defined(REVERIE_SP16) && defined(__arm__)
    __attribute__((noinline, cold))
#endif
    REVERIE_AUDIO_CODE (finishOutput) void finishOutput (float* left, float* right, int i, int n)
    {
        for (; i < n; ++i)
        {
            left[i] = limit (left[i] * volumeNow);
            right[i] = limit (right[i] * volumeNow);
            volumeNow += volumeStep;
            const float a = std::max (std::fabs (left[i]), std::fabs (right[i]));
            tickPeak = std::max (tickPeak, a);
        }
    }

    void publish()
    {
        // The page's picture, at most once a tick: a block sliced at every event calls render() a segment at a
        // time, and nothing it shows moves faster than the tick grid everything else runs on.
        if (publishedAt != ~0ull && now - publishedAt < (uint64_t) tickSize) return;
        publishedAt = now;
        // Keep the publication cadence on embedded builds. The empty picture needs writing only once.
        const bool isQuiet = quiet();
        if (isQuiet && publishedQuiet) return;
        publishedQuiet = isQuiet;
        uint32_t sounding = 0, held = 0;
        for (int i = 0; i < maxVoices; ++i)
        {
            const Voice& v = voices[i];
            const bool on = v.active && v.waitTicks == 0;
            if (on) sounding |= 1u << i;
            if (v.active && v.gated && v.releaseIn < 0)
            {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
                held |= 1u << heldPadSlot (v.key);
#else
                const PadKey pad = padOf (v.key);
                held |= 1u << pad.slot;
#endif
            }
            int note = -1;
            if (on)
            {
#if defined(REVERIE_SP16) && defined(__arm__)
                // The target is a MIDI note number. Only a gliding pitch needs rounding.
                if (v.pitch == v.target) note = (int) v.pitch;
                else
#endif
                    note = (int) std::lround (v.pitch);
            }
            tel->notes[i].store (note, std::memory_order_relaxed);
            tel->levels[i].store (on ? v.ampNow : 0.0f, std::memory_order_relaxed);
        }
        tel->sounding.store (sounding, std::memory_order_relaxed);
        tel->padsHeld.store (held, std::memory_order_relaxed);
    }

    // voicings() fills this snapshot on request. Keep it outside the live mixer state.
    VoicingSet shown {};
};
} // namespace reverie
