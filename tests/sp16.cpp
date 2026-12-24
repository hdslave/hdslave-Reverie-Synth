// Black-box CLAP screen contract test. Runs on the native preview and the ARMv7 device build.
#include "png.h"
#include <sixteen/screen.h>
#include <sixteen/screen-v1.h>
#include <sixteen/transpose.h>
#include "presets.h"
#include "engine.h"
#include "mood_notes.h"

#include <clap/clap.h>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace reverie::ParamId;
constexpr int canvasWidth = SIXTEEN_SCREEN_V1_WIDTH, height = SIXTEEN_SCREEN_V1_HEIGHT, stride = canvasWidth + 12;
constexpr uint32_t guard = 0x12345678;
int wakes = 0;

struct Fixture
{
    clap_host host {};
    const clap_plugin* plugin = nullptr;
    const sixteen_plugin_screen_v1_t* screen = nullptr;
    const clap_plugin_params_t* params = nullptr;
    clap_event_note_t note {};
    bool sendNote = false;
    clap_input_events_t in {};
    clap_audio_buffer_t audio {};
    clap_process_t process {};
    float left[256] {}, right[256] {};
    float* channels[2] = { left, right };
    std::vector<uint32_t> pixels = std::vector<uint32_t> (stride * height, guard);
    sixteen_screen_surface_v1_t surface { pixels.data(), canvasWidth, height, stride, 0 };

    void attach (const clap_plugin_factory_t& factory)
    {
        host.clap_version = CLAP_VERSION;
        host.name = "Screen test";
        host.get_extension = [] (const clap_host*, const char*) -> const void* { return nullptr; };
        host.request_process = [] (const clap_host*) { ++wakes; };
        plugin = factory.create_plugin (&factory, &host, factory.get_plugin_descriptor (&factory, 0)->id);
        assert (plugin && plugin->init (plugin));
        screen = static_cast<const sixteen_plugin_screen_v1_t*> (plugin->get_extension (plugin, SIXTEEN_EXT_SCREEN_V1));
        params = static_cast<const clap_plugin_params_t*> (plugin->get_extension (plugin, CLAP_EXT_PARAMS));
        assert (! plugin->get_extension (plugin, "melodee.screen/1")); // the MPC edition's page
        assert (screen && params && plugin->activate (plugin, 48000.0, 1, 256) && plugin->start_processing (plugin));

        in.ctx = this;
        in.size = [] (const clap_input_events_t* e) -> uint32_t { return static_cast<Fixture*> (e->ctx)->sendNote ? 1 : 0; };
        in.get = [] (const clap_input_events_t* e, uint32_t) -> const clap_event_header_t* { return &static_cast<Fixture*> (e->ctx)->note.header; };
        audio.channel_count = 2;
        audio.data32 = channels;
        process.audio_outputs_count = 1;
        process.audio_outputs = &audio;
        process.frames_count = 256;
        process.in_events = &in;
    }

    void stop()
    {
        plugin->stop_processing (plugin);
        plugin->deactivate (plugin);
        plugin->destroy (plugin);
    }

    double value (uint32_t id)
    {
        double v = 0.0;
        assert (params->get_value (plugin, id, &v));
        return v;
    }

    void setValue (uint32_t id, double value)
    {
        clap_event_param_value event { { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 },
                                       id, nullptr, -1, -1, -1, -1, value };
        clap_input_events changes { &event,
            [] (const clap_input_events*) { return 1u; },
            [] (const clap_input_events* e, uint32_t) { return &static_cast<const clap_event_param_value*> (e->ctx)->header; } };
        params->flush (plugin, &changes, nullptr);
    }

    std::array<double, count> values()
    {
        std::array<double, count> result {};
        for (uint32_t id = 0; id < count; ++id) result[id] = value (reverie::paramTable[id].id);
        return result;
    }

    bool touch (int phase, int x, int y) { return screen->touch (plugin, phase, x, y); }

    bool frame (bool forced = false)
    {
        surface.now_ms += 45;
        return screen->render (plugin, &surface, forced);
    }

    void capture (const char* folder, const char* name)
    {
        if (! folder) return;
        const std::string path = std::string (folder) + "/" + name + ".png";
        assert (writePng (path.c_str(), pixels.data(), canvasWidth, height, stride));
    }

    float block (int event = -1, int keyNumber = 36, int32_t noteId = 7, double vel = 0.8)
    {
        sendNote = event != -1;
        if (sendNote)
        {
            note = {};
            note.header = { sizeof (note), 0, CLAP_CORE_EVENT_SPACE_ID, uint16_t (event), 0 };
            note.note_id = noteId;
            note.key = static_cast<int16_t> (keyNumber);
            note.velocity = vel;
        }
        assert (plugin->process (plugin, &process) != CLAP_PROCESS_ERROR);
        float peak = 0.0f;
        for (int i = 0; i < 256; ++i)
        {
            assert (std::isfinite (left[i]) && std::isfinite (right[i]));
            peak = std::max (peak, std::max (std::abs (left[i]), std::abs (right[i])));
        }
        return peak;
    }

    int padSample (int slot) const { return (135 + (3 - slot / 4) * 33) * stride + 56 + (slot % 4) * 94; }
    uint32_t padPixel (int slot) const { return pixels[padSample (slot)]; }
    uint32_t heldPads (const std::vector<uint32_t>& idle) const
    {
        uint32_t held = 0;
        for (int slot = 0; slot < 16; ++slot)
            if (padPixel (slot) != idle[padSample (slot)]) held |= 1u << slot;
        return held;
    }
};
// Read the actual CLAP provider as the host does, including the display name and stable load key.
void checkFactoryList (const clap_plugin_entry_t* entry)
{
    const auto* factory = static_cast<const clap_preset_discovery_factory*> (entry->get_factory (CLAP_PRESET_DISCOVERY_FACTORY_ID));
    assert (factory && factory->count (factory) == 1);
    clap_preset_discovery_indexer indexer {};
    indexer.clap_version = CLAP_VERSION;
    indexer.name = "Screen test";
    indexer.declare_location = [] (const clap_preset_discovery_indexer*, const clap_preset_discovery_location* location) {
        return location && location->kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN;
    };
    const auto* provider = factory->create (factory, &indexer, factory->get_descriptor (factory, 0)->id);
    assert (provider && provider->init (provider));
    std::vector<std::pair<std::string, std::string>> sounds;
    clap_preset_discovery_metadata_receiver receiver {};
    receiver.receiver_data = &sounds;
    receiver.begin_preset = [] (const clap_preset_discovery_metadata_receiver* r, const char* name, const char* key) {
        static_cast<decltype (sounds)*> (r->receiver_data)->emplace_back (name, key);
        return true;
    };
    receiver.add_plugin_id = [] (const clap_preset_discovery_metadata_receiver*, const clap_universal_plugin_id*) {};
    receiver.set_flags = [] (const clap_preset_discovery_metadata_receiver*, uint32_t) {};
    receiver.add_creator = [] (const clap_preset_discovery_metadata_receiver*, const char*) {};
    assert (provider->get_metadata (provider, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &receiver));
    provider->destroy (provider);
    const std::pair<std::string, std::string> additions[] = {
        { "Undertow Wah", "undertow-wah" }, { "Opal Rain", "opal-rain" }, { "Lantern Ferry", "lantern-ferry" },
        { "Cinder Cello", "cinder-cello" }, { "Cloud Loom", "cloud-loom" }
    };
    assert (sounds.size() == reverie::presetCount && sounds.size() >= 25);
    assert (std::equal (std::begin (additions), std::end (additions), sounds.begin() + 20));
}

void checkProgressionRecall (Fixture& f)
{
    using namespace reverie;
    assert (f.value (99) == 0 && f.value (100) == 0);
    clap_param_info info {};
    assert (f.params->get_info (f.plugin, originalProgression, &info) && info.id == 99 && info.max_value == 45);
    char name[32];
    for (int i = 0; i < progressionCount; ++i)
    {
        assert (f.params->value_to_text (f.plugin, 99, i, name, sizeof (name)));
        assert (std::strcmp (name, progressionTable[i].name) == 0);
    }
    const auto* state = static_cast<const clap_plugin_state*> (f.plugin->get_extension (f.plugin, CLAP_EXT_STATE));
    struct OldState {
        char tag[4];
        uint32_t version, count;
        struct { uint32_t id; float value; } pairs[3];
    } old { { 'R', 'V', 'R', 'E' }, 2, 3, {{ 0, 207 }, { 97, 18 }, { 98, -3 }} };
    static_assert (sizeof (old) == 36);
    size_t at = 0;
    struct Reader { const OldState& old; size_t& at; } reader { old, at };
    clap_istream stream { &reader, [] (const clap_istream* stream, void* data, uint64_t n) -> int64_t {
        auto& r = *static_cast<Reader*> (stream->ctx);
        n = std::min<uint64_t> (n, sizeof (r.old) - r.at);
        std::memcpy (data, reinterpret_cast<const uint8_t*> (&r.old) + r.at, n);
        r.at += n;
        return (int64_t) n;
    } };
    f.setValue (publicId (inputMode), 1);
    assert (state && state->load (f.plugin, &stream));
    assert (f.value (publicId (inputMode)) == 0);
    assert (f.value (100) == 1 && f.value (0) == 207 && f.value (97) == 18 && f.value (98) == -3);
    assert (f.params->value_to_text (f.plugin, 0, 207, name, sizeof (name)) && std::strcmp (name, "Onward") == 0);
    old.version = 1;
    old.count = 1;
    old.pairs[0].value = 45;
    at = 0;
    assert (state->load (f.plugin, &stream));
    assert (f.value (100) == 0 && f.value (99) == 45 && f.value (97) == 0);
    assert (f.params->value_to_text (f.plugin, 99, 45, name, sizeof (name)) && std::strcmp (name, "Moonstone") == 0);
    f.setValue (99, 0);
    f.setValue (0, 0);

    uint64_t hash = 14695981039346656037ull;
    auto add = [&] (int value) { hash = (hash ^ (uint8_t) value) * 1099511628211ull; };
    float values[paramCount] {};
    for (int p = 0; p < progressionCount; ++p)
    {
        values[originalProgression] = (float) p;
        for (int style = 0; style < Voicing::count; ++style)
            for (int tonic = 0; tonic < 12; ++tonic)
                for (int pad = 0; pad < padSlots; ++pad)
                {
                    const auto c = performanceChord (selectedProgression (values), style, tonic, pad, 0, 0);
                    add (c.count | (c.hasBass ? 0x80 : 0));
                    for (int i = 0; i < c.count; ++i) add (c.note[i]);
                }
    }
    assert (hash == 0x65792b2a421b52ddull); // 52,992 original desktop pad voicings
}

void checkUndertow (Fixture& f, const char* out)
{
    const auto* loader = static_cast<const clap_plugin_preset_load*> (f.plugin->get_extension (f.plugin, CLAP_EXT_PRESET_LOAD));
    assert (loader);
    auto load = [&] (const char* key) {
        return loader->from_location (f.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key);
    };
    auto openSounds = [&] { assert (f.touch (SIXTEEN_TOUCH_DOWN, 638, 21)); };
    f.setValue (97, 2);
    f.setValue (98, -3);
    f.setValue (strum, 0.45);
    const auto original = f.values();
    assert (load ("undertow-wah"));
    const auto expected = f.values();
    assert (expected[mood] == 2 && expected[moodShift] == -3);
    assert (std::equal (original.begin(), original.begin() + chordSection, expected.begin()));
    assert (expected[phaserMix] == 0.78f && expected[phaserRate] == 0.0f && expected[phaserEnv] == 0.69f);
    openSounds();
    assert (f.frame());
    f.capture (out, "sounds-undertow");
    assert (f.screen->selector_turn (f.plugin, -1) && f.screen->selector_push (f.plugin));
    assert (f.values() != expected);
    // The host load placed focus on Undertow, so one step back lands on Satin Keys.
    const auto preceding = f.values();
    assert (load ("satin-keys") && f.values() == preceding);
    openSounds();
    assert (f.screen->selector_turn (f.plugin, 1) && f.screen->selector_push (f.plugin));
    assert (f.values() == expected);
    assert (load ("reverie"));
    openSounds();
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 86, 262)); // first tile in the fifth row
    assert (f.values() == expected);
    assert (load ("reverie"));
    f.setValue (97, 0);
    f.setValue (98, 0);
}

void checkPerformAnimation (const clap_plugin_factory_t& factory)
{
    Fixture f;
    f.attach (factory);
    f.setValue (motionShape, reverie::Motion::orbit);
    f.setValue (motionSync, 0);
    f.setValue (motionDepth, 1);
    f.setValue (motionRate, 0.75);
    f.setValue (ampRelease, 0.01);
    f.setValue (strum, 0);
    f.setValue (revMix, 0.7);
    f.setValue (revDecay, 0.8);
    f.block (CLAP_EVENT_NOTE_ON);
    assert (f.frame (true));
    auto checkPartial = [&] {
        const auto before = f.pixels;
        assert (f.frame() && f.pixels != before);
        const auto partial = f.pixels;
        assert (f.frame (true) && f.pixels == partial);
    };
    for (int i = 0; i < 45; ++i) f.block();
    checkPartial(); // keyboard and lens while held
    f.setValue (key, 5);
    checkPartial(); // pad labels, fields and header after a parameter edit
    f.block (CLAP_EVENT_NOTE_ON, 40, 8);
    checkPartial(); // pad colors and last strike
    f.block (CLAP_EVENT_NOTE_OFF, 40, 8);
    checkPartial();
    for (int i = 0; i < 45; ++i) f.block();
    f.block (CLAP_EVENT_NOTE_OFF);
    for (int i = 0; i < 20; ++i) f.block();
    assert (f.frame (true));
    float peak = 0.0f;
    for (int i = 0; i < 10; ++i) peak = std::max (peak, f.block());
    assert (peak > 0.001f);
    checkPartial(); // motion cursor during the audible effects tail
    assert (! f.frame());
    f.stop();
}

void checkUndertowAudio (const clap_plugin_factory_t& factory)
{
    Fixture host, touch;
    host.attach (factory);
    touch.attach (factory);
    const auto* loader = static_cast<const clap_plugin_preset_load*> (host.plugin->get_extension (host.plugin, CLAP_EXT_PRESET_LOAD));
    assert (loader && loader->from_location (host.plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "undertow-wah"));
    assert (touch.touch (SIXTEEN_TOUCH_DOWN, 638, 21) && touch.touch (SIXTEEN_TOUCH_DOWN, 86, 262));
    float peak = 0.0f;
    for (int b = 0; b < 80; ++b)
    {
        const int event = b == 0 ? CLAP_EVENT_NOTE_ON : -1;
        peak = std::max (peak, host.block (event, 62));
        touch.block (event, 62);
        assert (std::equal (std::begin (host.left), std::end (host.left), touch.left));
        assert (std::equal (std::begin (host.right), std::end (host.right), touch.right));
    }
    assert (peak > 0.01f);
    touch.setValue (phaserMix, 0.0);
    float difference = 0.0f;
    for (int b = 0; b < 32; ++b)
    {
        host.block();
        touch.block();
        for (int i = 0; i < 256; ++i) difference = std::max (difference, std::abs (host.left[i] - touch.left[i]));
    }
    assert (difference > 0.001f);
    touch.stop();
    host.stop();
}

// An SP-16 host that saves a plug-in's state only once it is marked dirty (freesp16 0.4.1) does not count the
// panel's own value reports as a change of state. So the panel calls clap.state's mark_dirty for what it changes: once
// a Motion drag ends (never while the finger moves), once a sound is loaded from a tile, an arrow or the selector, and
// once for a drag the closing panel ends. Tabs, sections, the selector's banks, auditioned chords, opening and closing
// the panel, the host's own edits and preset loads, and playing mark nothing.
int saveMarkFailures = 0, stateMarks = 0;
#define MARK_CHECK(c) do { if (! (c)) { ++saveMarkFailures; std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

bool checkSaveMarks (const clap_plugin_factory_t& factory)
{
    static const sixteen_host_screen_t screenHost { sizeof (sixteen_host_screen_t), SIXTEEN_SCREEN_VERSION, [] (const void*) {} };
    static const clap_host_timer_support_t timerHost { [] (const clap_host*, uint32_t, clap_id* id) { return id != nullptr && (*id = 1, true); },
                                                       [] (const clap_host*, clap_id) { return true; } };
    static const clap_host_params paramsHost { [] (const clap_host*, clap_param_rescan_flags) {},
                                               [] (const clap_host*, clap_id, clap_param_clear_flags) {}, [] (const clap_host*) {} };
    static const clap_host_preset_load presetHost { [] (const clap_host*, uint32_t, const char*, const char*, int32_t, const char*) {},
                                                    [] (const clap_host*, uint32_t, const char*, const char*) {} };
    static const clap_host_state stateHost { [] (const clap_host*) { ++stateMarks; } };
    clap_host host {};
    host.clap_version = CLAP_VERSION;
    host.name = "SP-16 save-mark test";
    host.get_extension = [] (const clap_host*, const char* id) -> const void* {
        if (std::strcmp (id, SIXTEEN_EXT_SCREEN_HOST) == 0) return &screenHost;
        if (std::strcmp (id, CLAP_EXT_TIMER_SUPPORT) == 0) return &timerHost;
        if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &paramsHost;
        if (std::strcmp (id, CLAP_EXT_PRESET_LOAD) == 0) return &presetHost;
        if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &stateHost;
        return nullptr;
    };
    host.request_process = [] (const clap_host*) {};
    host.request_restart = [] (const clap_host*) {};
    host.request_callback = [] (const clap_host*) {};
    const clap_plugin* plugin = factory.create_plugin (&factory, &host, factory.get_plugin_descriptor (&factory, 0)->id);
    assert (plugin && plugin->init (plugin));
    const auto* v2 = static_cast<const sixteen_plugin_screen_t*> (plugin->get_extension (plugin, SIXTEEN_EXT_SCREEN));
    const auto* params = static_cast<const clap_plugin_params_t*> (plugin->get_extension (plugin, CLAP_EXT_PARAMS));
    const auto* presets = static_cast<const clap_plugin_preset_load*> (plugin->get_extension (plugin, CLAP_EXT_PRESET_LOAD));
    assert (v2 && params && presets && plugin->activate (plugin, 48000.0, 1, 256) && plugin->start_processing (plugin));
    auto value = [&] (uint32_t index) {
        double v = 0.0;
        assert (params->get_value (plugin, reverie::paramTable[index].id, &v));
        return v;
    };
    auto touch = [&] (int phase, int x, int y) { return v2->touch (plugin, phase, x, y); };
    auto tap = [&] (int x, int y) {
        MARK_CHECK (touch (SIXTEEN_TOUCH_DOWN, x, y));
        touch (SIXTEEN_TOUCH_UP, x, y);
    };
    clap_event_note_t note {};
    float left[256] {}, right[256] {};
    float* channels[2] = { left, right };
    clap_audio_buffer_t audio {};
    audio.channel_count = 2;
    audio.data32 = channels;
    clap_input_events_t in { &note, [] (const clap_input_events_t* e) -> uint32_t { return static_cast<const clap_event_note_t*> (e->ctx)->header.size != 0 ? 1 : 0; },
                             [] (const clap_input_events_t* e, uint32_t) { return &static_cast<const clap_event_note_t*> (e->ctx)->header; } };
    clap_output_events_t out { nullptr, [] (const clap_output_events_t*, const clap_event_header_t*) { return true; } };
    auto play = [&] (int blocks, int event = -1) {
        for (int b = 0; b < blocks; ++b)
        {
            note = {};
            if (b == 0 && event != -1)
                note = { { sizeof (note), 0, CLAP_CORE_EVENT_SPACE_ID, uint16_t (event), 0 }, 9, 0, 0, 60, 0.8 };
            clap_process_t process {};
            process.frames_count = 256;
            process.audio_outputs = &audio;
            process.audio_outputs_count = 1;
            process.in_events = &in;
            process.out_events = &out;
            assert (plugin->process (plugin, &process) != CLAP_PROCESS_ERROR);
        }
    };
    uint16_t width = 0, height = 0;
    assert (v2->preferred_size (plugin, &width, &height));

    // Opening, the tabs, the sections, the selector's banks and section push, an auditioned chord and closing: nothing.
    v2->on_open (plugin, width, height);
    for (int x : { 637, 724, 550 })
        tap (x, 60);
    tap (408, 97);
    tap (16, 97);
    MARK_CHECK (v2->selector_turn (plugin, 1));
    MARK_CHECK (v2->selector_turn (plugin, -1));
    MARK_CHECK (v2->selector_push (plugin));
    tap (550, 60);
    tap (52, 231);
    play (8);
    v2->on_close (plugin);
    v2->on_open (plugin, width, height);
    MARK_CHECK (stateMarks == 0);

    // A drag on the Motion field: nothing while the finger moves, one mark at its release.
    const double x0 = value (motionX), y0 = value (motionY);
    MARK_CHECK (touch (SIXTEEN_TOUCH_DOWN, 472, 188));
    MARK_CHECK (touch (SIXTEEN_TOUCH_MOVE, 486, 174));
    MARK_CHECK (touch (SIXTEEN_TOUCH_MOVE, 500, 160));
    MARK_CHECK (value (motionX) != x0 && value (motionY) != y0);
    MARK_CHECK (stateMarks == 0);
    MARK_CHECK (touch (SIXTEEN_TOUCH_UP, 500, 160));
    MARK_CHECK (stateMarks == 1);

    // A sound from a tile (opening the browser marks nothing), from each arrow and from the selector: one mark each.
    const double wave = value (osc1Wave);
    tap (638, 21);
    MARK_CHECK (stateMarks == 1);
    tap (242, 244); // Ethereal Vox
    MARK_CHECK (value (osc1Wave) != wave);
    MARK_CHECK (stateMarks == 2);
    tap (754, 21);
    MARK_CHECK (stateMarks == 3);
    tap (527, 21);
    MARK_CHECK (stateMarks == 4);
    tap (638, 21);
    MARK_CHECK (v2->selector_turn (plugin, 1));
    MARK_CHECK (stateMarks == 4);
    MARK_CHECK (v2->selector_push (plugin));
    MARK_CHECK (stateMarks == 5);

    // The host's own preset load and parameter edit (the host marks those), and a chord held for 64 blocks (16,384
    // frames) and released: nothing.
    MARK_CHECK (presets->from_location (plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "glass-cathedral"));
    clap_event_param_value edit { { sizeof (edit), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 },
                                  reverie::paramTable[motionX].id, nullptr, -1, -1, -1, -1, 0.25 };
    clap_input_events edits { &edit, [] (const clap_input_events*) { return 1u; },
                              [] (const clap_input_events* e, uint32_t) { return &static_cast<const clap_event_param_value*> (e->ctx)->header; } };
    params->flush (plugin, &edits, &out);
    play (64, CLAP_EVENT_NOTE_ON);
    play (16, CLAP_EVENT_NOTE_OFF);
    MARK_CHECK (stateMarks == 5);

    // A Motion drag the closing panel ends: one mark, at the close.
    MARK_CHECK (touch (SIXTEEN_TOUCH_DOWN, 472, 188));
    MARK_CHECK (touch (SIXTEEN_TOUCH_MOVE, 440, 210));
    MARK_CHECK (stateMarks == 5);
    v2->on_close (plugin);
    MARK_CHECK (stateMarks == 6);

    plugin->stop_processing (plugin);
    plugin->deactivate (plugin);
    plugin->destroy (plugin);
    return saveMarkFailures == 0;
}
#if defined(__arm__)
// Force a render boundary before every parameter on one instance with an ignored
// event. The other can group the ramps, but must show and play the same samples.
static void checkParameterSpans (const clap_plugin_factory_t& factory)
{
    Fixture f[2];
    for (auto& synth : f)
    {
        synth.attach (factory);
        synth.setValue (strum, 0);
        synth.setValue (osc1Unison, 4);
        synth.setValue (osc2Unison, 4);
        synth.plugin->reset (synth.plugin);
    }
    using Events = std::vector<const clap_event_header_t*>;
    uint64_t now = 0;
    unsigned saved;
    asm volatile ("vmrs %0, fpscr" : "=r" (saved));
    for (int block = 0; block < 80; ++block)
    {
        // Then change rounding between short callbacks that share a control tick.
        const uint32_t n = block < 48 ? (block % 3 == 0 ? 37 : 64) : 13;
        clap_event_param_value_t edits[64] {};
        clap_event_header_t boundaries[64] {};
        clap_event_note_t note {};
        Events events[2];
        // Start off the tick grid so a panel update cannot hide a missed control tick.
        for (uint32_t i = 1; i < n; ++i)
        {
            boundaries[i] = { sizeof (boundaries[i]), i, 1, 0, 0 }; // outside the core event space
            events[0].push_back (&boundaries[i]);
            auto& edit = edits[i];
            edit.header = { sizeof (edit), i, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            edit.param_id = i % 3 == 0 ? resonance : cutoff;
            edit.value = i % 3 == 0 ? 0.5 : ((now + i) % 31) / 32.0;
            for (auto& list : events) list.push_back (&edit.header);
            if (i == 1u + (uint32_t) (block % 12))
            {
                const bool on = block % 12 < 6;
                note.header = { sizeof (note), i, CLAP_CORE_EVENT_SPACE_ID,
                                uint16_t (on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0 };
                note.note_id = -1;
                note.key = int16_t (42 + block % 6);
                note.velocity = 0.8;
                for (auto& list : events) list.push_back (&note.header);
            }
        }
        for (int k = 0; k < 2; ++k)
        {
            f[k].in = { &events[k],
                [] (const clap_input_events_t* e) { return (uint32_t) static_cast<const Events*> (e->ctx)->size(); },
                [] (const clap_input_events_t* e, uint32_t i) { return (*static_cast<const Events*> (e->ctx))[i]; } };
            f[k].process.frames_count = n;
            f[k].process.steady_time = (int64_t) now;
            const unsigned mode = block < 48 ? 0 : block % 4;
            const unsigned fp = (saved & ~(3u << 22)) | (mode << 22);
            asm volatile ("vmsr fpscr, %0" :: "r" (fp) : "memory");
            f[k].block();
            asm volatile ("vmsr fpscr, %0" :: "r" (saved) : "memory");
            f[k].frame (true);
        }
        assert (std::memcmp (f[0].left, f[1].left, n * sizeof (float)) == 0);
        assert (std::memcmp (f[0].right, f[1].right, n * sizeof (float)) == 0);
        assert (f[0].pixels == f[1].pixels);
        assert (f[0].values() == f[1].values());
        now += n;
    }
    for (auto& synth : f) synth.stop();
}

// Sixteen frames never mix a tick ahead. Compare the same notes and releases
// with two, three and four ticks at once, plus callbacks that split a tick.
static void checkTicksAhead (const clap_plugin_factory_t& factory)
{
    auto play = [&] (unsigned block, int pads) {
        Fixture f;
        assert (block > 0 && block < std::size (f.left)); // room for the guard sample
        f.attach (factory);
        f.setValue (voicing, reverie::Voicing::open);
        f.setValue (strum, 0.09);
        f.setValue (humanize, 0);
        f.setValue (lfoRate, 1);
        f.setValue (motionSync, 1);
        f.setValue (motionRetrig, 1);
        f.setValue (motionDiv, 6);
        f.setValue (motionDepth, 1);
        f.setValue (air, 0.4);
        f.setValue (phaserMix, 0.5);
        f.setValue (phaserEnv, 0.8);
        f.plugin->reset (f.plugin); // settle all controls before the first note
        std::vector<float> stereo;
        auto span = [&] (int event, int key, unsigned frames) {
            while (frames != 0)
            {
                const unsigned n = std::min (frames, block);
                f.process.frames_count = n;
                f.process.steady_time = (int64_t) (stereo.size() / 2);
                f.left[n] = f.right[n] = 17.0f;
                f.block (event, key, key);
                assert (f.left[n] == 17.0f && f.right[n] == 17.0f);
                for (unsigned i = 0; i < n; ++i)
                {
                    stereo.push_back (f.left[i]);
                    stereo.push_back (f.right[i]);
                }
                event = -1;
                frames -= n;
            }
        };
        const int last = 35 + pads;
        for (int key = 36; key < last; ++key) span (CLAP_EVENT_NOTE_ON, key, 83);
        span (CLAP_EVENT_NOTE_ON, last, 2801); // include LFO wraps under every voice
        for (int key = 36; key <= last; ++key) span (CLAP_EVENT_NOTE_OFF, key, 37);
        span (CLAP_EVENT_NOTE_ON, 43, 571); // steal during release, off the tick boundary
        f.stop();
        return stereo;
    };
    // One pad is a single chord, two leave voices free, seven fill all of them and steal.
    for (int pads : { 1, 2, 7 })
    {
        const auto reference = play (16, pads);
        assert (std::any_of (reference.begin(), reference.end(), [] (float x) { return std::fabs (x) > 1e-5f; }));
        for (unsigned block : { 32u, 37u, 48u, 64u })
        {
            const auto actual = play (block, pads);
            assert (actual.size() == reference.size());
            for (size_t i = 0; i < reference.size(); ++i)
                if (std::memcmp (&actual[i], &reference[i], sizeof (float)) != 0)
                {
                    std::fprintf (stderr, "Mismatch with %d pads at block size %u, frame %zu, channel %zu (%a vs %a)\n",
                                  pads, block, i / 2, i % 2, actual[i], reference[i]);
                    assert (false);
                }
        }
    }
}

// Repeat one hand-played pad with a distinct CLAP note ID for each press.
// The default 3 + 2 unison mix hits full polyphony while earlier chords decay.
static uint64_t repeatedPadHash (const clap_plugin_factory_t& factory)
{
    Fixture f;
    f.attach (factory);
    f.plugin->stop_processing (f.plugin);
    f.plugin->deactivate (f.plugin);
    assert (f.plugin->activate (f.plugin, 44100.0, 1, 64) && f.plugin->start_processing (f.plugin));
    f.process.frames_count = 64;
    clap_event_transport_t stopped {};
    stopped.header = { sizeof (stopped), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0 };
    stopped.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
    stopped.tempo = 120.0;
    f.process.transport = &stopped;
    uint64_t hash = 14695981039346656037ull;
    for (int block = 0; block < 8 * 86; ++block)
    {
        f.process.steady_time = block * 64;
        const int at = block % 86;
        const int event = at == 0 ? CLAP_EVENT_NOTE_ON : at == 52 ? CLAP_EVENT_NOTE_OFF : -1;
        f.block (event, 36, 1 + block / 86, at == 0 ? 102.0 / 127.0 : 0.0);
        for (unsigned i = 0; i < f.process.frames_count; ++i)
            for (float sample : { f.left[i], f.right[i] })
            {
                uint32_t bits;
                std::memcpy (&bits, &sample, sizeof (bits));
                hash = (hash ^ bits) * 1099511628211ull;
            }
    }
    f.stop();
    return hash;
}

// Four-frame steals first use nearest rounding. One-frame callbacks then change
// rounding while the same voices and fades still hold those stereo gains.
static uint64_t stealRoundingHash (const clap_plugin_factory_t& factory, bool switchFilters)
{
    Fixture f;
    f.attach (factory);
    f.setValue (voicing, reverie::Voicing::open);
    f.setValue (strum, 0);
    f.setValue (osc1Unison, 4);
    f.setValue (osc2Unison, 4);
    f.setValue (osc1Level, 0.8123);
    f.setValue (osc2Level, 0.6931);
    f.setValue (width, 0.8345);
    for (int key : { 44, 45, 46, 47, 48 }) f.block (CLAP_EVENT_NOTE_ON, key, -1);

    uint32_t saved;
    asm volatile ("vmrs %0, fpscr" : "=r" (saved));
    uint64_t hash = 14695981039346656037ull;
    constexpr uint32_t frames[] = { 4, 1, 4, 7 };
    constexpr unsigned mode[] = { 0, 1, 0, 2 };
    for (int beat = 0; beat < 32; ++beat)
    {
        if (switchFilters)
        {
            // A steal can keep the old filter while the new note uses the next type.
            constexpr int modes[] = { reverie::Filter::lp24, reverie::Filter::hp, reverie::Filter::lp24, reverie::Filter::bp };
            f.setValue (filterType, modes[beat % 4]);
        }
        for (int phase = 0; phase < 4; ++phase)
        {
            const uint32_t fp = (saved & ~(3u << 22)) | (mode[phase] << 22);
            asm volatile ("vmsr fpscr, %0" :: "r" (fp) : "memory");
            f.process.frames_count = frames[phase];
            const bool strike = phase == 0 || phase == 2;
            f.block (strike ? CLAP_EVENT_NOTE_ON : -1, 36 + (beat * 2 + phase / 2) % 16, -1);
            for (unsigned i = 0; i < f.process.frames_count; ++i)
                for (float sample : { f.left[i], f.right[i] })
                {
                    uint32_t bits;
                    std::memcpy (&bits, &sample, sizeof (bits));
                    hash = (hash ^ bits) * 1099511628211ull;
                }
        }
    }
    asm volatile ("vmsr fpscr, %0" :: "r" (saved) : "memory");
    f.stop();
    return hash;
}
#endif

} // namespace

static void checkKeyMode (const clap_plugin_factory_t& factory, const char* out)
{
    Fixture f;
    f.attach (factory);
    const clap_id mode = publicId (inputMode);
    f.setValue (latch, 1);
    f.setValue (ensMix, 0);
    f.setValue (dlyMix, 0);
    f.setValue (revMix, 0);
    f.setValue (ampRelease, 0);
    auto midi = [&] (uint8_t status, uint8_t key, uint8_t value) {
        clap_event_midi_t event { { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 },
                                  0, { status, key, value } };
        clap_input_events list { &event,
            [] (const clap_input_events*) { return 1u; },
            [] (const clap_input_events* e, uint32_t) { return &static_cast<const clap_event_midi_t*> (e->ctx)->header; } };
        f.process.in_events = &list;
        const float peak = f.block();
        f.process.in_events = &f.in;
        return peak;
    };
    midi (0xb0, 64, 127);
    assert (f.value (mode) == 0 && f.frame (true));
    const auto pad = f.padPixel (0);
    assert (f.block (CLAP_EVENT_NOTE_ON) > 0);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 449, 58));
    assert (f.value (mode) == 1 && f.frame() && f.padPixel (0) != pad);
    f.capture (out, "key-mode");
    assert (!f.touch (SIXTEEN_TOUCH_DOWN, 52, 231));
    uint32_t ids[6] {};
    char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE] {};
    assert (f.screen->knobs (f.plugin, ids, tab));
    for (auto id : ids) assert (id == SIXTEEN_SCREEN_V1_INVALID_PARAM_ID);
    for (int i = 0; i < 64; ++i) f.block();
    assert (f.block() == 0);

    // A known sine at the incoming MIDI pitch, even with pad octave and latch set.
    f.setValue (octave, -2);
    f.setValue (strum, 1);
    f.setValue (osc1Wave, 11);
    f.setValue (osc1Pos, 0);
    f.setValue (osc1Unison, 1);
    f.setValue (osc2Level, 0);
    f.setValue (drift, 0);
    f.setValue (air, 0);
    f.setValue (motionDepth, 0);
    f.setValue (lfoPitch, 0);
    assert (midi (0x90, 69, 100) > 0);
    for (int i = 0; i < 48; ++i) f.block();
    int crossings = 0;
    float previous = f.left[255];
    for (int i = 0; i < 48; ++i)
    {
        f.block();
        for (float sample : f.left)
        {
            if (previous <= 0 && sample > 0) ++crossings;
            previous = sample;
        }
    }
    assert (std::abs (crossings * 48000.0 / (48 * 256) - 440.0) < 5.0);
    midi (0x90, 69, 0);
    for (int i = 0; i < 32; ++i) f.block();
    assert (f.block() > 0);
    midi (0xb0, 64, 0);
    for (int i = 0; i < 64; ++i) f.block();
    assert (f.block() == 0);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 449, 58) && f.value (mode) == 0);
    assert (f.value (octave) == -2 && f.value (strum) == 1 && f.value (latch) == 1);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 52, 231));
    f.stop();
}

// org.sixteen.transpose/1 (SPEC 4.10). In Pad Mode a key picks the same chord whatever the track transpose, and the
// chord's notes move. In Key Mode the key's own note moves.
static void checkTranspose (const clap_plugin_factory_t& factory)
{
    using reverie::Engine;
    // Every chord at every transpose a host sends: the same notes moved, by octaves back into the playing range.
    for (int slot = 0; slot < 16; ++slot)
    {
        auto chord = [slot] (int semitones, int oct) {
            reverie::Telemetry shown;
            const auto engine = std::make_unique<Engine> (&shown);
            engine->prepare (48000.0);
            engine->set (strum, 0);
            engine->set (octave, (float) oct);
            engine->setTranspose (semitones);
            engine->noteOn (36 + slot, 0.8f);
            float l[64], r[64];
            engine->render (l, r, 64);
            std::vector<int> notes;
            for (const auto& note : shown.notes)
                if (const int n = note.load(); n >= 0) notes.push_back (n);
            assert (shown.lastSlot.load() == slot && shown.padsHeld.load() == 1u << slot);
            return notes;
        };
        const auto plain = chord (0, 0);
        assert (plain.size() > 2);
        for (int semitones : { -1000, -24, -7, 3, 12, 24, 1000 })
            for (int oct : { -2, 0, 2 })
            {
                auto expected = plain;
                for (int& n : expected)
                {
                    n += semitones + 12 * oct;
                    while (n > 115) n -= 12;
                    while (n < 12) n += 12;
                }
                assert (chord (semitones, oct) == expected);
            }
    }

    // The same through the plug-in's entry, compared sample by sample with a second instance.
    auto offered = [] (Fixture& f) {
        const auto* e = static_cast<const sixteen_plugin_transpose_t*> (f.plugin->get_extension (f.plugin, SIXTEEN_EXT_TRANSPOSE));
        assert (e && e->struct_size >= sizeof (sixteen_plugin_transpose_t) && e->version == SIXTEEN_TRANSPOSE_VERSION && e->set_transpose);
        return e;
    };
    auto state = [] (Fixture& f) {
        std::vector<uint8_t> bytes;
        const auto* e = static_cast<const clap_plugin_state*> (f.plugin->get_extension (f.plugin, CLAP_EXT_STATE));
        const clap_ostream stream { &bytes, [] (const clap_ostream* o, const void* data, uint64_t size) -> int64_t {
            const auto* from = static_cast<const uint8_t*> (data);
            auto& to = *static_cast<std::vector<uint8_t>*> (o->ctx);
            to.insert (to.end(), from, from + size);
            return (int64_t) size;
        } };
        assert (e && e->save (f.plugin, &stream));
        return bytes;
    };
    // Plays one note for a while in both and lets it go. True when every sample is the same.
    auto same = [] (Fixture& a, int keyA, Fixture& b, int keyB, auto held) {
        bool equal = true;
        float peak = 0.0f;
        for (int i = 0; i < 48; ++i)
        {
            const int event = i == 0 ? CLAP_EVENT_NOTE_ON : i == 24 ? CLAP_EVENT_NOTE_OFF : -1;
            if (i == 12) held();
            peak = std::max (peak, a.block (event, keyA));
            b.block (event, keyB);
            equal &= std::equal (std::begin (a.left), std::end (a.left), b.left)
                && std::equal (std::begin (a.right), std::end (a.right), b.right);
        }
        assert (peak > 0.001f);
        return equal;
    };
    const auto nothing = [] {};
    for (int mode : { 0, 1 }) // Pad, Key
    {
        Fixture moved, plain;
        moved.attach (factory);
        plain.attach (factory);
        const auto* transpose = offered (moved);
        for (auto* f : { &moved, &plain })
        {
            f->setValue (publicId (inputMode), mode);
            f->setValue (ampRelease, 0);
            f->setValue (revMix, 0);
        }

        // 0 is what a plug-in that was never told plays, and a second host value of 0 takes a transpose back.
        transpose->set_transpose (moved.plugin, 0);
        assert (same (moved, 40, plain, 40, nothing));
        const auto saved = state (moved);
        transpose->set_transpose (moved.plugin, 5);
        assert (state (moved) == saved); // the host's value, not the plug-in's
        transpose->set_transpose (moved.plugin, 0);
        assert (same (moved, 40, plain, 40, nothing));

        // A note that sounds keeps its pitch, and its off names the key it was struck with.
        assert (same (moved, 40, plain, 40, [&] { transpose->set_transpose (moved.plugin, 12); }));
        // The next one has it. In Pad Mode an octave is what the Oct knob does, in Key Mode it is another key.
        if (mode == 0) plain.setValue (octave, 1);
        assert (same (moved, 40, plain, mode == 0 ? 40 : 52, nothing));
        if (mode == 0)
        {
            // Once the chord has ended, the panel's keyboard shows it dimmed where it sounded.
            for (int i = 0; i < 96; ++i) moved.block(), plain.block();
            auto keyboards = [&] {
                bool equal = true;
                for (int y = 256; y < 278; ++y)
                    equal &= std::equal (moved.pixels.begin() + y * stride + 8, moved.pixels.begin() + y * stride + 381,
                                         plain.pixels.begin() + y * stride + 8);
                return equal;
            };
            assert (moved.frame (true) && plain.frame (true) && keyboards());
            plain.setValue (octave, 0);
            assert (plain.frame (true) && ! keyboards());
        }
        if (mode == 1)
        {
            transpose->set_transpose (moved.plugin, -3);
            assert (same (moved, 40, plain, 37, nothing));
            transpose->set_transpose (moved.plugin, 13);
            assert (same (moved, 120, plain, 121, nothing)); // 133 is past the range
            transpose->set_transpose (moved.plugin, -2);
            assert (same (moved, 0, plain, 10, nothing));
        }
        transpose->set_transpose (moved.plugin, 7);
        assert (! same (moved, 40, plain, 40, nothing));
        plain.stop();
        moved.stop();
    }
    // Called while inactive, on the main thread.
    Fixture early, plain;
    early.attach (factory);
    plain.attach (factory);
    for (auto* f : { &early, &plain })
    {
        f->plugin->stop_processing (f->plugin);
        f->plugin->deactivate (f->plugin);
    }
    offered (early)->set_transpose (early.plugin, 12);
    plain.setValue (octave, 1);
    for (auto* f : { &early, &plain })
        assert (f->plugin->activate (f->plugin, 48000.0, 1, 256) && f->plugin->start_processing (f->plugin));
    assert (same (early, 40, plain, 40, nothing));
    plain.stop();
    early.stop();
}

int main (int argc, char** argv)
{
    assert (argc >= 2);
    void* dylib = dlopen (argv[1], RTLD_NOW | RTLD_LOCAL);
    if (dylib == nullptr) { std::fprintf (stderr, "%s\n", dlerror()); return 1; }
    const auto* entry = static_cast<const clap_plugin_entry_t*> (dlsym (dylib, "clap_entry"));
    assert (entry && entry->init (argv[1]));
    const auto* factory = static_cast<const clap_plugin_factory_t*> (entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    assert (factory);
    checkFactoryList (entry);
    checkPerformAnimation (*factory);
    checkKeyMode (*factory, argc > 2 ? argv[2] : nullptr);
    checkTranspose (*factory);
    checkUndertowAudio (*factory);
    const bool saveMarks = checkSaveMarks (*factory);
    std::printf ("Page edits marked for saving: %s\n", saveMarks ? "PASS" : "FAIL");
    Fixture f;
    f.attach (*factory);
    checkProgressionRecall (f);

    const char* out = argc > 2 ? argv[2] : nullptr;
    const auto* screen = f.screen;
    const auto* plugin = f.plugin;
    assert (f.frame (true));
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < canvasWidth; ++x) assert ((f.pixels[y * stride + x] >> 24) == 255);
        for (int x = canvasWidth; x < stride; ++x) assert (f.pixels[y * stride + x] == guard);
    }
    assert (! f.frame());
    const auto first = f.pixels;
    assert (f.frame (true) && f.pixels == first);
    f.capture (out, "chords");

    // The Mood encoder bank, screen pads and physical chromatic notes must agree.
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 367, 97));
    uint32_t moodIds[6];
    char bankName[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE] {};
    assert (screen->knobs (plugin, moodIds, bankName) && moodIds[0] == 97 && moodIds[1] == 98);
    f.setValue (moodIds[0], 2);
    f.setValue (moodIds[1], -3);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 240, 97));
    uint32_t progIds[6];
    assert (screen->knobs (plugin, progIds, bankName));
    assert (progIds[0] == SIXTEEN_SCREEN_V1_INVALID_PARAM_ID && progIds[1] == SIXTEEN_SCREEN_V1_INVALID_PARAM_ID && progIds[2] == SIXTEEN_SCREEN_V1_INVALID_PARAM_ID);
    assert (progIds[3] == octave && progIds[4] == strum && progIds[5] == SIXTEEN_SCREEN_V1_INVALID_PARAM_ID);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 367, 97));
    assert (f.frame (true));
    const auto moodIdle = f.pixels;
    f.capture (out, "mood");
    for (int slot : { 0, 8, 15 })
    {
        const int x = 52 + 94 * (slot % 4), y = 132 + 33 * (3 - slot / 4);
        assert (f.touch (SIXTEEN_TOUCH_DOWN, x, y));
        f.block();
        f.frame();
        assert (f.heldPads (moodIdle) == (1u << slot));
        assert (f.touch (SIXTEEN_TOUCH_UP, x, y));
        f.block();
        f.block (CLAP_EVENT_NOTE_ON, 60 + slot);
        f.frame();
        assert (f.heldPads (moodIdle) == (1u << slot));
        f.block (CLAP_EVENT_NOTE_OFF, 60 + slot);
        f.frame();
        assert (f.heldPads (moodIdle) == 0u);
    }
    f.setValue (moodIds[0], 0);
    f.setValue (moodIds[1], 0);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 240, 97)); // progression bank

    assert (screen->knobs (plugin, progIds, bankName));
    assert (progIds[0] == 99 && progIds[1] == voicing && progIds[2] == key && progIds[5] == 100);
    f.setValue (progIds[5], 1);
    assert (screen->knobs (plugin, progIds, bankName) && progIds[0] == 0);
    f.setValue (progIds[5], 0);

    // Desktop patch strip. The old button location is scenery. Fast arrow taps,
    // external host loads, browser focus and cancelling all follow the same factory order.
    assert (! f.touch (SIXTEEN_TOUCH_DOWN, 350, 30));
    auto expectSound = [&] (int index) {
        float expected[reverie::paramCount] {};
        reverie::presetValuesOf (reverie::presetTable[index], expected);
        for (uint32_t i = chordSection; i < mood; ++i) assert (std::abs (f.value (i) - expected[i]) < 1.0e-6);
    };
    expectSound (0);
    for (int i = 1; i <= reverie::presetCount; ++i)
    {
        assert (f.touch (SIXTEEN_TOUCH_DOWN, 754, 21));
        expectSound (i % reverie::presetCount);
    }
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 527, 21));
    expectSound (reverie::presetCount - 1);
    const auto* load = static_cast<const clap_plugin_preset_load_t*> (plugin->get_extension (plugin, CLAP_EXT_PRESET_LOAD));
    assert (load && load->from_location (plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "glass-cathedral"));
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 638, 21));
    assert (screen->selector_turn (plugin, 1));
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 638, 21));
    expectSound (2);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 754, 21));
    expectSound (3);
    assert (load->from_location (plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "reverie"));
    f.block();
    plugin->reset (plugin);

    // Every parameter belongs to exactly one bank. Each page keeps the bank selected last.
    constexpr int bankCounts[] = { 3, 4, 4, 2, 2, 3 };
    constexpr const char* pageNames[] = { "chords", "motion", "osc", "filter", "amp", "fx" };
    std::array<int, count> uses {};
    for (int p = 0; p < 6; ++p)
    {
        if (p > 0)
        {
            assert (f.touch (SIXTEEN_TOUCH_DOWN, 550 + 87 * (p / 2), 60));
            assert (f.touch (SIXTEEN_TOUCH_DOWN, p % 2 ? 408 : 16, 97));
        }
        assert (f.frame() || p == 0);
        f.capture (out, pageNames[p]);
        for (int b = 0; b < bankCounts[p]; ++b)
        {
            uint32_t ids[6];
            char label[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE] {};
            assert (screen->knobs (plugin, ids, label));
            assert (std::strstr (label, " / ") != nullptr);
            for (auto id : ids)
                if (id != SIXTEEN_SCREEN_V1_INVALID_PARAM_ID) { const int row = reverie::paramIndex (id); assert (row >= 0); ++uses[row]; }
            if (p == 0 && b == 0)
            {
                const uint32_t expected[] = { 99, voicing, key, octave, strum, 100 };
                assert (std::equal (std::begin (ids), std::end (ids), std::begin (expected)));
            }
            assert (screen->selector_turn (plugin, 1));
        }
    }
    assert (uses[progression] == 0); // Shares the first encoder with Original Prog when Factory is selected.
    for (uint32_t i = 1; i < count; ++i) assert (uses[i] == 1);
    assert (screen->selector_push (plugin)); // FX → CHORDS

    // Touch each chord, then release outside the grid. The selected pad lights, and audio stays finite.
    assert (f.frame());
    for (int slot = 0; slot < 16; ++slot)
    {
        plugin->reset (plugin);
        f.frame();
        const auto idle = f.padPixel (slot);
        const int x = 52 + 94 * (slot % 4), y = 132 + 33 * (3 - slot / 4);
        assert (f.touch (SIXTEEN_TOUCH_DOWN, x, y));
        float peak = 0.0f;
        for (int i = 0; i < 10; ++i) peak = std::max (peak, f.block());
        assert (peak > 1.0e-4f && f.frame() && f.padPixel (slot) != idle);
        if (slot == 5) f.capture (out, "chord-held");
        assert (f.touch (SIXTEEN_TOUCH_UP, 779, 284));
        f.block();
        assert (f.frame() && f.padPixel (slot) == idle);
    }

    // Releasing the screen pad must leave the same chord held by MIDI alone.
    plugin->reset (plugin);
    f.block (CLAP_EVENT_NOTE_ON);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 52, 231));
    f.block();
    assert (f.touch (SIXTEEN_TOUCH_UP, 52, 231));
    f.block();
    f.frame();
    assert (f.padPixel (0) != first[f.padSample (0)]);
    f.block (CLAP_EVENT_NOTE_OFF);
    f.frame();
    assert (f.padPixel (0) == first[f.padSample (0)]);

    // A tap between blocks is played once. The close callback releases a hold.
    plugin->reset (plugin);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 52, 231) && f.touch (SIXTEEN_TOUCH_UP, 52, 231));
    f.block();
    f.frame();
    assert (f.padPixel (0) != first[f.padSample (0)]);
    f.block();
    f.frame();
    assert (f.padPixel (0) == first[f.padSample (0)]);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 52, 231));
    f.block();
    screen->on_close (plugin);
    f.block();
    f.frame();
    assert (f.padPixel (0) == first[f.padSample (0)]);

    // The freesp16 host stops rendering when leaving the plugin page. In that
    // case release the audition even if the touchscreen never sent touch-up.
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 52, 231));
    for (int i = 0; i < 200; ++i) f.block();
    f.frame();
    assert (f.padPixel (0) == first[f.padSample (0)]);
    screen->on_close (plugin);

    // Drag outside the Motion field clamps the two existing bipolar parameters.
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 405, 97));
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 472, 188));
    assert (f.value (motionX) == 0.0 && f.value (motionY) == 0.0);
    assert (f.touch (SIXTEEN_TOUCH_MOVE, 500, 160));
    assert (f.value (motionX) == 0.5 && f.value (motionY) == 0.5);
    assert (f.touch (SIXTEEN_TOUCH_MOVE, 779, 284));
    assert (f.value (motionX) == 1.0 && f.value (motionY) == -1.0);
    assert (f.touch (SIXTEEN_TOUCH_UP, 779, 284));
    assert (! f.touch (SIXTEEN_TOUCH_MOVE, 20, 140));
    assert (f.value (motionX) == 1.0 && f.value (motionY) == -1.0);
    assert (wakes >= 36);

    const double before = f.value (osc1Wave), prog = f.value (progression), tonic = f.value (key);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 638, 21));
    assert (f.frame());
    f.capture (out, "sounds");
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 242, 244)); // Ethereal Vox
    assert (f.value (osc1Wave) != before && f.value (progression) == prog && f.value (key) == tonic);
    assert (f.frame());
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 638, 21));
    assert (screen->selector_turn (plugin, -16));
    assert (screen->selector_push (plugin)); // back to Reverie's default sound
    assert (f.value (osc1Wave) == before);
    checkUndertow (f, out);
    // Every tile in the new bottom row selects the same sound as its factory key.
    for (int col = 0; col < 5; ++col)
    {
        assert (f.touch (SIXTEEN_TOUCH_DOWN, 638, 21));
        assert (f.touch (SIXTEEN_TOUCH_DOWN, 86 + col * 152, 262));
        expectSound (20 + col);
    }
    assert (load->from_location (plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "reverie"));
    // freesp16's unshifted chromatic SCALE mode sends 60–75. Legacy bank A
    // still sends 36–51. Both ranges address the same pads in the same order.
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 16, 97));
    bool bothRangesMatch = true;
    for (int base : { 60, 36 })
        for (int slot = 0; slot < 16; ++slot)
        {
            plugin->reset (plugin);
            f.block (CLAP_EVENT_NOTE_ON, base + slot);
            f.frame();
            bothRangesMatch &= f.heldPads (first) == (1u << slot);
            f.block (CLAP_EVENT_NOTE_OFF, base + slot);
            f.frame();
            bothRangesMatch &= f.heldPads (first) == 0u;
        }

    // A sound change releases a held chord even if no note-off reaches CLAP.
    plugin->reset (plugin);
    f.block (CLAP_EVENT_NOTE_ON, 36);
    f.frame();
    assert (f.heldPads (first) == 1u);
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 638, 21));
    assert (f.touch (SIXTEEN_TOUCH_DOWN, 242, 244)); // Ethereal Vox
    f.block();
    f.frame();
    const bool oldChordReleased = f.heldPads (first) == 0u;
    f.block (CLAP_EVENT_NOTE_OFF, 36); // the physical release can arrive after the sound changed
    f.block (CLAP_EVENT_NOTE_ON, 37);
    f.frame();
    assert (f.heldPads (first) == 2u);
    f.block (CLAP_EVENT_NOTE_OFF, 37);
    f.frame();
    assert (f.heldPads (first) == 0u);

    // A release or choke for either strike leaves the other ID of the same key held.
    bool retriggerKept = true;
    for (int firstEvent : { CLAP_EVENT_NOTE_OFF, CLAP_EVENT_NOTE_CHOKE })
        for (int firstId : { 301, 302 })
        {
            plugin->reset (plugin);
            f.block (CLAP_EVENT_NOTE_ON, 60, 301);
            f.block (CLAP_EVENT_NOTE_ON, 60, 302);
            f.block (firstEvent, 60, firstId);
            f.frame();
            retriggerKept &= f.heldPads (first) == 1u;
            f.block (CLAP_EVENT_NOTE_OFF, 60, 603 - firstId);
            f.frame();
            assert (f.heldPads (first) == 0u);
        }

    // Change sounds mid-waveform. The first new sample must meet the old one.
    Fixture transition;
    transition.attach (*factory);
    transition.block (CLAP_EVENT_NOTE_ON, 60, 7, 0.85);
    for (int i = 1; i < 211; ++i) transition.block();
    const float beforeLeft = transition.left[255], beforeRight = transition.right[255];
    assert (std::max (std::abs (beforeLeft), std::abs (beforeRight)) > 0.05f);
    assert (transition.touch (SIXTEEN_TOUCH_DOWN, 638, 21));
    assert (transition.touch (SIXTEEN_TOUCH_DOWN, 697, 209)); // Dark Matter
    transition.block();
    const float transitionJump = std::max (std::abs (transition.left[0] - beforeLeft),
                                           std::abs (transition.right[0] - beforeRight));
    transition.stop();

    std::printf ("Chromatic/legacy pad order: %s\nHeld chord on sound change: %s\n",
                 bothRangesMatch ? "PASS" : "FAIL", oldChordReleased ? "PASS" : "FAIL");
    std::printf ("Late keyed NOTE_OFF/CHOKE: %s\nPreset boundary jump: %.7f\n",
                 retriggerKept ? "PASS" : "FAIL", transitionJump);
    // sp16plugins SPEC 0.2: org.sixteen.screen/2 dirty rects, 18-page clap.remote-controls,
    // suggest_page, request_redraw coalescing, optional clap.timer-support, paired Motion gestures.
    {
        struct V2HostState
        {
            int redraws = 0, remoteChanged = 0;
            std::vector<clap_id> suggested;
            clap_id nextTimer = 10;
            std::vector<std::pair<clap_id, uint32_t>> regTimers;
            std::vector<clap_id> unregTimers;
        } st;
        static V2HostState* activeSt = nullptr;
        activeSt = &st;
        static const sixteen_host_screen_t s16Host { sizeof (sixteen_host_screen_t), SIXTEEN_SCREEN_VERSION,
                                                     [] (const void*) { ++activeSt->redraws; } };
        static const clap_host_remote_controls_t remoteHost {
            [] (const clap_host*) { ++activeSt->remoteChanged; },
            [] (const clap_host*, clap_id id) { activeSt->suggested.push_back (id); },
        };
        static const clap_host_timer_support_t timerHost {
            [] (const clap_host*, uint32_t ms, clap_id* id) {
                if (! id) return false;
                *id = activeSt->nextTimer++;
                activeSt->regTimers.push_back ({ *id, ms });
                return true;
            },
            [] (const clap_host*, clap_id id) {
                activeSt->unregTimers.push_back (id);
                return true;
            },
        };
        clap_host h2 {};
        h2.clap_version = CLAP_VERSION;
        h2.name = "SP-16 v2 test";
        h2.get_extension = [] (const clap_host*, const char* id) -> const void* {
            if (std::strcmp (id, SIXTEEN_EXT_SCREEN_HOST) == 0) return &s16Host;
            if (std::strcmp (id, CLAP_EXT_REMOTE_CONTROLS) == 0 || std::strcmp (id, CLAP_EXT_REMOTE_CONTROLS_COMPAT) == 0) return &remoteHost;
            if (std::strcmp (id, CLAP_EXT_TIMER_SUPPORT) == 0) return &timerHost;
            return nullptr;
        };
        h2.request_process = [] (const clap_host*) {};
        h2.request_callback = [] (const clap_host*) {};
        const clap_plugin* p2 = factory->create_plugin (factory, &h2, factory->get_plugin_descriptor (factory, 0)->id);
        assert (p2 && p2->init (p2));
        const auto* v2 = static_cast<const sixteen_plugin_screen_t*> (p2->get_extension (p2, SIXTEEN_EXT_SCREEN));
        const auto* rc = static_cast<const clap_plugin_remote_controls_t*> (p2->get_extension (p2, CLAP_EXT_REMOTE_CONTROLS));
        const auto* tm = static_cast<const clap_plugin_timer_support_t*> (p2->get_extension (p2, CLAP_EXT_TIMER_SUPPORT));
        const auto* pr = static_cast<const clap_plugin_params_t*> (p2->get_extension (p2, CLAP_EXT_PARAMS));
        assert (v2 && v2->struct_size >= sizeof (sixteen_plugin_screen_t) && v2->version == SIXTEEN_SCREEN_VERSION);
        assert (rc && rc->count (p2) == 18 && tm && pr);
        clap_remote_controls_page_t rpage {};
        assert (! rc->get (p2, 18, &rpage));
        for (uint32_t i = 0; i < 18; ++i)
        {
            std::memset (&rpage, 0, sizeof (rpage));
            assert (rc->get (p2, i, &rpage));
            assert (rpage.page_id == i && rpage.param_ids[6] == CLAP_INVALID_ID && rpage.param_ids[7] == CLAP_INVALID_ID);
        }
        uint16_t pw = 0, ph = 0;
        assert (v2->preferred_size (p2, &pw, &ph) && pw == SIXTEEN_SCREEN_DEFAULT_WIDTH && ph == SIXTEEN_SCREEN_DEFAULT_HEIGHT);
        assert (p2->activate (p2, 48000.0, 1, 256) && p2->start_processing (p2));
        v2->on_open (p2, pw, ph);
        assert (st.regTimers.size() == 1 && st.regTimers[0].second == 40);
        assert (st.suggested.size() == 1 && st.suggested.back() == 0);
        st.suggested.clear();
        tm->on_timer (p2, st.regTimers[0].first);
        tm->on_timer (p2, st.regTimers[0].first);
        assert (st.redraws == 1);

        std::vector<uint32_t> px ((size_t) pw * ph, 0u);
        sixteen_screen_surface_t s2 {};
        s2.struct_size = sizeof (s2);
        s2.version = SIXTEEN_SCREEN_VERSION;
        s2.pixels = px.data();
        s2.width = pw;
        s2.height = ph;
        s2.stride = pw;
        s2.now_ms = 1000;
        sixteen_screen_rect_t rects[4] {};
        // Defensive guard: no dirty-rect room paints nothing and returns 0.
        assert (v2->render (p2, &s2, true, nullptr, 0) == 0);
        for (uint32_t v : px) assert (v == 0u);
        uint32_t n = v2->render (p2, &s2, true, rects, 4);
        assert (n == 1 && rects[0].x == 0 && rects[0].y == 0 && rects[0].width == pw && rects[0].height == ph);
        assert (v2->render (p2, &s2, false, rects, 4) == 0);

        // Selector turn advances bank within Chord pads -> suggest_page(1).
        assert (v2->selector_turn (p2, 1));
        assert (st.suggested.size() == 1 && st.suggested.back() == 1);
        // A tap on the shown view or section suggests its page again: the player may have paged the encoders away.
        for (const auto& [x, y] : { std::pair { 520, 60 }, { 389, 97 } })
        {
            assert (v2->touch (p2, SIXTEEN_TOUCH_DOWN, x, y));
            v2->touch (p2, SIXTEEN_TOUCH_UP, x, y);
        }
        assert (st.suggested == std::vector<clap_id> ({ 1, 1, 1 }));
        const auto before = px;
        s2.now_ms += 45;
        n = v2->render (p2, &s2, false, rects, 4);
        assert (n == 1);
        for (int y = 0; y < ph; ++y)
            for (int x = 0; x < pw; ++x)
                if (px[(size_t) y * pw + (size_t) x] != before[(size_t) y * pw + (size_t) x])
                    assert (x >= rects[0].x && x < rects[0].x + rects[0].width && y >= rects[0].y && y < rects[0].y + rects[0].height);

        // Paired Motion X/Y touch drag gestures, closed cleanly on on_close mid-drag.
        struct Ev { uint16_t type; clap_id id; double value = 0; };
        std::vector<Ev> evs;
        clap_input_events_t emptyIn { nullptr, [] (const clap_input_events_t*) { return 0u; },
                                      [] (const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; } };
        clap_output_events_t capOut { &evs, [] (const clap_output_events_t* o, const clap_event_header_t* h) {
            auto* out = static_cast<std::vector<Ev>*> (o->ctx);
            if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE)
            {
                const auto& v = *reinterpret_cast<const clap_event_param_value*> (h);
                out->push_back ({ h->type, v.param_id, v.value });
            }
            else if (h->space_id == CLAP_CORE_EVENT_SPACE_ID
                     && (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || h->type == CLAP_EVENT_PARAM_GESTURE_END))
                out->push_back ({ h->type, reinterpret_cast<const clap_event_param_gesture*> (h)->param_id });
            return true;
        } };
        pr->flush (p2, &emptyIn, &capOut);
        evs.clear();
        assert (v2->touch (p2, SIXTEEN_TOUCH_DOWN, 472, 188));
        assert (v2->touch (p2, SIXTEEN_TOUCH_MOVE, 500, 160));
        assert (st.suggested.size() == 3); // not a tab
        v2->on_close (p2);
        assert (st.unregTimers.size() == 1 && st.unregTimers[0] == st.regTimers[0].first);
        pr->flush (p2, &emptyIn, &capOut);
        int xBeg = 0, xEnd = 0, yBeg = 0, yEnd = 0, xVal = 0, yVal = 0;
        for (const auto& ev : evs)
        {
            if (ev.id == reverie::paramTable[motionX].id && ev.type == CLAP_EVENT_PARAM_GESTURE_BEGIN) ++xBeg;
            if (ev.id == reverie::paramTable[motionX].id && ev.type == CLAP_EVENT_PARAM_GESTURE_END) ++xEnd;
            if (ev.id == reverie::paramTable[motionX].id && ev.type == CLAP_EVENT_PARAM_VALUE) ++xVal;
            if (ev.id == reverie::paramTable[motionY].id && ev.type == CLAP_EVENT_PARAM_GESTURE_BEGIN) ++yBeg;
            if (ev.id == reverie::paramTable[motionY].id && ev.type == CLAP_EVENT_PARAM_GESTURE_END) ++yEnd;
            if (ev.id == reverie::paramTable[motionY].id && ev.type == CLAP_EVENT_PARAM_VALUE) ++yVal;
        }
        assert (xBeg == 1 && xEnd == 1 && xVal >= 1 && yBeg == 1 && yEnd == 1 && yVal >= 1);
        // Reopening syncs host encoders to the remembered bank (page 1).
        st.suggested.clear();
        v2->on_open (p2, pw, ph);
        assert (st.suggested.size() == 1 && st.suggested.back() == 1);
        // A slow host can leave a whole drag queued. Neither axis may lose its final value or end.
        clap_output_events_t blocked { nullptr, [] (const clap_output_events_t*, const clap_event_header_t*) { return false; } };
        // A host with only one slot left must resume at the next event when it accepts more.
        struct Quota { clap_output_events_t* out; unsigned left; } quota { &capOut, 0 };
        clap_output_events_t limited { &quota, [] (const clap_output_events_t* o, const clap_event_header_t* h) {
            auto& q = *static_cast<Quota*> (o->ctx);
            if (q.left == 0) return false;
            --q.left;
            return q.out->try_push (q.out, h);
        } };
        for (bool close : { false, true })
        {
            evs.clear();
            assert (v2->touch (p2, SIXTEEN_TOUCH_DOWN, 472, 188));
            for (int i = 0; i < 300; ++i)
                assert (v2->touch (p2, SIXTEEN_TOUCH_MOVE, i % 2 ? 500 : 470, i % 2 ? 160 : 190));
            pr->flush (p2, &emptyIn, &blocked);
            if (close)
                v2->on_close (p2);
            else
                assert (v2->touch (p2, SIXTEEN_TOUCH_UP, 500, 160));
            quota.left = 1;
            pr->flush (p2, &emptyIn, &limited);
            assert (evs.size() == 1 && evs.front().type == CLAP_EVENT_PARAM_GESTURE_BEGIN);
            pr->flush (p2, &emptyIn, &capOut);
            for (int axis : { motionX, motionY })
            {
                const clap_id id = reverie::paramTable[axis].id;
                double expected = 0, last = 0;
                assert (pr->get_value (p2, id, &expected));
                int starts = 0, ends = 0, values = 0;
                for (const auto& ev : evs)
                {
                    if (ev.id != id) continue;
                    if (ev.type == CLAP_EVENT_PARAM_GESTURE_BEGIN) ++starts;
                    if (ev.type == CLAP_EVENT_PARAM_GESTURE_END) ++ends;
                    if (ev.type == CLAP_EVENT_PARAM_VALUE)
                    {
                        assert (starts == 1 && ends == 0);
                        last = ev.value;
                        ++values;
                    }
                }
                assert (starts == 1 && ends == 1 && values > 0 && last == expected);
            }
            evs.clear();
            pr->flush (p2, &emptyIn, &capOut);
            assert (evs.empty());
        }
        // Fill the ring, then start another drag before any consumer runs. It cannot open a half gesture.
        v2->on_open (p2, pw, ph);
        assert (v2->touch (p2, SIXTEEN_TOUCH_DOWN, 472, 188));
        for (int i = 0; i < 300; ++i)
            assert (v2->touch (p2, SIXTEEN_TOUCH_MOVE, i % 2 ? 500 : 470, i % 2 ? 160 : 190));
        assert (v2->touch (p2, SIXTEEN_TOUCH_UP, 500, 160));
        assert (v2->touch (p2, SIXTEEN_TOUCH_DOWN, 472, 188));
        assert (v2->touch (p2, SIXTEEN_TOUCH_UP, 472, 188));
        pr->flush (p2, &emptyIn, &blocked);
        pr->flush (p2, &emptyIn, &capOut);
        for (int axis : { motionX, motionY })
        {
            const clap_id id = reverie::paramTable[axis].id;
            int starts = 0, ends = 0;
            double last = 2.0, expected = 0;
            assert (pr->get_value (p2, id, &expected));
            for (const auto& ev : evs)
                if (ev.id == id)
                {
                    if (ev.type == CLAP_EVENT_PARAM_GESTURE_BEGIN) ++starts;
                    if (ev.type == CLAP_EVENT_PARAM_GESTURE_END) ++ends;
                    if (ev.type == CLAP_EVENT_PARAM_VALUE) last = ev.value;
                }
            assert (starts == 1 && ends == 1 && last == expected);
        }
        v2->on_close (p2);
        p2->stop_processing (p2);
        p2->deactivate (p2);
        p2->destroy (p2);
        activeSt = nullptr;
    }

    f.stop();
#if defined(__arm__)
    checkTicksAhead (*factory);
    checkParameterSpans (*factory);
    // Both channels. The samples are those of the packaged 0.4.4-sp16.29 until the fourth strike, the first past 16 voices.
    assert (repeatedPadHash (*factory) == 0xb385795ca9981cc7ull);
    // Stereo reference with the 16 voices and the steal fades of 0.4.4-sp16.34, including a mode change mid-fade.
    assert (stealRoundingHash (*factory, false) == 0xdc918e25757a60ccull);
    assert (stealRoundingHash (*factory, true) == 0x3fa8322eb5a4de98ull);
#endif
    entry->deinit();
    dlclose (dylib);
    if (! saveMarks || ! bothRangesMatch || ! oldChordReleased || ! retriggerKept || transitionJump > 1.0e-5f) return 1;
    assert (checkMoodNotes());
    std::puts ("SP-16 screen v2/v1, 18 remote-controls pages, Mood, Prog banks, 89 parameters, Pad/Key Mode, Motion gestures, factory discovery, bottom-row selection and wet phaser audio passed");
    return 0;
}
