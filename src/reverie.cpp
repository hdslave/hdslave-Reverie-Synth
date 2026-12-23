// Reverie: a pad and chord synthesizer for the Akai MPC Sample: the pads play chords from progressions (chords.h),
// voiced on a two-oscillator wavetable voice with Motion (engine.h) and lush effects (fx.h). This file is the CLAP
// side: the factory, ports, parameters, state, presets, notes and MIDI, Melodee's screen page and the process call.
#include "engine.h"
#ifndef REVERIE_SP16 // the page and the pad map of the MPC edition's host are not in the SP-16 build
#include "melodee_screen.h"
#endif
#include "params.h"
#include "presets.h"
#include "screen.h"
#ifdef REVERIE_SP16
#include "screen_sp16.h"
#include <sixteen/transpose.h>
#endif

#include <clap/clap.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

namespace reverie
{
namespace
{
const char* const features[] = { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor descriptor {
    CLAP_VERSION, "com.hdslave.reverie", "hdslave Reverie", "hdslave", "", "", "", REVERIE_VERSION,
    "Huge pads and lush chords: the pads play jazzy, soulful progressions, voiced and voice-led, on two morphing "
    "wavetable oscillators with an X / Y Motion path, ensemble, delay and a shimmering reverb, with its own page",
    features,
};

#ifndef REVERIE_SP16
// The pads as Melodee reads them from a plug-in's library: with this, a plug-in track on Reverie plays its pads as
// notes 36-51 (pads A01-A16) whatever the key or octave, and names them. Kept in the binary by padsJson() below.
[[gnu::used]] const char padMapJson[] =
    "{\"pad_layout\":\"drums\",\"name\":\"hdslave Reverie\",\"levels\":{"
    "\"c1\":{\"name\":\"Chord 1\",\"note\":36},\"c2\":{\"name\":\"Chord 2\",\"note\":37},"
    "\"c3\":{\"name\":\"Chord 3\",\"note\":38},\"c4\":{\"name\":\"Chord 4\",\"note\":39},"
    "\"c5\":{\"name\":\"Chord 5\",\"note\":40},\"c6\":{\"name\":\"Chord 6\",\"note\":41},"
    "\"c7\":{\"name\":\"Chord 7\",\"note\":42},\"c8\":{\"name\":\"Chord 8\",\"note\":43},"
    "\"l1\":{\"name\":\"Lift 1\",\"note\":44},\"l2\":{\"name\":\"Lift 2\",\"note\":45},"
    "\"l3\":{\"name\":\"Lift 3\",\"note\":46},\"l4\":{\"name\":\"Lift 4\",\"note\":47},"
    "\"l5\":{\"name\":\"Lift 5\",\"note\":48},\"l6\":{\"name\":\"Lift 6\",\"note\":49},"
    "\"l7\":{\"name\":\"Lift 7\",\"note\":50},\"l8\":{\"name\":\"Lift 8\",\"note\":51}}}";
const char* padsJson()
{
    const char* volatile json = padMapJson;
    return json;
}
#endif

// A bit a parameter row, set from any thread, taken (and cleared) by the audio thread.
struct RowBits
{
    static constexpr int words = (paramCount + 63) / 64;
    std::atomic<uint64_t> word[words];
    RowBits() { for (auto& w : word) w.store (0, std::memory_order_relaxed); }
    void set (uint32_t row) { word[row >> 6].fetch_or (uint64_t (1) << (row & 63), std::memory_order_release); }
    bool any() const
    {
        for (const auto& w : word)
            if (w.load (std::memory_order_relaxed) != 0) return true;
        return false;
    }
    void clear() { for (auto& w : word) w.store (0, std::memory_order_relaxed); }
};

#ifdef REVERIE_SP16
// One touch can be held. Preserve a strike even if its release arrives before the next audio block.
constexpr uint32_t auditionHeld = 1u << 8, auditionStrike = 1u << 9, auditionSlotMask = 0xffu;

// A sound can change oscillator or filter settings abruptly while the old
// release and effects tails still ring. Match the previous output at the
// boundary, then remove the correction over three milliseconds.
struct PresetFade
{
    void prepare (double rate)
    {
        length = static_cast<uint32_t> (rate * 0.003);
        reset();
    }

    void reset()
    {
        lastL = lastR = 0.0f;
        remaining = 0;
        starting = false;
    }

    void begin() { starting = true; }
    bool active() const { return starting || remaining != 0; }

    void apply (float* left, float* right, uint32_t frames)
    {
        if (frames == 0) return;
        if (starting)
        {
            remaining = std::max (std::abs (lastL), std::abs (lastR)) > 1.0e-5f ? length : 0;
            offsetL = lastL - left[0];
            offsetR = lastR - right[0];
            starting = false;
        }
        const uint32_t n = std::min (frames, remaining);
        if (n != 0)
        {
            const float inverse = 1.0f / static_cast<float> (length);
            for (uint32_t i = 0; i < n; ++i, --remaining)
            {
                const float t = static_cast<float> (remaining) * inverse;
                const float gain = t * t * (3.0f - 2.0f * t);
                left[i] = std::clamp (left[i] + offsetL * gain, -1.0f, 1.0f);
                right[i] = std::clamp (right[i] + offsetR * gain, -1.0f, 1.0f);
            }
        }
        lastL = left[frames - 1];
        lastR = right[frames - 1];
    }

private:
    float lastL = 0.0f, lastR = 0.0f, offsetL = 0.0f, offsetR = 0.0f;
    uint32_t length = 0, remaining = 0;
    bool starting = false;
};
#endif

enum MainChange : uint32_t { valuesChanged = 1, releasePresetNotes = 2 };

struct Plugin
{
    clap_plugin clap {};
    const clap_host* host = nullptr;
    // Every parameter's value. The audio thread writes it from events; the main thread reads it, and writes it when a
    // state or a sound is loaded or the page edits. The engine notices those at the next block.
    std::atomic<float> values[paramCount];
    std::atomic<uint32_t> mainChanges { 0 };
    // The Key's text follows the progression's mode (Db in a major one, C# in a minor one): set when the host moved
    // the progression to the other mode, so the main thread tells the host to read the text again.
    std::atomic<bool> keyTextMoved { false };
    bool shownFactoryBank = false; // main thread: bank last announced to the host
    float applied[paramCount] {};
    Telemetry telemetry;
    Engine engine { &telemetry };
    bool active = false;
    std::vector<float> spare; // the right channel of a mono output
    const clap_host_params* hostParams = nullptr;
    const clap_host_remote_controls* hostRemote = nullptr;
#ifndef REVERIE_SP16
    const melodee_screen_host_t* hostScreen = nullptr;
#endif
    Screen screen { values, telemetry };
#ifdef REVERIE_SP16
    const sixteen_host_screen_t* hostScreen16 = nullptr;
    const clap_host_timer_support_t* hostTimer = nullptr;
    clap_id screenTimerId = CLAP_INVALID_ID;
    std::atomic<bool> redraw16Pending { false };
    std::atomic<bool> sp16Open { false };
    std::atomic<bool> sp16Moving { true };
    bool shownMoodOn = false, shownKeyMode = false;
    enum class MotionGesture : uint8_t { closed, queued, coalesced, valuesOnly };
    MotionGesture motionGesture = MotionGesture::closed; // main thread
    // clap.state's mark_dirty. A host may save only a state marked dirty, and may not count the page's own value
    // reports as a change of state, so a page edit is marked: a Motion drag once it ends, a sound at once.
    const clap_host_state* hostState = nullptr;
    bool sp16Unsaved = false; // main thread
    enum class ScreenEvKind : uint8_t { GestureBegin, ParamValue, GestureEnd };
    struct ScreenEv { ScreenEvKind kind; uint32_t paramId; float value; };
    static constexpr uint32_t screenQueueMask = 255;
    ScreenEv screenQueue[screenQueueMask + 1] {};
    Sp16Screen sp16Screen { values, telemetry, screen };
    // Keep the cursors beside the audition state checked on each callback.
    std::atomic<uint32_t> screenQueueHead { 0 }, screenQueueTail { 0 };
    std::atomic<uint32_t> audition { 0 }, auditionHeartbeat { 0 };
    // The host calls on_close when unloading the CLAP. A screen navigation can
    // instead stop rendering without a touch-up, so a held chord needs a timeout.
    uint32_t auditionTimeout = 0;
    uint32_t auditionFrames = 0, seenAuditionHeartbeat = 0; // audio thread
    int auditionKey = -1;
    PresetFade presetFade;
#endif
    RowBits outgoing;
    bool valuesMoved = false;
    uint32_t shownStrikes = 0, shownSounding = 0, shownHeld = 0;
};

Plugin& of (const clap_plugin* p) { return *static_cast<Plugin*> (p->plugin_data); }

#ifdef REVERIE_SP16
void askRedraw16 (Plugin& p)
{
    if (p.hostScreen16 == nullptr || p.hostScreen16->request_redraw == nullptr)
        return;
    if (! p.redraw16Pending.exchange (true, std::memory_order_seq_cst))
        p.hostScreen16->request_redraw (p.host);
}

void clearRedraw16 (Plugin& p)
{
    p.redraw16Pending.store (false, std::memory_order_seq_cst);
}

// The page is the only writer. Once it reserves space the consumer can only make more room.
uint32_t screenSpace (const Plugin& p)
{
    const uint32_t tail = p.screenQueueTail.load (std::memory_order_relaxed);
    const uint32_t head = p.screenQueueHead.load (std::memory_order_acquire);
    return Plugin::screenQueueMask + 1 - (tail - head);
}

void pushScreenEvent (Plugin& p, Plugin::ScreenEvKind kind, uint32_t paramId, float value = 0.0f)
{
    const uint32_t tail = p.screenQueueTail.load (std::memory_order_relaxed);
    p.screenQueue[tail & Plugin::screenQueueMask] = { kind, paramId, value };
    p.screenQueueTail.store (tail + 1, std::memory_order_release);
}

// Keep the last X/Y pair and both gesture ends deliverable even while the host is full.
constexpr uint32_t motionReserve = 4;

void finishMotion (Plugin& p)
{
    using Motion = Plugin::MotionGesture;
    if (p.motionGesture == Motion::coalesced)
        for (int axis : { ParamId::motionX, ParamId::motionY })
            pushScreenEvent (p, Plugin::ScreenEvKind::ParamValue, paramTable[axis].id,
                             p.values[axis].load (std::memory_order_relaxed));
    if (p.motionGesture == Motion::queued || p.motionGesture == Motion::coalesced)
        for (int axis : { ParamId::motionX, ParamId::motionY })
            pushScreenEvent (p, Plugin::ScreenEvKind::GestureEnd, paramTable[axis].id);
    p.motionGesture = Motion::closed;
}
#endif

#ifdef REVERIE_SP16
REVERIE_AUDIO_CODE (requestPaint) void requestPaint (Plugin& p)
{
    p.sp16Moving.store (true, std::memory_order_relaxed);
    if (p.sp16Open.load (std::memory_order_relaxed))
        askRedraw16 (p);
}
#else
void requestPaint (Plugin& p, uint32_t flags = 0)
{
    if (p.hostScreen != nullptr && p.hostScreen->redraw != nullptr)
        p.hostScreen->redraw (p.host, flags);
}
#endif

// [main thread] The host reads the Key's text again when the progression moved to the other mode.
void refreshChordControls (Plugin& p, int progressionBefore = -1)
{
    const bool factory = p.values[ParamId::progBank].load (std::memory_order_relaxed) != 0;
#ifdef REVERIE_SP16
    const bool moodOn = std::lround (p.values[ParamId::mood].load (std::memory_order_relaxed)) != 0;
    const bool keyMode = p.values[ParamId::inputMode].load (std::memory_order_relaxed) != 0;
    if (factory != p.shownFactoryBank || moodOn != p.shownMoodOn || keyMode != p.shownKeyMode)
    {
        p.shownFactoryBank = factory;
        p.shownMoodOn = moodOn;
        p.shownKeyMode = keyMode;
        if (p.hostRemote && p.hostRemote->changed) p.hostRemote->changed (p.host);
    }
#else
    if (factory != p.shownFactoryBank)
    {
        p.shownFactoryBank = factory;
        if (p.hostRemote && p.hostRemote->changed) p.hostRemote->changed (p.host);
    }
#endif
    if (progressionBefore >= 0
        && progressionMinor (progressionBefore) != progressionMinor (selectedProgression (p.values)))
        p.keyTextMoved.store (true, std::memory_order_relaxed);
    if (p.keyTextMoved.exchange (false, std::memory_order_acquire) && p.hostParams != nullptr && p.hostParams->rescan != nullptr)
        p.hostParams->rescan (p.host, CLAP_PARAM_RESCAN_TEXT);
}

bool pushValue (const clap_output_events* out, uint32_t time, clap_id id, double value)
{
    if (out == nullptr)
        return false;
    clap_event_param_value e {};
    e.header = { sizeof (e), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
    e.param_id = id;
    e.note_id = e.port_index = e.channel = e.key = -1;
    e.value = value;
    return out->try_push (out, &e.header);
}

#ifdef REVERIE_SP16
// No event packing or queue writes in the usual empty callback.
__attribute__((noinline)) bool drainScreen (Plugin& p, const clap_output_events* out, uint32_t time,
                                            uint32_t head, uint32_t tail)
{
    const uint32_t begin = head;
    while (head != tail)
    {
        const auto& ev = p.screenQueue[head & Plugin::screenQueueMask];
        bool ok = true;
        if (ev.kind == Plugin::ScreenEvKind::ParamValue)
            ok = pushValue (out, time, ev.paramId, ev.value);
        else
        {
            clap_event_param_gesture e {};
            e.header = { sizeof (e), time, CLAP_CORE_EVENT_SPACE_ID,
                         ev.kind == Plugin::ScreenEvKind::GestureBegin ? (uint16_t) CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                       : (uint16_t) CLAP_EVENT_PARAM_GESTURE_END, 0 };
            e.param_id = ev.paramId;
            ok = out->try_push (out, &e.header);
        }
        if (! ok)
            break;
        ++head;
    }
    if (head != begin) p.screenQueueHead.store (head, std::memory_order_release);
    return head == tail;
}
#endif

// The values the page set, told to the host (its copy, its automation and its knobs follow). Retried if the queue is
// full.
REVERIE_AUDIO_CODE (tellHost) void tellHost (Plugin& p, const clap_output_events* out, uint32_t time)
{
    if (out == nullptr)
        return;
#ifdef REVERIE_SP16
    const uint32_t head = p.screenQueueHead.load (std::memory_order_relaxed);
    const uint32_t tail = p.screenQueueTail.load (std::memory_order_acquire);
    if (head != tail && ! drainScreen (p, out, time, head, tail))
        return;
#endif
    if (! p.outgoing.any())
        return;
    for (int w = 0; w < RowBits::words; ++w)
    {
        uint64_t rows = p.outgoing.word[w].exchange (0, std::memory_order_acquire);
#ifdef REVERIE_SP16
        // A full queue can publish an overflow value after our tail snapshot. Send its older gestures first.
        if (__builtin_expect (rows != 0 && p.screenQueueTail.load (std::memory_order_relaxed) != tail, false))
        {
            p.outgoing.word[w].fetch_or (rows, std::memory_order_release);
            return;
        }
#endif
        while (rows != 0)
        {
            const uint32_t row = (uint32_t) (w * 64 + __builtin_ctzll (rows));
            rows &= rows - 1;
            if (! pushValue (out, time, paramTable[row].id, p.values[row].load (std::memory_order_relaxed)))
                p.outgoing.set (row);
        }
    }
}

// Parameters --------------------------------------------------------------------------------------------------

uint32_t paramsCount (const clap_plugin*) { return paramCount; }

bool paramsInfo (const clap_plugin*, uint32_t index, clap_param_info* info)
{
    if (index >= (uint32_t) paramCount)
        return false;
    const auto& p = paramTable[index];
    *info = {};
    info->id = p.id;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE | (p.kind != Kind::continuous ? (uint32_t) CLAP_PARAM_IS_STEPPED : 0u)
                | (p.kind == Kind::choice ? (uint32_t) CLAP_PARAM_IS_ENUM : 0u);
    std::snprintf (info->name, sizeof (info->name), "%s", p.name);
    std::snprintf (info->module, sizeof (info->module), "%s", p.module);
    info->min_value = p.min;
    info->max_value = p.max;
    info->default_value = p.def;
    return true;
}

bool paramsValue (const clap_plugin* plugin, clap_id id, double* value)
{
    const int index = paramIndex (id);
    if (index < 0)
        return false;
    *value = of (plugin).values[index].load (std::memory_order_relaxed);
    return true;
}

bool paramsToText (const clap_plugin* plugin, clap_id id, double value, char* text, uint32_t size)
{
    const int index = paramIndex (id);
    if (index < 0 || size == 0)
        return false;
    if (id == ParamId::key) // as the page shows it: in the progression's mode
    {
        const bool minor = progressionMinor (selectedProgression (of (plugin).values));
        std::snprintf (text, size, "%s", keyTonic ((int) clampParam (paramTable[index], (float) value), minor));
        return true;
    }
    formatParam (paramTable[index], (float) value, text, size);
    return true;
}

bool paramsFromText (const clap_plugin*, clap_id id, const char* text, double* value)
{
    const int index = paramIndex (id);
    if (index < 0 || text == nullptr)
        return false;
    float v = 0.0f;
    if (! parseParam (paramTable[index], text, v))
        return false;
    *value = v;
    return true;
}

void applyEngineValue (Plugin& p, int index, float value)
{
    if (index == ParamId::inputMode)
    {
        if (p.applied[index] != value)
        {
            p.engine.inputModeChanged();
#ifdef REVERIE_SP16
            if (value != 0.0f)
                p.audition.store (0, std::memory_order_relaxed);
            p.auditionKey = -1;
#endif
        }
    }
    else p.engine.set ((uint32_t) index, value);
    p.applied[index] = value;
}

void inputNoteOn (Plugin& p, int key, float velocity, int channel, int32_t noteId = -1)
{
    if (p.applied[ParamId::inputMode] != 0.0f)
        p.engine.keyOn (key, velocity, channel, noteId);
    else p.engine.noteOn (key, velocity, channel, noteId);
}

// MIDI: notes, pitch bend, and the controllers the engine reads: the mod wheel (1, moves Motion's Y), sustain (64),
// Melodee's ties and slides (legato 68, portamento 84 naming the held pad) and the channel modes (120, 121, 123
// at 0: they stop sound or notes and never move a parameter).
void midi (Plugin& p, const uint8_t* data)
{
    const int status = data[0] & 0xf0, channel = data[0] & 0x0f;
    const int a = data[1] & 0x7f, b = data[2] & 0x7f;
    switch (status)
    {
        case 0x90:
            if (b > 0) { inputNoteOn (p, a, (float) b / 127.0f, channel); break; }
            [[fallthrough]]; // MIDI 1.0 reserves velocity zero for a release.
        case 0x80: p.engine.noteOff (a, channel); break;
        case 0xb0: p.engine.controller (a, b, channel); break;
        case 0xe0: p.engine.pitchBend (((float) ((b << 7) | a) - 8192.0f) / 8192.0f); break;
        default: break;
    }
}

REVERIE_AUDIO_CODE (handle) void handle (Plugin& p, const clap_event_header* e)
{
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return;
    switch (e->type)
    {
        case CLAP_EVENT_PARAM_VALUE:
        {
            const auto* v = reinterpret_cast<const clap_event_param_value*> (e);
            const int index = paramIndex (v->param_id);
            if (index < 0)
                break;
            const float value = clampParam (paramTable[index], (float) v->value);
            const bool moved = p.applied[index] != value;
            if (index == ParamId::inputMode)
            {
                p.values[index].store (value, std::memory_order_relaxed);
                applyEngineValue (p, index, value);
                if (moved && p.host->request_callback) p.host->request_callback (p.host);
            }
            else
            {
                const bool chordTextChanged = moved && (index == ParamId::progression
                  || index == ParamId::originalProgression || index == ParamId::progBank || index == ParamId::mood);
                const int before = chordTextChanged ? selectedProgression (p.applied) : 0;
                p.applied[index] = value;
                p.values[index].store (value, std::memory_order_relaxed);
                if (chordTextChanged)
                {
                    const bool keyChanged = progressionMinor (before) != progressionMinor (selectedProgression (p.applied));
                    if (keyChanged) p.keyTextMoved.store (true, std::memory_order_release);
                    if ((keyChanged || index == ParamId::progBank || index == ParamId::mood) && p.host->request_callback)
                        p.host->request_callback (p.host);
                }
                p.engine.set ((uint32_t) index, value);
            }
            p.valuesMoved |= moved;
            break;
        }
        case CLAP_EVENT_NOTE_ON:
        {
            const auto& n = *reinterpret_cast<const clap_event_note*> (e);
            if (n.port_index == 0 && n.channel >= 0 && n.channel < 16 && n.key >= 0 && n.key < 128
                && std::isfinite (n.velocity))
                inputNoteOn (p, n.key, (float) n.velocity, n.channel, n.note_id);
            break;
        }
        case CLAP_EVENT_NOTE_OFF:
        case CLAP_EVENT_NOTE_CHOKE:
        {
            const auto& n = *reinterpret_cast<const clap_event_note*> (e);
            if ((n.port_index != -1 && n.port_index != 0) || n.channel < -1 || n.channel >= 16
                || n.key < -1 || n.key >= 128 || n.note_id < -1) break;
            if (e->type == CLAP_EVENT_NOTE_OFF) p.engine.noteOff (n.key, n.channel, n.note_id);
            else p.engine.choke (n.key, n.channel, n.note_id);
            break;
        }
        case CLAP_EVENT_MIDI:
        {
            const auto& m = *reinterpret_cast<const clap_event_midi*> (e);
            if (m.port_index == 0) midi (p, m.data);
            break;
        }
        default: break;
    }
}

void paramsFlush (const clap_plugin* plugin, const clap_input_events* in, const clap_output_events* out)
{
    if (plugin == nullptr)
        return;
    auto& p = of (plugin);
    const uint32_t count = in != nullptr ? in->size (in) : 0;
    bool changed = false;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* e = in->get (in, i);
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID || e->type != CLAP_EVENT_PARAM_VALUE)
            continue;
        handle (p, e);
        changed = true;
    }
    tellHost (p, out, 0);
    if (changed)
        requestPaint (p);
}

#ifdef REVERIE_SP16
// sp16plugins SPEC 6.2: all 18 six-encoder banks, matching Sp16Screen::knobs().
uint32_t remoteCount (const clap_plugin*) { return Sp16Screen::remotePageCount; }
bool remoteGet (const clap_plugin* plugin, uint32_t index, clap_remote_controls_page* page)
{
    if (plugin == nullptr || page == nullptr)
        return false;
    uint32_t ids[6] = {};
    const char* section = nullptr;
    const char* name = nullptr;
    if (! of (plugin).sp16Screen.remotePageInfo (index, ids, section, name))
        return false;
    *page = {};
    std::snprintf (page->section_name, sizeof (page->section_name), "%s", section);
    page->page_id = index;
    std::snprintf (page->page_name, sizeof (page->page_name), "%s", name);
    for (int i = 0; i < 6; ++i)
        page->param_ids[i] = ids[i] == SIXTEEN_SCREEN_V1_INVALID_PARAM_ID ? CLAP_INVALID_ID : ids[i];
    page->param_ids[6] = CLAP_INVALID_ID;
    page->param_ids[7] = CLAP_INVALID_ID;
    page->is_for_preset = false;
    return true;
}
#else
// The MPC's standard Edit view and custom panel bind their first knob to the same bank.
uint32_t remoteCount (const clap_plugin*) { return 2; }
bool remoteGet (const clap_plugin* plugin, uint32_t index, clap_remote_controls_page* page)
{
    using namespace ParamId;
    if (index >= 2) return false;
    const bool factory = of (plugin).values[progBank].load (std::memory_order_relaxed) != 0;
    const clap_id original = publicId (originalProgression);
    if (index == 0)
        *page = { "Chords", 0, "Chords", { factory ? progression : original, key, voicing, octave, strum, humanize,
                                           CLAP_INVALID_ID, CLAP_INVALID_ID }, false };
    else
        *page = { "Chords", 1, "Chord Setup", { publicId (mood), publicId (moodShift), publicId (progBank),
                                                bass, latch, glide, velocity, factory ? original : progression }, false };
    return true;
}
#endif
const clap_plugin_remote_controls remoteExtension { remoteCount, remoteGet };

const clap_plugin_params paramsExtension { paramsCount, paramsInfo, paramsValue, paramsToText, paramsFromText, paramsFlush };

// State: "RVRE", a version, the number of values, then (id, value) pairs; unknown ids are skipped, missing ones keep
// their defaults. Version 1 used the original Prog at ID 0; version 2 used the factory bank there.
constexpr char stateTag[4] = { 'R', 'V', 'R', 'E' };
constexpr uint32_t stateVersion = 3;

bool writeAll (const clap_ostream* s, const void* data, uint64_t size)
{
    const auto* at = static_cast<const uint8_t*> (data);
    while (size > 0)
    {
        const int64_t n = s->write (s, at, size);
        if (n <= 0)
            return false;
        at += n;
        size -= (uint64_t) n;
    }
    return true;
}

bool readAll (const clap_istream* s, void* data, uint64_t size)
{
    auto* at = static_cast<uint8_t*> (data);
    while (size > 0)
    {
        const int64_t n = s->read (s, at, size);
        if (n <= 0)
            return false;
        at += n;
        size -= (uint64_t) n;
    }
    return true;
}

// Every value at once, from the main thread (a state or a sound loaded). Edits the page still had to tell are
// dropped: the loaded values win.
void setAll (Plugin& p, const float* values, uint32_t changes = valuesChanged)
{
    const int progressionBefore = selectedProgression (p.values);
    p.outgoing.clear();
    for (int i = 0; i < paramCount; ++i)
        p.values[i].store (values[i], std::memory_order_relaxed);
    p.mainChanges.fetch_or (changes, std::memory_order_release);
    if (! p.active)
        for (int i = 0; i < paramCount; ++i)
            applyEngineValue (p, i, values[i]);
    refreshChordControls (p, progressionBefore);
    requestPaint (p);
}

bool stateSave (const clap_plugin* plugin, const clap_ostream* stream)
{
    auto& p = of (plugin);
    const uint32_t header[2] = { stateVersion, (uint32_t) paramCount };
    if (! writeAll (stream, stateTag, 4) || ! writeAll (stream, header, sizeof (header)))
        return false;
    for (int i = 0; i < paramCount; ++i)
    {
        const struct { uint32_t id; float value; } pair { paramTable[i].id, p.values[i].load (std::memory_order_relaxed) };
        if (! writeAll (stream, &pair, sizeof (pair)))
            return false;
    }
    return true;
}

bool stateLoad (const clap_plugin* plugin, const clap_istream* stream)
{
    auto& p = of (plugin);
    char tag[4] = {};
    uint32_t header[2] = {};
    if (! readAll (stream, tag, 4) || std::memcmp (tag, stateTag, 4) != 0 || ! readAll (stream, header, sizeof (header))
        || header[0] == 0 || header[0] > stateVersion || header[1] > 4096)
        return false;
    float loaded[paramCount];
    for (int i = 0; i < paramCount; ++i)
        loaded[i] = paramTable[i].def;
    for (uint32_t i = 0; i < header[1]; ++i)
    {
        struct { uint32_t id; float value; } pair {};
        if (! readAll (stream, &pair, sizeof (pair)))
            return false;
        const int index = paramIndex (pair.id);
        if (index >= 0)
            loaded[index] = clampParam (paramTable[index], pair.value);
    }
    if (header[0] == 1)
    {
        const float old = loaded[ParamId::progression];
        loaded[ParamId::originalProgression] = old < progressionCount ? old : 0;
        loaded[ParamId::progBank] = 0;
    }
    else if (header[0] == 2)
        loaded[ParamId::progBank] = 1;
    setAll (p, loaded);
#ifdef REVERIE_SP16
    p.sp16Screen.soundLoaded (-1);
#endif
    return true;
}

const clap_plugin_state stateExtension { stateSave, stateLoad };

// Sounds (presets.h): inside the plug-in, listed by the preset-discovery factory and loaded by their key. A sound
// keeps the chord section as it is.
bool presetFromLocation (const clap_plugin* plugin, uint32_t kind, const char*, const char* key)
{
    auto& p = of (plugin);
    const Preset* preset = kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN ? findPreset (key) : nullptr;
    const auto* hostPresets = static_cast<const clap_host_preset_load*> (p.host->get_extension (p.host, CLAP_EXT_PRESET_LOAD));
    if (preset == nullptr)
    {
        if (hostPresets != nullptr && hostPresets->on_error != nullptr)
            hostPresets->on_error (p.host, kind, nullptr, key, 0, "no such preset");
        return false;
    }
    float values[paramCount];
    for (int i = 0; i < paramCount; ++i) values[i] = p.values[i].load (std::memory_order_relaxed);
    presetValuesOf (*preset, values);
#ifdef REVERIE_SP16
    // End the old sound's gates even when the host has yet to deliver the pad release.
    p.audition.store (0, std::memory_order_relaxed);
    setAll (p, values, valuesChanged | releasePresetNotes);
    p.sp16Screen.soundLoaded (int (preset - presetTable));
    if (p.host->request_process != nullptr)
        p.host->request_process (p.host);
#else
    setAll (p, values);
#endif
    if (p.hostParams != nullptr && p.hostParams->rescan != nullptr)
        p.hostParams->rescan (p.host, CLAP_PARAM_RESCAN_VALUES);
    if (hostPresets != nullptr && hostPresets->loaded != nullptr)
        hostPresets->loaded (p.host, kind, nullptr, key);
    return true;
}

const clap_plugin_preset_load presetExtension { presetFromLocation };

// Ports: one stereo out (Melodee plays a mono port on the left only), one note input (CLAP notes or MIDI).
uint32_t audioCount (const clap_plugin*, bool input) { return input ? 0 : 1; }
bool audioGet (const clap_plugin*, uint32_t index, bool input, clap_audio_port_info* info)
{
    if (input || index != 0)
        return false;
    *info = {};
    info->id = 0;
    std::snprintf (info->name, sizeof (info->name), "Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports audioExtension { audioCount, audioGet };

uint32_t noteCount (const clap_plugin*, bool input) { return input ? 1 : 0; }
bool noteGet (const clap_plugin*, uint32_t index, bool input, clap_note_port_info* info)
{
    if (! input || index != 0)
        return false;
    *info = {};
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf (info->name, sizeof (info->name), "Notes");
    return true;
}
const clap_plugin_note_ports noteExtension { noteCount, noteGet };

// The plug-in -------------------------------------------------------------------------------------------------

bool pluginInit (const clap_plugin* plugin)
{
    auto& p = of (plugin);
    for (int i = 0; i < paramCount; ++i)
    {
        p.values[i].store (paramTable[i].def, std::memory_order_relaxed);
        applyEngineValue (p, i, paramTable[i].def);
    }
    (void) WaveBank::get(); // the waves, made once (main thread)
#ifndef REVERIE_SP16
    (void) padsJson();
#endif
    p.hostParams = static_cast<const clap_host_params*> (p.host->get_extension (p.host, CLAP_EXT_PARAMS));
    p.hostRemote = static_cast<const clap_host_remote_controls*> (p.host->get_extension (p.host, CLAP_EXT_REMOTE_CONTROLS));
    if (! p.hostRemote)
        p.hostRemote = static_cast<const clap_host_remote_controls*> (p.host->get_extension (p.host, CLAP_EXT_REMOTE_CONTROLS_COMPAT));
#ifndef REVERIE_SP16
    p.hostScreen = static_cast<const melodee_screen_host_t*> (p.host->get_extension (p.host, MELODEE_SCREEN_CLAP_HOST));
#else
    const auto* s16 = static_cast<const sixteen_host_screen_t*> (p.host->get_extension (p.host, SIXTEEN_EXT_SCREEN_HOST));
    if (s16 != nullptr && s16->struct_size >= sizeof (sixteen_host_screen_t) && s16->version >= SIXTEEN_SCREEN_VERSION)
        p.hostScreen16 = s16;
    p.hostTimer = static_cast<const clap_host_timer_support_t*> (p.host->get_extension (p.host, CLAP_EXT_TIMER_SUPPORT));
    p.hostState = static_cast<const clap_host_state*> (p.host->get_extension (p.host, CLAP_EXT_STATE));
#endif
    return true;
}

void pluginDestroy (const clap_plugin* plugin)
{
    auto* p = &of (plugin);
#ifdef REVERIE_SP16
    if (p->screenTimerId != CLAP_INVALID_ID && p->hostTimer != nullptr && p->hostTimer->unregister_timer != nullptr)
    {
        p->hostTimer->unregister_timer (p->host, p->screenTimerId);
        p->screenTimerId = CLAP_INVALID_ID;
    }
#endif
    p->~Plugin();
    ::operator delete (p, std::align_val_t (64));
}

bool pluginActivate (const clap_plugin* plugin, double rate, uint32_t, uint32_t maxFrames)
{
    auto& p = of (plugin);
    if (! (rate >= 8000.0 && rate <= 192000.0))
        return false;
    for (int i = 0; i < paramCount; ++i)
    {
        const float v = p.values[i].load (std::memory_order_relaxed);
        applyEngineValue (p, i, v);
    }
    p.mainChanges.store (0, std::memory_order_relaxed);
    p.spare.assign (std::max<uint32_t> (maxFrames, 1) + 16, 0.0f);
    p.engine.prepare (rate);
#ifdef REVERIE_SP16
    p.auditionTimeout = static_cast<uint32_t> (rate * 0.75);
    p.presetFade.prepare (rate);
    p.auditionFrames = 0;
    p.auditionKey = -1;
#endif
    p.active = true;
    return true;
}

void pluginDeactivate (const clap_plugin* plugin)
{
    auto& p = of (plugin);
    p.active = false;
    p.engine.deactivate();
}
bool pluginStart (const clap_plugin*) { return true; }
void pluginStop (const clap_plugin*) {}
void pluginReset (const clap_plugin* plugin)
{
    auto& p = of (plugin);
    p.engine.reset();
#ifdef REVERIE_SP16
    p.audition.store (0, std::memory_order_relaxed);
    p.auditionKey = -1;
    p.auditionFrames = 0;
    p.presetFade.reset();
#endif
}

// Denormals: flushed to zero for the block (filters, envelopes and reverb tails decay into them).
struct FlushDenormals
{
#if defined(__aarch64__)
    uint64_t saved;
    FlushDenormals() { asm volatile ("mrs %0, fpcr" : "=r"(saved)); asm volatile ("msr fpcr, %0" ::"r"(saved | (1ull << 24))); }
    ~FlushDenormals() { asm volatile ("msr fpcr, %0" ::"r"(saved)); }
#elif defined(__arm__) && defined(REVERIE_SP16)
    uint32_t saved;
    FlushDenormals() { asm volatile ("vmrs %0, fpscr" : "=r"(saved)); asm volatile ("vmsr fpscr, %0" ::"r"(saved | (1u << 24))); }
    ~FlushDenormals() { asm volatile ("vmsr fpscr, %0" ::"r"(saved)); }
#elif defined(__SSE__)
    unsigned saved;
    FlushDenormals() { saved = __builtin_ia32_stmxcsr(); __builtin_ia32_ldmxcsr (saved | 0x8040); }
    ~FlushDenormals() { __builtin_ia32_ldmxcsr (saved); }
#endif
};

#ifdef REVERIE_SP16
REVERIE_AUDIO_CODE (playAudition) __attribute__((noinline)) void playAudition (Plugin& p, uint32_t frames, uint32_t touch)
{
    if (touch & auditionStrike)
        touch = p.audition.fetch_and (~auditionStrike, std::memory_order_acq_rel);
    const bool strike = (touch & auditionStrike) != 0;
    if (! strike && p.auditionKey < 0)
        return;
    const uint32_t heartbeat = p.auditionHeartbeat.load (std::memory_order_relaxed);
    if (strike || heartbeat != p.seenAuditionHeartbeat)
    {
        p.seenAuditionHeartbeat = heartbeat;
        p.auditionFrames = 0;
    }
    if (p.auditionKey >= 0 && (strike || (touch & auditionHeld) == 0 || p.auditionFrames >= p.auditionTimeout))
    {
        p.engine.noteOff (p.auditionKey);
        p.auditionKey = -1;
    }
    if (strike && p.applied[ParamId::inputMode] == 0.0f)
    {
        p.auditionKey = auditionKeyBase + int (touch & auditionSlotMask);
        p.engine.noteOn (p.auditionKey, 0.8f);
    }
    p.auditionFrames += frames;
}

// Avoid the full audition call on pad-only blocks. A held audition still needs its release and timeout checks.
inline void playAudition (Plugin& p, uint32_t frames)
{
    const uint32_t touch = p.audition.load (std::memory_order_acquire);
    if ((touch & auditionStrike) != 0 || p.auditionKey >= 0)
        playAudition (p, frames, touch);
}
#endif

#if defined(REVERIE_SP16) && defined(__arm__)
// Closes the audio thread's group of functions (REVERIE_AUDIO_CODE in fx.h) on a 64-byte boundary. Whatever order
// the group takes, the code after it then stays where it was, and tools/sp16-code-order.py can tell where every
// line of every function will sit. entryInit() calls it once, which keeps it in the link.
REVERIE_AUDIO_CODE (end) __attribute__((noinline, aligned (64))) void audioCodeEnd() { asm (""); }
#endif

REVERIE_AUDIO_CODE (pluginProcess) clap_process_status pluginProcess (const clap_plugin* plugin, const clap_process* process)
{
    auto& p = of (plugin);
    FlushDenormals flush;
    const uint32_t frames = process->frames_count;
    if (process->audio_outputs_count < 1 || process->audio_outputs[0].channel_count < 1)
        return CLAP_PROCESS_ERROR;
    float* left = process->audio_outputs[0].data32[0];
    float* right = process->audio_outputs[0].channel_count > 1 ? process->audio_outputs[0].data32[1] : nullptr;
    if (right == nullptr)
    {
        if (p.spare.size() < frames) return CLAP_PROCESS_ERROR;
        right = p.spare.data();
    }

    if (const auto* t = process->transport)
    {
        const bool playing = (t->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
        const bool placed = (t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0;
        const bool tempo = (t->flags & CLAP_TRANSPORT_HAS_TEMPO) && std::isfinite (t->tempo) && t->tempo > 0.0;
        p.engine.transport (playing && placed, placed ? (double) t->song_pos_beats / (double) CLAP_BEATTIME_FACTOR : 0.0,
                            tempo ? std::min (std::max (t->tempo, 20.0), 999.0) : 120.0);
    }
#ifdef REVERIE_SP16
    // Only take the write side of this cache line when the page has published edits.
    const uint32_t changes = p.mainChanges.load (std::memory_order_relaxed) == 0
        ? 0 : p.mainChanges.exchange (0, std::memory_order_acquire);
#else
    const uint32_t changes = p.mainChanges.exchange (0, std::memory_order_acquire);
#endif
#ifdef REVERIE_SP16
    if (changes & releasePresetNotes)
    {
        p.engine.allNotesOff();
        p.auditionKey = -1;
        p.presetFade.begin();
    }
#endif
    if (changes & valuesChanged)
        for (int i = 0; i < paramCount; ++i)
        {
            const float v = p.values[i].load (std::memory_order_relaxed);
            if (v != p.applied[i])
                applyEngineValue (p, i, v), p.valuesMoved = true;
        }
    tellHost (p, process->out_events, 0);

    // Keep event order and render up to every note, controller and control tick.
    const auto* in = process->in_events;
    const uint32_t count = in != nullptr ? in->size (in) : 0;
    uint32_t at = 0;
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
    uint32_t lastBoundary = 0;
#endif
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* e = in->get (in, i);
        const uint32_t time = std::min (e->time, frames);
        if (time > at)
        {
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
            // The first span starts the audition and establishes the panel clock.
            if (at != 0 && e->space_id == CLAP_CORE_EVENT_SPACE_ID && e->type == CLAP_EVENT_PARAM_VALUE
                && p.engine.canBatchParameter (time - at))
            {
                // Reuse an established pan for the rest of the tick. Otherwise
                // only combine spans that stay on the short-pan path.
                bool reuse = p.engine.canReusePan (at - lastBoundary);
                if (! reuse && time - at < 4)
                {
                    const uint32_t next = i + 1 < count ? std::min (in->get (in, i + 1)->time, frames) : frames;
                    reuse = next - at < Engine::longSpanFrames;
                }
                if (reuse)
                {
                    handle (p, e);
                    continue;
                }
            }
#endif
#ifdef REVERIE_SP16
            if (at == 0) playAudition (p, frames);
#endif
            p.engine.render (left + at, right + at, time - at);
            at = time;
        }
#if defined(REVERIE_SP16) && defined(__arm__) && defined(__ARM_NEON)
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID || e->type != CLAP_EVENT_PARAM_VALUE)
            lastBoundary = at;
#endif
        handle (p, e);
    }
    if (at < frames)
    {
#ifdef REVERIE_SP16
        if (at == 0) playAudition (p, frames);
#endif
        p.engine.render (left + at, right + at, frames - at);
    }

#ifdef REVERIE_SP16
    p.presetFade.apply (left, right, frames);
#endif

    // The page: a chord struck, notes starting or ending, or a value the host moved; it paces its own animation.
    const uint32_t strikes = p.telemetry.strikes.load (std::memory_order_relaxed);
    const uint32_t sounding = p.telemetry.sounding.load (std::memory_order_relaxed);
    const uint32_t held = p.telemetry.padsHeld.load (std::memory_order_relaxed);
    if (p.valuesMoved || strikes != p.shownStrikes || sounding != p.shownSounding || held != p.shownHeld)
    {
        p.shownStrikes = strikes, p.shownSounding = sounding, p.shownHeld = held;
        requestPaint (p);
    }
    p.valuesMoved = false;
#ifdef REVERIE_SP16
    if (p.presetFade.active())
        return CLAP_PROCESS_CONTINUE;
#endif
    return p.engine.quiet() && count == 0 ? CLAP_PROCESS_SLEEP : CLAP_PROCESS_CONTINUE;
}

#ifndef REVERIE_SP16
// Melodee's screen ---------------------------------------------------------------------------------------------

hdui::Host hostOf (const melodee_screen_frame_t* f)
{
    hdui::Host h;
    h.nowMs = f->time_ms;
    h.accent = 0xff000000u | (f->colour & 0x00ffffffu);
    h.shift = f->shift != 0;
    h.playing = f->playing != 0;
    for (int k = 0; k < 3; ++k)
        h.pot[k] = f->pots[k], h.engaged[k] = f->pots_live[k] != 0;
    return h;
}

bool screenDraw (const void* plugin, const melodee_screen_frame_t* f)
{
    if (plugin == nullptr || f == nullptr || f->pixels == nullptr
        || f->area != MELODEE_SCREEN_PAGE
        || f->width != (uint32_t) hdui::width || f->height != (uint32_t) hdui::height
        || f->stride < f->width)
        return false;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    const hdui::Host h = hostOf (f);
    const bool drew = p.screen.paint (h, f->pixels, (int) f->stride, f->redraw_all != 0);
    if (p.screen.animating())
        requestPaint (p);
    return drew;
}

bool applyScreenEdits (Plugin& p, const hdui::Edits& edits)
{
    const int progressionBefore = selectedProgression (p.values);
    bool changed = false;
    for (int i = 0; i < edits.count; ++i)
    {
        const auto& edit = edits.list[i];
        const int index = paramIndex (edit.id);
        if (index < 0)
            continue;
        const float value = clampParam (paramTable[index], edit.value);
        if (p.values[index].load (std::memory_order_relaxed) == value)
            continue;
        p.values[index].store (value, std::memory_order_relaxed);
        p.outgoing.set ((uint32_t) index);
        p.mainChanges.fetch_or (valuesChanged, std::memory_order_release);
        if (! p.active)
            applyEngineValue (p, index, p.values[index].load (std::memory_order_relaxed));
        changed = true;
    }
    if (changed && p.hostParams != nullptr)
    {
        if (p.hostParams->rescan != nullptr)
            p.hostParams->rescan (p.host, CLAP_PARAM_RESCAN_VALUES);
        refreshChordControls (p, progressionBefore);
        if (p.hostParams->request_flush != nullptr)
            p.hostParams->request_flush (p.host);
    }
    return changed;
}

bool screenInput (const void* plugin, const melodee_screen_input_t* e)
{
    if (plugin == nullptr || e == nullptr || e->kind > MELODEE_SCREEN_STEP)
        return false;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    hdui::Edits edits;
    const bool used = p.screen.input ((hdui::Key) e->kind, e->value, e->shift != 0, edits);
    const bool changed = applyScreenEdits (p, edits);
    if (changed && p.host != nullptr && p.host->request_process != nullptr)
        p.host->request_process (p.host);
    if (used)
        requestPaint (p, changed ? MELODEE_SCREEN_RUN : 0);
    return used;
}

void screenControls (const void* plugin, uint32_t ids[3])
{
    if (plugin == nullptr || ids == nullptr)
        return;
    uint32_t chosen[3];
    of (static_cast<const clap_plugin*> (plugin)).screen.knobs (chosen);
    for (int k = 0; k < 3; ++k)
        ids[k] = chosen[k] == hdui::noParam ? MELODEE_SCREEN_NO_CONTROL : paramTable[chosen[k]].id;
}

const melodee_screen_t screenExtension { screenDraw, screenInput, screenControls };
#else
// The SP-16's screen ------------------------------------------------------------------------------------------

void wakeSp16 (Plugin& p)
{
    if (p.host != nullptr && p.host->request_process != nullptr)
        p.host->request_process (p.host);
}

// The page's unmarked edits mark the host's state dirty, once no Motion drag is open.
void markSp16Edits (Plugin& p)
{
    if (! p.sp16Unsaved || p.motionGesture != Plugin::MotionGesture::closed)
        return;
    p.sp16Unsaved = false;
    if (p.hostState != nullptr && p.hostState->mark_dirty != nullptr)
        p.hostState->mark_dirty (p.host);
}

bool applySp16Edits (Plugin& p, bool nextMotionDrag, const hdui::Edits& edits)
{
    const int progressionBefore = selectedProgression (p.values);
    bool changed = false, gestureChanged = false;
    using Motion = Plugin::MotionGesture;
    if (nextMotionDrag && p.motionGesture == Motion::closed)
    {
        if (screenSpace (p) >= 2 + motionReserve)
        {
            for (int axis : { ParamId::motionX, ParamId::motionY })
                pushScreenEvent (p, Plugin::ScreenEvKind::GestureBegin, paramTable[axis].id);
            p.motionGesture = Motion::queued;
        }
        else
            p.motionGesture = Motion::valuesOnly;
        gestureChanged = true;
    }
    for (int i = 0; i < edits.count; ++i)
    {
        const auto& edit = edits.list[i];
        const int index = paramIndex (edit.id);
        if (index < 0)
            continue;
        const float value = clampParam (paramTable[index], edit.value);
        if (p.values[index].load (std::memory_order_relaxed) == value)
            continue;
        p.values[index].store (value, std::memory_order_relaxed);
        p.mainChanges.fetch_or (valuesChanged, std::memory_order_release);
        if (! p.active)
            applyEngineValue (p, index, value);
        const bool paired = p.motionGesture == Motion::queued || p.motionGesture == Motion::coalesced;
        const bool axis = index == ParamId::motionX || index == ParamId::motionY;
        if (paired && axis)
        {
            if (screenSpace (p) > motionReserve)
                pushScreenEvent (p, Plugin::ScreenEvKind::ParamValue, paramTable[index].id, value);
            else
                p.motionGesture = Motion::coalesced;
        }
        else if ((axis && p.motionGesture == Motion::valuesOnly) || screenSpace (p) < 3 + (paired ? motionReserve : 0))
            p.outgoing.set ((uint32_t) index); // No room for a whole gesture. Retry the latest value.
        else
        {
            pushScreenEvent (p, Plugin::ScreenEvKind::GestureBegin, paramTable[index].id);
            pushScreenEvent (p, Plugin::ScreenEvKind::ParamValue, paramTable[index].id, value);
            pushScreenEvent (p, Plugin::ScreenEvKind::GestureEnd, paramTable[index].id);
        }
        changed = true;
    }
    if (! nextMotionDrag && p.motionGesture != Motion::closed)
    {
        finishMotion (p);
        gestureChanged = true;
    }
    if ((changed || gestureChanged) && p.hostParams != nullptr)
    {
        if (changed && p.hostParams->rescan != nullptr)
            p.hostParams->rescan (p.host, CLAP_PARAM_RESCAN_VALUES);
        if (changed)
            refreshChordControls (p, progressionBefore);
        if (p.hostParams->request_flush != nullptr)
            p.hostParams->request_flush (p.host);
    }
    p.sp16Unsaved |= changed;
    markSp16Edits (p);
    return changed || gestureChanged;
}

// `tapped`: the player tapped its tab, so the encoders come back to it from another page (SPEC 6.2).
void suggestSp16Page (Plugin& p, uint32_t prevPage, bool tapped = false)
{
    const uint32_t nowPage = p.sp16Screen.currentPageId();
    if ((tapped || nowPage != prevPage) && p.hostRemote != nullptr && p.hostRemote->suggest_page != nullptr)
        p.hostRemote->suggest_page (p.host, nowPage);
}

void sp16CloseCommon (Plugin& p)
{
    p.sp16Screen.close();
    const bool needFlush = p.motionGesture != Plugin::MotionGesture::closed;
    if (needFlush)
        finishMotion (p);
    if (needFlush && p.hostParams != nullptr && p.hostParams->request_flush != nullptr)
        p.hostParams->request_flush (p.host);
    if (p.audition.exchange (0, std::memory_order_acq_rel) != 0 || (needFlush && p.active))
        wakeSp16 (p);
    markSp16Edits (p); // a Motion drag the closing page ended
}

void pluginOnTimer (const clap_plugin* plugin, clap_id timerId)
{
    auto& p = of (plugin);
    if (timerId == p.screenTimerId && p.sp16Open.load (std::memory_order_relaxed) && p.sp16Moving.load (std::memory_order_relaxed))
        askRedraw16 (p);
}
const clap_plugin_timer_support_t timerExtension { pluginOnTimer };

void loadSp16Sound (const clap_plugin* plugin, int sound)
{
    if (sound >= 0 && presetFromLocation (plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, presetTable[sound].key))
    {
        auto& p = of (plugin);
        p.sp16Unsaved = true; // the sound the page picked (a host's own preset load is the host's to mark)
        markSp16Edits (p);
    }
}

bool sp16TouchCommon (const void* plugin, int32_t phase, int32_t x, int32_t y, bool suggest)
{
    if (plugin == nullptr || phase < SIXTEEN_TOUCH_DOWN || phase > SIXTEEN_TOUCH_UP)
        return false;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    const uint32_t prevPage = p.sp16Screen.currentPageId();
    const auto touch = p.sp16Screen.touch (phase, x, y);
    loadSp16Sound (static_cast<const clap_plugin*> (plugin), touch.sound);
    if (touch.pad >= 0)
        p.audition.store (auditionHeld | auditionStrike | uint32_t (touch.pad), std::memory_order_release);
    else if (touch.release)
        p.audition.fetch_and (~auditionHeld, std::memory_order_release);
    const bool edited = applySp16Edits (p, p.sp16Screen.draggingMotion(), touch.edits);
    if (touch.pad >= 0 || touch.release || edited)
        wakeSp16 (p);
    if (touch.used && p.sp16Open.load (std::memory_order_relaxed))
    {
        p.sp16Moving.store (true, std::memory_order_relaxed);
        askRedraw16 (p);
    }
    if (suggest)
        suggestSp16Page (p, prevPage, touch.tab);
    return touch.used;
}

bool sp16TurnCommon (const void* plugin, int32_t delta, bool suggest)
{
    if (plugin == nullptr)
        return false;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    const uint32_t prevPage = p.sp16Screen.currentPageId();
    const bool used = p.sp16Screen.turn (delta);
    if (used && p.sp16Open.load (std::memory_order_relaxed))
    {
        p.sp16Moving.store (true, std::memory_order_relaxed);
        askRedraw16 (p);
    }
    if (suggest)
        suggestSp16Page (p, prevPage);
    return used;
}

bool sp16PushCommon (const void* plugin, bool suggest)
{
    if (plugin == nullptr)
        return false;
    const auto* clap = static_cast<const clap_plugin*> (plugin);
    auto& p = of (clap);
    const uint32_t prevPage = p.sp16Screen.currentPageId();
    loadSp16Sound (clap, p.sp16Screen.push());
    if (p.sp16Open.load (std::memory_order_relaxed))
    {
        p.sp16Moving.store (true, std::memory_order_relaxed);
        askRedraw16 (p);
    }
    if (suggest)
        suggestSp16Page (p, prevPage);
    return true;
}

// org.sixteen.screen/2 (SPEC 9.1)
bool sp16V2PreferredSize (const void*, uint16_t* w, uint16_t* h)
{
    if (w == nullptr || h == nullptr)
        return false;
    *w = SIXTEEN_SCREEN_DEFAULT_WIDTH;
    *h = SIXTEEN_SCREEN_DEFAULT_HEIGHT;
    return true;
}

void sp16V2Open (const void* plugin, uint16_t, uint16_t)
{
    if (plugin == nullptr)
        return;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    p.sp16Screen.open();
    p.sp16Open.store (true, std::memory_order_release);
    p.sp16Moving.store (true, std::memory_order_relaxed);
    clearRedraw16 (p);
    if (p.screenTimerId == CLAP_INVALID_ID && p.hostTimer != nullptr && p.hostTimer->register_timer != nullptr)
    {
        clap_id id = CLAP_INVALID_ID;
        if (p.hostTimer->register_timer (p.host, 40u, &id))
            p.screenTimerId = id;
    }
    if (p.hostRemote != nullptr && p.hostRemote->suggest_page != nullptr)
        p.hostRemote->suggest_page (p.host, p.sp16Screen.currentPageId());
    askRedraw16 (p);
}

void sp16V2Close (const void* plugin)
{
    if (plugin == nullptr)
        return;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    p.sp16Open.store (false, std::memory_order_release);
    if (p.screenTimerId != CLAP_INVALID_ID && p.hostTimer != nullptr && p.hostTimer->unregister_timer != nullptr)
    {
        p.hostTimer->unregister_timer (p.host, p.screenTimerId);
        p.screenTimerId = CLAP_INVALID_ID;
    }
    sp16CloseCommon (p);
}

uint32_t sp16V2Render (const void* plugin, const sixteen_screen_surface_t* surface, bool full,
                       sixteen_screen_rect_t* dirty, uint32_t maxDirty)
{
    if (plugin == nullptr || surface == nullptr || surface->pixels == nullptr
        || surface->struct_size < offsetof (sixteen_screen_surface_t, now_ms) + sizeof (surface->now_ms)
        || surface->version != SIXTEEN_SCREEN_VERSION || surface->stride < surface->width)
        return 0;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    clearRedraw16 (p);
    if (p.audition.load (std::memory_order_relaxed) & auditionHeld)
        p.auditionHeartbeat.fetch_add (1, std::memory_order_relaxed);
    bool moving = false;
    const uint32_t count = p.sp16Screen.renderV2 (surface->pixels, surface->width, surface->height, surface->stride,
                                                  surface->now_ms, full, dirty, maxDirty, &moving);
    p.sp16Moving.store (moving, std::memory_order_relaxed);
    return count;
}

bool sp16V2Touch (const void* plugin, int32_t phase, int32_t x, int32_t y) { return sp16TouchCommon (plugin, phase, x, y, true); }
bool sp16V2Turn (const void* plugin, int32_t delta) { return sp16TurnCommon (plugin, delta, true); }
bool sp16V2Push (const void* plugin) { return sp16PushCommon (plugin, true); }

const sixteen_plugin_screen_t sp16V2Extension { sizeof (sixteen_plugin_screen_t),
                                                SIXTEEN_SCREEN_VERSION,
                                                sp16V2PreferredSize,
                                                sp16V2Open,
                                                sp16V2Close,
                                                sp16V2Render,
                                                sp16V2Touch,
                                                sp16V2Turn,
                                                sp16V2Push };

// org.sixteen.screen/1 (SPEC 9.2, frozen: kept beside /2 for v1 hosts)
void sp16Close (const void* plugin)
{
    if (plugin != nullptr)
        sp16CloseCommon (of (static_cast<const clap_plugin*> (plugin)));
}

bool sp16Render (const void* plugin, const sixteen_screen_surface_v1_t* surface, bool full)
{
    if (plugin == nullptr || surface == nullptr)
        return false;
    auto& p = of (static_cast<const clap_plugin*> (plugin));
    if (p.audition.load (std::memory_order_relaxed) & auditionHeld)
        p.auditionHeartbeat.fetch_add (1, std::memory_order_relaxed);
    return p.sp16Screen.render (*surface, full);
}

bool sp16Touch (const void* plugin, int32_t phase, int32_t x, int32_t y) { return sp16TouchCommon (plugin, phase, x, y, false); }
bool sp16Turn (const void* plugin, int32_t delta) { return sp16TurnCommon (plugin, delta, false); }
bool sp16Push (const void* plugin) { return sp16PushCommon (plugin, false); }

bool sp16Knobs (const void* plugin, uint32_t ids[6], char label[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE])
{
    if (plugin == nullptr || ids == nullptr || label == nullptr)
        return false;
    of (static_cast<const clap_plugin*> (plugin)).sp16Screen.knobs (ids, label);
    return true;
}

const sixteen_plugin_screen_v1_t sp16Extension { nullptr, sp16Close, sp16Render, sp16Touch, sp16Turn, sp16Push, sp16Knobs };

// org.sixteen.transpose/1 (SPEC 4.10): a pad's key picks its chord, so the host passes the track transpose here.
void setTranspose (const clap_plugin* plugin, int32_t semitones)
{
    if (plugin != nullptr)
        of (plugin).engine.setTranspose (semitones);
}
const sixteen_plugin_transpose_t transposeExtension { sizeof (sixteen_plugin_transpose_t), SIXTEEN_TRANSPOSE_VERSION, setTranspose };
#endif

const void* pluginExtension (const clap_plugin*, const char* id)
{
#ifdef REVERIE_SP16
    if (std::strcmp (id, SIXTEEN_EXT_SCREEN) == 0) return &sp16V2Extension;
    if (std::strcmp (id, SIXTEEN_EXT_SCREEN_V1) == 0) return &sp16Extension;
    if (std::strcmp (id, CLAP_EXT_TIMER_SUPPORT) == 0) return &timerExtension;
    if (std::strcmp (id, SIXTEEN_EXT_TRANSPOSE) == 0) return &transposeExtension;
#else
    if (std::strcmp (id, MELODEE_SCREEN_CLAP) == 0) return &screenExtension;
#endif
    if (std::strcmp (id, CLAP_EXT_REMOTE_CONTROLS) == 0 || std::strcmp (id, CLAP_EXT_REMOTE_CONTROLS_COMPAT) == 0) return &remoteExtension;
    if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &paramsExtension;
    if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &stateExtension;
    if (std::strcmp (id, CLAP_EXT_AUDIO_PORTS) == 0) return &audioExtension;
    if (std::strcmp (id, CLAP_EXT_NOTE_PORTS) == 0) return &noteExtension;
    if (std::strcmp (id, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp (id, CLAP_EXT_PRESET_LOAD_COMPAT) == 0) return &presetExtension;
    return nullptr;
}

void pluginMainThread (const clap_plugin* plugin) { refreshChordControls (of (plugin)); }

// Factory -----------------------------------------------------------------------------------------------------

uint32_t factoryCount (const clap_plugin_factory*) { return 1; }
const clap_plugin_descriptor* factoryDescriptor (const clap_plugin_factory*, uint32_t index) { return index == 0 ? &descriptor : nullptr; }

const clap_plugin* factoryCreate (const clap_plugin_factory*, const clap_host* host, const char* id)
{
    if (host == nullptr || id == nullptr || ! clap_version_is_compatible (host->clap_version) || std::strcmp (id, descriptor.id) != 0)
        return nullptr;
    void* memory = ::operator new (sizeof (Plugin), std::align_val_t (64), std::nothrow);
    if (memory == nullptr)
        return nullptr;
    auto* p = new (memory) Plugin();
    p->host = host;
    p->clap = { &descriptor, p, pluginInit, pluginDestroy, pluginActivate, pluginDeactivate, pluginStart, pluginStop,
                pluginReset, pluginProcess, pluginExtension, pluginMainThread };
    return &p->clap;
}

const clap_plugin_factory factory { factoryCount, factoryDescriptor, factoryCreate };

// Preset discovery: one provider, one location inside the plug-in, the sounds of presets.h.
const clap_preset_discovery_provider_descriptor presetProviderDescriptor { CLAP_VERSION, "com.hdslave.reverie.presets",
                                                                           "hdslave Reverie sounds", "hdslave" };

bool providerInit (const clap_preset_discovery_provider* provider)
{
    const auto* indexer = static_cast<const clap_preset_discovery_indexer*> (provider->provider_data);
    const clap_preset_discovery_location location { CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT, "Factory",
                                                    CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr };
    return indexer->declare_location (indexer, &location);
}

void providerDestroy (const clap_preset_discovery_provider* provider) { delete provider; }

bool providerMetadata (const clap_preset_discovery_provider*, uint32_t kind, const char*, const clap_preset_discovery_metadata_receiver* r)
{
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN)
        return false;
    const clap_universal_plugin_id plugin { "clap", descriptor.id };
    for (const auto& preset : presetTable)
    {
        if (! r->begin_preset (r, preset.name, preset.key))
            break;
        r->add_plugin_id (r, &plugin);
        r->set_flags (r, CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT);
        r->add_creator (r, "hdslave");
    }
    return true;
}

const void* providerExtension (const clap_preset_discovery_provider*, const char*) { return nullptr; }

uint32_t presetFactoryCount (const clap_preset_discovery_factory*) { return 1; }
const clap_preset_discovery_provider_descriptor* presetFactoryDescriptor (const clap_preset_discovery_factory*, uint32_t index)
{
    return index == 0 ? &presetProviderDescriptor : nullptr;
}
const clap_preset_discovery_provider* presetFactoryCreate (const clap_preset_discovery_factory*, const clap_preset_discovery_indexer* indexer,
                                                           const char* id)
{
    if (indexer == nullptr || id == nullptr || std::strcmp (id, presetProviderDescriptor.id) != 0)
        return nullptr;
    return new (std::nothrow) clap_preset_discovery_provider { &presetProviderDescriptor, const_cast<clap_preset_discovery_indexer*> (indexer),
                                                               providerInit, providerDestroy, providerMetadata, providerExtension };
}

const clap_preset_discovery_factory presetFactory { presetFactoryCount, presetFactoryDescriptor, presetFactoryCreate };

bool entryInit (const char*)
{
#if defined(REVERIE_SP16) && defined(__arm__)
    audioCodeEnd();
#endif
    return true;
}
void entryDeinit() {}
const void* entryFactory (const char* id)
{
    if (std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0) return &factory;
    if (std::strcmp (id, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0 || std::strcmp (id, CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT) == 0)
        return &presetFactory;
    return nullptr;
}
} // namespace
} // namespace reverie

extern "C" CLAP_EXPORT const clap_plugin_entry clap_entry { CLAP_VERSION, reverie::entryInit, reverie::entryDeinit, reverie::entryFactory };
