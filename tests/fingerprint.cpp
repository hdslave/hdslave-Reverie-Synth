// The sound's fingerprint: renders fixed scenarios through the CLAP entry, as a host plays them, and prints a 64-bit
// hash of every output sample's bits for each. tests/fingerprint.txt holds the hashes the current sound gives, and
// `make test` fails if one changes: work meant to keep the sound (a speed-up, a clean-up) must leave them all as they
// are. A change meant to change the sound updates the file with `make fingerprint-update`.
//   fingerprint PLUGIN.clap [EXPECTED.txt]
// Scenarios: every sound playing a progression, every voicing, Strum, Latch, Chord Glide, each Motion path, other
// rates, the effects cleared (All Sound Off on every channel, the host's reset, falling asleep and waking, the reverb
// off and on again, while their tails ring), voices stolen, and the same scene in blocks of 1, 37 and 4096 frames,
// which must hash as in blocks of 128. Hashes hold for this toolchain and these flags (Melodee's build image, -O3
// -mcpu=cortex-a55 -ffp-contract=fast). The ARMv7 SP-16 reference is tests/fingerprint-sp16.txt.
#include "../src/params.h"
#include "../src/presets.h"

#include <clap/clap.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <string>
#include <vector>

#ifdef REVERIE_PROFILE_CALLBACKS
// Pressure runs include the first callback. Other benchmarks warm up for 48 hardware blocks.
extern "C" __attribute__((noinline, noclone)) void bench_begin() { asm volatile ("" ::: "memory"); }
extern "C" __attribute__((noinline, noclone)) void bench_end() { asm volatile ("" ::: "memory"); }
#endif

namespace
{
using namespace reverie;
const clap_plugin_factory* factory = nullptr;
const clap_host host { CLAP_VERSION, nullptr, "fingerprint", "", "", "1", [] (const clap_host*, const char*) -> const void* { return nullptr; },
                       [] (const clap_host*) {}, [] (const clap_host*) {}, [] (const clap_host*) {} };

// kind 0 on, 1 off, 2 param, 3 MIDI (key: the status, id and value: the data bytes), 4 the host's reset (before the
// block that holds the frame)
struct Event { uint64_t frame; int kind; int key; double value; uint32_t id = 0; };
Event On (uint64_t f, int key, double vel = 0.8) { return { f, 0, key, vel }; }
Event Off (uint64_t f, int key) { return { f, 1, key, 0.0 }; }
Event P (uint64_t f, uint32_t id, double v) { Event e { f, 2, 0, v }; e.id = id; return e; }
Event Midi (uint64_t f, int status, int d1, int d2) { Event e { f, 3, status, (double) d2 }; e.id = (uint32_t) d1; return e; }
Event Reset (uint64_t f) { return { f, 4, 0, 0.0 }; }

struct Scenario
{
    std::string name, preset;
    std::vector<Event> events;
    double rate = 48000.0, seconds = 6.0;
    uint32_t block = 128;
};

uint64_t fnv (uint64_t h, const void* data, size_t n)
{
    const auto* p = static_cast<const uint8_t*> (data);
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

uint64_t render (const Scenario& s)
{
    const clap_plugin* plugin = factory->create_plugin (factory, &host, "com.hdslave.reverie");
    const auto fail = [&] (const char* stage)
    {
        std::fprintf (stderr, "FAIL %s: %s\n", s.name.c_str(), stage);
        std::exit (1);
    };
    if (! plugin || ! plugin->init (plugin)) fail ("plug-in initialization");
    if (! s.preset.empty())
    {
        const auto* presets = static_cast<const clap_plugin_preset_load*> (plugin->get_extension (plugin, CLAP_EXT_PRESET_LOAD));
        if (! presets || ! presets->from_location (plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, s.preset.c_str()))
            fail ("could not load preset");
    }
    if (! plugin->activate (plugin, s.rate, 1, 4096)) fail ("activation");
    if (! plugin->start_processing (plugin)) fail ("start processing");
    struct Any { union { clap_event_header header; clap_event_note note; clap_event_param_value param; clap_event_midi midi; }; };
    std::vector<Any> list;
    clap_input_events in { &list, [] (const clap_input_events* e) { return (uint32_t) static_cast<std::vector<Any>*> (e->ctx)->size(); },
                           [] (const clap_input_events* e, uint32_t i) -> const clap_event_header* { return &(*static_cast<std::vector<Any>*> (e->ctx))[i].header; } };
    clap_output_events out { nullptr, [] (const clap_output_events*, const clap_event_header*) { return true; } };
    const uint64_t frames = (uint64_t) (s.seconds * s.rate);
    std::vector<float> l (s.block), r (s.block);
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t at = 0; at < frames; at += s.block)
    {
        const uint32_t n = (uint32_t) std::min<uint64_t> (s.block, frames - at);
        list.clear();
        for (const auto& e : s.events)
            if (e.kind == 4 && e.frame >= at && e.frame < at + n) plugin->reset (plugin);
        for (const auto& e : s.events)
            if (e.kind != 4 && e.frame >= at && e.frame < at + n)
            {
#ifdef REVERIE_BENCH_PRESSURE
                if (e.kind == 5) // load before the first sample of this block
                {
                    const auto* presets = static_cast<const clap_plugin_preset_load*> (plugin->get_extension (plugin, CLAP_EXT_PRESET_LOAD));
                    if (! presets || ! presets->from_location (plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, presetTable[e.key].key))
                        fail ("could not switch preset");
                    continue;
                }
#endif
                Any a {};
                const uint32_t t = (uint32_t) (e.frame - at);
                if (e.kind == 3)
                {
                    a.midi.header = { sizeof (clap_event_midi), t, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
                    a.midi.data[0] = (uint8_t) e.key, a.midi.data[1] = (uint8_t) e.id, a.midi.data[2] = (uint8_t) e.value;
                }
                else if (e.kind == 2)
                    a.param = { { sizeof (clap_event_param_value), t, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 }, e.id, nullptr, -1, -1, -1, -1, e.value };
                else
                    a.note = { { sizeof (clap_event_note), t, CLAP_CORE_EVENT_SPACE_ID, (uint16_t) (e.kind == 0 ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0 },
                               -1, 0, 0, (int16_t) e.key, e.value };
                list.push_back (a);
            }
        std::stable_sort (list.begin(), list.end(), [] (const Any& a, const Any& b) { return a.header.time < b.header.time; });
        float* ch[2] = { l.data(), r.data() };
        clap_audio_buffer buffer { ch, nullptr, 2, 0, 0 };
        clap_process p {};
        p.frames_count = n;
        p.audio_outputs = &buffer;
        p.audio_outputs_count = 1;
        p.in_events = &in;
        p.out_events = &out;
#ifdef REVERIE_PROFILE_CALLBACKS
#ifdef REVERIE_BENCH_PRESSURE
        constexpr uint64_t first = 0;
#else
        constexpr uint64_t first = 48 * 64;
#endif
        if (at >= first) bench_begin();
#endif
        const auto status = plugin->process (plugin, &p);
#ifdef REVERIE_PROFILE_CALLBACKS
        if (at >= first) bench_end();
#endif
        if (status == CLAP_PROCESS_ERROR) fail ("audio processing");
        for (uint32_t i = 0; i < n; ++i) // frame by frame, so the hash does not depend on the block
        {
            h = fnv (h, &l[i], 4);
            h = fnv (h, &r[i], 4);
        }
    }
    plugin->stop_processing (plugin);
    plugin->deactivate (plugin);
    plugin->destroy (plugin);
    return h;
}

// Four chords of a progression, a second and a half each.
std::vector<Event> phrase (int first = 36)
{
    std::vector<Event> e;
    for (int c = 0; c < 4; ++c) e.push_back (On (72000 * (uint64_t) c / 2 + 64, first + c)), e.push_back (Off (72000 * (uint64_t) (c + 1) / 2 - 2400, first + c));
    return e;
}

std::vector<Scenario> scenarios()
{
    using namespace ParamId;
    std::vector<Scenario> list;
    for (const auto& p : presetTable)
        list.push_back ({ std::string ("sound-") + p.key, p.key, phrase() });
    for (int v = 0; v < Voicing::count; ++v)
    {
        auto e = phrase (44);
        e.insert (e.begin(), P (0, voicing, v));
        e.insert (e.begin(), P (0, progression, 7 + 3 * v));
        list.push_back ({ "voicing-" + std::to_string (v), "", e });
    }
    for (int m = 1; m < Motion::count; ++m)
    {
        auto e = phrase();
        e.insert (e.begin(), { P (0, motionShape, m), P (0, motionDepth, 0.9), P (0, motionRate, 0.7), P (0, motionSpread, 1.0), P (0, xDest2, Dest::pitch), P (0, yDest2, Dest::width) });
        list.push_back ({ "motion-" + std::to_string (m), "", e });
    }
    list.push_back ({ "strum-humanize", "", { P (0, strum, 0.8), P (0, humanize, 1.0), On (0, 36), Off (96000, 36), On (100000, 41, 0.4) } });
    list.push_back ({ "latch", "", { P (0, latch, 1), On (0, 36), Off (1000, 36), On (72000, 37), Off (73000, 37), P (200000, latch, 0) } });
    list.push_back ({ "glide", "", { P (0, glide, 0.5), On (0, 36), On (60000, 37), Off (61000, 36), On (120000, 42), Off (121000, 37), Off (200000, 42) } });
    // Sequencer ties and slides (CC 84 naming the held pad, then the next note-on; CC 68 the legato pedal): no
    // re-attack, the late note-off of the pad slid from finding nothing.
    list.push_back ({ "ties-slides", "", { On (0, 36), Midi (60000, 0xb0, 84, 36), On (60000, 37), Off (61000, 36),
                                            Midi (120000, 0xb0, 84, 37), On (120000, 37), Midi (150000, 0xb0, 68, 127),
                                            Midi (180000, 0xb0, 84, 37), On (180000, 39), Off (181000, 37), Off (240000, 39) } });
    list.push_back ({ "retrig-sync", "", { P (0, motionRetrig, 1), P (0, motionSync, 1), P (0, motionDiv, 6), On (0, 38), Off (200000, 38) } });
    list.push_back ({ "keys-octaves", "", { P (0, key, 7), P (0, octave, 1), On (0, 40), On (60000, 56), On (120000, 23) } });
    list.push_back ({ "lp24-bp-hp", "", { P (0, filterType, 1), On (0, 36), P (60000, filterType, 2), P (120000, filterType, 3), Off (200000, 36) } });
    Scenario rate44 { "rate-44100", "", phrase() };
    rate44.rate = 44100.0;
    list.push_back (rate44);
    Scenario rate96 { "rate-96000", "", phrase() };
    rate96.rate = 96000.0, rate96.seconds = 3.0;
    list.push_back (rate96);
    // The effects cleared while their tails ring, then played again (the lines fill up again): All Sound Off on all
    // sixteen channels at once (as Melodee sends it), at 48 and 96 kHz; the host's reset; the reverb turned off and on
    // again; the engine falling asleep and woken.
    auto soundOff = [] (uint64_t f, uint64_t again) {
        std::vector<Event> e = { P (0, dlyMix, 0.4), P (0, dlyFeedback, 0.7), P (0, shimmer, 0.6), On (64, 36), Off (f / 2, 36) };
        for (int ch = 0; ch < 16; ++ch) e.push_back (Midi (f, 0xb0 | ch, 120, 0));
        e.push_back (On (again, 37)), e.push_back (Off (again + 3 * f / 4, 37));
        return e;
    };
    list.push_back ({ "sound-off", "", soundOff (96000, 120000), 48000.0, 7.0 });
    list.push_back ({ "sound-off-96000", "", soundOff (192000, 240000), 96000.0, 4.0 });
    list.push_back ({ "reset", "", { P (0, dlyMix, 0.4), On (64, 36), Off (48000, 36), Reset (96000), On (100000, 38), Off (180000, 38) }, 48000.0, 7.0 });
    list.push_back ({ "reverb-off-on", "", { On (64, 36), P (60000, revMix, 0), P (90000, revMix, 0.6), Off (150000, 36), P (200000, revMix, 0), P (200016, revMix, 0.5) } });
    list.push_back ({ "sleep-wake", "", { P (0, revDecay, 0), P (0, dlyMix, 0.3), P (0, dlyFeedback, 0), P (0, ampRelease, envKnob (300.0f)), On (64, 36),
                                          Off (24000, 36), On (432000, 40), Off (460000, 40) }, 48000.0, 12.0 });
    // Voices stolen: five lifted Open chords struck on one sample (26 notes, more than the voices), then chords struck at a
    // block's start and in a tick's middle while every voice rings.
    {
        std::vector<Event> e = { P (0, voicing, Voicing::open), P (0, ampRelease, 0.9), P (0, strum, 0) };
        for (int k : { 44, 45, 46, 47, 48 }) e.push_back (On (0, k));
        for (int c = 0; c < 12; ++c) e.push_back (On (24064 + 12000 * (uint64_t) c + (c & 1) * 8, 36 + c % 8)), e.push_back (Off (30000 + 12000 * (uint64_t) c, 36 + c % 8));
        list.push_back ({ "steals", "", e });
    }
#ifdef REVERIE_SP16
    // Full polyphony at the unit's short period, both sustained and stealing voices.
    const std::vector<Event> heavy = { P (0, voicing, Voicing::open), P (0, osc1Unison, 4), P (0, osc2Unison, 4), P (0, filterType, Filter::lp24),
        P (0, resonance, 0.5), P (0, air, 0.4), P (0, ensMix, 1.0), P (0, dlyMix, 0.5), P (0, dlyFeedback, 0.7),
        P (0, revMix, 0.8), P (0, shimmer, 0.8), P (0, revDecay, 1.0), P (0, strum, 0.0),
        P (0, xDest1, Dest::waves), P (0, xDest2, Dest::detune), P (0, yDest1, Dest::cutoff), P (0, yDest2, Dest::width) };
    for (const std::string mode : { "pad", "layered", "worst", "storm", "burst", "automation" })
    {
        std::vector<Event> events;
        if (mode == "worst" || mode == "storm" || mode == "burst" || mode == "automation")
            events = heavy;
        if (mode == "pad")
            events.push_back (On (0, 36));
        else
            for (int k : { 44, 45, 46, 47, 48 }) events.push_back (On (0, k));
        if (mode == "storm")
            for (int i = 0; i < 40; ++i)
            {
                events.push_back (Off (3200 + i * 192 + (i & 15), 44 + i % 8));
                events.push_back (On (3200 + i * 192 + (i & 15), 44 + (i + 5) % 8));
            }
        if (mode == "burst")
        {
            for (int k : { 44, 45, 46, 47, 48 }) events.push_back (Off (8192, k));
            for (int k : { 36, 37, 49, 50, 51 }) events.push_back (On (8192, k));
        }
        if (mode == "automation")
        {
            events.insert (events.end(), { P (4097, osc1Level, 0.0), P (5183, osc2Unison, 1), P (6144, filterType, Filter::bp),
                                           P (8003, osc1Level, 0.9), P (8867, filterType, Filter::hp), P (11009, filterType, Filter::lp24),
                                           P (14119, width, 0.1), P (16001, cutoff, 0.3), P (19000, resonance, 0.1) });
        }
        if (mode == "worst")
        {
            // Keep the same sound while forcing event boundaries inside each control tick.
            for (int spacing : { 1, 2, 3, 4, 7, 15 })
            {
                auto split = events;
                for (uint64_t frame = 3008; frame < 6656; frame += spacing)
                    split.push_back (P (frame, resonance, 0.5));
                list.push_back ({ "unit-split-" + std::to_string (spacing) + "f", "", split, 44100.0, 0.15, 64 });
            }
        }
        list.push_back ({ "unit-" + mode, "", events, 44100.0, 0.5, 64 });
    }
#ifdef REVERIE_BENCH_PASSAGE
    {
        auto events = heavy;
        const int keys[2][5] = { { 44, 45, 46, 47, 48 }, { 36, 37, 49, 50, 51 } };
        for (int key : keys[0]) events.push_back (On (0, key));
        for (int hit = 0; hit < 192; ++hit)
        {
            const uint64_t at = 8192 + hit * 1103u;
            for (int key : keys[hit & 1]) events.push_back (Off (at, key));
            for (int key : keys[1 - (hit & 1)]) events.push_back (On (at, key));
            if (hit % 3 == 0)
                for (int key : keys[hit & 1]) events.push_back (On (at + 12, key));
        }
        list.push_back ({ "extended-chords", "", events, 44100.0, 5.1, 64 });
    }
#endif
#ifdef REVERIE_BENCH_PRESSURE
    // Count only full callbacks, including the last one.
    constexpr double pressureSeconds = 311 * 64 / 44100.0;
    static_assert (uint64_t (pressureSeconds * 44100.0) == 311 * 64);
    // Sweep double strikes across every position in the 16-sample control tick.
    // The extra attack lands while the first chord is still fading.
    for (const std::string mode : { "double", "fast", "move", "release", "strum", "layers", "retrig", "sync" })
    {
        const bool sweeping = mode == "move";
        auto events = heavy;
        if (mode == "layers") events = { P (0, strum, 0) };
        if (mode == "strum") events.push_back (P (0, strum, 0.16));
        if (mode == "fast" || sweeping) events.push_back (P (0, ampAttack, 0.0));
        if (mode == "retrig" || mode == "sync")
            events.insert (events.end(), { P (0, motionShape, Motion::star), P (0, motionDepth, 1.0),
                                           P (0, motionRetrig, 1), P (0, motionSync, mode == "sync") });
        if (mode == "release") events.push_back (P (0, ampRelease, 0.0));
        const int keys[2][5] = { { 44, 45, 46, 47, 48 }, { 36, 37, 49, 50, 51 } };
        for (int key : keys[0]) events.push_back (On (0, key));
        for (int hit = 0; hit < 16; ++hit)
        {
            const uint64_t at = 8192 + hit * 641u;
            for (int key : keys[0]) events.push_back (Off (at, key));
            for (int key : keys[1]) events.push_back (On (at, key));
            for (int key : keys[1]) events.push_back (Off (at + 12, key));
            for (int key : keys[0]) events.push_back (On (at + 12, key));
            if (mode == "retrig" || mode == "sync")
            {
                events.push_back (P (at, motionSpread, (hit & 1) ? 0.0 : 1.0));
                events.push_back (P (at + 9, motionSync, (hit & 2) != 0));
                events.push_back (P (at + 17, motionRetrig, (hit & 4) != 0));
            }
            if (sweeping)
                for (int i = 0; i < 64; i += 3)
                    events.push_back (P (at + i, motionX, (i - 32) / 32.0));
        }
        list.push_back ({ "pressure-" + mode, mode == "layers" ? "velvet-nebula" : "", events, 44100.0, pressureSeconds, 64 });
    }
    // Four clusters of four five-pad replacements. Vary the sample offset
    // across all 16 control positions while the previous chord still fades.
    for (bool polar : { false, true })
    {
        auto events = polar ? std::vector<Event> { P (0, strum, 0) } : heavy;
        const int keys[2][5] = { { 44, 45, 46, 47, 48 }, { 36, 37, 49, 50, 51 } };
        for (int key : keys[0]) events.push_back (On (0, key));
        for (int hit = 0; hit < 16; ++hit)
        {
            const uint64_t at = 8192 + (hit / 4) * 2816 + (hit % 4) * 128 + (7 * hit) % 64;
            for (int key : keys[hit & 1]) events.push_back (Off (at, key));
            for (int key : keys[1 - (hit & 1)]) events.push_back (On (at, key));
        }
        list.push_back ({ polar ? "pressure-polar" : "pressure-bursts", polar ? "polar-lights" : "", events, 44100.0, pressureSeconds, 64 });
    }

    // Keep one processor running as a host loads each factory sound.
    // The preset request itself runs outside the measured audio callback.
    {
        std::vector<Event> events;
        static_assert (presetCount <= 310);
        for (int index = 0; index < presetCount; ++index)
        {
            const uint64_t at = (uint64_t) index * (310 / presetCount) * 64;
            events.push_back ({ at, 5, index, 0.0 });
            for (int key = 44; key < 49; ++key)
            {
                events.push_back (On (at, key));
                events.push_back (Off (at + 8 * 64, key));
            }
        }
        list.push_back ({ "pressure-switch", "", events, 44100.0, pressureSeconds, 64 });
    }
#endif
#ifdef REVERIE_BENCH_PRESETS
    // Every factory sound as a player can load it, at the unit's period. Five lifts on one sample fill all voices.
    // Nine more strikes of five chords each then steal voices while the tails ring, every other one off the tick grid.
    for (const auto& p : presetTable)
    {
        const int keys[2][5] = { { 44, 45, 46, 47, 48 }, { 36, 37, 49, 50, 51 } };
        std::vector<Event> events { P (0, strum, 0.0) };
        for (int key : keys[0]) events.push_back (On (0, key));
        for (int hit = 0; hit < 9; ++hit)
        {
            const uint64_t at = 8192 + (uint64_t) hit * 4096 + (hit & 1) * 7;
            for (int key : keys[hit & 1]) events.push_back (Off (at, key));
            for (int key : keys[1 - (hit & 1)]) events.push_back (On (at, key));
        }
        list.push_back ({ std::string ("preset-") + p.key, p.key, events, 44100.0, 1.0, 64 });
    }
#endif
    // Same-sample chord hits at the default and heavy settings, with a
    // cold engine, held voices, sub-tick timing and occupied fade slots.
    for (const std::string mode : { "default", "cold", "held", "offset", "dense" })
    {
        std::vector<Event> events;
        if (mode != "default") events = heavy;
        if (mode != "cold")
            for (int key : { 44, 45, 46, 47, 48 }) events.push_back (On (0, key));
        const uint64_t attack = mode == "offset" ? 8199 : 8192;
        if (mode == "offset" || mode == "dense" || mode == "default")
            for (int key : { 44, 45, 46, 47, 48 }) events.push_back (Off (attack, key));
        for (int key : { 36, 37, 49, 50, 51 }) events.push_back (On (attack, key));
        if (mode == "dense")
            for (int key : { 44, 45, 46, 47, 48 }) events.push_back (On (attack + 12, key));
        list.push_back ({ "unit-hit-" + mode, "", events, 44100.0, 0.28, 64 });
    }
    // Change the number of streams while stolen voices are fading, at every offset within a tick.
    // Short host buffers exercise the event-fragment render path.
    std::vector<Event> transitions { P (0, voicing, Voicing::open), P (0, strum, 0.0), P (0, ampRelease, 0.9),
                                     P (0, width, 1.0), P (0, osc1Unison, 4), P (0, osc2Unison, 4) };
    for (int key : { 44, 45, 46, 47, 48 }) transitions.push_back (On (0, key));
    for (int i = 0; i < 16; ++i)
    {
        const uint64_t frame = 2048 + i * 129;
        transitions.push_back (P (frame, osc1Unison, 1 + i % 4));
        transitions.push_back (P (frame, osc2Unison, 4 - i % 4));
        transitions.push_back (P (frame, width, (i & 1) ? 1.0 : 0.0));
        transitions.push_back (On (frame, 44 + i % 8));
        transitions.push_back (On (frame + 1, 44 + (i + 1) % 8));
    }
    for (uint32_t block : { 1u, 2u, 3u, 7u, 64u })
        list.push_back ({ "unit-unison-" + std::to_string (block), "", transitions, 44100.0, 0.14, block });

    // Chords over long tails: once all voices sound, each strike takes ringing ones, whose fades run across the callbacks
    // and the ticks mixed ahead. Every other one falls inside a tick, and every fourth is followed by another at once.
    std::vector<Event> tails { P (0, strum, 0.0), P (0, ampAttack, envKnob (5.0f)), P (0, ampRelease, envKnob (5000.0f)), P (0, air, 0.3) };
    for (int i = 0; i < 12; ++i)
    {
        const uint64_t frame = 4096 * (uint64_t) i + (i & 1) * 7;
        tails.push_back (On (frame, 36 + i % 8));
        tails.push_back (Off (frame + 3000, 36 + i % 8));
        if (i % 4 == 3) tails.push_back (On (frame + 90, 44 + i % 8)), tails.push_back (Off (frame + 2000, 44 + i % 8));
    }
    for (uint32_t block : { 3u, 64u, 256u })
        list.push_back ({ "unit-tails-" + std::to_string (block), "", tails, 44100.0, 1.2, block });

    // Every pair of stream counts at full polyphony, each with one of the four filters, while Motion silences one
    // oscillator or the other of each voice in turn. Events split the control ticks after every number of samples.
    std::vector<Event> streams { P (0, voicing, Voicing::open), P (0, strum, 0.0), P (0, ampRelease, 0.9), P (0, motionShape, Motion::star),
                                 P (0, motionRate, 0.9), P (0, motionDepth, 1), P (0, motionSpread, 1), P (0, xDest1, Dest::oscMix),
                                 P (0, xAmt1, 1), P (0, xDest2, Dest::oscMix), P (0, xAmt2, 1), P (0, yDest1, Dest::waves), P (0, yAmt1, 0.6) };
    for (int i = 0; i < 16; ++i)
    {
        const uint64_t frame = 1501 * (uint64_t) i;
        streams.push_back (P (frame, osc1Unison, 1 + i % 4));
        streams.push_back (P (frame, osc2Unison, 1 + i / 4));
        streams.push_back (P (frame, filterType, (i + i / 4) % 4));
        for (int key : { 44, 45, 46, 47, 48 }) streams.push_back (On (frame, i % 2 ? key - 8 : key));
        for (int split = 1; split < 64; ++split) streams.push_back (P (frame + 17 * split, resonance, 0.5));
        for (int key : { 44, 45, 46, 47, 48 }) streams.push_back (Off (frame + 1100, i % 2 ? key - 8 : key));
        for (int split = 65; split < 88; ++split) streams.push_back (P (frame + 17 * split, resonance, 0.3));
    }
    list.push_back ({ "unit-streams", "", streams, 44100.0, 0.6, 64 });

    // Old fades must keep their original gains while new chords change width and
    // unison. Off-tick hits leave different numbers of samples for the first ramp.
    auto panSteals = heavy;
    panSteals.insert (panSteals.end(), { P (0, humanize, 0), P (0, motionShape, Motion::star),
                                      P (0, motionRetrig, 1), P (0, motionDepth, 1), P (0, motionSpread, 1) });
    for (int key : { 44, 45, 46, 47, 48 }) panSteals.push_back (On (0, key));
    for (int hit = 0; hit < 32; ++hit)
    {
        const uint64_t frame = 1024 + 257 * hit;
        panSteals.push_back (P (frame, width, (hit % 7) / 6.0));
        panSteals.push_back (P (frame, osc1Unison, 1 + hit % 4));
        panSteals.push_back (P (frame + 12, osc2Unison, 4 - hit % 4));
        for (int key : { 36, 37, 49, 50, 51 }) panSteals.push_back (On (frame, key));
        for (int key : { 44, 45, 46, 47, 48 }) panSteals.push_back (On (frame + 12, key));
    }
    list.push_back ({ "unit-fade-pan", "", panSteals, 44100.0, 0.24, 64 });

    // Latch is released on a control tick. A brief off/on between ticks must
    // keep the chord, including notes still waiting for their strum.
    list.push_back ({ "unit-latch-steal", "", {
        P (0, voicing, Voicing::open), P (0, strum, 0.24), P (0, glide, 0.4), P (0, latch, 1),
        On (31, 44, 0.5), On (31, 44, 1.0), Off (55, 44),
        P (83, latch, 0), P (91, latch, 1), On (557, 47), Off (889, 47),
        P (1011, latch, 0), On (1013, 36), On (1013, 37), On (1013, 49), On (1013, 50), On (1013, 51),
        P (2019, latch, 1), On (2021, 44), P (2034, latch, 0), Off (2301, 44),
        Midi (3300, 0xb0, 120, 0), P (4099, latch, 1), On (4102, 46), Off (4325, 46), P (4799, latch, 0)
    }, 44100.0, 0.18, 37 });
#endif
    // the same scene in other blocks must hash as in blocks of 128 (fingerprint.txt has one line for all four)
    const std::vector<Event> scene = { P (0, motionShape, Motion::star), P (0, strum, 0.4), On (100, 36), On (7777, 44, 0.6), P (9000, cutoff, 0.4),
                                       Off (30000, 36), On (30001, 37), P (31000, glide, 0.4), On (40000, 38), Off (50000, 44), Off (60000, 37), Off (61000, 38) };
    for (uint32_t block : { 128u, 1u, 37u, 4096u })
    {
        Scenario s { "blocks-" + std::to_string (block), "", scene };
        s.block = block, s.seconds = 3.0;
        list.push_back (s);
    }
    // Keep the released factory audio baselines, then cover the new default and its Lift pads.
    for (auto& s : list) s.events.insert (s.events.begin(), P (0, publicId (progBank), 1));
    list.push_back ({ "original-velvet-night", "", phrase() });
    auto moonstone = phrase (44);
    moonstone.insert (moonstone.begin(), P (0, publicId (originalProgression), 45));
    list.push_back ({ "original-moonstone-lift", "", moonstone });
    return list;
}
} // namespace

int main (int argc, char** argv)
{
    if (argc < 2) { std::printf ("fingerprint PLUGIN.clap [EXPECTED.txt]\n"); return 2; }
    void* lib = dlopen (argv[1], RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) { std::printf ("%s\n", dlerror()); return 1; }
    const auto* entry = static_cast<const clap_plugin_entry*> (dlsym (lib, "clap_entry"));
    entry->init (argv[1]);
    factory = static_cast<const clap_plugin_factory*> (entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    std::map<std::string, std::string> expected;
    if (argc > 2)
        if (FILE* f = std::fopen (argv[2], "r"))
        {
            char name[128], hash[32];
            while (std::fscanf (f, "%127s %31s", name, hash) == 2) expected[name] = hash;
            std::fclose (f);
        }
    int failures = 0;
    int selected = 0;
    std::string blocks128;
#ifdef REVERIE_SP16
    std::string unisonHash, tailsHash;
#endif
    const char* only = std::getenv ("FINGERPRINT_ONLY"); // a part of the names to render (debugging)
    for (const auto& s : scenarios())
    {
        if (only != nullptr && s.name.find (only) == std::string::npos) continue;
        ++selected;
        char hash[32];
        std::snprintf (hash, sizeof (hash), "%016llx", (unsigned long long) render (s));
#ifdef REVERIE_SP16
        if (s.name.rfind ("unit-unison-", 0) == 0)
        {
            if (unisonHash.empty()) unisonHash = hash;
            else if (unisonHash != hash)
            {
                std::fprintf (stderr, "FAIL %s hashes %s, other unison block sizes %s\n", s.name.c_str(), hash, unisonHash.c_str());
                ++failures;
            }
        }
        if (s.name.rfind ("unit-tails-", 0) == 0)
        {
            if (tailsHash.empty()) tailsHash = hash;
            else if (tailsHash != hash)
            {
                std::fprintf (stderr, "FAIL %s hashes %s, other tail block sizes %s\n", s.name.c_str(), hash, tailsHash.c_str());
                ++failures;
            }
        }
#endif
        if (s.name.rfind ("blocks-", 0) == 0)
        {
            if (s.name == "blocks-128") blocks128 = hash;
            else if (blocks128 != hash) { std::fprintf (stderr, "FAIL %s hashes %s, blocks of 128 %s\n", s.name.c_str(), hash, blocks128.c_str()); ++failures; }
            if (s.name != "blocks-128") continue;
        }
        std::printf ("%s %s\n", s.name.c_str(), hash);
        if (argc > 2 && expected[s.name] != hash)
        {
            std::fprintf (stderr, "FAIL %s: %s, expected %s\n", s.name.c_str(), hash, expected[s.name].empty() ? "(none)" : expected[s.name].c_str());
            ++failures;
        }
    }
    entry->deinit();
    if (! selected)
    {
        std::fprintf (stderr, "No fingerprint scenes matched %s\n", only ? only : "(all)");
        return 1;
    }
    if (failures) std::fprintf (stderr, "%d fingerprint failures\n", failures);
    return failures == 0 ? 0 : 1;
}
