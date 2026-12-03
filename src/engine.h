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
#include <cstdint>
#include <cstring>
#if defined(__aarch64__) || (defined(REVERIE_SP16) && defined(__ARM_NEON))
#include <arm_neon.h>
#endif

namespace reverie
{
constexpr int maxVoices = 24;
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
    float bipolar() { return unit() * 2.0f - 1.0f; }
};

// The path a Motion shape draws, at phase t (cycles), in -1..1 each way.
inline void motionPoint (int shape, float t, float& px, float& py)
{
    constexpr float tau = 6.2831853f;
    t -= fast::floorPhase (t);
    const float a = tau * t;
    switch (shape)
    {
        case Motion::orbit: px = fast::cos (a), py = fast::sin (a); break;
        case Motion::figure8: px = fast::sin (a), py = 0.75f * fast::sin (2.0f * a); break;
        case Motion::pendulum: px = fast::sin (a), py = 1.25f * px * px - 0.65f; break;
        case Motion::spiral:
        {
            const float r = 0.15f + 0.85f * (1.0f - std::fabs (2.0f * t - 1.0f));
            px = r * fast::cos (4.0f * a), py = r * fast::sin (4.0f * a);
            break;
        }
        case Motion::wander:
            px = 0.55f * fast::sin (a) + 0.3f * fast::sin (3.0f * a + 1.3f) + 0.15f * fast::sin (7.0f * a + 2.1f);
            py = 0.5f * fast::sin (2.0f * a + 0.7f) + 0.35f * fast::sin (5.0f * a + 2.9f) + 0.15f * fast::sin (9.0f * a + 0.4f);
            break;
        case Motion::tide: px = 0.35f * fast::sin (3.0f * a), py = fast::sin (a); break;
        case Motion::star:
        {
            // a pentagram's five strokes, each eased
            const float s = t * 5.0f;
            const int k = (int) s;
            float f = s - (float) k;
            f = f * f * (3.0f - 2.0f * f);
            const float a0 = 1.5707963f + tau * 0.4f * (float) k, a1 = a0 + tau * 0.4f;
            px = fast::cos (a0) + (fast::cos (a1) - fast::cos (a0)) * f;
            py = fast::sin (a0) + (fast::sin (a1) - fast::sin (a0)) * f;
            break;
        }
        case Motion::lissajous: px = fast::sin (3.0f * a), py = fast::sin (2.0f * a); break;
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
        for (int i = 0; i < paramCount; ++i) target[i] = smooth[i] = paramTable[i].def;
        rng.s = 0x9e3779b9u;
    }

    void set (uint32_t index, float v)
    {
        if (index >= (uint32_t) paramCount) return;
        // The host may repeat the same value every tick. Compare its bits to preserve signed zero.
        if (running && std::memcmp (&target[index], &v, sizeof (v)) == 0) return;
        target[index] = v;
        if (paramTable[index].kind != Kind::continuous || ! running) smooth[index] = v;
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
        for (int i = 0; i < paramCount; ++i) smooth[i] = target[i];
        resetEffects();
        for (auto& input : channels) input = {};
        fxChannels = 0;
        tickPos = 0;
        now = 0;
        motionPhase = 0.0;
        groups = 0;
        fxAwake = false;
        activeCount = 0;
        tickPeak = 0.0f;
        noise = 0x1234567u;
        airLp[0] = airLp[1] = airHp[0] = airHp[1] = 0.0f;
        silentTicks = 0;
        bend = 0.0f;
        wheel = 0.0f;
        beatClock = hostBeats = 0.0, hostAt = 0;
        glideCoefAt = -1.0f, motionHzAt = -1.0f;
        publishedAt = ~0ull;
        volumePrimed = false;
        publishedQuiet = false;
        sh.amp = {};
        sh.flt = {};
        for (auto& f : fading) f.ticks = 0;
        fadingSlots = 0;
        wokeAt = ~0ull;
        dirty = true, smoothing = false;
        derive();
        running = true;
        tel->peak.store (0.0f, std::memory_order_relaxed);
        tel->sounding.store (0, std::memory_order_relaxed);
        tel->padsHeld.store (0, std::memory_order_relaxed);
    }

    void deactivate() { running = false; }

    // The host's transport, at the start of a block: where the song is at this sample.
    void transport (bool playing, double beats, double bpm)
    {
        tempo = bpm;
        if (playing) hostBeats = beats, hostAt = now;
        songPlaying = playing;
    }

    // --- Notes ------------------------------------------------------------------------------------------------------
    void noteOn (int key, float velocity, int channel = 0, int32_t noteId = -1)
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
            std::memcpy (smooth, target, sizeof (smooth));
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

        int notes[maxChordNotes], count = 0;
        const int shift = 12 * (int) chordSet[ParamId::octave] + pad.shift;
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
        Voice* glideFrom[maxChordNotes] {};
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
            for (auto& v : voices)
                if (v.active && v.gated && v.latched && v.group != group && ! separateStrike (v)) v.replaceNow();

        const float strumTicks = strumMs (chordSet[ParamId::strum]) * 0.001f * tickRate;
        const float human = chordSet[ParamId::humanize];
        const float norm = 1.0f / std::sqrt ((float) std::max (count, 1));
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
                v.panAt = -9.0f; // its place in the chord moved
                continue;
            }
            Voice& v = allocate (group);
            int wait = (int) std::lround (strumTicks * (float) i);
            if (human > 0.0f) wait += (int) (human * human * 0.02f * tickRate * rng.unit()); // up to 20 ms late
            start (v, key, group, notes[i], vel, gain, i, count, isBass, wait, latching);
            v.jitter = jitter, v.level = level;
            v.pressed = true, v.channel = channel, v.noteId = noteId, v.strikeVelocity = velocity;
        }
        if (noteId < 0) input.struck.set (key);
        fxChannels |= 1u << channel;
        tel->lastSlot.store (pad.slot, std::memory_order_relaxed);
        tel->strikes.fetch_add (1, std::memory_order_relaxed);
        if (! fxAwake && activeCount == 0) wokeAt = now;
        fxAwake = true;
        silentTicks = 0;
    }

    void noteOff (int key, int channel = -1, int32_t noteId = -1)
    {
        if (key < 0 && noteId < 0) allNotesOff (channel);
        else releaseNotes (key, channel, noteId, false);
    }

    void choke (int key, int channel = -1, int32_t noteId = -1)
    {
        releaseNotes (key, channel, noteId, true);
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
            if (channel < 0 || channel == i) channels[i].struck.reset(), channels[i].sustain = false;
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
    void render (float* left, float* right, uint32_t frames)
    {
        while (frames > 0)
        {
            if (tickPos == 0) tick();
            const int n = (int) std::min<uint32_t> (frames, (uint32_t) (tickSize - tickPos));
            std::fill (left, left + n, 0.0f);
            std::fill (right, right + n, 0.0f);
            // The clocks and output ramp still run while the synth sleeps.
            if (!quiet() || fadingSlots != 0)
                renderVoices (left, right, n);
            if (fxAwake)
            {
#ifdef REVERIE_SP16
                phaser.process (left, right, n);
#endif
                ensemble.process (left, right, n);
                delay.process (left, right, n);
                reverb.process (left, right, n);
                for (int i = 0; i < n; ++i)
                {
                    left[i] = limit (left[i] * volumeNow);
                    right[i] = limit (right[i] * volumeNow);
                    volumeNow += volumeStep;
                    const float a = std::max (std::fabs (left[i]), std::fabs (right[i]));
                    tickPeak = std::max (tickPeak, a);
                }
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

    // The chords the pads play now (for the tests).
    const VoicingSet& voicings()
    {
        for (int slot = 0; slot < padSlots; ++slot)
            shown.slot[slot] = performanceChord (selectedProgression (target), (int) target[ParamId::voicing],
                                                (int) target[ParamId::key], slot, (int) target[ParamId::mood], (int) target[ParamId::moodShift]);
        return shown;
    }

private:
    struct Voice
    {
        bool active = false, gated = false, latched = false, sustained = false, isBass = false, choking = false;
        int key = -1, channel = 0;
        int32_t noteId = -1;
        bool pressed = false;
        float strikeVelocity = 0.0f;
        uint32_t group = 0, birthGroup = 0, birthSeed = 0;
        int index = 0, size = 1;
        int waitTicks = 0;
        float velocity = 1.0f, gain = 1.0f, jitter = 1.0f, level = 1.0f;
        float pitch = 60.0f, target = 60.0f;
        uint64_t born = 0;
        uint32_t phase[maxStreams] {}, inc[maxStreams] {};
        const float* seg[2] {}; // each oscillator's segment (waves.h): its unison share it
        uint32_t shift[2] {};
        float wobble[maxStreams] {}, panL[maxStreams] {}, panR[maxStreams] {}, oscGain[2] {};
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // Consecutive short event spans share the stereo stream gains until control() runs again.
        float shortPan[2 * maxStreams] {};
        unsigned shortPanReady = 0;
#endif
        float panAt = -9.0f;
        int panUnison[2] {};
        float morphNow[2] {}, morphStep[2] {};
        int frame[2] { -1, -1 };
        Envelope amp, flt;
        float ampNow = 0.0f, ampStep = 0.0f, airNow = 0.0f, airStep = 0.0f;
        Svf fl[2], fr[2]; // the left and right states of each stage
        float g = 0.5f, k = 2.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
        int filterMode = 0;
        float lfoPhase = 0.0f, lfoRandom = 0.0f, lfoRandomTarget = 0.0f;
        uint32_t lfoTicks = 0, ticks = 0;
        float drift[2] {};
        double startBeat = 0.0;

        int releaseIn = -1; // a note let go before it was heard: the ticks it plays from its turn, then lets go

        // Let go (its pad up, the pedal up, Latch off). A note not heard yet plays as long as the pad was held, at
        // least its first tick: one before its strum turn, or one let go on the sample it struck, before its first
        // tick (hdslaveOS sends a note shorter than its 128-frame block so, its on and off both at frame 0).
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
    float target[paramCount] {}, smooth[paramCount] {};
    float rate = 48000.0f, tickRate = 3000.0f, smoothCoef = 0.016f;
    bool running = false, dirty = true, smoothing = false, stale = true;
    int tickPos = 0;
    uint64_t now = 0;
    double motionPhase = 0.0, tempo = 120.0, beatClock = 0.0, hostBeats = 0.0;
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
    VoicingSet shown {};
    bool fxAwake = false;
    uint64_t wokeAt = ~0ull; // the sample a note woke the engine on
    uint32_t silentTicks = 0;
    float tickPeak = 0.0f;
    int activeCount = 0;
    float volumeNow = 0.0f, volumeStep = 0.0f;
    bool volumePrimed = false;
    bool publishedQuiet = false;
    const Voice* newestVoice = nullptr;
    struct Fading { Voice voice; int ticks = 0; };
    Fading fading[maxVoices];
    uint32_t fadingSlots = 0; // a bit a slot fading
    static_assert (maxVoices <= 32, "a bit a slot");
    uint32_t noise = 0x1234567u;
    float airLp[2] {}, airHp[2] {};

    // What every voice reads each tick (from the smoothed knobs).
    struct Shared
    {
        int wave[2] {}, unison[2] { 1, 1 };
        float pos[2] {}, offset[2] {}, detune[2] {}, level[2] {};
        float width = 0.7f, air = 0.0f, airCoef = 0.5f, airHigh = 0.1f, drift = 0.0f;
        int filter = 0;
        float cutoffOct = 10.0f, reso = 0.0f, envAmt = 0.0f, keyTrack = 0.0f, velCut = 0.0f;
        Envelope::Coefs amp {}, flt {};
        int lfoShape = 0;
        float lfoInc = 0.0f, lfoFadeTicks = 1.0f, lfoPitch = 0.0f, lfoCutoff = 0.0f, lfoWave = 0.0f;
        int motion = 0;
        bool retrig = false, sync = false;
        float depth = 0.0f, spreadPath = 0.0f, mx = 0.0f, my = 0.0f, motionRate = 0.0f;
        double divBeats = 16.0;
        int dest[4] {};
        float amt[4] {};
        float unisonGain[2] { 1.0f, 1.0f };
        float at[maxUnison][maxUnison] {}; // each unison voice's place, -1 .. 1, for 1 to 4 of them
        float volume = 0.7f, ensHz = 0.35f, decay = 5.0f, damp = 5500.0f, predelay = 20.0f;
    } sh;

    struct MotionRoutes
    {
        float x, y;
        float amount[Dest::count];
    };

    void routeMotion (MotionRoutes& routes, float px, float py) const
    {
        routes.x = sh.mx;
        routes.y = sh.my;
        if (sh.depth > 0.0f)
        {
            routes.x = std::clamp (sh.mx + sh.depth * px, -1.0f, 1.0f);
            routes.y = std::clamp (sh.my + sh.depth * py, -1.0f, 1.0f);
        }
        std::fill_n (routes.amount, Dest::count, 0.0f);
        for (int i = 0; i < 4; ++i)
            routes.amount[sh.dest[i]] += sh.amt[i] * (i < 2 ? routes.x : routes.y);
    }

#if defined(REVERIE_SP16) && defined(__arm__)
    const WaveBank* waveBank = nullptr;
    struct MotionPoint { float x, y; MotionRoutes routes; };
    MotionPoint motionPoints[maxChordNotes * (maxChordNotes + 1) / 2] {};
    static_assert (sizeof (motionPoints) / sizeof (MotionPoint) <= 64, "one bit per chord position");
    uint64_t motionPointsReady = 0;
    float motionTickPhase = 0.0f;

    const MotionPoint& sharedMotionPoint (int size, int index)
    {
        // Free-running Motion has one point for each position in a chord of a given size.
        const int slot = index == 0 || sh.spreadPath == 0.0f ? 0 : size * (size - 1) / 2 + index;
        const uint64_t bit = uint64_t (1) << slot;
        MotionPoint& point = motionPoints[slot];
        if ((motionPointsReady & bit) == 0)
        {
            if (motionPointsReady == 0)
                motionTickPhase = (float) (motionPhase - std::floor (motionPhase));
            const float place = slot == 0 ? 0.0f : sh.spreadPath * (float) index / (float) size;
            motionPoint (sh.motion, motionTickPhase + place, point.x, point.y);
            routeMotion (point.routes, point.x, point.y);
            motionPointsReady |= bit;
        }
        return point;
    }
#endif

    void replaceKey (int key, int channel)
    {
        for (auto& v : voices)
            if (v.active && v.key == key && v.channel == channel && (v.noteId < 0 || ! v.pressed))
            {
                v.pressed = false;
                v.noteId = -1;
                if (v.gated) v.replaceNow();
            }
    }

    // Match the full CLAP note address. An ID-only release can find its sounding chord even
    // after other pads have been retriggered or its delayed strum has started.
    void releaseNotes (int key, int channel, int32_t noteId, bool choking)
    {
        for (auto& v : voices)
        {
            if (!v.active || (key >= 0 && key != v.key) || (channel >= 0 && channel != v.channel)
                || (noteId >= 0 && noteId != v.noteId)) continue;
            v.pressed = false;
            if (choking) v.chokeNow();
            else if (v.gated && !v.latched)
            {
                if (channels[v.channel].sustain) v.sustained = true;
                else v.releaseNow();
            }
        }
        // An identified release cannot clear the same-frame marker for an unaddressed strike.
        if (noteId >= 0) return;
        for (int i = 0; i < 16; ++i)
        {
            auto& input = channels[i];
            if ((channel >= 0 && channel != i) || input.strikeSample != now) continue;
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
            if (v.active && v.channel == channel && v.sustained) v.releaseNow();
    }

    // A voice for a note of chord `group`: a free one, else the quietest letting go, else the oldest held, each
    // taken from another chord first (a chord struck when every voice began on this sample never takes its own
    // notes). Of voices born on one sample the earliest chord's go first (chords count up), so a fifth chord struck
    // with four others takes the first one's notes, not the fourth's. The stolen voice's sound fades out apart (no
    // click) and it starts clean.
    Voice& allocate (uint32_t group)
    {
        for (auto& v : voices)
            if (! v.active) return v;
        auto rather = [group] (const Voice& v, const Voice* best, bool quieter) {
            if (best == nullptr) return true;
            if ((v.group == group) != (best->group == group)) return best->group == group;
            if (quieter) return v.amp.level < best->amp.level;
            return v.born < best->born || (v.born == best->born && (int32_t) (v.group - best->group) < 0);
        };
        Voice* best = nullptr;
        for (auto& v : voices)
            if (! v.gated && rather (v, best, true)) best = &v;
        if (best == nullptr)
            for (auto& v : voices)
                if (rather (v, best, false)) best = &v;
        fadeOut (*best);
        best->active = false;
        return *best;
    }

    // A stolen voice's sound, ramped to silence by the end of the next tick, in a free slot (a busy one is never
    // taken: with all of them fading, the voice stops at once). On a tick's first sample that tick has yet to run and
    // count down: the ramp is 32 samples, over it and the next.
    void fadeOut (const Voice& v)
    {
        constexpr uint32_t all = maxVoices == 32 ? ~0u : (1u << maxVoices) - 1u;
        if (v.waitTicks > 0 || (v.ampNow <= 1e-6f && v.airNow <= 1e-6f) || fadingSlots == all) return;
        const int slot = __builtin_ctz (~fadingSlots);
        Fading& f = fading[slot];
        f.voice = v;
        const float samples = (float) (2 * tickSize - tickPos);
        f.voice.ampStep = -v.ampNow / samples;
        f.voice.airStep = -v.airNow / samples;
        f.voice.morphStep[0] = f.voice.morphStep[1] = 0.0f;
        f.ticks = tickPos == 0 ? 3 : 2;
        fadingSlots |= 1u << slot;
    }

    void start (Voice& v, int key, uint32_t group, int note, float vel, float gain, int index, int size, bool isBass, int wait, bool latching)
    {
        v.active = true, v.gated = true, v.latched = latching, v.sustained = false, v.choking = false;
        v.key = key, v.group = group, v.index = index, v.size = size, v.isBass = isBass;
        v.birthGroup = group, v.birthSeed = rng.s;
        v.waitTicks = wait;
        v.releaseIn = -1;
        v.velocity = vel, v.gain = gain;
        v.pitch = v.target = (float) note;
        v.born = now;
        v.amp = Envelope {}, v.flt = Envelope {};
        v.ampNow = 0.0f, v.airNow = 0.0f, v.airStep = 0.0f;
        for (auto& f : v.fl) f.clear();
        for (auto& f : v.fr) f.clear();
        v.ampStep = 0.0f;
        v.amp.level = 0.0f;
        v.frame[0] = v.frame[1] = -1;
        v.panAt = -9.0f;
        v.lfoPhase = rng.unit();
        v.lfoRandom = v.lfoRandomTarget = rng.bipolar();
        v.lfoTicks = 0, v.ticks = 0;
        v.drift[0] = rng.bipolar() * 0.5f, v.drift[1] = rng.bipolar() * 0.5f;
        v.startBeat = beatClock;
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
    void tick()
    {
        for (uint32_t m = fadingSlots; m != 0; m &= m - 1)
        {
            const int slot = __builtin_ctz (m);
            if (--fading[slot].ticks == 0) fadingSlots &= ~(1u << slot);
        }
        // Asleep (nothing sounds, the tails are gone): the knobs go straight to their values and the clocks run on.
        if (! fxAwake && activeCount == 0)
        {
            if (dirty || smoothing)
            {
                std::memcpy (smooth, target, sizeof (smooth));
                dirty = smoothing = false;
                stale = true;
            }
            volumeNow = target[ParamId::volume], volumeStep = 0.0f;
            advanceClocks();
            return;
        }
        // The knobs, smoothed (about 20 ms), and what they mean worked out again while any moves.
        if (dirty || smoothing)
        {
            bool moving = false;
            for (int i = 0; i < paramCount; ++i)
            {
                if (smooth[i] == target[i]) continue;
                if (paramTable[i].kind != Kind::continuous) { smooth[i] = target[i]; continue; }
                const float previous = smooth[i];
                smooth[i] += (target[i] - smooth[i]) * smoothCoef;
                if (std::fabs (target[i] - smooth[i]) <= 1e-6f * (1.0f + std::fabs (target[i]))) smooth[i] = target[i];
                // At high rates a float may stop changing just outside the tolerance. Keep
                // its settled value: later ticks would calculate exactly the same coefficients.
                else if (smooth[i] != previous) moving = true;
            }
            dirty = false, smoothing = moving;
            derive();
            stale = false;
        }
        else if (stale)
            derive(), stale = false;
        advanceClocks();
        {
            float px = 0.0f, py = 0.0f; // the path's own point, for the page
#if defined(REVERIE_SP16) && defined(__arm__)
            const MotionPoint& point = sharedMotionPoint (1, 0);
            px = point.x, py = point.y;
#else
            motionPoint (sh.motion, (float) (motionPhase - std::floor (motionPhase)), px, py);
#endif
            tel->pathX.store (std::clamp (sh.mx + sh.depth * px, -1.0f, 1.0f), std::memory_order_relaxed);
            tel->pathY.store (std::clamp (sh.my + sh.depth * py, -1.0f, 1.0f), std::memory_order_relaxed);
        }

        // Latch turned off: latched chords whose pads are up let go.
        if (target[ParamId::latch] < 0.5f)
            for (auto& v : voices)
                if (v.active && v.latched)
                {
                    v.latched = false;
                    if (!v.pressed) v.releaseNow();
                }
        newestVoice = nullptr;
        for (const auto& v : voices)
            if (v.active && (v.waitTicks == 0 || v.waitTicks == 1)
                && (newestVoice == nullptr || v.born > newestVoice->born || (v.born == newestVoice->born && v.index < newestVoice->index)))
                newestVoice = &v;
        int active = 0;
        for (auto& v : voices)
        {
            if (! v.active) continue;
            if (v.waitTicks > 0)
            {
                ++active;
                ++v.ticks;
                if (--v.waitTicks != 0) continue;
                v.ticks = 0;
                begin (v);
                control (v, true);
                continue;
            }
            // (A note let go on the sample it struck, on this tick's, waits for this first tick before counting.)
            if (v.releaseIn > 0 && v.ticks > 0 && --v.releaseIn == 0) v.releaseNow();
            control (v, false);
            if (v.active) ++active;
        }
        activeCount = active;

        // Effects
        const float vol = sh.volume;
        if (! volumePrimed) volumeNow = vol, volumePrimed = true;
        volumeStep = (vol - volumeNow) / (float) tickSize;
        ensemble.control (smooth[ParamId::ensMix], smooth[ParamId::ensDepth], sh.ensHz);
        const double beat = 60.0 / tempo; // the delay line limits the selected duration to its capacity
        const int dlyAt = std::clamp ((int) smooth[ParamId::dlyTime], 0, (int) (sizeof (delayBeats) / sizeof (delayBeats[0])) - 1);
        delay.control (smooth[ParamId::dlyMix], (float) (delayBeats[dlyAt] * beat), smooth[ParamId::dlyFeedback]);
        reverb.control (smooth[ParamId::revMix], smooth[ParamId::revSize], sh.decay, sh.damp, sh.predelay, smooth[ParamId::shimmer]);
        // Asleep once nothing sounds and the tails have been quiet for four seconds (the longest delay fits in it).
        if (fxAwake)
        {
#ifdef REVERIE_SP16
            phaser.control (smooth[ParamId::phaserMix], smooth[ParamId::phaserRate], smooth[ParamId::phaserFeedback],
                            smooth[ParamId::phaserEnv], newestVoice != nullptr ? newestVoice->flt.level : 0.0f);
#endif
            if (active == 0 && tickPeak < 2e-6f)
            {
                if (++silentTicks > (uint32_t) (4.0f * tickRate))
                {
                    fxAwake = false;
                    fxChannels = 0;
                    resetEffects();
                }
            }
            else
                silentTicks = 0;
        }
        tel->peak.store (tickPeak, std::memory_order_relaxed);
        tickPeak = 0.0f;
    }

    // The beat clock (the song's place while it plays, worked out for this tick's sample from the host's last
    // position; running on at the tempo while it is stopped) and Motion's own (free, or the beats when synced).
    void advanceClocks()
    {
        if (songPlaying) beatClock = hostBeats + (double) (now - hostAt) * tempo / 60.0 / (double) rate;
        else beatClock += tempo / 60.0 * (double) tickSize / (double) rate;
        const bool sync = target[ParamId::motionSync] >= 0.5f;
        const double div = motionDivBeats[std::clamp ((int) target[ParamId::motionDiv], 0, 6)];
        if (sync) motionPhase = beatClock / div;
        else
        {
            // The rate at the knob's exact smoothed value, worked out once a value (the derived snapshot's copy
            // lags it while asleep, when derive() waits for the next note).
            const float k = smooth[ParamId::motionRate];
            if (k != motionHzAt) motionHzFor = motionHz (k), motionHzAt = k;
            motionPhase += (double) (motionHzFor / tickRate);
        }
        if (motionPhase > 1e6) motionPhase -= std::floor (motionPhase);
#if defined(REVERIE_SP16) && defined(__arm__)
        motionPointsReady = 0;
#endif
    }

    void derive()
    {
#if defined(REVERIE_SP16) && defined(__arm__)
        // A note can wake the engine between ticks, with a freshly derived shape or spread.
        motionPointsReady = 0;
#endif
        using namespace ParamId;
        const float* p = smooth;
        for (int o = 0; o < 2; ++o)
        {
            const uint32_t b = ParamId::osc (o, 0);
            sh.wave[o] = std::clamp ((int) p[b], 0, waveCount - 1);
            sh.pos[o] = p[b + 1];
            sh.offset[o] = 12.0f * p[b + 2] + p[b + 3] + p[b + 4] * 0.01f;
            sh.unison[o] = std::clamp ((int) p[b + 5], 1, maxUnison);
            sh.detune[o] = detuneCents (p[b + 6]) * 0.01f;
            sh.level[o] = p[b + 7];
        }
        sh.width = p[width];
        sh.air = p[air] * p[air] * 0.35f;
        sh.airCoef = onePoleCoef (900.0f * std::pow (18.0f, p[airTone]), rate);
        sh.airHigh = onePoleCoef (350.0f, rate);
        sh.drift = driftCents (p[drift]) * 0.01f;
        sh.filter = (int) p[filterType];
        sh.cutoffOct = std::log2 (cutoffHz (p[cutoff]));
        sh.reso = p[resonance];
        sh.envAmt = p[filterEnv] * 6.0f;
        sh.keyTrack = p[keyTrack];
        sh.velCut = p[velCutoff];
        const float tickMs = 1000.0f / tickRate;
        sh.amp.update (p[ampAttack], p[ampDecay], p[ampSustain], p[ampRelease], tickMs);
        sh.flt.update (p[fltAttack], p[fltDecay], p[fltSustain], p[fltRelease], tickMs);
        sh.lfoShape = (int) p[lfoShape];
        sh.lfoInc = lfoHz (p[lfoRate]) / tickRate;
        sh.lfoFadeTicks = std::max (1.0f, lfoDelayMs (p[lfoDelay]) * 0.001f * tickRate);
        sh.lfoPitch = p[lfoPitch] * 0.5f; // up to 50 cents
        sh.lfoCutoff = p[lfoCutoff] * 2.0f;
        sh.lfoWave = p[lfoWave] * 0.5f;
        sh.motion = (int) p[motionShape];
        sh.motionRate = motionHz (p[motionRate]);
        sh.sync = p[motionSync] >= 0.5f;
        sh.divBeats = motionDivBeats[std::clamp ((int) p[motionDiv], 0, 6)];
        sh.depth = sh.motion == Motion::off ? 0.0f : p[motionDepth];
        sh.spreadPath = p[motionSpread];
        sh.retrig = p[motionRetrig] >= 0.5f;
        sh.mx = p[motionX];
        sh.my = std::clamp (p[motionY] + wheel, -1.0f, 1.0f);
        const uint32_t dests[4] = { xDest1, xDest2, yDest1, yDest2 };
        for (int i = 0; i < 4; ++i) sh.dest[i] = std::clamp ((int) p[dests[i]], 0, Dest::count - 1), sh.amt[i] = p[dests[i] + 1];
        for (int o = 0; o < 2; ++o) sh.unisonGain[o] = 1.0f / std::sqrt ((float) sh.unison[o]);
        for (int n = 1; n <= maxUnison; ++n)
            for (int s = 0; s < n; ++s) sh.at[n - 1][s] = n == 1 ? 0.0f : -1.0f + 2.0f * (float) s / (float) (n - 1);
        sh.volume = p[ParamId::volume];
        sh.ensHz = ensHz (p[ParamId::ensRate]);
        sh.decay = decaySeconds (p[ParamId::revDecay]);
        sh.damp = dampHz (p[ParamId::revDamp]);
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
        x = vbslq_f32 (vcgtq_f32 (x, halfPi), vsubq_f32 (pi, x), x);
        x = vbslq_f32 (vcltq_f32 (x, vnegq_f32 (halfPi)), vsubq_f32 (vnegq_f32 (pi), x), x);
        return panPolynomial (x);
    }
#endif

    const MotionRoutes& voiceMotion (const Voice& v, MotionRoutes& local)
    {
#if defined(REVERIE_SP16) && defined(__arm__)
        // Free-running voices at the same chord position share all four route sums.
        if (sh.depth == 0.0f) return sharedMotionPoint (1, 0).routes;
        if (!sh.retrig) return sharedMotionPoint (v.size, v.index).routes;
#endif
        float px = 0.0f, py = 0.0f;
        if (sh.depth > 0.0f)
        {
            const double t = sh.retrig
                ? (sh.sync ? (beatClock - v.startBeat) / sh.divBeats : (double) v.ticks * (double) sh.motionRate / (double) tickRate)
                : motionPhase;
            const float place = v.size > 1 ? sh.spreadPath * (float) v.index / (float) v.size : 0.0f;
            motionPoint (sh.motion, (float) (t - std::floor (t)) + place, px, py);
        }
        routeMotion (local, px, py);
        return local;
    }

    // A voice's controls for the coming tick (or, `starting`, the rest of this one).
    void control (Voice& v, bool starting)
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        v.shortPanReady = 0;
#endif
        const int left = starting ? tickSize - tickPos : tickSize; // samples until the next tick
        const float amp = v.amp.step (sh.amp);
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
            v.lfoPhase -= fast::floorPhase (v.lfoPhase);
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
            default: lfo = fast::sin (6.2831853f * v.lfoPhase); break;
        }
        ++v.lfoTicks;
        lfo *= std::min (1.0f, (float) v.lfoTicks / sh.lfoFadeTicks);

        // Drift: each oscillator's own slow wander (an Ornstein-Uhlenbeck walk, about half a hertz)
        for (int o = 0; o < 2; ++o) v.drift[o] += 0.0775f * rng.bipolar() - 0.001f * v.drift[o];

        MotionRoutes localRoutes;
        const MotionRoutes& routes = voiceMotion (v, localRoutes);
        const int slot = (int) (&v - voices);
        tel->x[slot].store (routes.x, std::memory_order_relaxed);
        tel->y[slot].store (routes.y, std::memory_order_relaxed);
        const float* mod = routes.amount;
        const float lfoDepth = std::clamp (1.0f + mod[Dest::lfoDepth], 0.0f, 2.0f);
        lfo *= lfoDepth;

        // Oscillators
        const float detuneScale = std::clamp (1.0f + mod[Dest::detune], 0.0f, 3.0f) * (v.isBass ? 0.4f : 1.0f);
        const float mix = std::clamp (mod[Dest::oscMix], -1.0f, 1.0f);
        const float oscGain[2] = { sh.level[0] * (1.0f - std::max (0.0f, mix)), sh.level[1] * (1.0f + std::min (0.0f, mix)) };
        const float pitchMod = v.pitch + bend + lfo * sh.lfoPitch + mod[Dest::pitch] * 2.0f;
        float width = std::clamp (sh.width + mod[Dest::width], 0.0f, 1.0f) * (v.isBass ? 0.2f : 1.0f);
        if (std::fabs (width - v.panAt) > 1e-4f || v.panUnison[0] != sh.unison[0] || v.panUnison[1] != sh.unison[1])
        {
            v.panAt = width, v.panUnison[0] = sh.unison[0], v.panUnison[1] = sh.unison[1];
            // the voice's own place (upper notes alternate sides), then its unison across the width
            const float home = v.isBass ? 0.0f : 0.3f * width * ((v.index & 1) ? 1.0f : -1.0f);
            for (int o = 0; o < 2; ++o)
            {
                const int n = sh.unison[o], stream = o * maxUnison;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
                const float32x4_t spread = vmulq_n_f32 (vld1q_f32 (sh.at[n - 1]), width);
                float32x4_t pan = vmlaq_n_f32 (vdupq_n_f32 (home), spread, o == 0 ? 0.8f : -0.8f);
                pan = vminq_f32 (vmaxq_f32 (pan, vdupq_n_f32 (-1.0f)), vdupq_n_f32 (1.0f));
                const float32x4_t angle = vmulq_n_f32 (vaddq_f32 (pan, vdupq_n_f32 (1.0f)), 0.78539816f);
                vst1q_f32 (v.panL + stream, panCosine (angle));
                vst1q_f32 (v.panR + stream, panPolynomial (angle));
#else
                for (int s = 0; s < n; ++s)
                {
                    const float at = sh.at[n - 1][s];
                    const float pan = std::clamp (home + width * at * (o == 0 ? 0.8f : -0.8f), -1.0f, 1.0f);
                    const float angle = (pan + 1.0f) * 0.78539816f;
                    v.panL[stream + s] = fast::cos (angle);
                    v.panR[stream + s] = fast::sin (angle);
                }
#endif
                // A stolen voice can still read these lanes if unison changes during its fade.
                for (int s = n; s < maxUnison; ++s)
                {
                    v.panL[stream + s] = v.panL[stream + n - 1];
                    v.panR[stream + s] = v.panR[stream + n - 1];
                }
            }
        }
        for (int o = 0; o < 2; ++o)
        {
            const int n = sh.unison[o];
            float pos = sh.pos[o] + lfo * sh.lfoWave + mod[Dest::waves] + mod[o == 0 ? Dest::wave1 : Dest::wave2];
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
                v.morphStep[o] = (frac - v.morphNow[o]) / (float) left;
            const float noteHz = 440.0f * fast::exp2 ((pitchMod + sh.offset[o] + v.drift[o] * sh.drift - 69.0f) * (1.0f / 12.0f));
            const float base = noteHz / rate;
            const float spread = sh.detune[o] * detuneScale;
            float top = base;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            static_assert (maxUnison == 4, "one vector per oscillator");
            if (n >= 2)
            {
                const float32x4_t wobble = vld1q_f32 (v.wobble + o * maxUnison);
                const float32x4_t positions = vmlaq_n_f32 (vld1q_f32 (sh.at[n - 1]), wobble, 0.08f);
                const float32x4_t semis = vmulq_n_f32 (positions, spread);
                const float32x4_t ratio = fast::exp2Small (vmulq_n_f32 (semis, 1.0f / 12.0f));
                const float32x4_t cycles = vminq_f32 (vmulq_n_f32 (ratio, base), vdupq_n_f32 (0.49f));
                const uint32x4_t increments = vcvtq_n_u32_f32 (cycles, 32);
                uint32_t* dst = v.inc + o * maxUnison;
                float32x2_t pairs = vget_low_f32 (cycles);
                if (n == maxUnison)
                {
                    vst1q_u32 (dst, increments);
                    pairs = vmax_f32 (pairs, vget_high_f32 (cycles));
                }
                else
                {
                    // Inactive increments belong to the old sound if a steal overlaps a unison change.
                    vst1_u32 (dst, vget_low_u32 (increments));
                    if (n == 3)
                    {
                        vst1q_lane_u32 (dst + 2, increments, 2);
                        pairs = vmax_f32 (pairs, vdup_lane_f32 (vget_high_f32 (cycles), 0));
                    }
                }
                top = std::max (top, vget_lane_f32 (vpmax_f32 (pairs, pairs), 0));
            }
            else
#endif
            for (int s = 0; s < n; ++s)
            {
                const float at = sh.at[n - 1][s];
                const float semis = spread * (at + 0.08f * v.wobble[o * maxUnison + s]);
                const float cycles = std::min (base * fast::exp2Small (semis * (1.0f / 12.0f)), 0.49f);
                v.inc[o * maxUnison + s] = (uint32_t) (cycles * 4294967296.0f);
                top = std::max (top, cycles);
            }
            // one band limit for the unison: the highest of them
            const int level = WaveBank::levelFor (top);
#if defined(REVERIE_SP16) && defined(__arm__)
            const WaveBank& bank = *waveBank;
#else
            const WaveBank& bank = WaveBank::get();
#endif
            v.seg[o] = bank.segment (sh.wave[o], frame, level);
            v.shift[o] = WaveBank::shiftAt (level);
            v.oscGain[o] = oscGain[o] * sh.unisonGain[o];
        }
        if (&v == newestVoice)
        {
            tel->morph[0].store (std::clamp (sh.pos[0] + lfo * sh.lfoWave + mod[Dest::waves] + mod[Dest::wave1], 0.0f, 1.0f), std::memory_order_relaxed);
            tel->morph[1].store (std::clamp (sh.pos[1] + lfo * sh.lfoWave + mod[Dest::waves] + mod[Dest::wave2], 0.0f, 1.0f), std::memory_order_relaxed);
        }

        // Filter
        float oct = sh.cutoffOct + sh.envAmt * flt + sh.keyTrack * (v.pitch - 60.0f) / 12.0f + sh.velCut * (v.velocity - 1.0f) * 3.0f
                    + lfo * sh.lfoCutoff + mod[Dest::cutoff] * 4.0f;
        const float hz = std::clamp (fast::exp2 (oct), 16.0f, std::min (20000.0f, 0.45f * rate));
        const float reso = std::clamp (sh.reso + mod[Dest::resonance], 0.0f, 1.0f);
        // LP 24's second stage runs only in LP 24. Coming back to it, the stage starts clean, as on a first switch
        // (the voice's start cleared it), not from where it stopped when the filter left LP 24.
        if (sh.filter == Filter::lp24 && v.filterMode != Filter::lp24) v.fl[1].clear(), v.fr[1].clear();
        v.filterMode = sh.filter;
        v.g = fast::tan (3.14159265f * hz / rate);
        v.k = 2.0f - 1.94f * reso;
        v.a1 = 1.0f / (1.0f + v.g * (v.g + v.k));
        v.a2 = v.g * v.a1;
        v.a3 = v.g * v.a2;
        if (&v == newestVoice)
        {
            tel->cutoff.store (hz, std::memory_order_relaxed);
            tel->ampEnv.store (amp, std::memory_order_relaxed);
            tel->fltEnv.store (flt, std::memory_order_relaxed);
        }

        // Amplitude and air
        const float level = std::clamp (1.0f + mod[Dest::level] * 0.5f, 0.0f, 1.5f);
        const float goal = amp * v.gain * level;
        if (starting) v.ampStep = (goal - v.ampNow) / (float) left;
        else v.ampStep = (goal - v.ampNow) / (float) tickSize;
        const float airGoal = std::clamp (sh.air + mod[Dest::air] * 0.15f, 0.0f, 0.5f) * goal;
        v.airStep = (airGoal - v.airNow) / (float) left;

        if (v.amp.stage == Envelope::idle && v.ampNow <= 1e-6f && ! v.gated)
        {
            v.active = false;
            v.ampNow = 0.0f;
        }
    }

    // --- A voice's samples -----------------------------------------------------------------------------------------
    void renderVoices (float* left, float* right, int n)
    {
        float air[tickSize] {};
        bool breathing = false;
        for (auto& v : voices)
            if (v.active && v.waitTicks == 0)
            {
                breathing |= v.airNow > 0.0f || v.airStep > 0.0f;
                renderVoice (v, left, right, air, n);
            }
        for (uint32_t m = fadingSlots; m != 0; m &= m - 1)
        {
            Fading& f = fading[__builtin_ctz (m)];
            breathing |= f.voice.airNow > 0.0f;
            renderVoice (f.voice, left, right, air, n);
        }
        // Air: one stereo noise in its band, under the sum of the voices' air envelopes (the same sound as a noise
        // a voice, for a twentieth of the work).
        if (breathing)
        {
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

    // Event-split spans can be too short to amortize setup across four samples.
    static void mixShortOscillator (Voice& v, int o, int u, const float* morph, float* lr, int n)
    {
        const float* seg = v.seg[o];
        const uint32_t shift = v.shift[o], fracShift = 32u - shift;
        if ((v.shortPanReady & (1u << o)) == 0)
        {
            const int first = o * maxUnison;
            for (int i = first; i < first + maxUnison; ++i)
            {
                v.shortPan[2 * i] = v.panL[i] * v.oscGain[o];
                v.shortPan[2 * i + 1] = v.panR[i] * v.oscGain[o];
            }
            v.shortPanReady |= 1u << o;
        }
        int s = 0;
        // Two streams can share the morph and mix loads. Add them in the original order.
        for (; s + 1 < u; s += 2)
        {
            const int i = o * maxUnison + s;
            const uint32_t incA = v.inc[i], incB = v.inc[i + 1];
            const float32x2_t panA = vld1_f32 (v.shortPan + 2 * i);
            const float32x2_t panB = vld1_f32 (v.shortPan + 2 * (i + 1));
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
            const float32x2_t pan = vld1_f32 (v.shortPan + 2 * i);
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
    void renderVoice (Voice& v, float* outL, float* outR, float* air, int n)
    {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        // The regular tick and common event fragments have fixed loop bounds on the unit.
        switch (n)
        {
            case tickSize: return renderVoiceSpan<tickSize> (v, outL, outR, air, n);
            case 1: return renderVoiceSpan<1> (v, outL, outR, air, n);
            case 2: return renderVoiceSpan<2> (v, outL, outR, air, n);
            case 3: return renderVoiceSpan<3> (v, outL, outR, air, n);
            case 4: return renderVoiceSpan<4> (v, outL, outR, air, n);
        }
#endif
        renderVoiceSpan<0> (v, outL, outR, air, n);
    }

    template <int fixedFrames>
    void renderVoiceSpan (Voice& v, float* outL, float* outR, float* air, int frames)
    {
        const int n = fixedFrames != 0 ? fixedFrames : frames;
        alignas (16) float lr[2 * tickSize] {};
        for (int o = 0; o < 2; ++o)
        {
            const int u = sh.unison[o];
            float morph[tickSize];
            {
                float m = v.morphNow[o];
                for (int j = 0; j < n; ++j) morph[j] = m, m += v.morphStep[o];
                v.morphNow[o] = m;
            }
            if (v.oscGain[o] <= 0.0f) continue;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            if (n < 8)
            {
                mixShortOscillator (v, o, u, morph, lr, n);
                continue;
            }
#endif
            const float* seg = v.seg[o];
            const uint32_t shift = v.shift[o], fracShift = 32u - shift;
            for (int s = 0; s < u; ++s)
            {
                const int i = o * maxUnison + s;
                const uint32_t inc = v.inc[i];
                const float gl = v.panL[i] * v.oscGain[o], gr = v.panR[i] * v.oscGain[o];
                uint32_t ph = v.phase[i];
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
                const uint32x4_t offsets = { 0u, inc, 2u * inc, 3u * inc };
                uint32x4_t fraction = vshlq_u32 (vaddq_u32 (vdupq_n_u32 (ph), offsets), vdupq_n_s32 ((int) fracShift));
                const uint32x4_t stride = vdupq_n_u32 ((4u * inc) << fracShift);
                const int vectorFrames = n & ~3;
                for (int j = 0; j < vectorFrames; j += 4)
                {
                    // Gather four samples in two pairs. The first tap fills both lanes of each pair,
                    // so the second lane can be replaced without first clearing a four-vector tuple.
                    float32x2x4_t first = vld4_dup_f32 (seg + 2 * (ph >> shift)); ph += inc;
                    first = vld4_lane_f32 (seg + 2 * (ph >> shift), first, 1); ph += inc;
                    float32x2x4_t second = vld4_dup_f32 (seg + 2 * (ph >> shift)); ph += inc;
                    second = vld4_lane_f32 (seg + 2 * (ph >> shift), second, 1); ph += inc;
                    const float32x4x4_t points {
                        vcombine_f32 (first.val[0], second.val[0]), vcombine_f32 (first.val[1], second.val[1]),
                        vcombine_f32 (first.val[2], second.val[2]), vcombine_f32 (first.val[3], second.val[3])
                    };
                    const float32x4_t f = vcvtq_n_f32_u32 (fraction, 32);
                    fraction = vaddq_u32 (fraction, stride);
                    const float32x4_t value = vmlaq_f32 (points.val[0], vsubq_f32 (points.val[2], points.val[0]), f);
                    const float32x4_t diff = vmlaq_f32 (points.val[1], vsubq_f32 (points.val[3], points.val[1]), f);
                    const float32x4_t sample = vmlaq_f32 (value, vld1q_f32 (morph + j), diff);
                    float32x4x2_t pair = vld2q_f32 (lr + 2 * j);
                    pair.val[0] = vmlaq_n_f32 (pair.val[0], sample, gl);
                    pair.val[1] = vmlaq_n_f32 (pair.val[1], sample, gr);
                    vst2q_f32 (lr + 2 * j, pair);
                }
                const float32x2_t pan = { gl, gr };
                for (int j = vectorFrames; j < n; ++j)
                {
                    const float32x2_t x = oscillatorSample (seg, ph, shift, fracShift, vld1_dup_f32 (morph + j));
                    vst1_f32 (lr + 2 * j, vmla_lane_f32 (vld1_f32 (lr + 2 * j), pan, x, 0));
                    ph += inc;
                }
#elif defined(__aarch64__)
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
        }
        // the filter (two in series for LP 24: the first without resonance)
        if (v.filterMode == Filter::lp24)
        {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            filterLp24 (v, lr, n);
#else
            filter (v, 0, lr, n, Filter::lp12, true);
            filter (v, 1, lr, n, Filter::lp12, false);
#endif
        }
        else
            filter (v, 0, lr, n, v.filterMode, false);
        float a = v.ampNow;
        const float da = v.ampStep;
        for (int j = 0; j < n; ++j)
        {
            outL[j] += lr[2 * j] * a;
            outR[j] += lr[2 * j + 1] * a;
            a += da;
        }
        v.ampNow = std::max (0.0f, a);
        if (v.airNow > 0.0f || v.airStep > 0.0f)
        {
            float w = v.airNow;
            for (int j = 0; j < n; ++j) air[j] += w, w += v.airStep;
            v.airNow = std::max (0.0f, w);
        }
    }

#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    struct StereoSvf
    {
        float32x2_t s1, s2;

        StereoSvf (const Svf& l, const Svf& r) : s1 { l.s1, r.s1 }, s2 { l.s2, r.s2 } {}

        void step (float32x2_t x, float a1, float a2, float a3, float32x2_t& v1, float32x2_t& v2)
        {
            const float32x2_t v3 = vsub_f32 (x, s2);
            // Cortex-A9 VMLA rounds the product before adding.
            v1 = vmla_n_f32 (vmul_n_f32 (s1, a1), v3, a2);
            v2 = vmla_n_f32 (vmla_n_f32 (s2, s1, a2), v3, a3);
            s1 = vsub_f32 (vadd_f32 (v1, v1), s1);
            s2 = vsub_f32 (vadd_f32 (v2, v2), s2);
        }

        void store (Svf& l, Svf& r) const
        {
            l.s1 = vget_lane_f32 (s1, 0), r.s1 = vget_lane_f32 (s1, 1);
            l.s2 = vget_lane_f32 (s2, 0), r.s2 = vget_lane_f32 (s2, 1);
        }
    };

    static void filterLp24 (Voice& v, float* lr, int n)
    {
        const float a1 = 1.0f / (1.0f + v.g * (v.g + 1.4142136f)); // the first stage's Butterworth damping
        const float a2 = v.g * a1, a3 = v.g * a2;
        StereoSvf first (v.fl[0], v.fr[0]), second (v.fl[1], v.fr[1]);
        for (int j = 0; j < n; ++j)
        {
            float32x2_t v1, v2;
            first.step (vld1_f32 (lr + 2 * j), a1, a2, a3, v1, v2);
            second.step (v2, v.a1, v.a2, v.a3, v1, v2);
            vst1_f32 (lr + 2 * j, v2);
        }
        first.store (v.fl[0], v.fr[0]), second.store (v.fl[1], v.fr[1]);
    }
#endif

    // The TPT state-variable filter over a stereo buffer (pairs): mode LP 12, BP or HP; `firstOfTwo` makes LP 24's
    // first stage (Butterworth's damping, no resonance).
    void filter (Voice& v, int stage, float* lr, int n, int mode, bool firstOfTwo)
    {
        float a1 = v.a1, a2 = v.a2, a3 = v.a3, k = v.k;
        if (firstOfTwo)
        {
            k = 1.4142136f;
            a1 = 1.0f / (1.0f + v.g * (v.g + k));
            a2 = v.g * a1;
            a3 = v.g * a2;
        }
        Svf& L = v.fl[stage];
        Svf& R = v.fr[stage];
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
        StereoSvf state (L, R);
        for (int j = 0; j < n; ++j)
        {
            const float32x2_t x = vld1_f32 (lr + 2 * j);
            float32x2_t v1, v2;
            state.step (x, a1, a2, a3, v1, v2);
            if (mode == Filter::bp) v2 = vmul_n_f32 (v1, k);
            else if (mode == Filter::hp) v2 = vsub_f32 (vsub_f32 (x, vmul_n_f32 (v1, k)), v2);
            vst1_f32 (lr + 2 * j, v2);
        }
        state.store (L, R);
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

    static float limit (float x)
    {
        constexpr float t = 0.8f;
        const float a = std::fabs (x);
        if (a <= t) return x;
        const float y = t + (1.0f - t) * fast::tanh ((a - t) / (1.0f - t));
        return x < 0.0f ? -y : y;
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
                const PadKey pad = padOf (v.key);
                held |= 1u << pad.slot;
            }
            tel->notes[i].store (on ? (int) std::lround (v.pitch) : -1, std::memory_order_relaxed);
            tel->levels[i].store (on ? v.ampNow : 0.0f, std::memory_order_relaxed);
        }
        tel->sounding.store (sounding, std::memory_order_relaxed);
        tel->padsHeld.store (held, std::memory_order_relaxed);
    }
};
} // namespace reverie
