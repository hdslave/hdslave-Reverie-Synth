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
#if defined(__aarch64__)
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
    t -= std::floor (t);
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
    float s1[2] {}, s2[2] {};
    void clear() { *this = {}; }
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
        dirty = true;
    }

    void prepare (double sampleRate)
    {
        rate = (float) sampleRate;
        tickRate = rate / (float) tickSize;
        smoothCoef = 1.0f - std::exp (-1.0f / (0.02f * tickRate)); // about 20 ms
        waveBank = &WaveBank::get(); // resolve the shared table before the audio thread reads it
        phaser.prepare (rate);
        ensemble.prepare (rate);
        delay.prepare (rate);
        reverb.prepare (rate);
        reset();
    }

    void reset()
    {
        for (auto& v : voices) v = Voice {};
        for (int i = 0; i < engineParamCount; ++i) smooth[i] = target[i];
        phaser.reset(), ensemble.reset(), delay.reset(), reverb.reset();
        for (auto& input : channels) input = {};
        fxChannels = 0;
        tickPos = 0;
        now = 0;
        motionPhase = 0.0;
        groups = 0;
        fxAwake = false;
        mayHaveFollowers = false;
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
        fadingSlots = expiringFades = boundaryFades = 0;
        changedVoices = 0;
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
        if (key < 0 || key >= 128 || channel < 0 || channel >= 16) return;
        auto& input = channels[channel];
        velocity = std::clamp (velocity, 0.0f, 1.0f);
        const int slideFrom = input.portamentoFrom;
        input.portamentoFrom = -1;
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
        // Events at one sample can interleave several pads. Only an intervening release permits
        // a second strike of this key. The louder velocity uses the original chord's jitter.
        if (input.strikeSample != now)
        {
            input.struck.reset();
            input.strikeSample = now;
        }
        if (input.struck.test (key))
        {
            repeatStrike (key, channel, noteId, velocity);
            return;
        }
        const PadKey pad = padOf (key);
        const float* chordSet = target; // the chord section as set: a value sent with the note applies to it
        const ChordNotes chord = performanceChord (selectedProgression (chordSet), (int) chordSet[ParamId::voicing], (int) chordSet[ParamId::key],
                                                 pad.slot, (int) chordSet[ParamId::mood], (int) chordSet[ParamId::moodShift]);
        if (chord.count == 0) return;
        const bool latching = chordSet[ParamId::latch] >= 0.5f;
        const float glideTime = glideMs (chordSet[ParamId::glide]);

        // A key struck again while it holds a chord: that chord lets go first (a fresh strike, never a slide) --
        // unless this strike is a tie on that very pad, whose sounding chord is the slide's source below.
        bool slideHeld = false;
        if (slideFrom >= 0)
            for (auto& v : voices)
                slideHeld |= v.active && v.gated && v.waitTicks == 0 && v.releaseIn < 0 && v.channel == channel && v.key == slideFrom;
        if (! (slideHeld && slideFrom == key)) replaceKey (key, channel);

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
                    if (v.active && v.gated && v.waitTicks == 0 && v.releaseIn < 0 && v.channel == channel && v.key == slideFrom && v.group > held) held = v.group;
            if (held == 0)
                for (auto& v : voices)
                    if (v.active && v.gated && v.waitTicks == 0 && v.releaseIn < 0 && v.group > held) held = v.group;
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
                for (int i = 0; i < reused; ++i) glideFrom[i]->group = group; // spared by releaseLatched below
            }
        }
        if (latching) releaseLatched (group);

        const float strumTicks = strumMs (chordSet[ParamId::strum]) * 0.001f * tickRate;
        const float human = chordSet[ParamId::humanize];
        const float norm = 1.0f / std::sqrt ((float) std::max (count, 1));
        ChordSlots slots;
        if (reused < count) slots = chordSlots (group);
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
            Voice& v = allocate (slots);
            int wait = (int) std::lround (strumTicks * (float) i);
            if (human > 0.0f) wait += (int) (human * human * 0.02f * tickRate * rng.unit()); // up to 20 ms late
            start (v, key, group, notes[i], vel, gain, i, count, isBass, wait, latching);
            v.strummed = strumTicks > 0.0f;
            v.jitter = jitter, v.level = level;
            v.pressed = true, v.channel = channel, v.noteId = noteId, v.strikeVelocity = velocity;
        }
        input.struck.set (key);
        input.strikeIds[key] = noteId;
        fxChannels |= 1u << channel;
        tel->lastSlot.store (pad.slot, std::memory_order_relaxed);
        tel->strikes.fetch_add (1, std::memory_order_relaxed);
        if (! fxAwake && activeCount == 0) wokeAt = now;
        fxAwake = true;
        silentTicks = 0;
    }

    // Key Mode starts one voice with the incoming pitch and uses the ordinary release and render paths.
    __attribute__((noinline)) void keyOn (int key, float velocity, int channel, int32_t noteId = -1)
    {
        auto& input = channels[channel];
        input.portamentoFrom = -1;
        velocity = std::clamp (velocity, 0.0f, 1.0f);
        if ((dirty || smoothing) && ((! fxAwake && activeCount == 0) || wokeAt == now))
        {
            std::memcpy (smooth, target, sizeof (smooth));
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
                            start (voice, key, voice.group, key, velocity, voice.gain, 0, 1, false, 0, false);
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
        if (noteId < 0) input.strikeIds[key] = noteId;
        const uint32_t group = ++groups;
        auto slots = chordSlots (group);
        Voice& voice = allocate (slots);
        start (voice, key, group, key, velocity, velocity * outputGain, 0, 1, false, 0, false);
        voice.jitter = 1.0f;
        voice.level = outputGain;
        voice.pressed = true;
        voice.channel = channel;
        voice.noteId = noteId;
        voice.strikeVelocity = velocity;
        fxChannels |= 1u << channel;
        if (! fxAwake && activeCount == 0) wokeAt = now;
        fxAwake = true;
        silentTicks = 0;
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
    }

    // All Sound Off (CC 120): every voice choked and the effects' tails gone. The effects' resets do no work on their
    // lines, and none at all when they are already silent (Melodee sends it on all 16 channels at once).
    void silence (int channel = -1)
    {
        choke (-1, channel);
        if (channel >= 0) fxChannels &= ~(1u << channel);
        else fxChannels = 0;
        // Effect returns are shared. Clear them once every contributing channel is silenced.
        if (fxChannels == 0) { phaser.reset(), ensemble.reset(), delay.reset(), reverb.reset(); }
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
                phaser.process (left, right, n);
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
    // A stolen voice needs only the oscillator, filter and envelope ramps for its final samples.
    struct VoiceRenderState
    {
        uint32_t phase[maxStreams] {}, inc[maxStreams] {};
        const float* seg[2] {}; // each oscillator's segment (waves.h): its unison share it
        float panL[maxStreams] {}, panR[maxStreams] {}, oscGain[2] {};
        float morphNow[2] {}, morphStep[2] {};
        float ampNow = 0.0f, ampStep = 0.0f, airNow = 0.0f, airStep = 0.0f;
        Svf filterState[2]; // adjacent stereo samples for each integrator
        float g = 0.5f, k = 2.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
        uint8_t shift[2] {}, filterMode = 0;
    };

    struct Voice : VoiceRenderState
    {
        bool active = false, gated = false, latched = false, sustained = false, isBass = false, choking = false, pressed = false;
        bool strummed = false; // struck with Strum on: let go before its turn, it joins the chord's release
        int8_t key = -1;
        uint8_t channel = 0, index = 0, size = 1;
        uint8_t panUnison[2] {};
        int8_t frame[2] { -1, -1 };
        int32_t noteId = -1;
        float strikeVelocity = 0.0f;
        uint32_t group = 0, birthGroup = 0, birthSeed = 0;
        int waitTicks = 0;
        float velocity = 1.0f, gain = 1.0f, jitter = 1.0f, level = 1.0f;
        float pitch = 60.0f, target = 60.0f;
        uint64_t born = 0;
        float wobble[maxStreams] {};
        float panAt = -9.0f;
        Envelope amp, flt;
        float lfoPhase = 0.0f, lfoRandom = 0.0f, lfoRandomTarget = 0.0f;
        uint32_t lfoTicks = 0, ticks = 0;
        float drift[2] {};
        double startBeat = 0.0;

        int releaseIn = -1; // a note let go before it was heard: the ticks it plays from its turn, then lets go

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

    Telemetry* tel;
    const WaveBank* waveBank = nullptr;
    Voice voices[maxVoices];
    Phaser phaser;
    Ensemble ensemble;
    PingPong delay;
    Reverb reverb;
    Rng rng;
    static constexpr int engineParamCount = ParamId::inputMode;
    float target[engineParamCount] {}, smooth[engineParamCount] {};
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
        std::bitset<128> struck;
        int32_t strikeIds[128] {}; // valid for the keys in struck, even after their voices move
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
    // Only a strummed note let go before its turn leaves voices for followChords().
    bool mayHaveFollowers = false;
    uint64_t wokeAt = ~0ull; // the sample a note woke the engine on
    uint32_t silentTicks = 0;
    float tickPeak = 0.0f;
    int activeCount = 0;
    float volumeNow = 0.0f, volumeStep = 0.0f;
    bool volumePrimed = false;
    bool publishedQuiet = false;
    const Voice* newestVoice = nullptr;
    VoiceRenderState fading[maxVoices];
    uint32_t expiringFades = 0, boundaryFades = 0; // due this tick, or just started at its boundary
    uint32_t fadingSlots = 0; // one bit for each occupied fade slot
    static_assert (maxVoices <= 32, "a bit a slot");
    // A new filter type or wave under sounding notes (crossfadeVoices()): a bit for each voice whose old sound still
    // fades (`changed`, by voice), the ticks left, the sample it began on and the unison of the old sounds.
    static constexpr int changeTicks = 8; // 128 samples: 2.7 ms at 48 kHz
    uint32_t changedVoices = 0;
    int changeTicksLeft = 0, changedUnison[2] {};
    uint64_t changedAt = 0;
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

    struct MotionPoint { float x, y; };
    MotionPoint motionPoints[maxChordNotes * (maxChordNotes + 1) / 2] {};
    static_assert (sizeof (motionPoints) / sizeof (MotionPoint) <= 64, "one bit per chord position");
    uint64_t motionPointsReady = 0;
    float motionTickPhase = 0.0f;
    VoiceRenderState changed[maxVoices]; // read only while changedVoices has a bit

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
            motionPointsReady |= bit;
        }
        return point;
    }

    // Keep the stronger same-sample retrigger off the ordinary chord-attack path.
    __attribute__((noinline)) void repeatStrike (int key, int channel, int32_t noteId, float velocity)
    {
        channels[channel].strikeIds[key] = noteId;
        for (auto& v : voices)
            if (v.active && v.pressed && v.key == key && v.channel == channel)
            {
                v.noteId = noteId;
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
        for (auto& v : voices)
            if (v.active && v.key == key && v.channel == channel)
            {
                v.pressed = false;
                v.noteId = -1;
                if (v.gated || v.waitTicks > 0) v.replaceNow();
            }
    }

    // A strummed note let go before its turn joins its chord's release. It takes the envelopes of the chord's loudest
    // sounding note, now letting go, and they fall together while it waits, so it enters the tail with no attack of
    // its own: a short Release ends the strum early, a long one lets it trail off. Let go before any of the chord has
    // sounded (on the tick it struck), it follows the first note, which plays that tick and lets go at the next, so the
    // chord sounds as one let go a tick later. If Humanize delays the first note too, that note plays as long as the
    // pad was held and the rest never start.
    void releaseVoice (Voice& v)
    {
        if (v.waitTicks == 0 || !v.strummed) v.releaseNow();
        else joinRelease (v);
    }
    // (Out of line, as followChords(): rare, and kept out of the event handler and the control tick.)
    __attribute__((noinline))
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
    __attribute__((noinline))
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
        for (auto& v : voices)
        {
            if (!v.active || (key >= 0 && key != v.key) || (channel >= 0 && channel != v.channel)
                || (noteId >= 0 && noteId != v.noteId)) continue;
            v.pressed = false;
            if (choking) v.chokeNow();
            else if (v.gated && !v.latched)
            {
                if (channels[v.channel].sustain) v.sustained = true;
                else releaseVoice (v);
            }
        }
        // A glide or voice steal can move every voice before this release. Match the
        // strike's own address so a genuine restrike can play and a stale ID cannot unlock it.
        for (int i = 0; i < 16; ++i)
        {
            auto& input = channels[i];
            if ((channel >= 0 && channel != i) || input.strikeSample != now) continue;
            if (key >= 0)
            {
                if (key < int (input.struck.size()) && (noteId == -1 || input.strikeIds[key] == noteId))
                    input.struck.reset (key);
            }
            else if (noteId == -1)
                input.struck.reset();
            else
                for (int k = 0; k < int (input.struck.size()); ++k)
                    if (input.struck.test (k) && input.strikeIds[k] == noteId) input.struck.reset (k);
        }
    }

    void liftSustain (int channel)
    {
        channels[channel].sustain = false;
        for (auto& v : voices)
            if (v.active && v.channel == channel && v.sustained) releaseVoice (v);
    }

    // A new chord replaces the latched ones (but `keep`, the chord now sounding).
    void releaseLatched (uint32_t keep = 0)
    {
        for (auto& v : voices)
            if (v.active && v.gated && v.latched && v.group != keep) v.replaceNow();
    }

    struct ChordSlots
    {
        uint32_t free = 0, releasing = 0, otherGroups = 0;
    };

    ChordSlots chordSlots (uint32_t group) const
    {
        ChordSlots slots;
        for (int i = 0; i < maxVoices; ++i)
        {
            const Voice& v = voices[i];
            const uint32_t bit = 1u << i;
            if (!v.active) slots.free |= bit;
            else
            {
                if (!v.gated) slots.releasing |= bit;
                if (v.group != group) slots.otherGroups |= bit;
            }
        }
        return slots;
    }

    // A voice for a note of chord `group`: a free one, else the quietest letting go, else the oldest held, each
    // taken from another chord first (a chord struck when every voice began on this sample never takes its own
    // notes). Of voices born on one sample the earliest chord's go first (chords count up), so a fifth chord struck
    // with four others takes the first one's notes, not the fourth's. The stolen voice's sound fades out apart (no
    // click) and it starts clean.
    Voice& allocate (ChordSlots& slots)
    {
        if (slots.free != 0)
        {
            const int slot = __builtin_ctz (slots.free);
            slots.free &= slots.free - 1;
            return voices[slot];
        }

        // A release always wins over a held note. Within each class prefer
        // another chord, retaining the original slot order when levels or ages tie.
        constexpr uint32_t all = ~uint32_t (0) >> (32 - maxVoices);
        uint32_t candidates = slots.releasing != 0 ? slots.releasing : all;
        if (candidates & slots.otherGroups) candidates &= slots.otherGroups;
        int best = __builtin_ctz (candidates);
        candidates &= candidates - 1;
        if (slots.releasing != 0)
        {
            float level = voices[best].amp.level;
            for (; candidates; candidates &= candidates - 1)
            {
                const int i = __builtin_ctz (candidates);
                if (voices[i].amp.level < level)
                {
                    best = i;
                    level = voices[i].amp.level;
                }
            }
        }
        else
        {
            for (; candidates; candidates &= candidates - 1)
            {
                const int i = __builtin_ctz (candidates);
                const auto& v = voices[i];
                if (v.born < voices[best].born ||
                    (v.born == voices[best].born && (int32_t) (v.group - voices[best].group) < 0)) best = i;
            }
        }
        const uint32_t remaining = ~(1u << best);
        slots.releasing &= remaining;
        slots.otherGroups &= remaining;
        Voice& voice = voices[best];
        fadeOut (voice);
        voice.active = false;
        return voice;
    }

    // A stolen voice's sound, ramped to silence by the end of the next tick, in a free slot (a busy one is never
    // taken: with all of them fading, the voice stops at once). On a tick's first sample that tick has yet to run and
    // count down: the ramp is 32 samples, over it and the next.
    void fadeOut (const Voice& v)
    {
        constexpr uint32_t all = maxVoices == 32 ? ~0u : (1u << maxVoices) - 1u;
        if (v.waitTicks > 0 || (v.ampNow <= 1e-6f && v.airNow <= 1e-6f) || fadingSlots == all) return;
        const int slot = __builtin_ctz (~fadingSlots);
        VoiceRenderState& f = fading[slot];
        f = v;
        const float samples = (float) (2 * tickSize - tickPos);
        f.ampStep = -v.ampNow / samples;
        f.airStep = -v.airNow / samples;
        f.morphStep[0] = f.morphStep[1] = 0.0f;
        const uint32_t bit = 1u << slot;
        fadingSlots |= bit;
        if (tickPos == 0) boundaryFades |= bit;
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
        for (auto& f : v.filterState) f.clear();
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
        if (fadingSlots != 0)
        {
            // A steal between ticks lasts through the next full tick. One arriving
            // on this boundary also plays the tick that is about to start.
            fadingSlots &= ~expiringFades;
            expiringFades = fadingSlots & ~boundaryFades;
            boundaryFades = 0;
        }
        if (changedVoices != 0 && --changeTicksLeft == 0) changedVoices = 0;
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
            for (int i = 0; i < engineParamCount; ++i)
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
            if ((int) smooth[ParamId::filterType] != sh.filter || (int) smooth[ParamId::osc1Wave] != sh.wave[0]
                || (int) smooth[ParamId::osc2Wave] != sh.wave[1])
                crossfadeVoices();
            derive();
            stale = false;
        }
        else if (stale)
            derive(), stale = false;
        advanceClocks();
        {
            float px = 0.0f, py = 0.0f; // the path's own point, for the page
            const MotionPoint& point = sharedMotionPoint (1, 0);
            px = point.x, py = point.y;
            tel->pathX.store (std::clamp (sh.mx + sh.depth * px, -1.0f, 1.0f), std::memory_order_relaxed);
            tel->pathY.store (std::clamp (sh.my + sh.depth * py, -1.0f, 1.0f), std::memory_order_relaxed);
        }

        // Latch turned off: latched chords whose pads are up let go.
        if (target[ParamId::latch] < 0.5f)
            for (auto& v : voices)
                if (v.active && v.latched)
                {
                    v.latched = false;
                    if (!v.pressed) releaseVoice (v);
                }
        newestVoice = nullptr;
        for (const auto& v : voices)
            if (v.active && (v.waitTicks == 0 || v.waitTicks == 1)
                && (newestVoice == nullptr || v.born > newestVoice->born || (v.born == newestVoice->born && v.index < newestVoice->index)))
                newestVoice = &v;
        if (mayHaveFollowers) followChords();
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
                if (v.gated) begin (v); // one let go while it waited is already falling with its chord
                control (v, true);
                continue;
            }
            // (A note let go on the sample it struck, on this tick's, waits for this first tick before counting.)
            if (v.releaseIn > 0 && v.ticks > 0 && --v.releaseIn == 0) v.releaseNow();
            control (v, false);
            if (v.active) ++active;
        }
        activeCount = active;
        if (changedVoices != 0) fadeInChanged();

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
            phaser.control (smooth[ParamId::phaserMix], smooth[ParamId::phaserRate], smooth[ParamId::phaserFeedback],
                            smooth[ParamId::phaserEnv], newestVoice != nullptr ? newestVoice->flt.level : 0.0f);
            if (active == 0 && tickPeak < 2e-6f)
            {
                if (++silentTicks > (uint32_t) (4.0f * tickRate))
                {
                    fxAwake = false;
                    fxChannels = 0;
                    phaser.reset(), ensemble.reset(), delay.reset(), reverb.reset();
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
        motionPointsReady = 0;
    }

    // Before derive(): a new filter type or wave would step the output under a sounding note. Every voice heard keeps
    // its old sound (wave, unison, filter) in a copy that fades out while the voice, from the same phases, fades in
    // over the same samples. One change at a time: another that comes meanwhile waits for the end of the fade. (Out
    // of line, as the two below: they run only for such a change.)
    __attribute__((noinline))
    void crossfadeVoices()
    {
        if (changedVoices != 0)
        {
            smooth[ParamId::filterType] = (float) sh.filter;
            smooth[ParamId::osc1Wave] = (float) sh.wave[0], smooth[ParamId::osc2Wave] = (float) sh.wave[1];
            dirty = true;
            return;
        }
        for (int i = 0; i < maxVoices; ++i)
        {
            Voice& v = voices[i];
            if (! v.active || v.waitTicks > 0 || v.ampNow <= 1e-6f) continue;
            VoiceRenderState& old = changed[i];
            old = v;
            old.ampStep = -v.ampNow / (float) (changeTicks * tickSize);
            old.morphStep[0] = old.morphStep[1] = 0.0f;
            old.airNow = old.airStep = 0.0f; // the breath has no filter or wave: it goes on in the voice
            v.ampNow = 0.0f;
            changedVoices |= 1u << i;
        }
        changeTicksLeft = changeTicks;
        changedAt = now;
        changedUnison[0] = sh.unison[0], changedUnison[1] = sh.unison[1];
    }
    // After the voices' controls: each goes only as far towards its level as the fade has come. (Not a note struck
    // since then on a voice that was let go or stolen: it has its own attack.)
    __attribute__((noinline))
    void fadeInChanged()
    {
        const float part = (float) (changeTicks - changeTicksLeft + 1) / (float) changeTicks;
        for (uint32_t m = changedVoices; m != 0; m &= m - 1)
        {
            Voice& v = voices[__builtin_ctz (m)];
            if (! v.active || v.born >= changedAt) continue;
            const float goal = v.ampNow + v.ampStep * (float) tickSize;
            v.ampStep = (goal * part - v.ampNow) / (float) tickSize;
        }
    }
    __attribute__((noinline))
    void renderChanged (float* left, float* right, float* air, int n)
    {
        std::swap (sh.unison, changedUnison); // renderVoice() reads it there
        for (uint32_t m = changedVoices; m != 0; m &= m - 1) renderVoice (changed[__builtin_ctz (m)], left, right, air, n);
        std::swap (sh.unison, changedUnison);
    }

    void derive()
    {
        // A note can wake the engine between ticks, with a freshly derived shape or spread.
        motionPointsReady = 0;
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

#if defined(__aarch64__)
    // The right pan angle is already in [0, pi/2], the reduced range of fast::sin.
    static float32x4_t panPolynomial (float32x4_t x)
    {
        const auto& c = fast::sineCoefficients;
        const float32x4_t x2 = vmulq_f32 (x, x);
        const float32x4_t inner = vfmaq_n_f32 (vdupq_n_f32 (c[1]), x2, c[2]);
        return vmulq_f32 (x, vfmaq_f32 (vdupq_n_f32 (c[0]), x2, inner));
    }

    static float32x4_t panCosine (float32x4_t angle)
    {
        // Use the same offset and reduction as fast::cos, including the wrap near pi.
        const float32x4_t pi = vdupq_n_f32 (3.14159265f), halfPi = vmulq_n_f32 (pi, 0.5f);
        angle = vaddq_f32 (angle, vdupq_n_f32 (1.5707963f));
        const float32x4_t turns = vfmaq_n_f32 (vdupq_n_f32 (0.5f), angle, 0.15915494f);
        float32x4_t x = vfmsq_n_f32 (angle, vrndmq_f32 (turns), 6.2831853f);
        x = vbslq_f32 (vcgtq_f32 (x, halfPi), vsubq_f32 (pi, x), x);
        x = vbslq_f32 (vcltq_f32 (x, vnegq_f32 (halfPi)), vsubq_f32 (vnegq_f32 (pi), x), x);
        return panPolynomial (x);
    }
#endif

    // A voice's controls for the coming tick (or, `starting`, the rest of this one).
    void control (Voice& v, bool starting)
    {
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
            v.lfoPhase -= std::floor (v.lfoPhase);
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

        // Motion
        float mx = sh.mx, my = sh.my;
        if (sh.depth > 0.0f)
        {
            float px, py;
            if (!sh.retrig)
            {
                const MotionPoint& point = sharedMotionPoint (v.size, v.index);
                px = point.x, py = point.y;
            }
            else
            {
                const double t = sh.sync ? (beatClock - v.startBeat) / sh.divBeats : (double) v.ticks * (double) sh.motionRate / (double) tickRate;
                const float place = v.size > 1 ? sh.spreadPath * (float) v.index / (float) v.size : 0.0f;
                motionPoint (sh.motion, (float) (t - std::floor (t)) + place, px, py);
            }
            mx = std::clamp (mx + sh.depth * px, -1.0f, 1.0f);
            my = std::clamp (my + sh.depth * py, -1.0f, 1.0f);
        }
        const int slot = (int) (&v - voices);
        tel->x[slot].store (mx, std::memory_order_relaxed);
        tel->y[slot].store (my, std::memory_order_relaxed);
        float mod[Dest::count] {};
        for (int i = 0; i < 4; ++i) mod[sh.dest[i]] += sh.amt[i] * (i < 2 ? mx : my);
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
#if defined(__aarch64__)
                const float32x4_t spread = vmulq_n_f32 (vld1q_f32 (sh.at[n - 1]), width);
                float32x4_t pan = vfmaq_n_f32 (vdupq_n_f32 (home), spread, o == 0 ? 0.8f : -0.8f);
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
#if defined(__aarch64__)
        auto pitches = vadd_f32 (vdup_n_f32 (pitchMod), vld1_f32 (sh.offset));
        pitches = vfma_n_f32 (pitches, vld1_f32 (v.drift), sh.drift);
        const auto exponents = vmul_n_f32 (vsub_f32 (pitches, vdup_n_f32 (69.0f)), 1.0f / 12.0f);
        float frequencies[2];
        vst1_f32 (frequencies, vmul_n_f32 (fast::exp2 (exponents), 440.0f));
#endif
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
#if defined(__aarch64__)
            const float noteHz = frequencies[o];
#else
            const float noteHz = 440.0f * fast::exp2 ((pitchMod + sh.offset[o] + v.drift[o] * sh.drift - 69.0f) * (1.0f / 12.0f));
#endif
            const float base = noteHz / rate;
            const float spread = sh.detune[o] * detuneScale;
            float top = base;
#if defined(__aarch64__)
            static_assert (maxUnison == 4, "one vector per oscillator");
            if (n >= 2)
            {
                const float32x4_t wobble = vld1q_f32 (v.wobble + o * maxUnison);
                const float32x4_t positions = vfmaq_n_f32 (vld1q_f32 (sh.at[n - 1]), wobble, 0.08f);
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
            v.seg[o] = waveBank->segment (sh.wave[o], frame, level);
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
        if (sh.filter == Filter::lp24 && v.filterMode != Filter::lp24) v.filterState[1].clear();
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
            VoiceRenderState& f = fading[__builtin_ctz (m)];
            breathing |= f.airNow > 0.0f;
            renderVoice (f, left, right, air, n);
        }
        if (changedVoices != 0) renderChanged (left, right, air, n);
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

#if defined(__aarch64__)
    static float32x2_t oscillatorSample (const float* segment, uint32_t phase, uint32_t shift, uint32_t fracShift, float32x2_t morph)
    {
        const float32x4_t points = vld1q_f32 (segment + 2 * (phase >> shift));
        const float32x2_t lo = vget_low_f32 (points);
        const float32x2_t frac = vcvt_n_f32_u32 (vdup_n_u32 (phase << fracShift), 32);
        const float32x2_t interpolated = vfma_f32 (lo, vsub_f32 (vget_high_f32 (points), lo), frac);
        return vfma_lane_f32 (vdup_lane_f32 (interpolated, 0), morph, interpolated, 1);
    }

    // Interpolate the value and morph difference together for two pairs of table
    // points. Unzip once to morph all four samples.
    static float32x4_t fourSamples (const float* t0, const float* t1, const float* t2, const float* t3,
                                    float32x4_t fraction, float32x4_t morph)
    {
        const auto interpolatePair = [] (const float* a, const float* b, float32x4_t f)
        {
            const auto x = vld1q_f32 (a), y = vld1q_f32 (b);
            const auto lo = vcombine_f32 (vget_low_f32 (x), vget_low_f32 (y));
            const auto hi = vcombine_f32 (vget_high_f32 (x), vget_high_f32 (y));
            return vfmaq_f32 (lo, vsubq_f32 (hi, lo), f);
        };
        const auto a = interpolatePair (t0, t1, vzip1q_f32 (fraction, fraction));
        const auto b = interpolatePair (t2, t3, vzip2q_f32 (fraction, fraction));
        return vfmaq_f32 (vuzp1q_f32 (a, b), morph, vuzp2q_f32 (a, b));
    }

    // Four-way unison uses one lane per stream at every span length. Add each stereo
    // contribution in stream order to preserve the full-span renderer’s rounding.
    static void mixFourStreams (VoiceRenderState& v, int o, float* lr, int n)
    {
        static_assert (maxUnison == 4);
        const int first = o * maxUnison;
        const auto* seg = v.seg[o];
        const uint32_t shift = v.shift[o];
        const auto indexShift = vdupq_n_s32 (-(int32_t) shift);
        const auto fractionShift = vdupq_n_s32 (32 - shift);
        const auto gains = vzipq_f32 (vmulq_n_f32 (vld1q_f32 (v.panL + first), v.oscGain[o]),
                                      vmulq_n_f32 (vld1q_f32 (v.panR + first), v.oscGain[o]));
        auto phase = vld1q_u32 (v.phase + first);
        const auto increment = vld1q_u32 (v.inc + first);
        float morph = v.morphNow[o];
        const float step = v.morphStep[o];
        for (int j = 0; j < n; ++j)
        {
            const auto ix = vshlq_u32 (phase, indexShift);
            const auto frac = vcvtq_n_f32_u32 (vshlq_u32 (phase, fractionShift), 32);
            const auto value = fourSamples (seg + 2 * vgetq_lane_u32 (ix, 0), seg + 2 * vgetq_lane_u32 (ix, 1),
                                            seg + 2 * vgetq_lane_u32 (ix, 2), seg + 2 * vgetq_lane_u32 (ix, 3),
                                            frac, vdupq_n_f32 (morph));
            auto sum = vld1_f32 (lr);
            sum = vfma_laneq_f32 (sum, vget_low_f32 (gains.val[0]), value, 0);
            sum = vfma_laneq_f32 (sum, vget_high_f32 (gains.val[0]), value, 1);
            sum = vfma_laneq_f32 (sum, vget_low_f32 (gains.val[1]), value, 2);
            vst1_f32 (lr, vfma_laneq_f32 (sum, vget_high_f32 (gains.val[1]), value, 3));
            phase = vaddq_u32 (phase, increment);
            lr += 2;
            morph += step;
        }
        v.morphNow[o] = morph;
        vst1q_u32 (v.phase + first, phase);
    }

    // Event-split spans can be too short to amortize setup across four samples.
    static void mixShortOscillator (VoiceRenderState& v, int o, int u, const float* morph, float* lr, int n)
    {
        const float* seg = v.seg[o];
        const uint32_t shift = v.shift[o], fracShift = 32u - shift;
        int s = 0;
        // Two streams can share the morph and mix loads. Add them in the original order.
        for (; s + 1 < u; s += 2)
        {
            const int i = o * maxUnison + s;
            const uint32_t incA = v.inc[i], incB = v.inc[i + 1];
            const float gain = v.oscGain[o];
            const float32x2_t panA = { v.panL[i] * gain, v.panR[i] * gain };
            const float32x2_t panB = { v.panL[i + 1] * gain, v.panR[i + 1] * gain };
            uint32_t phaseA = v.phase[i], phaseB = v.phase[i + 1];
            for (int j = 0; j < n; ++j)
            {
                const float32x2_t position = vld1_dup_f32 (morph + j);
                const float32x2_t a = oscillatorSample (seg, phaseA, shift, fracShift, position);
                const float32x2_t b = oscillatorSample (seg, phaseB, shift, fracShift, position);
                float* pair = lr + 2 * j;
                const float32x2_t withA = vfma_lane_f32 (vld1_f32 (pair), panA, a, 0);
                vst1_f32 (pair, vfma_lane_f32 (withA, panB, b, 0));
                phaseA += incA, phaseB += incB;
            }
            v.phase[i] = phaseA, v.phase[i + 1] = phaseB;
        }
        if (s < u)
        {
            const int i = o * maxUnison + s;
            uint32_t ph = v.phase[i];
            const float gain = v.oscGain[o];
            const float32x2_t pan = { v.panL[i] * gain, v.panR[i] * gain };
            for (int j = 0; j < n; ++j)
            {
                const float32x2_t x = oscillatorSample (seg, ph, shift, fracShift, vld1_dup_f32 (morph + j));
                vst1_f32 (lr + 2 * j, vfma_lane_f32 (vld1_f32 (lr + 2 * j), pan, x, 0));
                ph += v.inc[i];
            }
            v.phase[i] = ph;
        }
    }
#endif

    // The oscillators into a stereo buffer (pairs), the filter over it, then the amplitude into the output; the voice's
    // air envelope into `air` (one noise for every voice: Engine::render).
    void renderVoice (VoiceRenderState& v, float* outL, float* outR, float* air, int n)
    {
#if defined(__aarch64__)
        // The regular tick and common event fragments have fixed loop bounds on the MPC.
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

    // Full ticks and long event fragments use the same four-sample interpolation loop.
    __attribute__((noinline)) static void mixLongOscillator (VoiceRenderState& v, int o, int u,
                                                             const float* morph, float* lr, int n)
    {
        const float* seg = v.seg[o];
        const uint32_t shift = v.shift[o], fracShift = 32u - shift;
        for (int s = 0; s < u; ++s)
        {
            const int i = o * maxUnison + s;
            const uint32_t inc = v.inc[i];
            const float gl = v.panL[i] * v.oscGain[o], gr = v.panR[i] * v.oscGain[o];
            uint32_t ph = v.phase[i];
#if defined(__aarch64__)
            const uint32x4_t offsets = { 0u, inc, 2u * inc, 3u * inc };
            uint32x4_t fraction = vshlq_u32 (vaddq_u32 (vdupq_n_u32 (ph), offsets), vdupq_n_s32 ((int) fracShift));
            const uint32x4_t stride = vdupq_n_u32 ((4u * inc) << fracShift);
            const int vectorFrames = n & ~3;
            for (int j = 0; j < vectorFrames; j += 4)
            {
                // Gather adjacent wavetable points for four consecutive output samples.
                const float* t0 = seg + 2 * (ph >> shift); ph += inc;
                const float* t1 = seg + 2 * (ph >> shift); ph += inc;
                const float* t2 = seg + 2 * (ph >> shift); ph += inc;
                const float* t3 = seg + 2 * (ph >> shift); ph += inc;
                const auto sample = fourSamples (t0, t1, t2, t3, vcvtq_n_f32_u32 (fraction, 32), vld1q_f32 (morph + j));
                fraction = vaddq_u32 (fraction, stride);
                float32x4x2_t pair = vld2q_f32 (lr + 2 * j);
                pair.val[0] = vfmaq_n_f32 (pair.val[0], sample, gl);
                pair.val[1] = vfmaq_n_f32 (pair.val[1], sample, gr);
                vst2q_f32 (lr + 2 * j, pair);
            }
            const float32x2_t pan = { gl, gr };
            for (int j = vectorFrames; j < n; ++j)
            {
                const float32x2_t x = oscillatorSample (seg, ph, shift, fracShift, vld1_dup_f32 (morph + j));
                vst1_f32 (lr + 2 * j, vfma_lane_f32 (vld1_f32 (lr + 2 * j), pan, x, 0));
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

    template <int fixedFrames>
    void renderVoiceSpan (VoiceRenderState& v, float* outL, float* outR, float* air, int frames)
    {
        const int n = fixedFrames != 0 ? fixedFrames : frames;
        alignas (16) float lr[2 * (fixedFrames == 0 ? tickSize : fixedFrames)] {};
        for (int o = 0; o < 2; ++o)
        {
            const int u = sh.unison[o];
#if defined(__aarch64__)
            if (u == maxUnison && v.oscGain[o] > 0.0f)
            {
                mixFourStreams (v, o, lr, n);
                continue;
            }
#endif
            float morph[fixedFrames == 0 ? tickSize : fixedFrames];
            {
                float m = v.morphNow[o];
                for (int j = 0; j < n; ++j) morph[j] = m, m += v.morphStep[o];
                v.morphNow[o] = m;
            }
            if (v.oscGain[o] <= 0.0f) continue;
#if defined(__aarch64__)
            if (n < 8)
            {
                mixShortOscillator (v, o, u, morph, lr, n);
                continue;
            }
#endif
            mixLongOscillator (v, o, u, morph, lr, n);
        }
        // the filter (two in series for LP 24: the first without resonance)
        if (v.filterMode == Filter::lp24)
        {
#if defined(__aarch64__)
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

#if defined(__aarch64__)
    struct StereoSvf
    {
        float32x2_t s1, s2;

        explicit StereoSvf (const Svf& f) : s1 (vld1_f32 (f.s1)), s2 (vld1_f32 (f.s2)) {}

        void step (float32x2_t x, float a1, float a2, float a3, float32x2_t& v1, float32x2_t& v2)
        {
            const float32x2_t v3 = vsub_f32 (x, s2);
            v1 = vfma_n_f32 (vmul_n_f32 (s1, a1), v3, a2);
            v2 = vfma_n_f32 (vfma_n_f32 (s2, s1, a2), v3, a3);
            s1 = vsub_f32 (vadd_f32 (v1, v1), s1);
            s2 = vsub_f32 (vadd_f32 (v2, v2), s2);
        }

        void store (Svf& f) const
        {
            vst1_f32 (f.s1, s1);
            vst1_f32 (f.s2, s2);
        }
    };

    static void filterLp24 (VoiceRenderState& v, float* lr, int n)
    {
        const float a1 = 1.0f / (1.0f + v.g * (v.g + 1.4142136f)); // the first stage's Butterworth damping
        const float a2 = v.g * a1, a3 = v.g * a2;
        StereoSvf first (v.filterState[0]), second (v.filterState[1]);
        for (int j = 0; j < n; ++j)
        {
            float32x2_t v1, v2;
            first.step (vld1_f32 (lr + 2 * j), a1, a2, a3, v1, v2);
            second.step (v2, v.a1, v.a2, v.a3, v1, v2);
            vst1_f32 (lr + 2 * j, v2);
        }
        first.store (v.filterState[0]), second.store (v.filterState[1]);
    }
#endif

    // The TPT state-variable filter over a stereo buffer (pairs): mode LP 12, BP or HP; `firstOfTwo` makes LP 24's
    // first stage (Butterworth's damping, no resonance).
    void filter (VoiceRenderState& v, int stage, float* lr, int n, int mode, bool firstOfTwo)
    {
        float a1 = v.a1, a2 = v.a2, a3 = v.a3, k = v.k;
        if (firstOfTwo)
        {
            k = 1.4142136f;
            a1 = 1.0f / (1.0f + v.g * (v.g + k));
            a2 = v.g * a1;
            a3 = v.g * a2;
        }
        Svf& f = v.filterState[stage];
#if defined(__aarch64__)
        StereoSvf state (f);
        for (int j = 0; j < n; ++j)
        {
            const float32x2_t x = vld1_f32 (lr + 2 * j);
            float32x2_t v1, v2;
            state.step (x, a1, a2, a3, v1, v2);
            if (mode == Filter::bp) v2 = vmul_n_f32 (v1, k);
            else if (mode == Filter::hp) v2 = vsub_f32 (vsub_f32 (x, vmul_n_f32 (v1, k)), v2);
            vst1_f32 (lr + 2 * j, v2);
        }
        state.store (f);
#else
        for (int c = 0; c < 2; ++c)
        {
            float s1 = f.s1[c], s2 = f.s2[c];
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
            f.s1[c] = s1, f.s2[c] = s2;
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
