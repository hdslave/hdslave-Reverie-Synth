// The VST3 build against the CLAP build. Both hold the same instrument and editor; the VST3 reaches it through
// clap-wrapper and the patches in cmake/ReverieVST3.cmake.
//
// One performance is played through both formats at block sizes from 1 to 4,000 samples, and every output sample and
// every value the plug-in reports back must match: chords under dense automation through a stop and a loop wrap;
// pads sharing a sample with each other and with parameter and controller points; the wheel, bend, sustain and the
// channel-mode messages on two channels, sent as single-precision normalized values. Then states cross between the
// formats; the program list, zero-sample calls and the output flags are checked; and the editor is driven with
// mouse events the way a VST3 host (and, through the shell's debug interface, a CLAP host) delivers them.
//
//   vst3_test <Reverie.clap> <Reverie.vst3> [sections]
//
// `sections`, a comma-separated list such as 2,8d, runs only those checks (1 2 2b 3 4 4b 5 5b 5c 5d 6 7 8a 8c 8d 8f
// 8g 8h 8i 8j 8k 8l 8m 9 9b). On macOS both arguments are bundles. On Windows the first is Reverie.clap and the second the DLL inside
// Reverie.vst3/Contents/x86_64-win (the editor checks are macOS only).

#include <clap/clap.h>
#include <clap/ext/preset-load.h>

#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <pluginterfaces/vst/ivsthostapplication.h>
#include <pluginterfaces/vst/ivstmidicontrollers.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/ivstunits.h>


#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <CoreFoundation/CoreFoundation.h>
#endif

using namespace Steinberg;
using namespace Steinberg::Vst;

// The shell's test hook (com.hdslave.desktop.debug/1), as tests/host_test.cpp declares it.
extern "C" typedef struct hdslave_desktop_debug_api
{
    uint32_t version;
    bool (*ui_open) (const clap_plugin_t* plugin);
    void (*ui_close) (const clap_plugin_t* plugin);
    const uint32_t* (*ui_render) (const clap_plugin_t* plugin, int w, int h, int scale, int* physW, int* physH);
    void (*ui_mouse) (const clap_plugin_t* plugin, int kind, float x, float y, int button, uint32_t mods, float delta, int clicks);
    int (*preset_count) (const clap_plugin_t* plugin);
    bool (*preset_load) (const clap_plugin_t* plugin, int index);
    double (*ms_per_full_render) (const clap_plugin_t* plugin, int w, int h, int scale);
} hdslave_desktop_debug_api_t;

#define CHECK(condition)                                                                   \
    do                                                                                     \
    {                                                                                      \
        if (!(condition))                                                                  \
        {                                                                                  \
            std::fprintf (stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
            std::exit (1);                                                                 \
        }                                                                                  \
    } while (false)

#ifdef __APPLE__
bool testVst3View (IPlugView* view); // tests/vst3_view_macos.mm
bool testVst3AttachUnsized (IPlugView* view, int width, int height);
bool panelOpen (IPlugView* view, int w, int h);
void panelClose (IPlugView* view);
void panelMouse (int kind, float x, float y);
#endif

namespace
{
constexpr double rate = 48000.0;
constexpr int second = 48000;
constexpr int total = 5 * second;
constexpr int maxBlock = 4096;
constexpr int panelW = 960, panelH = 648; // the panel size the host test aims at

// The main thread's own work (the adapter's idle timer): let it run for a moment.
void pumpMainThread (double seconds)
{
#ifdef __APPLE__
    CFRunLoopRunInMode (kCFRunLoopDefaultMode, seconds, false);
#else
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double> (seconds);
    MSG msg;
    while (std::chrono::steady_clock::now() < until)
    {
        while (PeekMessageW (&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage (&msg);
            DispatchMessageW (&msg);
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    }
#endif
}

// --- The performance ---------------------------------------------------------------------------------------------

struct Action
{
    enum Kind { param, noteOn, noteOff, cc, bend } kind;
    int frame = 0;
    clap_id id = 0; // a parameter
    double normalized = 0.0;
    int key = 0;
    float velocity = 0.0f;
    int32_t noteId = -1;
    int controller = 0;
    int value = 0;
    int channel = 0;
};

// The host's transport: playing from bar 1 at 126 BPM for two seconds, stopped for one, then playing at 98 BPM in a
// loop from beat 32 that lasts exactly a second, so it wraps at 4 s. Every block size used here divides a second,
// so each block starts inside one segment, and the wrap falls between blocks as a host's does.
struct Place
{
    bool playing, looping;
    double beats, tempo;
    int64_t projectSamples;
};
const double loopStart = 32.0, loopEnd = 32.0 + 98.0 / 60.0;

// A host that tells the bar but not the song position: the plug-in must count the beats from Play itself.
bool barOnly = false;

Place placeAt (int frame)
{
    if (frame < 2 * second)
        return { true, false, frame / rate * 126.0 / 60.0, 126.0, frame };
    if (frame < 3 * second)
        return { false, false, 2.0 * 126.0 / 60.0, 126.0, 2 * second };
    const int into = (frame - 3 * second) % second;
    const int64_t start = int64_t (loopStart * 60.0 / 98.0 * rate);
    return { true, true, loopStart + into / rate * 98.0 / 60.0, 98.0, start + into };
}

struct ClapParam
{
    clap_id id;
    std::string name;
    double min, max, def;
    uint32_t flags;
    void* cookie;
    bool stepped() const { return (flags & CLAP_PARAM_IS_STEPPED) != 0; }
};

// Reverie's automatable sound parameters (the chord section, ids 0 - 9 and 97 - 100, is set separately).
std::vector<ClapParam> soundParams (const std::vector<ClapParam>& all, bool stepped)
{
    std::vector<ClapParam> out;
    for (const auto& p : all)
        if ((p.flags & CLAP_PARAM_IS_AUTOMATABLE) && p.stepped() == stepped && !(p.id <= 9 || (p.id >= 97 && p.id <= 100)))
            out.push_back (p);
    return out;
}

std::vector<Action> performance (const std::vector<ClapParam>& all)
{
    const auto smooth = soundParams (all, false), steps = soundParams (all, true);
    CHECK (smooth.size() >= 6 && !steps.empty());
    std::vector<Action> list;
    std::vector<bool> taken (total, false); // frames already holding a parameter or controller point
    auto point = [&] (int frame, clap_id id, double normalized, bool exact = false) {
        while (!exact && taken[size_t (frame)]) ++frame;
        taken[size_t (frame)] = true;
        Action a { Action::param, frame };
        a.id = id;
        a.normalized = normalized;
        list.push_back (a);
    };
    auto controller = [&] (int frame, Action::Kind kind, int number, int value, int channel = 0, bool exact = false) {
        while (!exact && taken[size_t (frame)]) ++frame;
        taken[size_t (frame)] = true;
        Action a { kind, frame };
        a.controller = number;
        a.value = value;
        a.channel = channel;
        list.push_back (a);
    };
    auto note = [&] (int frame, bool on, int key, float velocity, int32_t id) {
        Action a { on ? Action::noteOn : Action::noteOff, frame };
        a.key = key;
        a.velocity = velocity;
        a.noteId = id;
        list.push_back (a);
    };

    // Chords on the pads while the tone is automated: one parameter at every 37th sample, others now and then.
    for (int f = 0; f < 70000; f += 37)
        point (f, smooth[0].id, 0.35 + 0.3 * std::sin (f * 0.0007));
    for (int f = 11; f < 200000; f += 997)
        point (f, smooth[1].id, 0.4 + 0.5 * std::fabs (std::sin (f * 0.0001)));
    for (int f = 5; f < total; f += 4801)
        point (f, smooth[2].id, 0.2 + 0.07 * ((f / 4801) % 9));
    point (3001, smooth[3].id, 0.6);
    point (9001, smooth[4].id, 0.55);
    point (15013, smooth[5].id, 0.7);
    point (30011, 57, 0.8); // Motion X
    point (30013, 58, 0.2); // Motion Y
    note (0, true, 36, 0.7f, 1);
    note (20000, false, 36, 0.0f, 1);
    note (24000, true, 38, 0.9f, 2);
    note (24000, true, 40, 0.5f, 3); // two pads on one sample
    note (44000, false, 38, 0.0f, 2);
    note (46000, false, 40, 0.0f, 3);
    // A choice changed on a chord's very sample: the chord plays under the new setting.
    const auto& step = steps[0];
    point (60000, step.id, 1.0, true);
    note (60000, true, 41, 0.8f, 4);
    note (70000, false, 41, 0.0f, 4);
    // The progression moved on a pad's sample.
    point (80000, 0, 5.0 / 207.0, true);
    note (80000, true, 37, 0.8f, 5);
    note (90000, false, 37, 0.0f, 5);

    // Stopped: a re-pressed pad arriving as on, on, off on one frame, a pad whose on and off share a frame, the
    // wheel (Motion Y) on two channels, the bend, sustain, Reset All Controllers, All Notes Off, and All Notes Off
    // with a pad on one sample (the pad plays).
    note (100000, true, 39, 0.7f, 6);
    note (104000, true, 39, 0.8f, 7);
    note (104000, true, 39, 0.8f, 8);
    note (104000, false, 39, 0.0f, 7);
    note (110000, false, 39, 0.0f, 8);
    note (112000, true, 42, 0.95f, 9);
    note (112000, false, 42, 0.0f, 9);
    note (114000, true, 43, 0.75f, 10);
    for (int f = 114100, v = 0; f < 126000; f += 211, v = (v + 5) % 128)
        controller (f, Action::cc, 1, v, f % 2 ? 15 : 0);
    for (int f = 114150, v = 8192; f < 127000; f += 307, v = (v + 997) % 16384)
        controller (f, Action::bend, 0, v);
    controller (127500, Action::cc, 64, 127);
    note (128000, false, 43, 0.0f, 10); // held by the pedal
    controller (131000, Action::cc, 64, 0);
    controller (132000, Action::cc, 121, 0);
    controller (133000, Action::cc, 123, 0, 0, true);
    note (133000, true, 44, 0.7f, 11);
    note (138000, false, 44, 0.0f, 11);

    // Playing again in the loop, which wraps at 4 s, with more automation after it.
    note (150000, true, 45, 0.85f, 12);
    note (170000, false, 45, 0.0f, 12);
    for (int f = 192013; f < 230000; f += 53)
        point (f, smooth[0].id, 0.45 + 0.25 * std::sin (f * 0.0011));
    note (190000, true, 46, 0.7f, 13);
    note (214000, false, 46, 0.0f, 13);
    std::stable_sort (list.begin(), list.end(), [] (const Action& a, const Action& b) { return a.frame < b.frame; });
    return list;
}

// What a VST3 host sends for a controller value: normalized in single precision, as Steinberg's own wrapper does.
double ccNormalized (int value) { return double (float (value / 127.0)); }
double bendNormalized (int value) { return double (float (value / 16383.0)); }

// A value the plug-in sent back to its host: a released button, a new seed.
struct Reported
{
    int frame;
    uint32_t id;
    double value;
    bool operator== (const Reported& o) const { return frame == o.frame && id == o.id && value == o.value; }
};

struct Render
{
    std::vector<float> left, right;
    std::vector<Reported> reported;
};

Render blank (int frames)
{
    Render r;
    r.left.assign (size_t (frames), 0.0f);
    r.right.assign (size_t (frames), 0.0f);
    return r;
}

// --- The CLAP host -----------------------------------------------------------------------------------------------


const clap_plugin_entry_t* clapEntry = nullptr;

const void* CLAP_ABI hostExtension (const clap_host_t*, const char*) { return nullptr; }
void CLAP_ABI hostRequest (const clap_host_t*) {}

const clap_host_t clapHost {
    CLAP_VERSION, nullptr, "Reverie VST3 test", "hdslave", "", "1", hostExtension, hostRequest, hostRequest, hostRequest,
};

struct ClapEvents
{
    std::vector<std::vector<uint8_t>> storage;
    static uint32_t CLAP_ABI size (const clap_input_events_t* l) { return uint32_t (static_cast<ClapEvents*> (l->ctx)->storage.size()); }
    static const clap_event_header_t* CLAP_ABI get (const clap_input_events_t* l, uint32_t i)
    {
        auto* self = static_cast<ClapEvents*> (l->ctx);
        return i < self->storage.size() ? reinterpret_cast<const clap_event_header_t*> (self->storage[i].data()) : nullptr;
    }
    template <typename T> void add (const T& event)
    {
        std::vector<uint8_t> bytes (sizeof (T));
        std::memcpy (bytes.data(), &event, sizeof (T));
        storage.push_back (std::move (bytes));
    }
};

struct ClapOut
{
    std::vector<Reported>* reported = nullptr;
    int blockStart = 0;
    int begins = 0, ends = 0;
    static bool CLAP_ABI push (const clap_output_events_t* l, const clap_event_header_t* e)
    {
        auto* self = static_cast<ClapOut*> (l->ctx);
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
        if (e->type == CLAP_EVENT_PARAM_VALUE && self->reported)
        {
            const auto* v = reinterpret_cast<const clap_event_param_value_t*> (e);
            self->reported->push_back ({ self->blockStart + int (e->time), v->param_id, v->value });
        }
        self->begins += e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN;
        self->ends += e->type == CLAP_EVENT_PARAM_GESTURE_END;
        return true;
    }
};

struct ClapSynth
{
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    const clap_plugin_preset_load_t* presets = nullptr;
    std::vector<ClapParam> list;

    ClapSynth()
    {
        const auto* factory = static_cast<const clap_plugin_factory_t*> (clapEntry->get_factory (CLAP_PLUGIN_FACTORY_ID));
        CHECK (factory && factory->get_plugin_count (factory) == 1);
        const auto* descriptor = factory->get_plugin_descriptor (factory, 0);
        plugin = factory->create_plugin (factory, &clapHost, descriptor->id);
        CHECK (plugin && plugin->init (plugin));
        params = static_cast<const clap_plugin_params_t*> (plugin->get_extension (plugin, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state_t*> (plugin->get_extension (plugin, CLAP_EXT_STATE));
        presets = static_cast<const clap_plugin_preset_load_t*> (plugin->get_extension (plugin, CLAP_EXT_PRESET_LOAD));
        CHECK (params && state && presets);
        for (uint32_t i = 0; i < params->count (plugin); ++i)
        {
            clap_param_info_t info {};
            CHECK (params->get_info (plugin, i, &info));
            list.push_back ({ info.id, info.name, info.min_value, info.max_value, info.default_value, info.flags, info.cookie });
        }
        CHECK (plugin->activate (plugin, rate, 1, maxBlock) && plugin->start_processing (plugin));
    }
    ~ClapSynth()
    {
        plugin->stop_processing (plugin);
        plugin->deactivate (plugin);
        plugin->destroy (plugin);
    }
    const ClapParam& named (const std::string& name) const
    {
        for (const auto& p : list)
            if (p.name == name) return p;
        std::fprintf (stderr, "no parameter %s\n", name.c_str());
        std::exit (1);
    }
    const ClapParam& byId (clap_id id) const
    {
        for (const auto& p : list)
            if (p.id == id) return p;
        std::fprintf (stderr, "no parameter %u\n", unsigned (id));
        std::exit (1);
    }
};

// What a VST3 host's normalized point stands for, as a CLAP host would send it: the stepped values whole.
double plainOf (const ClapParam& p, double normalized)
{
    const double plain = p.min + normalized * (p.max - p.min);
    return p.stepped() ? std::round (plain) : plain;
}

clap_event_transport_t clapTransport (const Place& place)
{
    clap_event_transport_t transport {};
    transport.header = { sizeof (transport), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0 };
    transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_TIME_SIGNATURE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE
                      | (barOnly ? 0 : CLAP_TRANSPORT_HAS_BEATS_TIMELINE) | (place.playing ? CLAP_TRANSPORT_IS_PLAYING : 0)
                      | (place.looping ? CLAP_TRANSPORT_IS_LOOP_ACTIVE : 0);
    transport.song_pos_beats = barOnly ? 0 : clap_beattime (std::round (place.beats * CLAP_BEATTIME_FACTOR));
    transport.song_pos_seconds = clap_sectime (std::round (place.projectSamples / rate * CLAP_SECTIME_FACTOR));
    transport.tempo = place.tempo;
    transport.tsig_num = 4;
    transport.tsig_denom = 4;
    if (place.looping)
    {
        transport.loop_start_beats = clap_beattime (std::round (loopStart * CLAP_BEATTIME_FACTOR));
        transport.loop_end_beats = clap_beattime (std::round (loopEnd * CLAP_BEATTIME_FACTOR));
    }
    return transport;
}

void processClap (ClapSynth& synth, ClapEvents& events, int start, int frames, const clap_event_transport_t* transport,
                  float* left, float* right, ClapOut* sink)
{
    static std::vector<float> scratchL (maxBlock), scratchR (maxBlock);
    float* channels[2] { left ? left : scratchL.data(), right ? right : scratchR.data() };
    clap_audio_buffer_t output {};
    output.data32 = channels;
    output.channel_count = 2;
    clap_input_events_t in { &events, ClapEvents::size, ClapEvents::get };
    ClapOut local;
    if (!sink) sink = &local;
    sink->blockStart = start;
    clap_output_events_t outEvents { sink, ClapOut::push };
    clap_process_t process {};
    process.steady_time = start;
    process.frames_count = uint32_t (frames);
    process.transport = transport;
    process.audio_outputs = &output;
    process.audio_outputs_count = 1;
    process.in_events = &in;
    process.out_events = &outEvents;
    CHECK (synth.plugin->process (synth.plugin, &process) != CLAP_PROCESS_ERROR); // a quiet Reverie may sleep
}

void addClapAction (ClapSynth& synth, ClapEvents& events, const Action& a, uint32_t time)
{
    switch (a.kind)
    {
        case Action::noteOn:
        case Action::noteOff:
        {
            clap_event_note_t e {};
            e.header = { sizeof (e), time, CLAP_CORE_EVENT_SPACE_ID, uint16_t (a.kind == Action::noteOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0 };
            e.note_id = a.noteId;
            e.port_index = 0;
            e.channel = 0;
            e.key = int16_t (a.key);
            e.velocity = double (a.velocity);
            events.add (e);
            break;
        }
        case Action::param:
        {
            const auto& p = synth.byId (a.id);
            clap_event_param_value_t e {};
            e.header = { sizeof (e), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            e.param_id = p.id;
            e.cookie = p.cookie;
            e.note_id = -1;
            e.port_index = e.channel = e.key = -1;
            e.value = plainOf (p, a.normalized);
            events.add (e);
            break;
        }
        case Action::cc:
        case Action::bend:
        {
            clap_event_midi_t e {};
            e.header = { sizeof (e), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
            e.port_index = 0;
            if (a.kind == Action::cc)
                e.data[0] = uint8_t (0xB0 | a.channel), e.data[1] = uint8_t (a.controller), e.data[2] = uint8_t (a.value);
            else
                e.data[0] = uint8_t (0xE0 | a.channel), e.data[1] = uint8_t (a.value & 0x7F), e.data[2] = uint8_t (a.value >> 7);
            events.add (e);
            break;
        }
    }
}

// As a DAW means them: on one sample, the parameter and controller points come before the notes.
void renderClap (ClapSynth& synth, const std::vector<Action>& actions, int begin, int end, int block, Render& out)
{
    size_t next = 0;
    while (next < actions.size() && actions[next].frame < begin) ++next;
    for (int start = begin; start < end; start += block)
    {
        const int frames = std::min (block, end - start);
        ClapEvents events;
        std::vector<const Action*> notes, points;
        for (; next < actions.size() && actions[next].frame < start + frames; ++next)
            (actions[next].kind == Action::noteOn || actions[next].kind == Action::noteOff ? notes : points).push_back (&actions[next]);
        size_t n = 0, q = 0;
        while (n < notes.size() || q < points.size())
        {
            const Action* a = (q < points.size() && (n == notes.size() || points[q]->frame <= notes[n]->frame)) ? points[q++] : notes[n++];
            addClapAction (synth, events, *a, uint32_t (a->frame - start));
        }
        const auto transport = clapTransport (placeAt (start));
        ClapOut sink;
        sink.reported = &out.reported;
        processClap (synth, events, start, frames, &transport, out.left.data() + start, out.right.data() + start, &sink);
    }
}

std::vector<uint8_t> saveClap (ClapSynth& synth)
{
    struct Sink
    {
        std::vector<uint8_t> bytes;
        static int64_t CLAP_ABI write (const clap_ostream_t* s, const void* data, uint64_t size)
        {
            auto& b = static_cast<Sink*> (s->ctx)->bytes;
            b.insert (b.end(), static_cast<const uint8_t*> (data), static_cast<const uint8_t*> (data) + size);
            return int64_t (size);
        }
    } sink;
    clap_ostream_t stream { &sink, Sink::write };
    CHECK (synth.state->save (synth.plugin, &stream));
    return sink.bytes;
}

void loadClap (ClapSynth& synth, const std::vector<uint8_t>& bytes)
{
    struct Source
    {
        const std::vector<uint8_t>* bytes;
        size_t at;
        static int64_t CLAP_ABI read (const clap_istream_t* s, void* data, uint64_t size)
        {
            auto* self = static_cast<Source*> (s->ctx);
            const size_t n = std::min<size_t> (size_t (size), self->bytes->size() - self->at);
            std::memcpy (data, self->bytes->data() + self->at, n);
            self->at += n;
            return int64_t (n);
        }
    } source { &bytes, 0 };
    clap_istream_t stream { &source, Source::read };
    CHECK (synth.state->load (synth.plugin, &stream));
}

// --- The saved state: the shell's envelope (HDSD) around the instrument's records (TB3P), then the CC map ----------

uint32_t innerSizeOf (const std::vector<uint8_t>& s)
{
    CHECK (s.size() > 12 && std::memcmp (s.data(), "HDSD", 4) == 0);
    uint32_t n;
    std::memcpy (&n, s.data() + 8, 4);
    return n;
}
size_t valueAt (const std::vector<uint8_t>& s, uint32_t id)
{
    CHECK (std::memcmp (s.data() + 12, "RVRE", 4) == 0);
    uint32_t records;
    std::memcpy (&records, s.data() + 20, 4);
    for (uint32_t i = 0; i < records; ++i)
    {
        const size_t at = 24 + size_t (i) * 8;
        uint32_t pid;
        std::memcpy (&pid, s.data() + at, 4);
        if (pid == id) return at + 4;
    }
    CHECK (false);
    return 0;
}
float valueIn (const std::vector<uint8_t>& s, uint32_t id)
{
    float v;
    std::memcpy (&v, s.data() + valueAt (s, id), 4);
    return v;
}
void setValue (std::vector<uint8_t>& s, uint32_t id, float v) { std::memcpy (s.data() + valueAt (s, id), &v, 4); }
uint32_t ccIn (const std::vector<uint8_t>& s, int cc)
{
    uint32_t v;
    std::memcpy (&v, s.data() + 12 + innerSizeOf (s) + size_t (cc) * 4, 4);
    return v;
}
void setCc (std::vector<uint8_t>& s, int cc, uint32_t id) { std::memcpy (s.data() + 12 + innerSizeOf (s) + size_t (cc) * 4, &id, 4); }

// --- The VST3 host -----------------------------------------------------------------------------------------------

template <typename Base>
struct Unknown : Base
{
    const TUID& iid;
    explicit Unknown (const TUID& id) : iid (id) {}
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    tresult PLUGIN_API queryInterface (const TUID id, void** object) override
    {
        if (std::memcmp (id, iid, sizeof (TUID)) == 0 || std::memcmp (id, FUnknown_iid, sizeof (TUID)) == 0)
        {
            *object = static_cast<Base*> (this);
            return kResultOk;
        }
        *object = nullptr;
        return kNoInterface;
    }
};

struct Host : Unknown<IHostApplication>
{
    Host() : Unknown (IHostApplication_iid) {}
    tresult PLUGIN_API getName (String128 name) override
    {
        const char16_t label[] = u"Reverie VST3 test";
        std::copy (std::begin (label), std::end (label), name);
        return kResultOk;
    }
    tresult PLUGIN_API createInstance (TUID, TUID, void** object) override
    {
        *object = nullptr;
        return kNoInterface;
    }
};

// The host's side of the controller: user edits (begin, perform, end), restarts and the project's dirty flag.
struct Handler : IComponentHandler, IComponentHandler2
{
    int restarts = 0, begins = 0, ends = 0, dirty = 0;
    // The host's view of each edit: a begin for an edit already open, an end for none, or a value outside its edit
    // breaks it. And where each end came: the edits the host had been told by then.
    std::set<ParamID> open;
    int nested = 0, stray = 0, outside = 0;
    std::vector<std::pair<ParamID, ParamValue>> edits;
    std::vector<std::pair<ParamID, size_t>> endsAt;
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    tresult PLUGIN_API queryInterface (const TUID id, void** object) override
    {
        *object = nullptr;
        if (std::memcmp (id, IComponentHandler_iid, sizeof (TUID)) == 0 || std::memcmp (id, FUnknown_iid, sizeof (TUID)) == 0)
            *object = static_cast<IComponentHandler*> (this);
        else if (std::memcmp (id, IComponentHandler2_iid, sizeof (TUID)) == 0)
            *object = static_cast<IComponentHandler2*> (this);
        return *object ? kResultOk : kNoInterface;
    }
    tresult PLUGIN_API beginEdit (ParamID id) override
    {
        ++begins;
        nested += open.insert (id).second ? 0 : 1;
        return kResultOk;
    }
    tresult PLUGIN_API performEdit (ParamID id, ParamValue v) override
    {
        outside += open.count (id) ? 0 : 1;
        edits.emplace_back (id, v);
        return kResultOk;
    }
    tresult PLUGIN_API endEdit (ParamID id) override
    {
        ++ends;
        stray += open.erase (id) ? 0 : 1;
        endsAt.emplace_back (id, edits.size());
        return kResultOk;
    }
    tresult PLUGIN_API restartComponent (int32) override
    {
        ++restarts;
        return kResultOk;
    }
    tresult PLUGIN_API setDirty (TBool state) override
    {
        dirty += state ? 1 : 0;
        return kResultOk;
    }
    tresult PLUGIN_API requestOpenEditor (FIDString) override { return kResultFalse; }
    tresult PLUGIN_API startGroupEdit() override { return kResultOk; }
    tresult PLUGIN_API finishGroupEdit() override { return kResultOk; }
};

struct Queue : Unknown<IParamValueQueue>
{
    ParamID id = 0;
    std::vector<std::pair<int32, ParamValue>> points;
    Queue() : Unknown (IParamValueQueue_iid) {}
    ParamID PLUGIN_API getParameterId() override { return id; }
    int32 PLUGIN_API getPointCount() override { return int32 (points.size()); }
    tresult PLUGIN_API getPoint (int32 i, int32& offset, ParamValue& value) override
    {
        if (i < 0 || i >= getPointCount()) return kResultFalse;
        offset = points[size_t (i)].first;
        value = points[size_t (i)].second;
        return kResultOk;
    }
    tresult PLUGIN_API addPoint (int32 offset, ParamValue value, int32& index) override
    {
        index = int32 (points.size());
        points.emplace_back (offset, value);
        return kResultOk;
    }
};

struct Changes : Unknown<IParameterChanges>
{
    std::vector<Queue> queues;
    size_t used = 0;
    Changes() : Unknown (IParameterChanges_iid) { queues.resize (4096); }
    void clear()
    {
        for (size_t i = 0; i < used; ++i) queues[i].points.clear();
        used = 0;
    }
    Queue& queueFor (ParamID id)
    {
        for (size_t i = 0; i < used; ++i)
            if (queues[i].id == id) return queues[i];
        CHECK (used < queues.size());
        queues[used].id = id;
        return queues[used++];
    }
    void add (ParamID id, int32 offset, ParamValue value)
    {
        int32 index = 0;
        queueFor (id).addPoint (offset, value, index);
    }
    int32 PLUGIN_API getParameterCount() override { return int32 (used); }
    IParamValueQueue* PLUGIN_API getParameterData (int32 i) override { return i >= 0 && size_t (i) < used ? &queues[size_t (i)] : nullptr; }
    IParamValueQueue* PLUGIN_API addParameterData (const ParamID& id, int32& index) override
    {
        auto& q = queueFor (id);
        index = int32 (&q - queues.data());
        return &q;
    }
};

struct Events : Unknown<IEventList>
{
    std::vector<Event> list;
    Events() : Unknown (IEventList_iid) {}
    int32 PLUGIN_API getEventCount() override { return int32 (list.size()); }
    tresult PLUGIN_API getEvent (int32 i, Event& e) override
    {
        if (i < 0 || i >= getEventCount()) return kResultFalse;
        e = list[size_t (i)];
        return kResultOk;
    }
    tresult PLUGIN_API addEvent (Event& e) override
    {
        list.push_back (e);
        return kResultOk;
    }
};

struct Memory : Unknown<IBStream>
{
    std::vector<uint8_t> bytes;
    int64 at = 0;
    Memory() : Unknown (IBStream_iid) {}
    tresult PLUGIN_API read (void* data, int32 n, int32* done) override
    {
        const int32 k = int32 (std::min<int64> (n, int64 (bytes.size()) - at));
        if (k > 0) std::memcpy (data, bytes.data() + at, size_t (k));
        at += std::max (k, 0);
        if (done) *done = std::max (k, 0);
        return kResultOk;
    }
    tresult PLUGIN_API write (void* data, int32 n, int32* done) override
    {
        if (at + n > int64 (bytes.size())) bytes.resize (size_t (at + n));
        std::memcpy (bytes.data() + at, data, size_t (n));
        at += n;
        if (done) *done = n;
        return kResultOk;
    }
    tresult PLUGIN_API seek (int64 pos, int32 mode, int64* result) override
    {
        at = mode == kIBSeekSet ? pos : mode == kIBSeekCur ? at + pos : int64 (bytes.size()) + pos;
        if (result) *result = at;
        return kResultOk;
    }
    tresult PLUGIN_API tell (int64* pos) override
    {
        *pos = at;
        return kResultOk;
    }
};

IPluginFactory* vstFactory = nullptr;

template <typename T>
T* query (FUnknown* object, const TUID iid)
{
    void* out = nullptr;
    return object->queryInterface (iid, &out) == kResultOk ? static_cast<T*> (out) : nullptr;
}

struct VstSynth
{
    Host host;
    Handler handler;
    IComponent* component = nullptr;
    IAudioProcessor* processor = nullptr;
    IEditController* controller = nullptr;
    IMidiMapping* midi = nullptr;
    std::map<std::string, ParameterInfo> byName;
    Changes changes, outChanges;
    Events events, outEvents;

    explicit VstSynth (bool activate = true)
    {
        PClassInfo info {};
        CHECK (vstFactory->countClasses() == 1 && vstFactory->getClassInfo (0, &info) == kResultOk);
        CHECK (std::strcmp (info.category, kVstAudioEffectClass) == 0);
        CHECK (vstFactory->createInstance (info.cid, IComponent_iid, reinterpret_cast<void**> (&component)) == kResultOk && component);
        CHECK (component->initialize (&host) == kResultOk);
        processor = query<IAudioProcessor> (component, IAudioProcessor_iid);
        controller = query<IEditController> (component, IEditController_iid);
        midi = query<IMidiMapping> (component, IMidiMapping_iid);
        CHECK (processor && controller && midi);
        CHECK (controller->setComponentHandler (&handler) == kResultOk);
        for (int32 i = 0; i < controller->getParameterCount(); ++i)
        {
            ParameterInfo p {};
            CHECK (controller->getParameterInfo (i, p) == kResultOk);
            std::string name;
            for (int c = 0; c < 128 && p.title[c]; ++c) name += char (p.title[c]);
            byName.emplace (name, p);
        }
        if (activate) start();
    }
    void start (double sampleRate = rate)
    {
        SpeakerArrangement stereo = SpeakerArr::kStereo;
        CHECK (processor->setBusArrangements (nullptr, 0, &stereo, 1) == kResultOk);
        ProcessSetup setup { kRealtime, kSample32, maxBlock, sampleRate };
        CHECK (processor->setupProcessing (setup) == kResultOk);
        CHECK (component->activateBus (kAudio, kOutput, 0, true) == kResultOk);
        CHECK (component->activateBus (kEvent, kInput, 0, true) == kResultOk);
        CHECK (component->setActive (true) == kResultOk && processor->setProcessing (true) == kResultOk);
    }
    ~VstSynth()
    {
        processor->setProcessing (false);
        component->setActive (false);
        // Whatever a check did, the host never saw a begin for an edit already open, an end for none, or a value
        // outside its edit.
        if (handler.nested || handler.stray || handler.outside)
            std::fprintf (stderr, "the host saw %d nested begins, %d stray ends and %d values outside an edit\n",
                          handler.nested, handler.stray, handler.outside);
        CHECK (!handler.nested && !handler.stray && !handler.outside);
        midi->release();
        controller->release();
        processor->release();
        CHECK (component->terminate() == kResultOk);
        component->release();
    }
    ParamID controllerId (int number, int channel = 0)
    {
        ParamID id = kNoParamId;
        CHECK (midi->getMidiControllerAssignment (0, int16 (channel), CtrlNumber (number), id) == kResultTrue);
        return id;
    }
};

struct VstPoint
{
    ParamID id;
    int32 offset;
    double value;
};

// One VST3 block: points, notes, a transport (null: no ProcessContext), the output into `left` / `right`. The
// output buffers arrive flagged as `flags` says, and must leave unflagged.
void processVst (VstSynth& synth, int frames, const std::vector<VstPoint>& points, const std::vector<Event>& notes,
                 const ProcessContext* context, float* left = nullptr, float* right = nullptr, uint64 flags = 0)
{
    static std::vector<float> scratchL (maxBlock), scratchR (maxBlock);
    synth.changes.clear();
    synth.outChanges.clear();
    synth.events.list = notes;
    synth.outEvents.list.clear();
    for (const auto& p : points) synth.changes.add (p.id, p.offset, p.value);
    float* channels[2] { left ? left : scratchL.data(), right ? right : scratchR.data() };
    AudioBusBuffers bus {};
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    bus.silenceFlags = flags;
    ProcessData data {};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = frames;
    data.numOutputs = frames > 0 ? 1 : 0;
    data.outputs = frames > 0 ? &bus : nullptr;
    data.inputParameterChanges = &synth.changes;
    data.outputParameterChanges = &synth.outChanges;
    data.inputEvents = &synth.events;
    data.outputEvents = &synth.outEvents;
    data.processContext = const_cast<ProcessContext*> (context);
    CHECK (synth.processor->process (data) == kResultOk);
    CHECK (frames == 0 || bus.silenceFlags == 0);
}

ProcessContext vstContext (const Place& place)
{
    ProcessContext context {};
    context.state = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid | (place.playing ? ProcessContext::kPlaying : 0)
                    | (barOnly ? ProcessContext::kBarPositionValid : ProcessContext::kProjectTimeMusicValid)
                    | (place.looping ? ProcessContext::kCycleActive | ProcessContext::kCycleValid : 0);
    context.sampleRate = rate;
    context.projectTimeSamples = place.projectSamples;
    context.projectTimeMusic = place.beats;
    context.barPositionMusic = std::floor (place.beats / 4.0) * 4.0;
    context.cycleStartMusic = loopStart;
    context.cycleEndMusic = loopEnd;
    context.tempo = place.tempo;
    context.timeSigNumerator = 4;
    context.timeSigDenominator = 4;
    return context;
}

Event vstNote (bool on, int32 offset, int key, float velocity, int32 id)
{
    Event e {};
    e.busIndex = 0;
    e.sampleOffset = offset;
    if (on)
    {
        e.type = Event::kNoteOnEvent;
        e.noteOn = { 0, int16 (key), 0.0f, velocity, 0, id };
    }
    else
    {
        e.type = Event::kNoteOffEvent;
        e.noteOff = { 0, int16 (key), velocity, id, 0.0f };
    }
    return e;
}

void renderVst (VstSynth& synth, ClapSynth& names, const std::vector<Action>& actions, int begin, int end, int block, Render& out)
{
    const ParamID bendId = synth.controllerId (kPitchBend);
    size_t next = 0;
    while (next < actions.size() && actions[next].frame < begin) ++next;
    for (int start = begin; start < end; start += block)
    {
        const int frames = std::min (block, end - start);
        std::vector<VstPoint> points;
        std::vector<Event> notes;
        for (; next < actions.size() && actions[next].frame < start + frames; ++next)
        {
            const auto& a = actions[next];
            const int32 offset = a.frame - start;
            switch (a.kind)
            {
                case Action::noteOn:
                case Action::noteOff:
                    notes.push_back (vstNote (a.kind == Action::noteOn, offset, a.key, a.velocity, a.noteId));
                    break;
                case Action::param:
                    points.push_back ({ ParamID (a.id), offset, a.normalized });
                    break;
                case Action::cc:
                    points.push_back ({ synth.controllerId (a.controller, a.channel), offset, ccNormalized (a.value) });
                    break;
                case Action::bend:
                    points.push_back ({ bendId, offset, bendNormalized (a.value) });
                    break;
            }
        }
        const auto context = vstContext (placeAt (start));
        processVst (synth, frames, points, notes, &context, out.left.data() + start, out.right.data() + start);
        for (size_t i = 0; i < synth.outChanges.used; ++i)
        {
            const auto& q = synth.outChanges.queues[i];
            const auto& p = names.byId (q.id);
            for (const auto& [offset, value] : q.points)
                out.reported.push_back ({ start + offset, p.id, plainOf (p, value) });
        }
    }
}

std::vector<uint8_t> saveVst (VstSynth& synth)
{
    Memory m;
    CHECK (synth.component->getState (&m) == kResultOk);
    return m.bytes;
}

void loadVst (VstSynth& synth, const std::vector<uint8_t>& bytes)
{
    Memory m;
    m.bytes = bytes;
    CHECK (synth.component->setState (&m) == kResultOk);
}

// Where two renders first part, or -1.
long firstDifference (const Render& a, const Render& b)
{
    for (size_t i = 0; i < a.left.size(); ++i)
        if (std::memcmp (&a.left[i], &b.left[i], sizeof (float)) != 0 || std::memcmp (&a.right[i], &b.right[i], sizeof (float)) != 0)
            return long (i);
    return -1;
}

void sameReports (std::vector<Reported> a, std::vector<Reported> b, const char* what)
{
    auto order = [] (const Reported& x, const Reported& y) { return x.frame != y.frame ? x.frame < y.frame : x.id < y.id; };
    std::stable_sort (a.begin(), a.end(), order);
    std::stable_sort (b.begin(), b.end(), order);
    if (a == b) return;
    std::fprintf (stderr, "%s: the plug-in's reported values differ (%zu against %zu)\n", what, a.size(), b.size());
    for (size_t i = 0; i < std::max (a.size(), b.size()); ++i)
    {
        if (i < a.size() && i < b.size() && a[i] == b[i]) continue;
        if (i < a.size()) std::fprintf (stderr, "  CLAP %d id %u = %.9g\n", a[i].frame, unsigned (a[i].id), a[i].value);
        if (i < b.size()) std::fprintf (stderr, "  VST3 %d id %u = %.9g\n", b[i].frame, unsigned (b[i].id), b[i].value);
        break;
    }
    std::exit (1);
}

double peak (const Render& r, size_t from = 0, size_t to = ~size_t (0))
{
    float m = 0.0f;
    for (size_t i = from; i < std::min (to, r.left.size()); ++i) m = std::max (m, std::fabs (r.left[i]));
    return m;
}

// --- The panel ---------------------------------------------------------------------------------------------------
// Points on the 960 x 648 panel, as tests/host_test.cpp aims at it (its coordinates times 1.5).

using Mouse = std::function<void (int kind, float x, float y)>;

struct Spot { float x, y; };
constexpr Spot motionPad { 384 * 1.5f, 136 * 1.5f }, learnButton { 465 * 1.5f, 33 * 1.5f },
               motionX { 467 * 1.5f, 89 * 1.5f }, presetNext { 624 * 1.5f, 14 * 1.5f };

void click (const Mouse& mouse, Spot s)
{
    mouse (0, s.x, s.y);
    mouse (2, s.x, s.y);
}

// Across the Motion pad (X by Y) in `moves` mouse moves.
void dragPad (const Mouse& mouse, int moves)
{
    mouse (0, motionPad.x, motionPad.y);
    for (int i = 1; i <= moves; ++i)
    {
        const float t = float (i % 200) / 200.0f;
        mouse (1, motionPad.x - 40 + 80 * t, motionPad.y + 40 - 80 * t);
    }
    mouse (2, motionPad.x + 54, motionPad.y - 54);
}

void* loadLibrary (const char* path, const char* symbol, bool data)
{
#ifdef _WIN32
    (void) data;
    const auto library = LoadLibraryA (path);
    CHECK (library);
    if (std::strcmp (symbol, "GetPluginFactory") == 0)
    {
        const auto init = reinterpret_cast<bool (PLUGIN_API*)()> (GetProcAddress (library, "InitDll"));
        CHECK (init && init());
    }
    return reinterpret_cast<void*> (GetProcAddress (library, symbol));
#else
    const auto url = CFURLCreateFromFileSystemRepresentation (nullptr, reinterpret_cast<const UInt8*> (path), CFIndex (std::strlen (path)), true);
    CHECK (url);
    const auto bundle = CFBundleCreate (nullptr, url);
    CFRelease (url);
    CHECK (bundle && CFBundleLoadExecutable (bundle));
    const auto key = CFStringCreateWithCString (nullptr, symbol, kCFStringEncodingUTF8);
    void* address = data ? CFBundleGetDataPointerForName (bundle, key) : CFBundleGetFunctionPointerForName (bundle, key);
    CFRelease (key);
    if (std::strcmp (symbol, "GetPluginFactory") == 0)
    {
        const auto entry = reinterpret_cast<bool (*) (CFBundleRef)> (CFBundleGetFunctionPointerForName (bundle, CFSTR ("bundleEntry")));
        CHECK (entry && entry (bundle));
    }
    return address;
#endif
}

std::string utf8 (const char16* s)
{
    std::string out;
    for (int c = 0; c < 128 && s[c]; ++c) out += char (s[c]);
    return out;
}

// The program list: waits for the adapter's preset scan (it is published on the main thread's idle tick).
ProgramListInfo programList (IUnitInfo* units)
{
    ProgramListInfo list {};
    UnitInfo root {};
    CHECK (units->getUnitInfo (0, root) == kResultOk && root.id == kRootUnitId);
    for (int tries = 0; tries < 200; ++tries)
    {
        pumpMainThread (0.02);
        for (int32 i = 0; i < units->getProgramListCount(); ++i)
            if (units->getProgramListInfo (i, list) == kResultOk && list.id == root.programListId && list.programCount > 0)
                return list;
    }
    CHECK (false);
    return list;
}

bool becomes (VstSynth& vst, const std::vector<uint8_t>& state)
{
    for (int tries = 0; tries < 100; ++tries)
    {
        pumpMainThread (0.02);
        if (saveVst (vst) == state) return true;
    }
    const auto now = saveVst (vst);
    std::fprintf (stderr, "state: %zu bytes, wanted %zu\n", now.size(), state.size());
    for (const auto& [id, value] : vst.handler.edits) std::fprintf (stderr, "  edit %u = %.4f\n", unsigned (id), value);
    for (size_t i = 0; i < std::min (now.size(), state.size()); ++i)
        if (now[i] != state[i])
        {
            std::fprintf (stderr, "  first difference at byte %zu\n", i);
            break;
        }
    return false;
}

// --- MIDI checks -------------------------------------------------------------------------------------------------

// A short script of actions through one CLAP instance, from a state, at one block size; transport playing from beat
// `from` at `bpm` when `play` is set.
Render clapScript (const std::vector<uint8_t>& state, const std::vector<Action>& script, int frames, int block,
                   bool play = false, double from = 0.0, double bpm = 120.0)
{
    Render out = blank (frames);
    ClapSynth clap;
    loadClap (clap, state);
    size_t next = 0;
    for (int start = 0; start < frames; start += block)
    {
        const int n = std::min (block, frames - start);
        ClapEvents events;
        std::vector<const Action*> notes, points;
        for (; next < script.size() && script[next].frame < start + n; ++next)
            (script[next].kind == Action::noteOn || script[next].kind == Action::noteOff ? notes : points).push_back (&script[next]);
        size_t a = 0, b = 0;
        while (a < notes.size() || b < points.size())
        {
            const Action* x = (b < points.size() && (a == notes.size() || points[b]->frame <= notes[a]->frame)) ? points[b++] : notes[a++];
            addClapAction (clap, events, *x, uint32_t (x->frame - start));
        }
        const auto transport = clapTransport ({ play, false, from + start / rate * bpm / 60.0, bpm, int64_t (start) });
        processClap (clap, events, start, n, &transport, out.left.data() + start, out.right.data() + start, nullptr);
    }
    return out;
}

Render vstScript (const std::vector<uint8_t>& state, const std::vector<Action>& script, int frames, int block,
                  bool play = false, double from = 0.0, double bpm = 120.0)
{
    Render out = blank (frames);
    ClapSynth names;
    VstSynth vst;
    loadVst (vst, state);
    size_t next = 0;
    for (int start = 0; start < frames; start += block)
    {
        const int n = std::min (block, frames - start);
        std::vector<VstPoint> points;
        std::vector<Event> notes;
        for (; next < script.size() && script[next].frame < start + n; ++next)
        {
            const auto& a = script[next];
            const int32 offset = a.frame - start;
            if (a.kind == Action::noteOn || a.kind == Action::noteOff)
                notes.push_back (vstNote (a.kind == Action::noteOn, offset, a.key, a.velocity, a.noteId));
            else if (a.kind == Action::param)
                points.push_back ({ ParamID (a.id), offset, a.normalized });
            else if (a.kind == Action::cc)
                points.push_back ({ vst.controllerId (a.controller, a.channel), offset, ccNormalized (a.value) });
            else
                points.push_back ({ vst.controllerId (kPitchBend), offset, bendNormalized (a.value) });
        }
        const auto context = vstContext ({ play, false, from + start / rate * bpm / 60.0, bpm, int64_t (start) });
        processVst (vst, n, points, notes, &context, out.left.data() + start, out.right.data() + start);
    }
    return out;
}

Action noteAt (int frame, bool on, int key, int32_t id = -1, float velocity = 0.7f)
{
    Action a { on ? Action::noteOn : Action::noteOff, frame };
    a.key = key, a.noteId = id, a.velocity = on ? velocity : 0.0f;
    return a;
}
Action ccAt (int frame, int cc, int value)
{
    Action a { Action::cc, frame };
    a.controller = cc, a.value = value;
    return a;
}
Action bendAt (int frame, int value)
{
    Action a { Action::bend, frame };
    a.value = value;
    return a;
}

double rms (const Render& r, size_t from, size_t to)
{
    double sum = 0.0;
    for (size_t i = from; i < to; ++i) sum += double (r.left[i]) * r.left[i];
    return std::sqrt (sum / double (to - from));
}

} // namespace

std::string sections;
bool section (const char* name)
{
    if (sections.empty()) return true;
    return ("," + sections + ",").find (std::string (",") + name + ",") != std::string::npos;
}

int main (int argc, char** argv)
{
    CHECK (argc == 3 || argc == 4);
    if (argc == 4) sections = argv[3];
    clapEntry = static_cast<const clap_plugin_entry_t*> (loadLibrary (argv[1], "clap_entry", true));
    CHECK (clapEntry && clapEntry->init (argv[1]));
    const auto getFactory = reinterpret_cast<IPluginFactory* (PLUGIN_API*)()> (loadLibrary (argv[2], "GetPluginFactory", false));
    CHECK (getFactory);
    vstFactory = getFactory();
    CHECK (vstFactory);

    std::vector<uint8_t> initState;
    std::vector<Action> actions;
    ClapParam smooth {}; // a continuous sound parameter, to set in a saved state
    {
        ClapSynth clap;
        initState = saveClap (clap);
        actions = performance (clap.list);
        smooth = soundParams (clap.list, false)[0];
    }
    auto plainAt = [&] (double normalized) { return float (smooth.min + normalized * (smooth.max - smooth.min)); };
    constexpr clap_id motionXId = 57, motionYId = 58;

    // 1. The class a project names, and the parameters a host lists: the CLAP's, by the same ids, ranges, steps and
    //    defaults. Projects refer to the class id: it never changes.
    if (section ("1"))
    {
        auto* factory2 = query<IPluginFactory2> (vstFactory, IPluginFactory2_iid);
        CHECK (factory2);
        PClassInfo2 info {};
        CHECK (factory2->getClassInfo2 (0, &info) == kResultOk);
        char cid[33] {};
        FUID::fromTUID (info.cid).toString (cid);
        CHECK (std::string (cid) == "7DC0CCB2B3D95C6E9F43BB31D305A4FE");
        CHECK (std::string (info.subCategories) == "Instrument|Synth");
        CHECK (std::string (info.name) == "hdslave Reverie" && std::string (info.vendor) == "hdslave");
        factory2->release();

        ClapSynth clap;
        VstSynth vst (false);
        for (const auto& p : clap.list)
        {
            bool found = false;
            for (const auto& [name, param] : vst.byName)
                if (param.id == p.id)
                {
                    found = true;
                    CHECK (param.stepCount == (p.stepped() ? int32 (p.max - p.min) : 0));
                    CHECK (std::fabs (param.defaultNormalizedValue - (p.def - p.min) / (p.max - p.min)) < 1.0e-12);
                    CHECK (bool (param.flags & ParameterInfo::kCanAutomate) == bool (p.flags & CLAP_PARAM_IS_AUTOMATABLE));
                }
            CHECK (found);
        }
        for (int16 channel = 0; channel < 16; ++channel)
            for (CtrlNumber c : { CtrlNumber (kCtrlModWheel), CtrlNumber (kPitchBend), CtrlNumber (kCtrlSustainOnOff), CtrlNumber (kCtrlAllNotesOff) })
            {
                ParamID id = kNoParamId;
                CHECK (vst.midi->getMidiControllerAssignment (0, channel, c, id) == kResultTrue && id != kNoParamId);
            }
        ParamID id = 0;
        CHECK (vst.midi->getMidiControllerAssignment (0, 16, kCtrlModWheel, id) == kResultFalse);
        CHECK (std::fabs (vst.controller->getParamNormalized (vst.controllerId (kPitchBend)) - 8192.0 / 16383.0) < 1.0e-12);
        std::printf ("ok  class 7DC0CCB2B3D95C6E9F43BB31D305A4FE, Instrument|Synth; %zu parameters match the CLAP's\n", clap.list.size());
    }

    // 2. One performance, both formats, block sizes from one sample to 4,000.
    Render reference = blank (total);
    if (section ("2"))
    {
        ClapSynth clap;
        renderClap (clap, actions, 0, total, 128, reference);
        CHECK (peak (reference) > 0.02);
        CHECK (peak (reference, 133000, 138000) > 0.01); // the pad on All Notes Off's sample plays
    }
    for (int block : { 1, 75, 128, 480, 1000, 4000 })
        if (section ("2"))
        {
            Render clapRender = blank (total), vstRender = blank (total);
            {
                ClapSynth clap;
                renderClap (clap, actions, 0, total, block, clapRender);
            }
            {
                ClapSynth names;
                VstSynth vst;
                renderVst (vst, names, actions, 0, total, block, vstRender);
            }
            const long clapAt = firstDifference (reference, clapRender), vstAt = firstDifference (clapRender, vstRender);
            if (clapAt >= 0) std::fprintf (stderr, "the CLAP at %d-sample blocks parts from 128 at sample %ld\n", block, clapAt);
            if (vstAt >= 0) std::fprintf (stderr, "the VST3 at %d-sample blocks parts from the CLAP at sample %ld\n", block, vstAt);
            CHECK (clapAt < 0 && vstAt < 0);
            sameReports (clapRender.reported, vstRender.reported, "reported values");
            std::printf ("ok  %4d-sample blocks: VST3 = CLAP, %d samples\n", block, total);
        }

    if (section ("strum"))
    {
        constexpr int end = second / 2;
        constexpr int padUp = second / 100 + 3;
        constexpr int nextNote = second * 80 / 1000 - 16; // the second voice starts one control tick early
        ClapSynth params;
        auto point = [&] (const char* name, const char* display) {
            const auto& p = params.named (name);
            double value = 0;
            CHECK (params.params->text_to_value (params.plugin, p.id, display, &value));
            Action a { Action::param, 0 };
            a.id = p.id;
            a.normalized = (value - p.min) / (p.max - p.min);
            return a;
        };
        auto play = [&] (const char* release, Action stop, const char* latch = "0", const char* humanize = "0") {
            Action on { Action::noteOn, 0 };
            on.key = 36;
            on.velocity = 0.8f;
            if (stop.kind == Action::noteOff) stop.key = on.key;
            const std::vector<Action> notes {
                point ("Strum", "80 ms"), point ("Humanize", humanize), point ("Attack", "0 ms"),
                point ("Release", release), point ("Latch", latch),
                point ("Ensemble", "0"), point ("Delay", "0"), point ("Reverb", "0"),
                on, stop
            };
            Render clapAudio = blank (end), vstAudio = blank (end);
            ClapSynth clap;
            VstSynth vst;
            renderClap (clap, notes, 0, end, 75, clapAudio);
            renderVst (vst, params, notes, 0, end, 128, vstAudio);
            CHECK (firstDifference (clapAudio, vstAudio) < 0);
            return clapAudio;
        };
        const Action off { Action::noteOff, padUp };
        const auto shortTail = play ("20 ms", off);
        CHECK (peak (shortTail, padUp, padUp + 256) > 0.001);
        CHECK (peak (shortTail, nextNote) == 0.0);
        for (const char* humanize : { "0", "100" })
        {
            const auto sameFrameTap = play ("20 ms", { Action::noteOff, 0 }, "0", humanize);
            CHECK (peak (sameFrameTap, 0, nextNote) > 0.001 && peak (sameFrameTap, nextNote) == 0.0);
        }

        // Let go on the frame it struck, the chord sounds as one let go a tick later: the waiting notes follow the first.
        const auto tap = play ("180 ms", { Action::noteOff, 0 });
        CHECK (firstDifference (tap, play ("180 ms", { Action::noteOff, 16 })) < 0);
        CHECK (peak (tap, nextNote) > 0.001);

        const auto longTail = play ("180 ms", off);
        Action cancelPending { Action::cc, padUp };
        cancelPending.controller = 123;
        const auto firstVoiceOnly = play ("180 ms", cancelPending);
        // The two tails are identical until the next note joins. They fall silent on the same release.
        CHECK (firstDifference (longTail, firstVoiceOnly) == nextNote + 1);
        CHECK (peak (longTail, second * 260 / 1000) == 0.0);
        const auto held = play ("180 ms", { Action::noteOff, end });
        CHECK (peak (held, nextNote) > peak (longTail, nextNote) * 8.0);
        CHECK (firstDifference (held, play ("180 ms", off, "1")) < 0);
        std::puts ("ok  strum follows the gate and shares the chord release in CLAP and VST3");
    }

    // The bar alone, no song position.
    if (section ("2b"))
    {
        barOnly = true;
        Render clapRender = blank (2 * second), vstRender = blank (2 * second);
        {
            ClapSynth clap;
            renderClap (clap, actions, 0, 2 * second, 480, clapRender);
        }
        {
            ClapSynth names;
            VstSynth vst;
            renderVst (vst, names, actions, 0, 2 * second, 480, vstRender);
        }
        barOnly = false;
        CHECK (peak (clapRender) > 0.02 && firstDifference (clapRender, vstRender) < 0);
        std::printf ("ok  a host's bar position without its song position: VST3 = CLAP\n");
    }

    // 3. States cross between the formats.
    if (section ("3"))
    {
        ClapSynth clap;
        VstSynth vst;
        Render a = blank (total), b = blank (total);
        renderClap (clap, actions, 0, 2 * second, 256, a);
        renderVst (vst, clap, actions, 0, 2 * second, 256, b);
        const auto clapState = saveClap (clap), vstState = saveVst (vst);
        CHECK (!clapState.empty() && clapState == vstState);
        ClapSynth clap2;
        VstSynth vst2;
        loadClap (clap2, vstState);
        loadVst (vst2, clapState);
        Render c = blank (total), d = blank (total);
        renderClap (clap2, actions, 2 * second, total, 256, c);
        renderVst (vst2, clap2, actions, 2 * second, total, 256, d);
        CHECK (firstDifference (c, d) < 0);
        CHECK (saveClap (clap2) == saveVst (vst2));
        std::printf ("ok  a %zu-byte state crosses between CLAP and VST3 both ways, the same sound after\n", clapState.size());
    }

    // 3b. A project the host opens: the adapter brings the host's copy of every value up to date inside setState, so
    //     nothing follows the load, processing or not: no parameter restart (the CLAP build's rescan after a state
    //     load is for CLAP hosts) and no dirty project.
    if (section ("3b"))
    {
        auto project = initState;
        ClapParam moved {};
        {
            ClapSynth clap;
            for (const auto& p : clap.list)
                if (!p.stepped() && p.max > p.min)
                {
                    moved = p;
                    break;
                }
        }
        CHECK (moved.max > moved.min);
        setValue (project, moved.id, float (moved.min + 0.37 * (moved.max - moved.min)));
        for (const bool active : { false, true })
        {
            VstSynth vst (active);
            auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
            programList (units); // the preset list is complete, and its own restart has gone out
            units->release();
            pumpMainThread (0.2);
            const int restarts = vst.handler.restarts, dirty = vst.handler.dirty;
            loadVst (vst, project);
            CHECK (std::fabs (vst.controller->getParamNormalized (moved.id) - 0.37) < 1.0e-6);
            for (int i = 0; i < 10; ++i)
            {
                if (active) processVst (vst, 512, {}, {}, nullptr);
                pumpMainThread (0.03);
            }
            CHECK (vst.handler.restarts == restarts && vst.handler.dirty == dirty);
        }
        std::printf ("ok  a project the host opens: its values in the host's copy at once, then no restart and no dirty project\n");
        // The tail for a bounce follows Delay and Reverb, and turning them is no restart, which could cut the sound.
        VstSynth vst;
        const ParamID delay = vst.byName.at ("Delay").id, reverb = vst.byName.at ("Reverb").id;
        const auto tail = [&] (double d, double r) {
            for (int i = 0; i < 4; ++i) processVst (vst, 512, { { delay, 0, d }, { reverb, 0, r } }, {}, nullptr), pumpMainThread (0.03);
            return vst.processor->getTailSamples();
        };
        const uint32 none = tail (0.0, 0.0);
        const int restarts = vst.handler.restarts;
        const uint32 some = tail (0.5, 0.0), both = tail (0.5, 0.5);
        CHECK (none == kNoTail && some > uint32 (rate / 4) && both > some && both < kInfiniteTail);
        CHECK (tail (0.0, 0.0) == kNoTail && vst.handler.restarts == restarts);
        std::printf ("ok  the tail: %u samples with Delay, %u with Reverb too, none without them, and no restart\n", some, both);
    }

    // 4. The factory presets as a host's program list; a pick loads; a project's state is kept over the selector the
    //    host sends with it, and a host that sends the selector only when the user picks gets that first pick.
    if (section ("4"))
    {
        std::vector<uint8_t> breathState;
        {
            ClapSynth clap;
            CHECK (clap.presets->from_location (clap.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "breath-of-angels"));
            breathState = saveClap (clap);
        }
        auto project = initState;
        setValue (project, smooth.id, plainAt (0.123));
        for (int round = 0; round < 3; ++round)
        {
            VstSynth vst;
            auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
            CHECK (units);
            const auto list = programList (units);
            CHECK (list.programCount == 25);
            String128 name {};
            CHECK (units->getProgramName (list.id, 1, name) == kResultOk && utf8 (name) == "Breath of Angels");
            const double breath = 1.0 / (list.programCount - 1);
            if (round == 0)
            {
                processVst (vst, 512, { { ParamID (list.id), 0, breath } }, {}, nullptr);
                CHECK (becomes (vst, breathState));
            }
            else if (round == 1)
            {
                loadVst (vst, project);
                for (int b = 0; b < 4; ++b)
                {
                    processVst (vst, 512, { { ParamID (list.id), 0, breath } }, {}, nullptr);
                    pumpMainThread (0.05);
                }
                CHECK (saveVst (vst) == project);
            }
            else
            {
                loadVst (vst, project);
                for (int b = 0; b < 200; ++b) processVst (vst, 512, {}, {}, nullptr);
                processVst (vst, 512, { { ParamID (list.id), 0, breath } }, {}, nullptr);
                CHECK (becomes (vst, breathState));
            }
            units->release();
        }
        std::printf ("ok  25 presets; a pick loads; a project's state is kept; the first pick after it loads\n");
    }

    // 4b. The adopt window is two seconds of audio at any block size and sample rate: a host processing 32-sample
    //     blocks that first sends the project's selector a second after the load has it adopted, and one that sends it
    //     after more than two seconds has it loaded. So does a host that loads the project before it sets up
    //     processing at 96 kHz and sends the selector 1.5 s of audio later.
    if (section ("4b"))
    {
        std::vector<uint8_t> breathState;
        {
            ClapSynth clap;
            CHECK (clap.presets->from_location (clap.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "breath-of-angels"));
            breathState = saveClap (clap);
        }
        auto project = initState;
        setValue (project, smooth.id, plainAt (0.123));
        for (const double seconds : { 1.0, 2.1 })
        {
            VstSynth vst;
            auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
            const auto list = programList (units);
            loadVst (vst, project);
            for (int b = 0; b < int (seconds * 48000 / 32); ++b) processVst (vst, 32, {}, {}, nullptr);
            processVst (vst, 32, { { ParamID (list.id), 0, 1.0 / (list.programCount - 1) } }, {}, nullptr);
            if (seconds < 2.0)
            {
                for (int b = 0; b < 10; ++b) pumpMainThread (0.02), processVst (vst, 32, {}, {}, nullptr);
                CHECK (saveVst (vst) == project);
            }
            else
                CHECK (becomes (vst, breathState));
            units->release();
        }
        {
            VstSynth vst (false);
            auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
            const auto list = programList (units);
            loadVst (vst, project);
            vst.start (96000.0);
            for (int b = 0; b < int (1.5 * 96000.0 / 32); ++b) processVst (vst, 32, {}, {}, nullptr);
            processVst (vst, 32, { { ParamID (list.id), 0, 1.0 / (list.programCount - 1) } }, {}, nullptr);
            for (int b = 0; b < 10; ++b) pumpMainThread (0.02), processVst (vst, 32, {}, {}, nullptr);
            CHECK (saveVst (vst) == project);
            units->release();
        }
        std::printf ("ok  the selector after a state load is adopted for two seconds of audio at 32-sample blocks and 96 kHz, then loads\n");
    }

    // 5. Zero-sample calls. Processing, the notes and controllers in one reach the instrument as in the CLAP, which
    //    hears them at the next block's start. Not processing, a parameter value is taken.
    if (section ("5"))
    {
        ClapSynth clap;
        VstSynth vst;
        Render a = blank (16 * 512), b = blank (16 * 512);
        for (int k = 0; k < 16; ++k)
        {
            ClapEvents events;
            std::vector<Event> notes;
            if (k == 0) addClapAction (clap, events, noteAt (0, true, 36, 1, 0.8f), 0), notes.push_back (vstNote (true, 0, 36, 0.8f, 1));
            if (k == 3) addClapAction (clap, events, bendAt (0, 12000), 0);
            if (k == 4) addClapAction (clap, events, ccAt (0, 1, 100), 0);
            if (k == 6) addClapAction (clap, events, noteAt (0, false, 36, 1), 0);
            if (k == 8) addClapAction (clap, events, noteAt (0, true, 40, 2, 0.7f), 0);
            if (k == 12) addClapAction (clap, events, ccAt (0, 123, 0), 0);
            if (k == 3) processVst (vst, 0, { { vst.controllerId (kPitchBend), 0, bendNormalized (12000) } }, {}, nullptr);
            if (k == 4) processVst (vst, 0, { { vst.controllerId (kCtrlModWheel), 0, ccNormalized (100) } }, {}, nullptr);
            if (k == 6) processVst (vst, 0, {}, { vstNote (false, 0, 36, 0.0f, 1) }, nullptr);
            if (k == 8) processVst (vst, 0, {}, { vstNote (true, 0, 40, 0.7f, 2) }, nullptr);
            if (k == 12) processVst (vst, 0, { { vst.controllerId (kCtrlAllNotesOff), 0, 0.0 } }, {}, nullptr);
            processClap (clap, events, k * 512, 512, nullptr, a.left.data() + k * 512, a.right.data() + k * 512, nullptr);
            processVst (vst, 512, {}, notes, nullptr, b.left.data() + k * 512, b.right.data() + k * 512);
        }
        CHECK (peak (a, 0, 3000) > 0.01 && peak (a, 8 * 512, 12 * 512) > 0.01);
        const long at = firstDifference (a, b);
        if (at >= 0) std::fprintf (stderr, "a zero-sample call parts the VST3 from the CLAP at sample %ld\n", at);
        CHECK (at < 0);
        vst.processor->setProcessing (false);
        processVst (vst, 0, { { ParamID (smooth.id), 0, 0.9 } }, {}, nullptr);
        CHECK (std::fabs (valueIn (saveVst (vst), smooth.id) - plainAt (0.9)) < 1.0e-4f * std::max (1.0, smooth.max - smooth.min));
        vst.processor->setProcessing (true);
        std::printf ("ok  zero-sample calls: notes and controllers while processing as the CLAP hears them, values while not\n");
    }

    // 5b. What a zero-sample call brings comes ahead of the next block's own events at its start, as it is older: a
    //     note-on before the next block's note-off of that key (no stuck note), and All Notes Off before the next
    //     block's note-on (which still plays).
    if (section ("5b"))
    {
        for (int scenario = 0; scenario < 2; ++scenario)
        {
            ClapSynth clap;
            VstSynth vst;
            constexpr int blocks = 40;
            Render a = blank (blocks * 512), b = blank (blocks * 512);
            for (int k = 0; k < blocks; ++k)
            {
                ClapEvents events;
                std::vector<Event> notes;
                if (k == 2 && scenario == 0)
                {
                    addClapAction (clap, events, noteAt (0, true, 40, 2, 0.7f), 0);
                    addClapAction (clap, events, noteAt (0, false, 40, 2), 0);
                    processVst (vst, 0, {}, { vstNote (true, 0, 40, 0.7f, 2) }, nullptr);
                    notes.push_back (vstNote (false, 0, 40, 0.0f, 2));
                }
                if (k == 2 && scenario == 1)
                {
                    addClapAction (clap, events, ccAt (0, 123, 0), 0);
                    addClapAction (clap, events, noteAt (0, true, 36, 1, 0.8f), 0);
                    processVst (vst, 0, { { vst.controllerId (kCtrlAllNotesOff), 0, 0.0 } }, {}, nullptr);
                    notes.push_back (vstNote (true, 0, 36, 0.8f, 1));
                }
                processClap (clap, events, k * 512, 512, nullptr, a.left.data() + k * 512, a.right.data() + k * 512, nullptr);
                processVst (vst, 512, {}, notes, nullptr, b.left.data() + k * 512, b.right.data() + k * 512);
            }
            if (scenario == 1) CHECK (peak (a, 2 * 512, 10 * 512) > 0.01);
            const long at = firstDifference (a, b);
            if (at >= 0)
                std::fprintf (stderr, "5b scenario %d: the VST3 parts from the CLAP at sample %ld (late rms %.5f, CLAP %.5f)\n", scenario,
                              at, rms (b, 30 * 512, 40 * 512), rms (a, 30 * 512, 40 * 512));
            CHECK (at < 0);
        }
        std::printf ("ok  a zero-sample call's notes and controllers come ahead of the next block's\n");
    }

    // 5c. A note a zero-sample call held for the next block does not outlive the end of processing: after the host
    //     stops and starts processing again, nothing plays.
    if (section ("5c"))
    {
        VstSynth vst;
        processVst (vst, 512, {}, {}, nullptr);
        processVst (vst, 0, {}, { vstNote (true, 0, 40, 0.8f, 2) }, nullptr);
        vst.processor->setProcessing (false);
        vst.processor->setProcessing (true);
        Render r = blank (20 * 512);
        for (int k = 0; k < 20; ++k) processVst (vst, 512, {}, {}, nullptr, r.left.data() + k * 512, r.right.data() + k * 512);
        if (peak (r) != 0.0) std::fprintf (stderr, "5c: a held note played after processing restarted (peak %.4f)\n", peak (r));
        CHECK (peak (r) == 0.0);
        std::printf ("ok  a held note ends with processing\n");
    }

    // 5d. Blocks the host calls with samples but no output bus (the adapter flushes them): a note that starts and ends
    //     in them plays nothing later, as before, and the end of a note begun in a real block still ends it.
    if (section ("5d"))
    {
        auto busless = [] (VstSynth& vst, std::vector<Event> notes) {
            vst.changes.clear(), vst.outChanges.clear(), vst.outEvents.list.clear();
            vst.events.list = std::move (notes);
            ProcessData data {};
            data.processMode = kRealtime;
            data.symbolicSampleSize = kSample32;
            data.numSamples = 512;
            data.inputParameterChanges = &vst.changes;
            data.outputParameterChanges = &vst.outChanges;
            data.inputEvents = &vst.events;
            data.outputEvents = &vst.outEvents;
            vst.processor->process (data);
        };
        {
            VstSynth vst;
            for (int k = 0; k < 4; ++k) processVst (vst, 512, {}, {}, nullptr);
            for (int k = 0; k < 20; ++k) busless (vst, { vstNote (true, 0, 36 + k, 0.9f, 100 + k), vstNote (false, 256, 36 + k, 0.0f, 100 + k) });
            Render r = blank (40 * 512);
            for (int k = 0; k < 40; ++k) processVst (vst, 512, {}, {}, nullptr, r.left.data() + k * 512, r.right.data() + k * 512);
            if (peak (r) != 0.0) std::fprintf (stderr, "5d: notes from bus-less blocks played later (peak %.4f)\n", peak (r));
            CHECK (peak (r) == 0.0);
        }
        Render ended = blank (200 * 512), cut = blank (200 * 512);
        for (const bool viaBusless : { false, true })
        {
            VstSynth vst;
            Render& r = viaBusless ? cut : ended;
            for (int k = 0; k < 200; ++k)
            {
                std::vector<Event> notes;
                if (k == 0) notes.push_back (vstNote (true, 0, 48, 0.9f, 7));
                if (k == 20 && viaBusless) busless (vst, { vstNote (false, 0, 48, 0.0f, 7) });
                if (k == 20 && !viaBusless) notes.push_back (vstNote (false, 0, 48, 0.0f, 7));
                processVst (vst, 512, {}, notes, nullptr, r.left.data() + k * 512, r.right.data() + k * 512);
            }
        }
        const long at = firstDifference (ended, cut);
        if (at >= 0) std::fprintf (stderr, "5d: a note ended in a bus-less block parts from one ended in a real block at %ld\n", at);
        CHECK (peak (ended, 0, 20 * 512) > 0.01 && at < 0);
        std::printf ("ok  notes in blocks with no output bus: a note within them stays silent, an end of an earlier note ends it\n");
    }

    // 6. The output is never left flagged silent.
    if (section ("6"))
    {
        VstSynth vst;
        processVst (vst, 256, {}, {}, nullptr, nullptr, nullptr, ~uint64 (0));
        std::printf ("ok  the output's silence flags are cleared\n");
    }

#ifdef __APPLE__
    // 7. The editor: attached, resized, removed, attached again; a second view while the first lives; one attached
    //    without its size asked first.
    if (section ("7"))
    {
        int defaultW = 0, defaultH = 0;
        {
            VstSynth vst;
            IPlugView* view = vst.controller->createView (ViewType::kEditor);
            ViewRect size;
            CHECK (view && view->getSize (&size) == kResultOk);
            defaultW = size.getWidth(), defaultH = size.getHeight();
            CHECK (testVst3View (view));
            IPlugView* again = vst.controller->createView (ViewType::kEditor);
            CHECK (again == view && again->release() >= 1);
            view->release();
        }
        VstSynth other;
        IPlugView* fresh = other.controller->createView (ViewType::kEditor);
        CHECK (fresh && testVst3AttachUnsized (fresh, defaultW, defaultH));
        fresh->release();
        std::printf ("ok  the editor attaches, resizes, leaves the host's window, comes back, and counts its references\n");
    }

    // 8. The editor driven by mouse events, as a VST3 host's window delivers them.
    const Mouse vstMouse = [] (int kind, float x, float y) { panelMouse (kind, x, y); };
    auto withPanel = [] (VstSynth& vst, const std::function<void()>& body) {
        IPlugView* view = vst.controller->createView (ViewType::kEditor);
        CHECK (view && panelOpen (view, panelW, panelH));
        body();
        panelClose (view);
        view->release();
    };
    auto dragMotion = [&] (const Mouse& mouse) {
        mouse (0, motionPad.x, motionPad.y);
        mouse (1, motionPad.x + 54, motionPad.y - 54);
        mouse (2, motionPad.x + 54, motionPad.y - 54);
    };
    // A long drag on Motion while the host's idle tick does not run: more edits than the adapter's queue to the
    // controller holds (8192 events; each move edits both axes).
    auto fillControllerQueue = [&] (VstSynth& vst) {
        for (int batch = 0; batch < 40; ++batch)
        {
            for (int move = 0; move < 128; ++move)
            {
                const float d = move % 2 ? 8.0f : 12.0f;
                vstMouse (1, motionPad.x + d, motionPad.y - d);
            }
            processVst (vst, 128, {}, {}, nullptr);
        }
    };
    // The drag's last move and its release, then blocks and idle ticks until all of it has reached the host.
    auto settleDrag = [&] (VstSynth& vst, float x, float y) {
        vstMouse (1, x, y);
        vstMouse (2, x, y);
        for (int i = 0; i < 10; ++i)
        {
            processVst (vst, 128, {}, {}, nullptr);
            pumpMainThread (0.05);
        }
    };
    // The host's last edit of each Motion axis is the value the plug-in holds (Motion runs from -1 to 1).
    auto lastMotionHeld = [&] (VstSynth& vst) {
        const auto state = saveVst (vst);
        for (const clap_id id : { motionXId, motionYId })
        {
            const auto last = std::find_if (vst.handler.edits.rbegin(), vst.handler.edits.rend(),
                                            [&] (const auto& edit) { return edit.first == ParamID (id); });
            if (last == vst.handler.edits.rend() || std::fabs (last->second - (valueIn (state, id) + 1.0) / 2.0) > 1.0e-6)
                return false;
        }
        return true;
    };
    if (section ("8a"))
    {
        // Inactive (a host that keeps a plug-in inactive while its editor is open): the drag lands at once.
        VstSynth vst (false);
        withPanel (vst, [&] {
            dragMotion (vstMouse);
            pumpMainThread (0.3);
            const auto s = saveVst (vst);
            CHECK (std::fabs (valueIn (s, motionXId) - 0.8f) < 1.0e-3f && std::fabs (valueIn (s, motionYId) - 0.8f) < 1.0e-3f);
            CHECK (vst.handler.begins >= 2 && vst.handler.begins == vst.handler.ends);
        });
        std::printf ("ok  panel edits reach the host while the host keeps the plug-in inactive\n");
    }
    if (section ("8c"))
    {
        // Processing, but the host has stopped calling process (a suspended track): the drag still reaches the host.
        VstSynth vst;
        for (int k = 0; k < 4; ++k) processVst (vst, 256, {}, {}, nullptr);
        withPanel (vst, [&] {
            vst.handler.edits.clear();
            dragMotion (vstMouse);
            pumpMainThread (0.3);
            bool told = false;
            for (const auto& [id, value] : vst.handler.edits) told |= id == motionXId;
            CHECK (told && vst.handler.begins == vst.handler.ends);
        });
        std::printf ("ok  panel edits reach the host when it stops calling process\n");
    }
    if (section ("8d"))
    {
        // More edits than the queue holds before anything takes them: every gesture still ends, the last value is
        // the host's too, and the host's automation of Motion X applies afterwards.
        VstSynth vst (false);
        withPanel (vst, [&] {
            dragPad (vstMouse, 1500);
            vst.start();
            pumpMainThread (0.3);
            processVst (vst, 256, {}, {}, nullptr);
            pumpMainThread (0.3);
            CHECK (vst.handler.begins >= 2 && vst.handler.begins == vst.handler.ends);
            double lastX = -1.0;
            for (const auto& [id, value] : vst.handler.edits)
                if (id == motionXId) lastX = value;
            ClapSynth names;
            const auto& x = names.byId (motionXId);
            CHECK (lastX >= 0.0 && std::fabs (x.min + lastX * (x.max - x.min) - valueIn (saveVst (vst), motionXId)) < 1.0e-3);
            pumpMainThread (1.1);
            processVst (vst, 256, { { motionXId, 0, 0.05 } }, {}, nullptr);
            CHECK (std::fabs (valueIn (saveVst (vst), motionXId) - float (x.min + 0.05 * (x.max - x.min))) < 1.0e-5f);
        });
        std::printf ("ok  an overfull edit queue keeps every gesture balanced and its last value\n");
    }
    if (section ("8f"))
    {
        // A host that hands every user edit back to the processor three blocks after the main-thread tick that sent
        // it. A MIDI-learned CC sweep is no user edit: nothing comes back, and the sound is the CLAP's. A panel
        // drag's late echoes never pull the values back.
        auto run = [&] (bool echo, bool learned, Render& out, int& edits) {
            VstSynth vst;
            auto project = initState;
            setCc (project, 24, motionXId);
            loadVst (vst, project);
            for (int b = 0; b < 200; ++b) processVst (vst, 256, {}, {}, nullptr);
            std::vector<std::vector<VstPoint>> late (4);
            withPanel (vst, [&] {
                const ParamID cc24 = vst.controllerId (24);
                for (int b = 0; b < 240; ++b)
                {
                    std::vector<VstPoint> points;
                    std::vector<Event> notes;
                    if (b == 0) notes.push_back (vstNote (true, 0, 36, 0.8f, 1));
                    if (learned) points.push_back ({ cc24, 64, ccNormalized ((b * 3) % 128) });
                    if (echo)
                        for (const auto& p : late[size_t (b % 4)]) points.push_back (p);
                    late[size_t (b % 4)].clear();
                    if (!learned)
                    {
                        if (b == 20) vstMouse (0, motionPad.x, motionPad.y);
                        if (b > 20 && b < 60) vstMouse (1, motionPad.x + (b - 20) * 1.2f, motionPad.y - (b - 20) * 1.2f);
                        if (b == 60) vstMouse (2, motionPad.x + 48, motionPad.y - 48);
                    }
                    processVst (vst, 256, points, notes, nullptr, out.left.data() + b * 256, out.right.data() + b * 256);
                    pumpMainThread (0.002);
                    for (const auto& [id, value] : vst.handler.edits)
                    {
                        if (id == motionXId) ++edits;
                        late[size_t ((b + 3) % 4)].push_back ({ id, 0, value });
                    }
                    vst.handler.edits.clear();
                }
            });
        };
        Render clapRender = blank (240 * 256);
        {
            ClapSynth clap;
            auto project = initState;
            setCc (project, 24, motionXId);
            loadClap (clap, project);
            for (int b = 0; b < 200; ++b) // the same warm-up as the VST3's
            {
                ClapEvents none;
                processClap (clap, none, 0, 256, nullptr, nullptr, nullptr, nullptr);
            }
            for (int b = 0; b < 240; ++b)
            {
                ClapEvents events;
                if (b == 0) addClapAction (clap, events, noteAt (0, true, 36, 1, 0.8f), 0);
                addClapAction (clap, events, ccAt (0, 24, (b * 3) % 128), 64);
                processClap (clap, events, b * 256, 256, nullptr, clapRender.left.data() + b * 256, clapRender.right.data() + b * 256, nullptr);
            }
        }
        Render learnedEcho = blank (240 * 256);
        int edits = 0;
        run (true, true, learnedEcho, edits);
        const long learnedAt = firstDifference (clapRender, learnedEcho);
        if (learnedAt >= 0 || edits != 0)
            std::fprintf (stderr, "learned CC under an echoing host: %d user edits, parts from the CLAP at sample %ld (peak %.3f)\n",
                          edits, learnedAt, peak (clapRender));
        CHECK (peak (clapRender) > 0.01 && edits == 0 && learnedAt < 0);
        Render quiet = blank (240 * 256), echoed = blank (240 * 256);
        int quietEdits = 0, echoEdits = 0;
        run (false, false, quiet, quietEdits);
        run (true, false, echoed, echoEdits);
        CHECK (quietEdits > 10 && echoEdits == quietEdits);
        const long at = firstDifference (quiet, echoed);
        if (at >= 0) std::fprintf (stderr, "a host's late echoes of a panel drag change the sound from sample %ld\n", at);
        CHECK (at < 0);
        std::printf ("ok  a learned CC sends no user edits; a panel drag's late echoes from the host change nothing\n");
    }
    if (section ("8g"))
    {
        // A preset picked on the panel moves the host's program list. The host hands that value back, as a VST3 host
        // does with an edit, and its user's pick of program 1 then loads it.
        std::vector<uint8_t> breathState;
        {
            ClapSynth clap;
            CHECK (clap.presets->from_location (clap.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "breath-of-angels"));
            breathState = saveClap (clap);
        }
        VstSynth vst;
        auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
        const auto list = programList (units);
        withPanel (vst, [&] {
            vst.handler.edits.clear();
            click (vstMouse, presetNext); // a fresh instance: the first preset, Reverie, which it already holds
            click (vstMouse, presetNext); // then Velvet Nebula
            pumpMainThread (0.2);
            double movedTo = -1.0;
            for (const auto& [id, value] : vst.handler.edits)
                if (id == ParamID (list.id)) movedTo = value;
            CHECK (movedTo >= 0.0 && saveVst (vst) != initState);
            processVst (vst, 256, { { ParamID (list.id), 0, movedTo } }, {}, nullptr); // the host hands the edit back
            processVst (vst, 256, { { ParamID (list.id), 0, 1.0 / (list.programCount - 1) } }, {}, nullptr);
            CHECK (becomes (vst, breathState));
        });
        units->release();
        std::printf ("ok  the panel's preset moves the host's program list, and the host's pick loads its own\n");
    }
    if (section ("8h"))
    {
        // A host that sends the selector in every block (Breath of Angels), and a preset picked on the panel: the
        // blocks before the host follows still carry Breath of Angels, which is no pick and loads nothing over the
        // panel's. Once the host follows, its user's pick of Breath of Angels loads, and so does another program.
        std::vector<uint8_t> breathState;
        {
            ClapSynth clap;
            CHECK (clap.presets->from_location (clap.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "breath-of-angels"));
            breathState = saveClap (clap);
        }
        auto changesFrom = [] (VstSynth& vst, const std::vector<uint8_t>& from) {
            for (int t = 0; t < 100; ++t)
            {
                pumpMainThread (0.02);
                if (saveVst (vst) != from) return true;
            }
            return false;
        };
        VstSynth vst;
        auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
        const auto list = programList (units);
        const double breath = 1.0 / (list.programCount - 1);
        for (int b = 0; b < 4; ++b) processVst (vst, 256, { { ParamID (list.id), 0, breath } }, {}, nullptr), pumpMainThread (0.02);
        CHECK (becomes (vst, breathState));
        withPanel (vst, [&] {
            vst.handler.edits.clear();
            click (vstMouse, presetNext);
            CHECK (changesFrom (vst, breathState));
            pumpMainThread (0.1);
            const auto picked = saveVst (vst);
            double movedTo = -1.0;
            for (const auto& [id, value] : vst.handler.edits)
                if (id == ParamID (list.id)) movedTo = value;
            CHECK (movedTo >= 0.0 && std::fabs (movedTo - breath) > 1.0e-9);
            for (int b = 0; b < 3; ++b) processVst (vst, 256, { { ParamID (list.id), 0, breath } }, {}, nullptr), pumpMainThread (0.05);
            if (saveVst (vst) != picked) std::fprintf (stderr, "8h: the host's earlier program was loaded over the panel's pick\n");
            CHECK (saveVst (vst) == picked);
            for (int b = 0; b < 3; ++b) processVst (vst, 256, { { ParamID (list.id), 0, movedTo } }, {}, nullptr), pumpMainThread (0.05);
            CHECK (saveVst (vst) == picked);
            processVst (vst, 256, { { ParamID (list.id), 0, breath } }, {}, nullptr);
            CHECK (becomes (vst, breathState));
            vst.handler.edits.clear();
            click (vstMouse, presetNext);
            CHECK (changesFrom (vst, breathState));
            pumpMainThread (0.1);
            const auto again = saveVst (vst);
            for (const auto& [id, value] : vst.handler.edits)
                if (id == ParamID (list.id)) movedTo = value;
            processVst (vst, 256, { { ParamID (list.id), 0, movedTo } }, {}, nullptr);
            processVst (vst, 256, { { ParamID (list.id), 0, 0.0 } }, {}, nullptr);
            CHECK (changesFrom (vst, again));
        });
        units->release();
        std::printf ("ok  the host's selector before it follows a panel pick loads nothing over it; its next pick loads\n");
    }
    if (section ("8j"))
    {
        // A host that sends the selector in every block, four blocks behind its own program list, and two presets
        // picked on the panel three blocks apart: the host's lagging values, its own Breath of Angels and then the
        // first pick, load nothing, and the second pick stays. A host that never follows a pick has its own program
        // loaded again after a second.
        std::vector<uint8_t> breathState;
        {
            ClapSynth clap;
            CHECK (clap.presets->from_location (clap.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "breath-of-angels"));
            breathState = saveClap (clap);
        }
        {
            VstSynth vst;
            auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
            const auto list = programList (units);
            double shown = 1.0 / (list.programCount - 1);
            std::vector<double> history;
            auto hostBlock = [&] {
                for (const auto& [id, value] : vst.handler.edits)
                    if (id == ParamID (list.id)) shown = value;
                vst.handler.edits.clear();
                history.push_back (shown);
                processVst (vst, 256, { { ParamID (list.id), 0, history[history.size() > 4 ? history.size() - 5 : 0] } }, {}, nullptr);
                pumpMainThread (0.004);
            };
            for (int b = 0; b < 16; ++b) hostBlock();
            CHECK (becomes (vst, breathState));
            withPanel (vst, [&] {
                click (vstMouse, presetNext);
                pumpMainThread (0.03);
                const auto first = saveVst (vst);
                for (int b = 0; b < 3; ++b) hostBlock();
                click (vstMouse, presetNext);
                pumpMainThread (0.03);
                const auto picked = saveVst (vst);
                CHECK (first != breathState && picked != first && picked != breathState);
                int loads = 0;
                for (int b = 0; b < 200; ++b)
                {
                    hostBlock();
                    loads += saveVst (vst) != picked;
                }
                if (loads) std::fprintf (stderr, "8j: %d blocks did not hold the panel's pick\n", loads);
                CHECK (loads == 0);
            });
            units->release();
        }
        {
            VstSynth vst;
            auto* units = query<IUnitInfo> (vst.component, IUnitInfo_iid);
            const auto list = programList (units);
            const double breath = 1.0 / (list.programCount - 1);
            for (int b = 0; b < 4; ++b) processVst (vst, 256, { { ParamID (list.id), 0, breath } }, {}, nullptr), pumpMainThread (0.02);
            CHECK (becomes (vst, breathState));
            withPanel (vst, [&] {
                click (vstMouse, presetNext);
                pumpMainThread (0.05);
                const auto picked = saveVst (vst);
                CHECK (picked != breathState);
                const auto from = std::chrono::steady_clock::now();
                bool held = true;
                for (double t = 0.0; t < 1.5; t = std::chrono::duration<double> (std::chrono::steady_clock::now() - from).count())
                {
                    processVst (vst, 256, { { ParamID (list.id), 0, breath } }, {}, nullptr);
                    pumpMainThread (0.01);
                    if (t < 0.8) held &= saveVst (vst) == picked;
                }
                CHECK (held && saveVst (vst) == breathState);
            });
            units->release();
        }
        std::printf ("ok  two panel picks under a host that follows late hold; a host that never follows loads its own after a second\n");
    }
    if (section ("8i"))
    {
        // While the host calls process, the editor's edits go out with the next block, never through a flush on the
        // main thread between blocks, which would hold the audio thread up.
        VstSynth vst;
        for (int k = 0; k < 4; ++k) processVst (vst, 256, {}, {}, nullptr);
        withPanel (vst, [&] {
            processVst (vst, 256, {}, {}, nullptr);
            const auto lastBlock = std::chrono::steady_clock::now();
            vst.handler.edits.clear();
            const int beginsBefore = vst.handler.begins;
            dragMotion (vstMouse);
            pumpMainThread (0.05); // five idle ticks
            const double since = std::chrono::duration<double> (std::chrono::steady_clock::now() - lastBlock).count();
            if (since < 0.09)
                CHECK (vst.handler.begins == beginsBefore && vst.handler.edits.empty());
            else
                std::fprintf (stderr, "8i: the drag took %.0f ms; not checked\n", since * 1000.0);
            // The host goes on processing; the edits reach it from the blocks.
            for (int b = 0; b < 100 && vst.handler.edits.empty(); ++b) processVst (vst, 256, {}, {}, nullptr), pumpMainThread (0.01);
            CHECK (vst.handler.begins > beginsBefore && !vst.handler.edits.empty()
                   && std::fabs (valueIn (saveVst (vst), motionXId) - 0.8f) < 1.0e-3f);
        });
        std::printf ("ok  panel edits go out with the next block while the host processes\n");
    }
    if (section ("8k"))
    {
        // The host deactivates and reactivates while a drag is held (a device change). The adapter ends the drag's
        // edits at the deactivate. The drag's next value opens one new edit per axis, and the release ends it.
        VstSynth vst;
        for (int k = 0; k < 4; ++k) processVst (vst, 256, {}, {}, nullptr);
        withPanel (vst, [&] {
            const int begins = vst.handler.begins, ends = vst.handler.ends;
            auto blocks = [&] (const std::function<bool()>& done) {
                for (int b = 0; b < 100 && !done(); ++b) processVst (vst, 256, {}, {}, nullptr), pumpMainThread (0.01);
            };
            vstMouse (0, motionPad.x, motionPad.y);
            vstMouse (1, motionPad.x + 20, motionPad.y - 20);
            blocks ([&] { return vst.handler.begins == begins + 2; });
            CHECK (vst.handler.begins == begins + 2 && vst.handler.ends == ends);
            vst.processor->setProcessing (false);
            vst.component->setActive (false);
            pumpMainThread (0.05); // the adapter hands its ends to the host on the main thread
            CHECK (vst.handler.ends == ends + 2);
            vst.start();
            vst.handler.edits.clear();
            vstMouse (1, motionPad.x + 54, motionPad.y - 54);
            blocks ([&] { return !vst.handler.edits.empty(); });
            bool told = false;
            for (const auto& [id, value] : vst.handler.edits) told |= id == motionXId;
            if (!told || vst.handler.begins != begins + 4 || vst.handler.ends != ends + 2)
                std::fprintf (stderr, "8k: after the reactivate %d begins, %d ends, Motion X %s\n", vst.handler.begins - begins,
                              vst.handler.ends - ends, told ? "told" : "not told");
            CHECK (told && vst.handler.begins == begins + 4 && vst.handler.ends == ends + 2);
            vstMouse (2, motionPad.x + 54, motionPad.y - 54);
            blocks ([&] { return vst.handler.ends == ends + 4; });
            CHECK (vst.handler.begins == begins + 4 && vst.handler.ends == ends + 4);

            // The host deactivates, the drag goes on while it is inactive, and the host calls setActive(false) once
            // more (as after a failed setActive(true)). The edits the drag reopened stay open until its release.
            const int begins2 = vst.handler.begins, ends2 = vst.handler.ends;
            vstMouse (0, motionPad.x, motionPad.y);
            vstMouse (1, motionPad.x + 20, motionPad.y - 20);
            blocks ([&] { return vst.handler.begins == begins2 + 2; });
            vst.processor->setProcessing (false);
            vst.component->setActive (false);
            pumpMainThread (0.05);
            vstMouse (1, motionPad.x + 40, motionPad.y - 40);
            pumpMainThread (0.3); // the idle tick hands the inactive plug-in's edits to the host
            CHECK (vst.handler.begins == begins2 + 4 && vst.handler.ends == ends2 + 2);
            vst.component->setActive (false);
            pumpMainThread (0.05);
            vst.start();
            vst.handler.edits.clear();
            vstMouse (1, motionPad.x + 10, motionPad.y - 10);
            blocks ([&] { return !vst.handler.edits.empty(); });
            bool toldAgain = false;
            for (const auto& [id, value] : vst.handler.edits) toldAgain |= id == motionXId;
            if (!toldAgain || vst.handler.begins != begins2 + 4 || vst.handler.ends != ends2 + 2)
                std::fprintf (stderr, "8k: after a second deactivate %d begins, %d ends, Motion X %s\n",
                              vst.handler.begins - begins2, vst.handler.ends - ends2, toldAgain ? "told" : "not told");
            CHECK (toldAgain && vst.handler.begins == begins2 + 4 && vst.handler.ends == ends2 + 2);
            vstMouse (2, motionPad.x + 10, motionPad.y - 10);
            blocks ([&] { return vst.handler.ends == ends2 + 4; });
            CHECK (vst.handler.begins == begins2 + 4 && vst.handler.ends == ends2 + 4);

            // The host deactivates after a long drag has filled the adapter's queue to the controller (its idle tick
            // has not run), and the drag goes on before the next tick. The deactivate's ends follow the edits queued
            // before them, and the rest of the drag is one new edit per axis after those ends.
            const int begins3 = vst.handler.begins, ends3 = vst.handler.ends;
            const size_t endsAt3 = vst.handler.endsAt.size();
            vstMouse (0, motionPad.x, motionPad.y);
            vstMouse (1, motionPad.x + 20, motionPad.y - 20);
            blocks ([&] { return vst.handler.begins == begins3 + 2; });
            const size_t queuedFrom = vst.handler.edits.size(); // the press has reached the host: the queue is empty
            fillControllerQueue (vst);
            vst.processor->setProcessing (false);
            vst.component->setActive (false);
            vst.start();
            for (int b = 0; b < 4; ++b)
            {
                vstMouse (1, motionPad.x + 30 + b, motionPad.y - 30 - b);
                processVst (vst, 128, {}, {}, nullptr);
            }
            settleDrag (vst, motionPad.x + 35, motionPad.y - 35);
            const bool held = lastMotionHeld (vst);
            if (vst.handler.nested || vst.handler.stray || !vst.handler.open.empty() || !held)
                std::fprintf (stderr, "8k: with a full queue %d nested begins, %d stray ends, %d left open, %d begins, %d ends, last values %s\n",
                              vst.handler.nested, vst.handler.stray, int (vst.handler.open.size()), vst.handler.begins - begins3,
                              vst.handler.ends - ends3, held ? "held" : "lost");
            CHECK (!vst.handler.nested && !vst.handler.stray && !vst.handler.outside && vst.handler.open.empty() && held);
            CHECK (vst.handler.begins == begins3 + 4 && vst.handler.ends == ends3 + 4);
            // The queue was full (it holds 8191 events, here all values) when the host deactivated, and all of them
            // reached the host before the deactivation's ends.
            CHECK (vst.handler.endsAt.size() > endsAt3 && vst.handler.endsAt[endsAt3].second - queuedFrom == 8191);
        });
        std::printf ("ok  a drag held across host deactivations, even a repeated one or one with a full queue, goes on as one edit per axis and ends\n");
    }
    if (section ("8l"))
    {
        // A host whose idle tick does not run for a long drag: the adapter's queue to the controller fills. The drag
        // keeps one edit per axis, and the host is told its last values, here one a learned CC set after the drag's
        // last move. A second drag that starts while the queue is still full is one edit per parameter too.
        auto mapped = initState;
        setCc (mapped, 1, motionXId);
        VstSynth vst;
        loadVst (vst, mapped);
        for (int k = 0; k < 4; ++k) processVst (vst, 256, {}, {}, nullptr);
        withPanel (vst, [&] {
            pumpMainThread (0.1);
            const int begins = vst.handler.begins, ends = vst.handler.ends;
            vst.handler.edits.clear();
            vst.handler.endsAt.clear();
            vstMouse (0, motionPad.x, motionPad.y);
            fillControllerQueue (vst);
            vstMouse (1, motionPad.x + 35, motionPad.y - 35);
            vstMouse (2, motionPad.x + 35, motionPad.y - 35);
            processVst (vst, 128, {}, {}, nullptr);
            const float dragged = valueIn (saveVst (vst), motionXId);
            processVst (vst, 128, { { vst.controllerId (1), 0, ccNormalized (100) } }, {}, nullptr);
            const bool ccMoved = std::fabs (valueIn (saveVst (vst), motionXId) - dragged) > 0.05f;

            // The filter's response spot edits cutoff (31) and resonance (32).
            const float fx = 398 * 1.5f, fy = 243 * 1.5f;
            vstMouse (1, fx, fy);
            vstMouse (0, fx, fy);
            vstMouse (1, fx + 6, fy - 3);
            processVst (vst, 128, {}, {}, nullptr);
            for (int i = 0; i < 6; ++i)
            {
                pumpMainThread (0.05);
                vstMouse (1, fx + 8 + 2 * i, fy - 4 - i);
                processVst (vst, 128, {}, {}, nullptr);
            }
            vstMouse (2, fx + 20, fy - 10);
            for (int i = 0; i < 10; ++i)
            {
                processVst (vst, 128, {}, {}, nullptr);
                pumpMainThread (0.05);
            }
            const auto state = saveVst (vst);
            const bool held = lastMotionHeld (vst);
            bool filterHeld = true;
            for (const clap_id id : { clap_id (31), clap_id (32) })
            {
                const auto last = std::find_if (vst.handler.edits.rbegin(), vst.handler.edits.rend(),
                                                [&] (const auto& edit) { return edit.first == ParamID (id); });
                filterHeld &= last != vst.handler.edits.rend() &&
                              std::fabs (last->second - vst.controller->plainParamToNormalized (id, valueIn (state, id))) < 1.0e-6;
            }
            // Fewer edits reached the host than the drag made: the queue filled and refused some.
            const bool filled = vst.handler.edits.size() < size_t (2 * 40 * 128) && !vst.handler.endsAt.empty() &&
                                vst.handler.endsAt[0].second >= 8191;
            if (vst.handler.nested || vst.handler.stray || vst.handler.outside || !vst.handler.open.empty() || !held ||
                !filterHeld || !ccMoved || !filled || vst.handler.begins != begins + 4 || vst.handler.ends != ends + 4)
                std::fprintf (stderr, "8l: %d nested begins, %d stray ends, %d values outside, %d left open, %d begins, %d ends, "
                              "Motion %s, the filter %s, the CC %s, the queue %s\n",
                              vst.handler.nested, vst.handler.stray, vst.handler.outside, int (vst.handler.open.size()),
                              vst.handler.begins - begins, vst.handler.ends - ends, held ? "held" : "lost",
                              filterHeld ? "held" : "lost", ccMoved ? "moved Motion X" : "did nothing",
                              filled ? "filled" : "never filled");
            CHECK (!vst.handler.nested && !vst.handler.stray && !vst.handler.outside && vst.handler.open.empty());
            CHECK (held && filterHeld && ccMoved && filled);
            CHECK (vst.handler.begins == begins + 4 && vst.handler.ends == ends + 4);

            // A state load while the drag's last value still waits: the loaded value wins, and the host is never
            // told the waiting one.
            vst.handler.edits.clear();
            vstMouse (0, motionPad.x, motionPad.y);
            fillControllerQueue (vst);
            vstMouse (1, motionPad.x - 30, motionPad.y + 30);
            vstMouse (2, motionPad.x - 30, motionPad.y + 30);
            processVst (vst, 128, {}, {}, nullptr);
            const double waiting = (valueIn (saveVst (vst), motionXId) + 1.0) / 2.0;
            loadVst (vst, mapped);
            for (int i = 0; i < 10; ++i)
            {
                processVst (vst, 128, {}, {}, nullptr);
                pumpMainThread (0.05);
            }
            const bool told = std::any_of (vst.handler.edits.begin(), vst.handler.edits.end(), [&] (const auto& edit) {
                return edit.first == ParamID (motionXId) && std::fabs (edit.second - waiting) < 1.0e-6;
            });
            if (told || !vst.handler.open.empty())
                std::fprintf (stderr, "8l: after a load the host was %s the waiting value, %d edits left open\n",
                              told ? "told" : "not told", int (vst.handler.open.size()));
            CHECK (!told && vst.handler.open.empty() && valueIn (saveVst (vst), motionXId) == valueIn (mapped, motionXId));
        });
        std::printf ("ok  drags while the queue to the controller is full keep one edit per parameter and their last values\n");
    }
    if (section ("8m"))
    {
        // A learned CC moves a parameter the panel is dragging while the queue to the controller is full. The host's
        // last edit of it is the CC's value, whether the drag's own value of it was waiting for room or not.
        auto mapped = initState;
        setCc (mapped, 1, motionXId);
        auto lastEdit = [] (VstSynth& vst, clap_id id) {
            for (size_t i = vst.handler.edits.size(); i-- > 0;)
                if (vst.handler.edits[i].first == ParamID (id)) return int (i);
            return -1;
        };
        auto normalizedX = [&] (VstSynth& vst) { return (valueIn (saveVst (vst), motionXId) + 1.0) / 2.0; };
        auto run = [&] (bool lapsed) {
            VstSynth vst;
            loadVst (vst, mapped);
            for (int k = 0; k < 4; ++k) processVst (vst, 256, {}, {}, nullptr);
            withPanel (vst, [&] {
                pumpMainThread (0.1);
                vst.handler.edits.clear();
                double panelX = 0.0;
                if (!lapsed)
                {
                    // The press's begins and values reach the host, and the queue is empty again. 4095 moves of two
                    // edits each then leave one of its 8191 slots: the next move's X edit takes it, and its Y edit
                    // waits. Motion X's edit is open, and none of its values waits.
                    vstMouse (0, motionPad.x, motionPad.y);
                    processVst (vst, 128, {}, {}, nullptr);
                    pumpMainThread (0.05);
                    for (int move = 0; move < 4096; ++move)
                    {
                        const float d = move == 4095 ? 35.0f : move % 2 ? 8.0f : 12.0f;
                        vstMouse (1, motionPad.x + d, motionPad.y - d);
                        if (move % 128 == 127) processVst (vst, 128, {}, {}, nullptr);
                    }
                }
                else
                {
                    // The filter's response spot fills the queue, and Motion is pressed while it is full: the host
                    // had no room for its begins, and Motion X's value waits.
                    const float fx = 398 * 1.5f, fy = 243 * 1.5f;
                    vstMouse (1, fx, fy);
                    vstMouse (0, fx, fy);
                    for (int batch = 0; batch < 40; ++batch)
                    {
                        for (int move = 0; move < 128; ++move)
                        {
                            const float d = move % 2 ? 8.0f : 12.0f;
                            vstMouse (1, fx + d, fy - d / 2);
                        }
                        processVst (vst, 128, {}, {}, nullptr);
                    }
                    vstMouse (2, fx + 8, fy - 4);
                    vstMouse (0, motionPad.x, motionPad.y);
                    vstMouse (1, motionPad.x + 35, motionPad.y - 35);
                    processVst (vst, 128, {}, {}, nullptr);
                }
                panelX = normalizedX (vst);
                processVst (vst, 128, { { vst.controllerId (1), 0, ccNormalized (100) } }, {}, nullptr);
                const double ccX = normalizedX (vst);
                vstMouse (2, motionPad.x + 35, motionPad.y - 35);
                for (int i = 0; i < 10; ++i)
                {
                    processVst (vst, 128, {}, {}, nullptr);
                    pumpMainThread (0.05);
                }
                const int lastX = lastEdit (vst, motionXId), lastY = lastEdit (vst, motionYId);
                const bool panelTold = std::any_of (vst.handler.edits.begin(), vst.handler.edits.end(), [&] (const auto& edit) {
                    return edit.first == ParamID (motionXId) && std::fabs (edit.second - panelX) < 1.0e-6;
                });
                // Open: the move's X edit reached the host, and its Y edit came after the CC's value (it waited, so
                // the queue was full when the CC came). Lapsed: the CC's value took the waiting one's place.
                const bool precondition = lapsed ? !panelTold : panelTold && lastY > lastX;
                const bool told = lastX >= 0 && std::fabs (vst.handler.edits[size_t (lastX)].second - ccX) < 1.0e-6;
                if (vst.handler.nested || vst.handler.stray || vst.handler.outside || !vst.handler.open.empty() ||
                    !precondition || !told || std::fabs (ccX - panelX) < 0.02)
                    std::fprintf (stderr, "8m %s: %d nested begins, %d stray ends, %d values outside, %d left open, "
                                  "the drag's X edit %s, the CC's value %s (CC %.4f, panel %.4f)\n", lapsed ? "lapsed" : "open",
                                  vst.handler.nested, vst.handler.stray, vst.handler.outside, int (vst.handler.open.size()),
                                  panelTold ? "reached the host" : "did not reach the host",
                                  told ? "is the host's last" : "is not the host's last", ccX, panelX);
                CHECK (!vst.handler.nested && !vst.handler.stray && !vst.handler.outside && vst.handler.open.empty());
                CHECK (std::fabs (ccX - panelX) >= 0.02 && precondition && told);
            });
        };
        run (false);
        run (true);

        // Motion X's knob held: while its edit is open, each CC value goes to the controller, and 8191 of them fill
        // the queue. Held after a state load with no value of its own since, a CC the queue refuses still reaches the
        // host. Released while the queue is full, its end waits, and a CC right after the release is the edit's last
        // value, ahead of that end.
        auto knob = [&] (bool ending) {
            VstSynth vst;
            loadVst (vst, mapped);
            for (int k = 0; k < 4; ++k) processVst (vst, 256, {}, {}, nullptr);
            withPanel (vst, [&] {
                pumpMainThread (0.1);
                auto settle = [&] {
                    for (int i = 0; i < 10; ++i) processVst (vst, 128, {}, {}, nullptr), pumpMainThread (0.05);
                };
                if (!ending)
                {
                    vstMouse (1, motionX.x, motionX.y);
                    vstMouse (0, motionX.x, motionX.y);
                    vstMouse (1, motionX.x, motionX.y - 10);
                    vstMouse (2, motionX.x, motionX.y - 10);
                    settle();
                    loadVst (vst, mapped); // the knob's panel edits are discarded
                    settle();
                }
                vst.handler.edits.clear();
                vstMouse (1, motionX.x, motionX.y);
                vstMouse (0, motionX.x, motionX.y);
                if (ending) vstMouse (1, motionX.x, motionX.y - 10);
                processVst (vst, 128, {}, {}, nullptr);
                // The begin (and the move's value) reach the host, and the queue is empty again.
                for (int i = 0; i < 200 && (vst.handler.open.empty() || (ending && vst.handler.edits.empty())); ++i)
                    pumpMainThread (0.01);
                const ParamID cc1 = vst.controllerId (1);
                for (int sent = 0; sent < 8191;)
                {
                    std::vector<VstPoint> points;
                    for (int i = 0; i < 128 && sent < 8191; ++i, ++sent) points.push_back ({ cc1, i, ccNormalized (sent % 2 ? 10 : 20) });
                    processVst (vst, 128, points, {}, nullptr);
                }
                if (ending) vstMouse (2, motionX.x, motionX.y - 10);
                processVst (vst, 128, { { cc1, 0, ccNormalized (100) } }, {}, nullptr);
                const double ccX = normalizedX (vst);
                if (!ending) vstMouse (2, motionX.x, motionX.y);
                settle();
                const int lastX = lastEdit (vst, motionXId);
                const bool told = lastX >= 0 && std::fabs (vst.handler.edits[size_t (lastX)].second - ccX) < 1.0e-6;
                const bool filled = vst.handler.edits.size() >= 8191; // the CC values went to the host as edits
                if (vst.handler.nested || vst.handler.stray || vst.handler.outside || !vst.handler.open.empty() || !told || !filled)
                    std::fprintf (stderr, "8m %s: %d nested begins, %d stray ends, %d values outside, %d left open, %zu edits, "
                                  "the CC's value %s (CC %.4f, host %.4f)\n", ending ? "ending" : "after a load",
                                  vst.handler.nested, vst.handler.stray, vst.handler.outside, int (vst.handler.open.size()),
                                  vst.handler.edits.size(), told ? "is the host's last" : "is not the host's last", ccX,
                                  lastX >= 0 ? vst.handler.edits[size_t (lastX)].second : -1.0);
                CHECK (!vst.handler.nested && !vst.handler.stray && !vst.handler.outside && vst.handler.open.empty());
                CHECK (told && filled);
            });
        };
        knob (false);
        knob (true);
        std::printf ("ok  a learned CC on a dragged parameter while the queue to the controller is full is the host's last value\n");
    }
#endif

    // 9. Both formats: a CC learned on the panel sets its parameter alone (a learned CC 1 no longer moves Motion's
    //    Y too). And the CLAP's panel, driven through its debug interface: an overfull edit queue keeps every gesture
    //    balanced.
    if (section ("9"))
    {
        auto one = initState, two = initState;
        setCc (one, 1, motionXId);
        setCc (two, 2, motionXId);
        std::vector<Action> a { noteAt (0, true, 36) }, b { noteAt (0, true, 36) };
        for (int f = 100, v = 0; f < 40000; f += 300, v = (v + 9) % 128) a.push_back (ccAt (f, 1, v)), b.push_back (ccAt (f, 2, v));
        const auto byOne = clapScript (one, a, 48000, 256), byTwo = clapScript (two, b, 48000, 256);
        CHECK (peak (byOne) > 0.01 && firstDifference (byOne, byTwo) < 0);
        CHECK (firstDifference (byOne, vstScript (one, a, 48000, 256)) < 0);

        ClapSynth clap;
        const auto* debug = static_cast<const hdslave_desktop_debug_api_t*> (clap.plugin->get_extension (clap.plugin, "com.hdslave.desktop.debug/1"));
        CHECK (debug && debug->ui_open (clap.plugin));
        int w = 0, h = 0;
        CHECK (debug->ui_render (clap.plugin, panelW, panelH, 1, &w, &h));
        const Mouse mouse = [&] (int kind, float x, float y) { debug->ui_mouse (clap.plugin, kind, x, y, 0, 0, 0.0f, 1); };
        ClapOut sink;
        auto block = [&] {
            ClapEvents events;
            processClap (clap, events, 0, 256, nullptr, nullptr, nullptr, &sink);
        };
        dragPad (mouse, 1500);
        block();
        block();
        CHECK (sink.begins >= 2 && sink.begins == sink.ends);
        debug->ui_close (clap.plugin);
        std::printf ("ok  a learned CC 1 is that parameter alone; CLAP: an overfull edit queue stays balanced\n");
    }

    // 9b. The sustain pedal learned on the panel while it is down: the release that the mapping now takes lets the
    //     held note go, as the pedal's release did before (no note hangs).
    if (section ("9b"))
    {
        auto run = [&] (bool learn) {
            ClapSynth clap;
            const auto* debug = static_cast<const hdslave_desktop_debug_api_t*> (clap.plugin->get_extension (clap.plugin, "com.hdslave.desktop.debug/1"));
            CHECK (debug && debug->ui_open (clap.plugin));
            int w = 0, h = 0;
            CHECK (debug->ui_render (clap.plugin, panelW, panelH, 1, &w, &h));
            const Mouse mouse = [&] (int kind, float x, float y) { debug->ui_mouse (clap.plugin, kind, x, y, 0, 0, 0.0f, 1); };
            constexpr int blocks = 8 * 48000 / 256;
            Render out = blank (blocks * 256);
            for (int k = 0; k < blocks; ++k)
            {
                ClapEvents events;
                if (k == 0) addClapAction (clap, events, noteAt (0, true, 60, 1, 0.8f), 0), addClapAction (clap, events, ccAt (0, 64, 127), 0);
                if (k == 40) addClapAction (clap, events, noteAt (0, false, 60, 1), 0); // held by the pedal
                if (k == 60 && learn) click (mouse, learnButton), click (mouse, motionX);
                if (k == 80) addClapAction (clap, events, ccAt (0, 64, 0), 0);
                processClap (clap, events, k * 256, 256, nullptr, out.left.data() + k * 256, out.right.data() + k * 256, nullptr);
            }
            if (learn) CHECK (ccIn (saveClap (clap), 64) == motionXId);
            debug->ui_close (clap.plugin);
            return out;
        };
        const Render released = run (false), learned = run (true);
        const size_t from = 6 * 48000, to = 8 * 48000;
        std::printf ("    late rms: pedal released %.6f, released by the learned pedal %.6f (early %.4f)\n", rms (released, from, to),
                     rms (learned, from, to), rms (learned, 0, 40 * 256));
        CHECK (rms (learned, 0, 40 * 256) > 0.01);
        CHECK (rms (learned, from, to) <= 2.0 * rms (released, from, to) + 1.0e-5);
        std::printf ("ok  learning the sustain pedal while it is down lets the held note go\n");
    }

    vstFactory->release();
    clapEntry->deinit();
    std::puts ("PASS: Reverie's VST3 plays, reports, saves and loads as its CLAP does");
    return 0;
}
