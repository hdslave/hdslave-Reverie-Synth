#include <clap/clap.h>
#include "state_rescan.h"
#include "panel_scaling.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifdef _WIN32
bool checkEditorCapture (const clap_plugin_t* plugin, const clap_plugin_gui_t* gui);
#endif
#if defined(__APPLE__) || defined(_WIN32)
bool checkEditorFocus (const clap_plugin_t* plugin, const clap_plugin_gui_t* gui);
#else
static bool checkEditorFocus (const clap_plugin_t*, const clap_plugin_gui_t*) { return false; }
#endif

extern "C"
{
typedef struct hdslave_desktop_debug_api
{
    uint32_t version;
    bool (*ui_open) (const clap_plugin_t* plugin);
    void (*ui_close) (const clap_plugin_t* plugin);
    const uint32_t* (*ui_render) (const clap_plugin_t* plugin, int w, int h, int scale, int* physW, int* physH);
    void (*ui_mouse) (const clap_plugin_t* plugin, int kind, float x, float y, int button, uint32_t mods, float delta, int clicks);
    int (*preset_count) (const clap_plugin_t* plugin);
    bool (*preset_load) (const clap_plugin_t* plugin, int index);
    double (*ms_per_full_render) (const clap_plugin_t* plugin, int w, int h, int scale);
    // Version 2.
    void (*panel_set) (const clap_plugin_t* plugin, clap_id id, double value);
    const char* (*preset_key) (const clap_plugin_t* plugin, int index);
    clap_id (*ui_hover_param) (const clap_plugin_t* plugin);
} hdslave_desktop_debug_api_t;
}

namespace
{
constexpr uint64_t kHostCanary = 0x4844534C5544494Full;

struct StrictHostCtx
{
    uint64_t canary = kHostCanary;
    const clap_host_t* expectedHost = nullptr;
    int badHostCalls = 0;
    int paramRescans = 0;
    int flushRequests = 0;
    int presetLoadedCalls = 0;
    int stateDirtyCalls = 0;
    int callbackRequests = 0;
    bool allowResize = false;
    int resizeRequests = 0;
    uint32_t requestedWidth = 0, requestedHeight = 0;
    std::set<clap_id> openGestures;
    std::set<clap_id> edited;
    uint32_t lastOutTime = 0;
    int bareParamValues = 0;
    int outParamValues = 0;
    double lastOutputValue = 0;
    bool rejectNextEnd = false;
    int tailChanges = 0;
};

void checkHostPtr (const clap_host_t* h, const char* fn)
{
    if (!h || !h->host_data)
    {
        std::fprintf (stderr, "FAIL: %s called with null host/host_data!\n", fn);
        std::abort();
    }
    auto* ctx = static_cast<StrictHostCtx*> (h->host_data);
    if (ctx->canary != kHostCanary || h != ctx->expectedHost)
    {
        std::fprintf (stderr, "FAIL: %s called with WRONG clap_host pointer (proxy leak — causes FL Studio crash)!\n", fn);
        std::abort();
    }
}

void CLAP_ABI hParamsRescan (const clap_host_t* h, clap_param_rescan_flags)
{
    checkHostPtr (h, "host_params.rescan");
    ++static_cast<StrictHostCtx*> (h->host_data)->paramRescans;
}
void CLAP_ABI hParamsClear (const clap_host_t* h, clap_id, clap_param_clear_flags)
{
    checkHostPtr (h, "host_params.clear");
}
void CLAP_ABI hParamsFlush (const clap_host_t* h)
{
    checkHostPtr (h, "host_params.request_flush");
    ++static_cast<StrictHostCtx*> (h->host_data)->flushRequests;
}
const clap_host_params_t kHostParams { hParamsRescan, hParamsClear, hParamsFlush };

void CLAP_ABI hPresetError (const clap_host_t* h, uint32_t, const char* loc, const char* key, int32_t, const char*)
{
    checkHostPtr (h, "host_preset_load.on_error");
    if (!loc || !key)
    {
        std::fprintf (stderr, "FAIL: host_preset_load.on_error received NULL string!\n");
        std::abort();
    }
}
void CLAP_ABI hPresetLoaded (const clap_host_t* h, uint32_t, const char* loc, const char* key)
{
    checkHostPtr (h, "host_preset_load.loaded");
    if (!loc || !key)
    {
        std::fprintf (stderr, "FAIL: host_preset_load.loaded received NULL location/key (crashes FL Studio)!\n");
        std::abort();
    }
    ++static_cast<StrictHostCtx*> (h->host_data)->presetLoadedCalls;
}
const clap_host_preset_load_t kHostPresetLoad { hPresetError, hPresetLoaded };

void CLAP_ABI hStateDirty (const clap_host_t* h)
{
    checkHostPtr (h, "host_state.mark_dirty");
    ++static_cast<StrictHostCtx*> (h->host_data)->stateDirtyCalls;
}
const clap_host_state_t kHostState { hStateDirty };

bool CLAP_ABI hGuiResize (const clap_host_t* h, uint32_t w, uint32_t height)
{
    checkHostPtr (h, "host_gui.request_resize");
    auto& ctx = *static_cast<StrictHostCtx*> (h->host_data);
    ++ctx.resizeRequests;
    ctx.requestedWidth = w;
    ctx.requestedHeight = height;
    return ctx.allowResize;
}
const clap_host_gui_t kHostGui { nullptr, hGuiResize, nullptr, nullptr, nullptr };

void CLAP_ABI hTailChanged (const clap_host_t* h)
{
    checkHostPtr (h, "host_tail.changed");
    ++static_cast<StrictHostCtx*> (h->host_data)->tailChanges;
}
const clap_host_tail_t kHostTail { hTailChanged };

const void* CLAP_ABI hostGetExtension (const clap_host_t* h, const char* id)
{
    checkHostPtr (h, "host.get_extension");
    if (!id) return nullptr;
    if (std::strcmp (id, CLAP_EXT_GUI) == 0) return &kHostGui;
    if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &kHostParams;
    if (std::strcmp (id, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp (id, CLAP_EXT_PRESET_LOAD_COMPAT) == 0) return &kHostPresetLoad;
    if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &kHostState;
    if (std::strcmp (id, CLAP_EXT_TAIL) == 0) return &kHostTail;
    return nullptr;
}
void CLAP_ABI hostRequestRestart (const clap_host_t* h) { checkHostPtr (h, "host.request_restart"); }
void CLAP_ABI hostRequestProcess (const clap_host_t* h) { checkHostPtr (h, "host.request_process"); }
void CLAP_ABI hostRequestCallback (const clap_host_t* h)
{
    checkHostPtr (h, "host.request_callback");
    ++static_cast<StrictHostCtx*> (h->host_data)->callbackRequests;
}

uint32_t CLAP_ABI emptyInSize (const clap_input_events_t*) { return 0; }
const clap_event_header_t* CLAP_ABI emptyInGet (const clap_input_events_t*, uint32_t) { return nullptr; }
bool CLAP_ABI strictOutPush (const clap_output_events_t* list, const clap_event_header_t* h)
{
    auto* ctx = static_cast<StrictHostCtx*> (list->ctx);
    if (!ctx || !h) return false;
    if (h->time < ctx->lastOutTime)
    {
        std::fprintf (stderr, "FAIL: out_events non-monotonic time (%u < %u)!\n", h->time, ctx->lastOutTime);
        std::abort();
    }
    ctx->lastOutTime = h->time;
    if (h->space_id == CLAP_CORE_EVENT_SPACE_ID)
    {
        if (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN)
        {
            if (!ctx->openGestures.insert (reinterpret_cast<const clap_event_param_gesture_t*> (h)->param_id).second) std::abort();
        }
        else if (h->type == CLAP_EVENT_PARAM_GESTURE_END)
        {
            if (ctx->rejectNextEnd) { ctx->rejectNextEnd = false; return false; }
            if (!ctx->openGestures.erase (reinterpret_cast<const clap_event_param_gesture_t*> (h)->param_id)) std::abort();
        }
        else if (h->type == CLAP_EVENT_PARAM_VALUE)
        {
            ++ctx->outParamValues;
            const auto* pv = reinterpret_cast<const clap_event_param_value_t*> (h);
            ctx->lastOutputValue = pv->value;
            ctx->edited.insert (pv->param_id);
            if (!ctx->openGestures.count (pv->param_id))
            {
                ++ctx->bareParamValues;
                std::fprintf (stderr, "FAIL: bare CLAP_EVENT_PARAM_VALUE without gesture (id=%u)!\n", pv->param_id);
                std::abort();
            }
        }
    }
    return true;
}

struct MemStream
{
    std::vector<uint8_t> data;
    size_t readPos = 0;

    static int64_t CLAP_ABI write (const clap_ostream_t* s, const void* buf, uint64_t size)
    {
        auto* self = static_cast<MemStream*> (s->ctx);
        const auto* b = static_cast<const uint8_t*> (buf);
        self->data.insert (self->data.end(), b, b + size);
        return int64_t (size);
    }

    static int64_t CLAP_ABI read (const clap_istream_t* s, void* buf, uint64_t size)
    {
        auto* self = static_cast<MemStream*> (s->ctx);
        size_t avail = (self->readPos < self->data.size()) ? (self->data.size() - self->readPos) : 0;
        size_t n = avail < size ? avail : size_t (size);
        if (n > 0)
        {
            std::memcpy (buf, self->data.data() + self->readPos, n);
            self->readPos += n;
        }
        return int64_t (n);
    }

    static MemStream save (const clap_plugin_t* plugin, const clap_plugin_state_t* state)
    {
        MemStream result;
        clap_ostream_t out { &result, write };
        if (!state->save (plugin, &out)) std::abort();
        return result;
    }

    bool load (const clap_plugin_t* plugin, const clap_plugin_state_t* state)
    {
        readPos = 0;
        clap_istream_t input { this, read };
        return state->load (plugin, &input);
    }

    void bindCc (unsigned cc, clap_id id)
    {
        if (cc >= 128 || data.size() < 128 * sizeof (id)) std::abort();
        std::memcpy (data.data() + data.size() - (128 - cc) * sizeof (id), &id, sizeof (id));
    }
};

// Exercise raw hardware streams through the desktop wrapper, including failure
// atomicity of both the sound parameters and the desktop-only MIDI CC map.
bool checkStateImports (const clap_plugin_t* plugin, const clap_plugin_state_t* state,
                        const clap_plugin_params_t* params, MemStream initial)
{
    auto save = [&] { return MemStream::save (plugin, state); };
    auto load = [&] (MemStream& data) { return data.load (plugin, state); };
    using Param = std::pair<uint32_t, float>;
    auto hardware = [] (uint32_t version, std::initializer_list<Param> params) {
        MemStream s;
        clap_ostream_t out { &s, MemStream::write };
        const uint32_t count = uint32_t (params.size());
        out.write (&out, "RVRE", 4);
        out.write (&out, &version, 4);
        out.write (&out, &count, 4);
        for (const auto& [id, value] : params)
        {
            out.write (&out, &id, 4);
            out.write (&out, &value, 4);
        }
        return s;
    };
    auto imports = [&] (MemStream data, double expected) {
        double progression = -1;
        return load (data) && params->get_value (plugin, 0, &progression) && progression == expected;
    };
    auto rejects = [&] (MemStream data) {
        const auto before = save();
        return !load (data) && save().data == before.data;
    };

    MemStream withMap = initial;
    withMap.bindCc (24, 57);
    withMap.bindCc (124, 57);
    if (!load (withMap) || save().data != withMap.data) return false;
    if (!imports (hardware (1, {{0, 9}}), 9)) return false;
    const auto otherSound = save();
    if (!imports (hardware (3, {{0, 20}, {99, 12}, {100, 0}}), 12) ||
        !imports (hardware (3, {{99, 13}, {100, 0}, {0, 20}}), 13)) return false;
    if (!rejects (hardware (2, {{0, 9}})) ||
        !rejects (hardware (3, {{0, 9}, {99, 14}, {100, 1}})) ||
        !rejects (hardware (3, {{99, 46}, {100, 0}})) ||
        !rejects (hardware (4, {{0, 5}}))) return false;
    for (size_t missing : { size_t (1), 128 * sizeof (uint32_t) })
    {
        MemStream truncated = otherSound;
        truncated.data.resize (truncated.data.size() - missing);
        if (!rejects (truncated)) return false;
    }
    return load (initial);
}

void writePpm (const std::string& path, const uint32_t* argb, int w, int h)
{
    FILE* f = std::fopen (path.c_str(), "wb");
    if (!f) return;
    std::fprintf (f, "P6\n%d %d\n255\n", w, h);
    std::vector<uint8_t> row (size_t (w) * 3);
    for (int y = 0; y < h; ++y)
    {
        const uint32_t* src = argb + size_t (y) * size_t (w);
        for (int x = 0; x < w; ++x)
        {
            const uint32_t p = src[x];
            row[size_t (x) * 3 + 0] = uint8_t ((p >> 16) & 0xFFu);
            row[size_t (x) * 3 + 1] = uint8_t ((p >> 8) & 0xFFu);
            row[size_t (x) * 3 + 2] = uint8_t (p & 0xFFu);
        }
        std::fwrite (row.data(), 1, row.size(), f);
    }
    std::fclose (f);
}

std::string resolveBinaryPath (const std::string& clapPath, std::string& baseOut)
{
    size_t slash = clapPath.find_last_of ("/\\");
    std::string base = (slash == std::string::npos) ? clapPath : clapPath.substr (slash + 1);
    if (base.size() > 5 && base.substr (base.size() - 5) == ".clap")
        base = base.substr (0, base.size() - 5);
    baseOut = base;
#ifdef __APPLE__
    return clapPath + "/Contents/MacOS/" + base;
#else
    return clapPath;
#endif
}

// What a test block told the host, passed on to the strict host's checks: its values, and its gestures, each
// begun once and ended once.
struct ToldHost
{
    StrictHostCtx* ctx;
    std::vector<std::pair<clap_id, double>> values;
    std::set<clap_id> open;
    bool unpaired = false;
    static bool CLAP_ABI push (const clap_output_events_t* list, const clap_event_header_t* h)
    {
        auto* self = static_cast<ToldHost*> (list->ctx);
        if (h && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto* pv = reinterpret_cast<const clap_event_param_value_t*> (h);
            self->values.emplace_back (pv->param_id, pv->value);
        }
        if (h && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN)
            self->unpaired |= !self->open.insert (reinterpret_cast<const clap_event_param_gesture_t*> (h)->param_id).second;
        if (h && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_GESTURE_END)
            self->unpaired |= self->open.erase (reinterpret_cast<const clap_event_param_gesture_t*> (h)->param_id) == 0;
        const clap_output_events_t strict { self->ctx, strictOutPush };
        return strictOutPush (&strict, h);
    }
};

// A panel edit still queued (no block or flush has taken it yet) when a state or a preset loads is dropped: neither
// applied over the load nor told to the host. That holds for a state with or without the desktop header, the panel's
// preset pick, the host's preset load, and a flush while inactive. An edit made after the load lands, and so does one
// queued before a load that fails. A drag held across a load does not write its old value back, and every gesture
// the host was told of ends.
bool testQueuedPanelEdits (const clap_plugin_t* plug, const hdslave_desktop_debug_api_t* dbg, StrictHostCtx& ctx,
                           uint32_t gw, uint32_t gh)
{
    const auto* params = static_cast<const clap_plugin_params_t*> (plug->get_extension (plug, CLAP_EXT_PARAMS));
    const auto* state = static_cast<const clap_plugin_state_t*> (plug->get_extension (plug, CLAP_EXT_STATE));
    const auto* presetLoad = static_cast<const clap_plugin_preset_load_t*> (plug->get_extension (plug, CLAP_EXT_PRESET_LOAD));
    if (!params || !state || dbg->version < 2 || !dbg->panel_set || !dbg->preset_key || !dbg->ui_hover_param)
    {
        std::fprintf (stderr, "FAIL: no panel_set test hook\n");
        return false;
    }
    // Parameters the panel can set to either end of their range.
    std::vector<clap_param_info_t> usable;
    for (uint32_t i = 0; i < params->count (plug); ++i)
    {
        clap_param_info_t info {};
        if (params->get_info (plug, i, &info) && (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0
            && (info.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) == 0 && info.max_value > info.min_value)
            usable.push_back (info);
    }
    if (usable.empty())
    {
        std::fprintf (stderr, "FAIL: no parameter for the queued-edit test\n");
        return false;
    }
    auto value = [&] (const clap_param_info_t& p) { double v = 0.0; params->get_value (plug, p.id, &v); return v; };
    auto other = [] (const clap_param_info_t& p, double v) { return v - p.min_value < p.max_value - v ? p.max_value : p.min_value; };
    auto same = [] (const clap_param_info_t& p, double a, double b) { return std::fabs (a - b) <= 1.0e-6 * (p.max_value - p.min_value); };
    float inL[256] {}, inR[256] {}, outL[256] {}, outR[256] {};
    float* inPtrs[2] = { inL, inR };
    float* outPtrs[2] = { outL, outR };
    clap_audio_buffer_t inBuf { inPtrs, nullptr, 2, 0, 0 };
    clap_audio_buffer_t outBuf { outPtrs, nullptr, 2, 0, 0 };
    clap_input_events_t none { nullptr, emptyInSize, emptyInGet };
    ToldHost told { &ctx, {} };
    clap_output_events_t out { &told, ToldHost::push };
    int64_t steady = 1 << 20;
    auto block = [&] {
        ctx.lastOutTime = 0;
        told.values.clear();
        clap_process_t proc {};
        proc.steady_time = steady;
        steady += 256;
        proc.frames_count = 256;
        proc.audio_inputs = &inBuf;
        proc.audio_inputs_count = 1;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &none;
        proc.out_events = &out;
        plug->process (plug, &proc);
        if (plug->on_main_thread) plug->on_main_thread (plug);
    };
    auto flush = [&] {
        ctx.lastOutTime = 0;
        told.values.clear();
        params->flush (plug, &none, &out);
    };
    auto save = [&] { MemStream m; clap_ostream_t os { &m, MemStream::write }; state->save (plug, &os); return m; };
    auto load = [&] (MemStream m) { m.readPos = 0; clap_istream_t is { &m, MemStream::read }; return state->load (plug, &is); };
    // The plug-in's own state inside the desktop one (an MPC state): after "HDSD", a version and its size.
    auto innerOf = [] (const MemStream& m) {
        MemStream inner;
        uint32_t size = 0;
        if (m.data.size() >= 12 && std::memcmp (m.data.data(), "HDSD", 4) == 0)
        {
            std::memcpy (&size, m.data.data() + 8, 4);
            if (m.data.size() >= size_t (12) + size)
                inner.data.assign (m.data.begin() + 12, m.data.begin() + 12 + long (size));
        }
        return inner;
    };
    auto toldHost = [&] (const clap_param_info_t& p, double v) {
        for (const auto& [id, told] : told.values)
            if (id == p.id && std::fabs (told - v) <= 1.0e-6 * (p.max_value - p.min_value)) return true;
        return false;
    };
    bool ok = true;
    auto check = [&] (bool c, const char* what, const clap_param_info_t& p) {
        if (!c) std::fprintf (stderr, "FAIL: %s (%s)\n", what, p.name);
        ok = ok && c;
    };
    // Dropped: the value is the loaded one, and the host was not told the edit.
    auto dropped = [&] (const clap_param_info_t& p, double loaded, double edit, const char* what) {
        check (same (p, value (p), loaded) && !toldHost (p, edit), what, p);
        check (told.open.empty() && !told.unpaired, "a gesture left open", p);
    };
    // Landed: the value is the edit's, and the host was told it.
    auto landed = [&] (const clap_param_info_t& p, double edit, const char* what) {
        check (same (p, value (p), edit) && toldHost (p, edit), what, p);
        check (told.open.empty() && !told.unpaired, "a gesture left open", p);
    };

    // States, with and without the desktop header, and one that fails to load.
    const auto& info = usable.front();
    block();
    const double kept = value (info);
    const MemStream saved = save();
    dbg->panel_set (plug, info.id, other (info, kept));
    check (load (saved), "state load", info);
    block();
    dropped (info, kept, other (info, kept), "a panel edit queued before a state load was not dropped");
    dbg->panel_set (plug, info.id, other (info, kept));
    block();
    landed (info, other (info, kept), "a panel edit made after a state load did not land");
    const MemStream inner = innerOf (saved);
    check (!inner.data.empty(), "no plug-in state inside the desktop state", info);
    dbg->panel_set (plug, info.id, other (info, kept));
    check (load (inner), "state load without the desktop header", info);
    block();
    dropped (info, kept, other (info, kept), "a panel edit queued before a state load without the desktop header was not dropped");
    MemStream junk;
    junk.data.assign (64, 0x5a);
    dbg->panel_set (plug, info.id, other (info, kept));
    check (!load (junk), "a state of junk loaded", info);
    block();
    landed (info, other (info, kept), "a panel edit queued before a state load that failed was dropped");

    // Presets: the panel's pick, the host's load, and a host load that fails.
    if (dbg->preset_count (plug) > 0)
    {
        // A parameter the preset sets: a sound may keep some as they are (Reverie's keeps its chord section).
        const clap_param_info_t* set = nullptr;
        double preset = 0.0;
        for (const auto& p : usable)
        {
            check (dbg->preset_load (plug, 0), "preset load", p);
            block();
            preset = value (p);
            dbg->panel_set (plug, p.id, other (p, preset));
            block();
            check (dbg->preset_load (plug, 0), "preset load", p);
            block();
            if (same (p, value (p), preset))
            {
                set = &p;
                break;
            }
        }
        if (!set)
            check (false, "no parameter the first preset sets", info);
        else
        {
            dbg->panel_set (plug, set->id, other (*set, preset));
            check (dbg->preset_load (plug, 0), "preset load", *set);
            block();
            dropped (*set, preset, other (*set, preset), "a panel edit queued before a panel preset pick was not dropped");
            dbg->panel_set (plug, set->id, other (*set, preset));
            block();
            landed (*set, other (*set, preset), "a panel edit made after a preset pick did not land");
            const char* key = dbg->preset_key (plug, 0);
            check (presetLoad != nullptr && key != nullptr, "no preset-load extension or key", *set);
            if (presetLoad && key)
            {
                dbg->panel_set (plug, set->id, other (*set, preset));
                check (presetLoad->from_location (plug, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key), "host preset load", *set);
                block();
                dropped (*set, preset, other (*set, preset), "a panel edit queued before a host preset load was not dropped");
                dbg->panel_set (plug, set->id, other (*set, preset));
                check (!presetLoad->from_location (plug, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "no such preset"),
                       "an unknown preset loaded", *set);
                block();
                landed (*set, other (*set, preset), "a panel edit queued before a preset load that failed was dropped");
            }
        }
    }

    // A drag held across a load (each kind): its next move does not write a value worked out from before the load.
    int dragged = 0;
    if (gw > 0 && gh > 0 && dbg->ui_open (plug))
    {
        int pw = 0, ph = 0;
        dbg->ui_render (plug, int (gw), int (gh), 1, &pw, &ph);
        const clap_param_info_t* knob = nullptr;
        float kx = 0.0f, ky = 0.0f;
        for (int y = 40; y < int (gh) && !knob; y += 6)
            for (int x = 4; x < int (gw) && !knob; x += 6)
            {
                dbg->ui_mouse (plug, 1, float (x), float (y), 0, 0, 0.0f, 0);
                const clap_id id = dbg->ui_hover_param (plug);
                for (const auto& p : usable)
                    if (id != CLAP_INVALID_ID && p.id == id && (p.flags & CLAP_PARAM_IS_STEPPED) == 0)
                        knob = &p, kx = float (x), ky = float (y);
            }
        const char* key = dbg->preset_key (plug, 0);
        const char* kinds[4] = { "a state load", "a state load without the desktop header", "a panel preset pick",
                                 "a host preset load" };
        for (int kind = 0; knob && kind < 4; ++kind)
        {
            if (kind >= 2 && (dbg->preset_count (plug) == 0 || (kind == 3 && (!presetLoad || !key))))
                continue;
            dbg->panel_set (plug, knob->id, 0.5 * (knob->min_value + knob->max_value));
            block();
            const double mid = value (*knob);
            const MemStream before = save();
            dbg->ui_mouse (plug, 0, kx, ky, 0, 0, 0.0f, 1);
            dbg->ui_mouse (plug, 1, kx, ky - 30.0f, 0, 0, 0.0f, 1);
            block();
            dragged += !same (*knob, value (*knob), mid);
            bool loadedOk = false;
            if (kind == 0) loadedOk = load (before);
            else if (kind == 1) loadedOk = load (innerOf (before));
            else if (kind == 2) loadedOk = dbg->preset_load (plug, 0);
            else loadedOk = presetLoad->from_location (plug, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key);
            check (loadedOk, kinds[kind], *knob);
            block();
            const double loaded = value (*knob);
            dbg->ui_mouse (plug, 1, kx, ky - 60.0f, 0, 0, 0.0f, 1);
            block();
            if (!same (*knob, value (*knob), loaded))
                std::fprintf (stderr, "FAIL: a drag held across %s wrote over it (%s)\n", kinds[kind], knob->name), ok = false;
            dbg->ui_mouse (plug, 2, kx, ky - 60.0f, 0, 0, 0.0f, 1);
            block();
            if (!same (*knob, value (*knob), loaded))
                std::fprintf (stderr, "FAIL: a drag let go after %s wrote over it (%s)\n", kinds[kind], knob->name), ok = false;
            check (told.open.empty() && !told.unpaired, "a drag's gesture left open or ended twice", *knob);
        }
        dbg->ui_close (plug);
    }
    check (dragged >= 2, "no panel control the test could drag", info);

    // Inactive: a flush takes the queue.
    plug->stop_processing (plug);
    plug->deactivate (plug);
    const double before = value (info);
    const MemStream saved2 = save();
    dbg->panel_set (plug, info.id, other (info, before));
    check (load (saved2), "state load", info);
    flush();
    dropped (info, before, other (info, before), "a panel edit queued before a state load was not dropped by a flush");
    dbg->panel_set (plug, info.id, other (info, before));
    flush();
    landed (info, other (info, before), "a panel edit made after a state load did not land at a flush");
    check (plug->activate (plug, 48000.0, 1, 512) && plug->start_processing (plug), "activate again", info);
    if (ok)
        std::printf ("ok    a panel edit queued before a state or preset load is dropped; one after it, or before a "
                     "failed load, lands; a drag held across a load stops\n");
    return ok;
}

// A plug-in of its own in a strict host, one block or flush at a time.
struct Alone
{
    union Any { clap_event_header_t header; clap_event_param_value_t param; clap_event_note_t note; clap_event_midi_t midi; };
    StrictHostCtx ctx {};
    clap_host_t host { CLAP_VERSION, &ctx, "hdslave-strict-host", "hdslave", "", "1.0.0",
                       hostGetExtension, hostRequestRestart, hostRequestProcess, hostRequestCallback };
    const clap_plugin_t* plug = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    const hdslave_desktop_debug_api_t* dbg = nullptr;
    std::vector<Any> events; // the host's, for the next call
    ToldHost told { &ctx, {} };
    bool full = false; // the host takes nothing
    double tempo = 120.0;
    std::vector<float> l, r;
    static constexpr double rate = 48000.0;

    Alone (const clap_plugin_factory_t* factory, const char* id)
    {
        ctx.expectedHost = &host;
        plug = factory->create_plugin (factory, &host, id);
        if (!plug || !plug->init (plug)) return;
        params = static_cast<const clap_plugin_params_t*> (plug->get_extension (plug, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state_t*> (plug->get_extension (plug, CLAP_EXT_STATE));
        dbg = static_cast<const hdslave_desktop_debug_api_t*> (plug->get_extension (plug, "com.hdslave.desktop.debug/1"));
        if (!plug->activate (plug, rate, 1, 512) || !plug->start_processing (plug)) params = nullptr;
    }
    ~Alone()
    {
        if (!plug) return;
        plug->stop_processing (plug);
        plug->deactivate (plug);
        plug->destroy (plug);
    }
    bool ready() const { return params && state && dbg; }
    Any& add (uint32_t time, uint16_t type, uint32_t size)
    {
        events.emplace_back();
        std::memset (&events.back(), 0, sizeof (Any));
        events.back().header = { size, time, CLAP_CORE_EVENT_SPACE_ID, type, 0 };
        return events.back();
    }
    void set (uint32_t time, clap_id id, double v)
    {
        auto& e = add (time, CLAP_EVENT_PARAM_VALUE, sizeof (clap_event_param_value_t)).param;
        e.param_id = id;
        e.note_id = e.port_index = e.channel = e.key = -1;
        e.value = v;
    }
    void note (uint32_t time, bool on, int16_t key)
    {
        auto& e = add (time, on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF, sizeof (clap_event_note_t)).note;
        e.note_id = -1;
        e.key = key;
        e.velocity = 1.0;
    }
    void controller (uint32_t time, uint8_t cc, uint8_t v)
    {
        auto& e = add (time, CLAP_EVENT_MIDI, sizeof (clap_event_midi_t)).midi;
        e.data[0] = 0xb0, e.data[1] = cc, e.data[2] = v;
    }
    void run (bool flush, uint32_t frames = 256)
    {
        const clap_input_events_t in { &events,
            [] (const clap_input_events_t* e) { return uint32_t (static_cast<const std::vector<Any>*> (e->ctx)->size()); },
            [] (const clap_input_events_t* e, uint32_t i) { return &(*static_cast<const std::vector<Any>*> (e->ctx))[i].header; } };
        const clap_output_events_t out { this, [] (const clap_output_events_t* o, const clap_event_header_t* h) {
            auto* self = static_cast<Alone*> (o->ctx);
            const clap_output_events_t on { &self->told, ToldHost::push };
            return !self->full && ToldHost::push (&on, h); } };
        ctx.lastOutTime = 0;
        told.values.clear();
        if (flush)
            params->flush (plug, &in, &out);
        else
        {
            l.assign (frames, 0.0f), r.assign (frames, 0.0f);
            float* outs[2] { l.data(), r.data() };
            clap_audio_buffer_t buffer { outs, nullptr, 2, 0, 0 };
            clap_event_transport_t t {};
            t.header = { sizeof (t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0 };
            t.flags = CLAP_TRANSPORT_HAS_TEMPO;
            t.tempo = tempo;
            clap_process_t proc {};
            proc.steady_time = -1;
            proc.frames_count = frames;
            proc.transport = &t;
            proc.audio_outputs = &buffer;
            proc.audio_outputs_count = 1;
            proc.in_events = &in;
            proc.out_events = &out;
            plug->process (plug, &proc);
        }
        events.clear();
    }
    double value (clap_id id) const { double v = -1.0; params->get_value (plug, id, &v); return v; }
};

// The host's own value stands. A panel edit, or a learned controller, and a value the host sets later in the same block
// for that parameter: the plug-in ends on the host's, so the host is not told the older one (its knob, readout and
// recording would stay on it). An edit the host had no room for is older than whatever it sets afterwards. A value set
// before the edit, or for another parameter, leaves the report as it was.
bool testHostValueStands (const clap_plugin_factory_t* factory, const char* pluginId)
{
    Alone a (factory, pluginId);
    if (!a.ready()) return false;
    std::vector<clap_param_info_t> knobs;
    for (uint32_t i = 0; i < a.params->count (a.plug); ++i)
    {
        clap_param_info_t info {};
        if (a.params->get_info (a.plug, i, &info) && (info.flags & CLAP_PARAM_IS_STEPPED) == 0) knobs.push_back (info);
    }
    if (knobs.size() < 2) return false;
    const auto x = knobs[0], y = knobs[1];
    int failed = 0;
    // What the host shows after the call: the last it was told, else what it set itself.
    auto check = [&] (const char* what, const clap_param_info_t& p, double set, double expected, bool expectTold) {
        const double close = 1.0e-6 * (p.max_value - p.min_value);
        double shown = set;
        bool told = false;
        for (const auto& [id, v] : a.told.values)
            if (id == p.id) shown = v, told = true;
        const bool ok = std::fabs (a.value (p.id) - expected) <= close && std::fabs (shown - expected) <= close
                     && told == expectTold && a.told.open.empty() && !a.told.unpaired;
        if (!ok)
            std::fprintf (stderr, "FAIL: %s: the plug-in has %g, the host shows %g, %g expected\n", what, a.value (p.id), shown, expected), ++failed;
    };
    auto at = [] (const clap_param_info_t& p, double k) { return p.min_value + k * (p.max_value - p.min_value); };
    auto edit = [&] (double k) { a.dbg->panel_set (a.plug, x.id, at (x, k)); };

    a.run (false);
    edit (1.0), a.set (100, x.id, at (x, 0.4)), a.run (false);
    check ("a panel edit, then the host's value in the block", x, at (x, 0.4), at (x, 0.4), false);
    edit (1.0), a.set (0, x.id, at (x, 0.3)), a.run (false);
    check ("the host's value on the first frame, then a panel edit", x, at (x, 0.3), at (x, 1.0), true);
    edit (0.0), a.set (100, y.id, at (y, 0.4)), a.run (false);
    check ("a panel edit, and the host's value of another parameter", x, at (x, 1.0), at (x, 0.0), true);
    edit (1.0), a.set (0, x.id, at (x, 0.6)), a.run (true);
    check ("the host's value in a flush, then a panel edit", x, at (x, 0.6), at (x, 1.0), true);
    // More edits than the queue holds: the last ones wait beside it.
    for (int i = 0; i < 3000; ++i) edit (i & 1 ? 1.0 : 0.0);
    bool toldOlder = false;
    for (int i = 0; i < 16; ++i)
    {
        a.set (100, x.id, at (x, 0.45)), a.run (false);
        toldOlder |= !a.told.values.empty();
    }
    check (toldOlder ? "the host was told an edit of a burst, older than its own value" : "a burst of panel edits, then the host's value",
           x, at (x, 0.45), toldOlder ? -1.0 : at (x, 0.45), false);

    // No room at the host for the edit: held, then dropped for the host's own value.
    a.full = true, edit (1.0), a.run (false), a.full = false;
    a.set (0, x.id, at (x, 0.2)), a.run (false);
    check ("a panel edit the host had no room for, then its own value", x, at (x, 0.2), at (x, 0.2), false);
    a.full = true, edit (1.0), a.run (false), a.full = false;
    a.set (0, y.id, at (y, 0.2)), a.run (false);
    check ("a panel edit the host had no room for, then its value of another parameter", x, at (x, 0.2), at (x, 1.0), true);

    // A controller learned for `x`, as a project holds it: the state's last 128 words.
    constexpr uint8_t cc = 20;
    MemStream saved;
    clap_ostream_t os { &saved, MemStream::write };
    if (!a.state->save (a.plug, &os) || saved.data.size() <= 512) return false;
    const uint32_t target = x.id;
    std::memcpy (saved.data.data() + saved.data.size() - 512 + 4 * cc, &target, 4);
    clap_istream_t is { &saved, MemStream::read };
    if (!a.state->load (a.plug, &is)) return false;
    a.run (false);
    a.controller (10, cc, 127), a.set (100, x.id, at (x, 0.4)), a.run (false);
    check ("a controller, then the host's value in the block", x, at (x, 0.4), at (x, 0.4), false);
    a.controller (10, cc, 127), a.set (10, x.id, at (x, 0.7)), a.run (false);
    check ("a controller, then the host's value on the same sample", x, at (x, 0.7), at (x, 0.7), false);
    a.set (10, x.id, at (x, 0.4)), a.controller (10, cc, 127), a.run (false);
    check ("the host's value, then a controller on the same sample", x, at (x, 0.4), at (x, 1.0), true);
    a.controller (10, cc, 0), a.set (100, y.id, at (y, 0.6)), a.run (false);
    check ("a controller, and the host's value of another parameter", x, at (x, 1.0), at (x, 0.0), true);
    if (failed) std::fprintf (stderr, "FAIL: %d of 11 checks that the host's own value stands\n", failed);
    else std::printf ("ok    the host is not told an older panel or controller value over its own (11 checks)\n");
    return failed == 0;
}

// clap.tail: at least as long as the delay and the reverb ring after a chord, down to 100 dB under it, 0 with both off,
// and the host told, through the shell, when it changes.
bool testTail (const clap_plugin_factory_t* factory, const char* pluginId)
{
    struct Set { const char* name; double value; };
    struct Case { const char* name; std::vector<Set> sets; double tempo; };
    const std::vector<Set> dry { { "Phaser Mix", 0 }, { "Ensemble", 0 }, { "Delay", 0 }, { "Reverb", 0 }, { "Release", 0 } };
    const double two = std::log (2.0 / 0.4) / std::log (100.0); // Rev Decay at 2 s
    int failed = 0, count = 0;
    double floor = 0.0; // 100 dB under the dry chord
    auto check = [&] (bool ok, const char* what) { ++count; if (!ok) std::fprintf (stderr, "FAIL: tail: %s\n", what), ++failed; };
    for (const Case& c : std::vector<Case> {
             { "off", { { "Delay Feedback", 1 }, { "Rev Decay", 1 } }, 120.0 },
             { "delay", { { "Delay", 0.6 }, { "Delay Time", 8 } }, 120.0 },
             { "slow delay", { { "Delay", 1 }, { "Delay Time", 11 }, { "Delay Feedback", 0.1 } }, 20.0 },
             { "reverb", { { "Reverb", 1 }, { "Rev Decay", two }, { "Rev Tone", 1 }, { "Shimmer", 0 }, { "Pre-Delay", 1 } }, 120.0 },
             { "shimmer", { { "Reverb", 1 }, { "Rev Decay", two }, { "Rev Tone", 1 }, { "Rev Size", 0 }, { "Shimmer", 0.6 } }, 120.0 },
             { "delay into reverb", { { "Delay", 1 }, { "Delay Time", 8 }, { "Reverb", 1 }, { "Rev Decay", two } }, 120.0 } })
    {
        Alone a (factory, pluginId);
        if (!a.ready()) return false;
        a.tempo = c.tempo;
        auto id = [&] (const char* name) {
            for (uint32_t i = 0; i < a.params->count (a.plug); ++i)
            {
                clap_param_info_t info {};
                if (a.params->get_info (a.plug, i, &info) && std::strcmp (info.name, name) == 0) return info.id;
            }
            std::fprintf (stderr, "FAIL: tail: no parameter called %s\n", name);
            ++failed;
            return clap_id (CLAP_INVALID_ID);
        };
        for (const auto* sets : { &dry, &c.sets })
            for (const auto& s : *sets) a.set (0, id (s.name), s.value);
        a.note (0, true, 36);
        const uint32_t block = 480, blocks = uint32_t (20.0 * Alone::rate) / block, off = 10;
        double peak = 0.0;
        size_t last = 0;
        for (uint32_t b = 0; b < blocks; ++b)
        {
            if (b == off) a.note (0, false, 36);
            a.run (false, block);
            for (uint32_t i = 0; i < block; ++i)
            {
                const double level = std::max (std::fabs (a.l[i]), std::fabs (a.r[i]));
                if (b < off) peak = std::max (peak, level);
                else if (level > floor) last = size_t (b - off) * block + i;
            }
        }
        const auto* tail = static_cast<const clap_plugin_tail_t*> (a.plug->get_extension (a.plug, CLAP_EXT_TAIL));
        const double told = tail ? tail->get (a.plug) / Alone::rate : 0.0, ring = double (last) / Alone::rate;
        const bool none = std::strcmp (c.name, "off") == 0;
        if (none) floor = 1.0e-5 * peak;
        const bool ok = none ? told == 0.0 : ring > 0.5 && told + 0.02 >= ring && told <= 3.0 * ring;
        check (ok, c.name);
        if (!ok) std::fprintf (stderr, "      it rings %.2f s, the plug-in says %.2f s\n", ring, told);
        if (!none) continue;
        auto changes = [&] { const int before = a.ctx.tailChanges; a.run (false); a.run (false); return a.ctx.tailChanges - before; };
        check (changes() == 0, "told though nothing moved");
        a.set (0, id ("Delay"), 0.5);
        check (changes() == 1, "not told once that Delay was turned up");
        a.tempo = 97.0;
        check (changes() == 1, "not told once that the tempo changed");
        a.set (0, id ("Volume"), 0.5);
        check (changes() == 0, "told for a value the tail does not hang on");
    }
    if (failed == 0) std::printf ("ok    the reported tail covers the delay and the reverb, and the host is told when it moves (%d checks)\n", count);
    return failed == 0;
}

// A new filter type or oscillator wave under a held chord, picked or brought by another sound, crossfades: no step from one
// sample to the next larger than twice the sound's own (it stepped by up to nine times that, a click), and the same sound at
// any block size.
bool testSoundChanges (const clap_plugin_factory_t* factory, const char* pluginId)
{
    struct Cue { uint32_t time; clap_id id; double value; }; // the filter type or a wave; a key is struck with `strike`
    constexpr clap_id strike = CLAP_INVALID_ID, filterType = 30, osc1Wave = 10, osc2Wave = 18;
    constexpr uint32_t at = 48000, end = at + 12000;
    int failed = 0, count = 0;
    auto check = [&] (bool ok, const std::string& what) { ++count; if (!ok) std::fprintf (stderr, "FAIL: a sound changed under a chord: %s\n", what.c_str()), ++failed; };
    auto play = [&] (const char* from, const char* to, const std::vector<Cue>& cues, uint32_t size) {
        std::vector<float> out[2];
        Alone a (factory, pluginId);
        if (!a.ready()) return std::pair (out[0], out[1]);
        const auto* presets = static_cast<const clap_plugin_preset_load_t*> (a.plug->get_extension (a.plug, CLAP_EXT_PRESET_LOAD));
        auto load = [&] (const char* key) { check (presets && presets->from_location (a.plug, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key), key); };
        load (from);
        for (uint32_t start = 0; start < end;)
        {
            if (to && start == at) load (to);
            const uint32_t frames = std::min (size, (start < at ? at : end) - start);
            for (const auto& c : cues)
                if (c.time >= start && c.time < start + frames)
                {
                    if (c.id == strike) a.note (c.time - start, true, int16_t (c.value));
                    else a.set (c.time - start, c.id, c.value);
                }
            a.run (false, frames);
            out[0].insert (out[0].end(), a.l.begin(), a.l.end()), out[1].insert (out[1].end(), a.r.begin(), a.r.end());
            start += frames;
        }
        return std::pair (out[0], out[1]);
    };
    // The largest step from the change on, against the largest of the sound before it and of the sound after it.
    auto smooth = [&] (const char* from, const char* to, const std::vector<Cue>& cues, const std::string& name, uint32_t settled = 1024) {
        const auto s = play (from, to, cues, 512);
        auto step = [&s] (uint32_t b, uint32_t e) {
            double d = 0.0;
            for (const auto* x : { &s.first, &s.second })
                for (uint32_t i = b; i < e && i < x->size(); ++i) d = std::max (d, double (std::fabs ((*x)[i] - (*x)[i - 1])));
            return d;
        };
        const double own = std::max (step (at - 9600, at), step (at + settled, end)), change = step (at, at + settled);
        check (own > 0.0 && change < 2.0 * own, name + ", a step of " + std::to_string (change / std::max (own, 1.0e-9)) + " times the sound's own");
    };
    for (int from = 0; from < 4; ++from)
        for (int to = 0; to < 4; ++to)
            if (from != to)
                smooth ("undertow-wah", nullptr, { { 0, filterType, double (from) }, { 64, strike, 40 }, { at, filterType, double (to) } },
                        "filter type " + std::to_string (from) + " to " + std::to_string (to));
    const std::vector<const char*> sounds { "undertow-wah", "cinder-cello", "opal-rain", "lofi-dream", "satin-keys" };
    for (const char* from : sounds)
        for (const char* to : sounds)
            if (from != to) smooth (from, to, { { 64, strike, 40 } }, std::string (from) + " to " + to);
    // Types and waves that change faster than the fade, with chords struck meanwhile.
    std::vector<Cue> sweep { { 64, strike, 40 } };
    for (uint32_t i = 0; i < 40; ++i) sweep.push_back ({ at + 16 * i + i % 5, filterType, double (i % 4) });
    smooth ("undertow-wah", nullptr, sweep, "a sweep over the types", 2048);
    for (uint32_t i = 0; i < 12; ++i)
        sweep.push_back ({ at + 40 + 50 * i, i % 2 ? osc1Wave : osc2Wave, double (i % 5) }), sweep.push_back ({ at + 45 + 50 * i, strike, 36.0 + i });
    std::stable_sort (sweep.begin(), sweep.end(), [] (const Cue& a, const Cue& b) { return a.time < b.time; });
    const auto whole = play ("undertow-wah", nullptr, sweep, 512);
    for (uint32_t size : { 1u, 37u }) check (whole.first.size() == end && play ("undertow-wah", nullptr, sweep, size) == whole, "another sound at another block size");
    if (failed == 0) std::printf ("ok    filter types, waves and sounds change under a chord without a click (%d checks)\n", count);
    return failed == 0;
}

bool testOnePlugin (const std::string& clapPath, const std::string& snapDir, bool checkFocus)
{
    std::string baseName;
    const std::string binPath = resolveBinaryPath (clapPath, baseName);

#ifdef _WIN32
    HMODULE lib = LoadLibraryA (binPath.c_str());
    if (!lib)
    {
        std::fprintf (stderr, "FAIL: LoadLibrary(%s) failed\n", binPath.c_str());
        return false;
    }
    const auto* entry = reinterpret_cast<const clap_plugin_entry_t*> (GetProcAddress (lib, "clap_entry"));
#else
    void* lib = dlopen (binPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib)
    {
        std::fprintf (stderr, "FAIL: dlopen(%s): %s\n", binPath.c_str(), dlerror());
        return false;
    }
    const auto* entry = reinterpret_cast<const clap_plugin_entry_t*> (dlsym (lib, "clap_entry"));
#endif

    if (!entry || !entry->init (clapPath.c_str()))
    {
        std::fprintf (stderr, "FAIL: entry missing or init failed for %s\n", binPath.c_str());
        return false;
    }

    const auto* factory = static_cast<const clap_plugin_factory_t*> (entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    if (!factory || factory->get_plugin_count (factory) == 0)
    {
        std::fprintf (stderr, "FAIL: no plugins in factory for %s\n", clapPath.c_str());
        return false;
    }

    const auto* desc = factory->get_plugin_descriptor (factory, 0);
    if (!staterescan::stateLoadRescanCheck (factory, desc->id))
    {
        std::fprintf (stderr, "FAIL: %s: the state-load checks above failed\n", desc->id);
        return false;
    }
    const bool stands = testHostValueStands (factory, desc->id), tails = testTail (factory, desc->id);
    const bool changesClean = testSoundChanges (factory, desc->id);
    if (!stands || !tails || !changesClean) return false;
    StrictHostCtx ctx {};
    clap_host_t host { CLAP_VERSION, &ctx, "hdslave-strict-host", "hdslave", "", "1.0.0",
                       hostGetExtension, hostRequestRestart, hostRequestProcess, hostRequestCallback };
    ctx.expectedHost = &host;

    const clap_plugin_t* plug = factory->create_plugin (factory, &host, desc->id);
    if (!plug || !plug->init (plug))
    {
        std::fprintf (stderr, "FAIL: create/init failed for %s\n", desc->id);
        return false;
    }

    // 1. Verify CLAP_EXT_GUI
    const auto* gui = static_cast<const clap_plugin_gui_t*> (plug->get_extension (plug, CLAP_EXT_GUI));
    const char* api = nullptr;
    bool floating = true;
    uint32_t gw = 0, gh = 0;
    if (!gui || !gui->get_preferred_api (plug, &api, &floating) || floating || !api || !gui->get_size (plug, &gw, &gh) || gw != 960 || gh != 648)
    {
        std::fprintf (stderr, "FAIL: expected a 960x648 opening size for %s (got %ux%u)\n", desc->id, gw, gh);
        return false;
    }

    clap_gui_resize_hints_t hints {};
    if (!gui->can_resize (plug) || !gui->get_resize_hints (plug, &hints)
        || !hints.can_resize_horizontally || !hints.can_resize_vertically
        || !hints.preserve_aspect_ratio || !hints.aspect_ratio_height
        || hints.aspect_ratio_width * 27 != hints.aspect_ratio_height * 40)
    {
        std::fprintf (stderr, "FAIL: missing 40:27 aspect hint\n");
        return false;
    }

    for (auto size : {std::pair<uint32_t, uint32_t> {1100, 648}, {1000, 900}, {1367, 923},
                      {1, 1}, {UINT32_MAX, UINT32_MAX}})
    {
        auto [w, h] = size;
        if (!gui->adjust_size (plug, &w, &h) || w < 960 || h < 648 || h > 2000
            || std::abs (double (h) - w * 27.0 / 40) > 0.5) return false;
        uint32_t w2 = w, h2 = h;
        if (!gui->adjust_size (plug, &w2, &h2) || w2 != w || h2 != h) return false;
    }
    auto currentSize = [&] (uint32_t w, uint32_t h) {
        uint32_t actualW, actualH;
        return gui->get_size (plug, &actualW, &actualH) && actualW == w && actualH == h;
    };
    if (!currentSize (gw, gh) || gui->set_size (plug, 1100, 646) || !currentSize (gw, gh)) return false;
    ctx.allowResize = true;
    if (!gui->set_size (plug, 1100, 646) || !currentSize (960, 648)
        || ctx.requestedWidth != 960 || ctx.requestedHeight != 648
        || !gui->set_size (plug, 1200, 648) || !currentSize (1200, 810)
        || !gui->set_size (plug, 1200, 945) || !currentSize (1400, 945)
        || !gui->set_size (plug, gw, gh) || ctx.resizeRequests != 4) return false;

    if (checkFocus && !checkEditorFocus (plug, gui))
    {
        std::fprintf (stderr, "FAIL: panel click changed host keyboard focus\n");
        return false;
    }
#ifdef _WIN32
    if (!checkEditorCapture (plug, gui))
    {
        std::fprintf (stderr, "FAIL: Win32 capture or arrow-key routing\n");
        return false;
    }
#endif

    // 2. Verify CLAP_EXT_PARAMS
    const auto* params = static_cast<const clap_plugin_params_t*> (plug->get_extension (plug, CLAP_EXT_PARAMS));
    if (!params) return false;
    const uint32_t pCount = params->count (plug);
    std::set<std::string> modules;
    for (uint32_t i = 0; i < pCount; ++i)
    {
        clap_param_info_t info {};
        if (params->get_info (plug, i, &info))
            modules.insert (info.module);
    }

    // The native editor and the VST3 adapter read these names and values through CLAP.
    clap_param_info_t prog {};
    if (!params->get_info (plug, 0, &prog) || prog.id != 0 || prog.min_value != 0
        || prog.max_value != 45 || prog.default_value != 0) return false;
    uint64_t nameHash = 14695981039346656037ull;
    for (int slot = 0; slot <= 45; ++slot)
    {
        char name[64] {};
        double parsed = -1;
        if (!params->value_to_text (plug, prog.id, slot, name, sizeof (name))
            || !params->text_to_value (plug, prog.id, name, &parsed) || parsed != slot) return false;
        for (size_t i = 0; i <= std::strlen (name); ++i)
            nameHash = (nameHash ^ (uint8_t) name[i]) * 1099511628211ull;
    }
    if (nameHash != 0x586bf394a2781510ull)
    {
        std::fprintf (stderr, "FAIL: original progression names or order changed\n");
        return false;
    }

    // 3. Verify CLAP_EXT_STATE round-trip
    const auto* state = static_cast<const clap_plugin_state_t*> (plug->get_extension (plug, CLAP_EXT_STATE));
    MemStream ms;
    clap_ostream_t os { &ms, MemStream::write };
    if (!state || !state->save (plug, &os) || ms.data.size() < 12 || std::memcmp (ms.data.data(), "HDSD", 4) != 0)
    {
        std::fprintf (stderr, "FAIL: state save envelope invalid for %s\n", desc->id);
        return false;
    }
    clap_istream_t is { &ms, MemStream::read };
    if (!state->load (plug, &is))
    {
        std::fprintf (stderr, "FAIL: state load failed for %s\n", desc->id);
        return false;
    }
    if (!checkStateImports (plug, state, params, ms))
    {
        std::fprintf (stderr, "FAIL: desktop or raw hardware state import\n");
        return false;
    }

    // 4. Audio processing
    if (!plug->activate (plug, 48000.0, 32, 512) || !plug->start_processing (plug))
        return false;

    float inL[256] {}, inR[256] {}, outL[256] {}, outR[256] {};
    float* inPtrs[2] = { inL, inR };
    float* outPtrs[2] = { outL, outR };
    clap_audio_buffer_t inBuf { inPtrs, nullptr, 2, 0, 0 };
    clap_audio_buffer_t outBuf { outPtrs, nullptr, 2, 0, 0 };
    clap_input_events_t inEv { nullptr, emptyInSize, emptyInGet };
    clap_output_events_t outEv { &ctx, strictOutPush };

    for (int blk = 0; blk < 4; ++blk)
    {
        ctx.lastOutTime = 0;
        clap_process_t proc {};
        proc.steady_time = blk * 256;
        proc.frames_count = 256;
        proc.audio_inputs = &inBuf;
        proc.audio_inputs_count = 1;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &inEv;
        proc.out_events = &outEv;
        plug->process (plug, &proc);
        for (int i = 0; i < 256; ++i)
        {
            if (!std::isfinite (outL[i]) || !std::isfinite (outR[i]))
                return false;
        }
    }

    // 5. Strict Preset Load stress test (exercises proxy host trampolines + deferred on_main_thread!) + UI render
    const auto* dbg = static_cast<const hdslave_desktop_debug_api_t*> (plug->get_extension (plug, "com.hdslave.desktop.debug/1"));
    int pPresets = 0;
    double renderMs = 0.0;
    if (dbg)
    {
        if (!dbg->ui_open (plug)) return false;
        pPresets = dbg->preset_count (plug);
        clap_event_note_t testNote {};
        testNote.header = { sizeof (testNote), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0 };
        testNote.note_id = -1;
        testNote.port_index = 0;
        testNote.channel = 0;
        testNote.key = 48;
        testNote.velocity = 0.85;
        auto oneNoteSize = [] (const clap_input_events_t*) -> uint32_t { return 1; };
        auto oneNoteGet = [] (const clap_input_events_t* l, uint32_t) -> const clap_event_header_t* {
            return static_cast<const clap_event_header_t*> (l->ctx);
        };
        clap_input_events_t noteIn { &testNote.header, oneNoteSize, oneNoteGet };

        auto setParam = [&] (clap_id id, double value) {
            clap_event_param_value_t event {};
            event.header = { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            event.param_id = id;
            event.note_id = event.port_index = event.channel = event.key = -1;
            event.value = value;
            clap_input_events_t input { &event.header, oneNoteSize, oneNoteGet };
            params->flush (plug, &input, nullptr);
        };
        setParam (97, 2);
        setParam (98, -4);

        for (int pi = 0; pi < pPresets; ++pi)
        {
            if (!dbg->preset_load (plug, pi))
            {
                std::fprintf (stderr, "FAIL: preset_load(%d) failed for %s\n", pi, desc->id);
                return false;
            }
            double set = 0, shift = 0;
            if (!params->get_value (plug, 97, &set) || set != 2
                || !params->get_value (plug, 98, &shift) || shift != -4) return false;
            if (plug->on_main_thread) plug->on_main_thread (plug);

            // Render 6 blocks with a note-on + subtle audio input to catch any NaN/Inf in every single preset!
            for (int blk = 0; blk < 6; ++blk)
            {
                for (int i = 0; i < 256; ++i) inL[i] = inR[i] = 0.1f * std::sin (float (i) * 0.05f);
                ctx.lastOutTime = 0;
                clap_process_t proc {};
                proc.steady_time = (pi * 6 + blk) * 256;
                proc.frames_count = 256;
                proc.audio_inputs = &inBuf;
                proc.audio_inputs_count = 1;
                proc.audio_outputs = &outBuf;
                proc.audio_outputs_count = 1;
                proc.in_events = (blk == 0) ? &noteIn : &inEv;
                proc.out_events = &outEv;
                plug->process (plug, &proc);
                for (int i = 0; i < 256; ++i)
                {
                    if (!std::isfinite (outL[i]) || !std::isfinite (outR[i]))
                    {
                        std::fprintf (stderr, "FAIL: non-finite audio on preset %d in %s\n", pi, desc->id);
                        return false;
                    }
                }
            }
        }
        if (pPresets > 0)
        {
            dbg->preset_load (plug, 0);
            if (plug->on_main_thread) plug->on_main_thread (plug);
        }

        clap_process_t proc {};
        proc.frames_count = 256;
        proc.audio_inputs = &inBuf;
        proc.audio_inputs_count = 1;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.out_events = &outEv;
        auto process = [&] (const clap_input_events_t* events) {
            ctx.lastOutTime = 0;
            proc.in_events = events;
            plug->process (plug, &proc);
            proc.steady_time += proc.frames_count;
        };

        // Check all four artwork corners at fractional zoom, including odd Retina sizes.
        int w = 0, h = 0;
        auto corners = [&] (int width, int height, int scale) {
            const auto* pixels = dbg->ui_render (plug, width, height, scale, &w, &h);
            if (!pixels || w != width * scale || h != height * scale) std::abort();
            return std::array<uint32_t, 4> {pixels[0], pixels[w - 1], pixels[(h - 1) * w], pixels[h * w - 1]};
        };
        const auto artworkCorners = corners (1280, 864, 1);
        if (corners (1367, 923, 2) != artworkCorners || corners (960, 648, 2) != artworkCorners)
        {
            std::fprintf (stderr, "FAIL: artwork does not fill the resized viewport\n");
            return false;
        }
        auto mouse = [&] (int kind, int x, int y, int mods = 0, int button = 0) {
            dbg->ui_mouse (plug, kind, x * 1.5f, y * 1.5f, button, mods, 0, 1);
        };
        auto click = [&] (int x, int y, int mods = 0, int button = 0) {
            mouse (0, x, y, mods, button);
            mouse (2, x, y, mods, button);
        };
        auto value = [&] (clap_id id) {
            double v = 0;
            if (!params->get_value (plug, id, &v)) std::abort();
            return v;
        };
        // The Mood set supplies these three controls. Their stored values survive the switch.
        setParam (0, 3);
        setParam (1, 4);
        setParam (2, 2);
        auto chordBeds = [&] {
            const auto* pixels = dbg->ui_render (plug, 960, 648, 2, &w, &h);
            auto pixel = [&] (int x, int y) { return pixels[(y * 3) * w + x * 3]; };
            return std::array<uint32_t, 4> {pixel (225, 82), pixel (225, 95), pixel (212, 108), pixel (278, 108)};
        };
        const auto muted = chordBeds();
        ctx.edited.clear();
        click (205, 86, 2);
        click (205, 99, 2);
        click (205, 112, 2);
        click (274, 112, 2); // Octave still works.
        process (&inEv);
        if (ctx.edited != std::set<clap_id> {3} || !ctx.openGestures.empty()) return false;
        setParam (97, 0);
        const auto active = chordBeds();
        if (value (0) != 3 || value (1) != 4 || value (2) != 2 || muted[3] != active[3]) return false;
        for (int i = 0; i < 3; ++i)
            if (muted[i] != 0xffd4dcdc || muted[i] == active[i]) return false;

        // Host automation can enable Mood in the middle of a Key gesture.
        mouse (0, 205, 112);
        process (&inEv);
        setParam (97, 18);
        chordBeds();
        mouse (1, 205, 85);
        mouse (2, 205, 85);
        process (&inEv);
        if (value (1) != 4 || !ctx.openGestures.empty()) return false;
        setParam (97, 0);
        // Alt-click each visible control bed. Every exposed ID must reach the host.
        ctx.edited.clear();
        auto scan = [&] (int left, int top, int right, int bottom) {
            for (int y = top; y < bottom; y += 10)
            {
                for (int x = left; x < right; x += 35) click (x, y, 2);
                process (&inEv);
            }
        };
        scan (180, 85, 315, 184);     // chords
        scan (452, 86, 635, 201);     // motion
        scan (9, 248, 315, 318);      // both oscillators
        scan (481, 236, 635, 313);    // filter and filter envelope
        scan (161, 350, 315, 429);    // amp and LFO
        scan (435, 349, 635, 417);    // ensemble, delay and reverb
        click (344, 423, 2);          // output level
        process (&inEv);
        constexpr int phaserX[] = {452, 510, 564, 614};
        for (clap_id i = 0; i < 4; ++i)
        {
            click (phaserX[i], 423, 2);
            process (&inEv);
            if (!ctx.edited.count (80 + i))
            {
                std::fprintf (stderr, "FAIL: phaser control %u does not edit ID %u\n", i + 1, 80 + i);
                return false;
            }
        }
        click (267, 73, 2);         // input mode
        process (&inEv);
        if (ctx.edited.size() != pCount || !ctx.openGestures.empty())
        {
            std::fprintf (stderr, "FAIL: surface control coverage %zu/%u\n", ctx.edited.size(), pCount);
            return false;
        }

        ctx.edited.clear();
        mouse (0, 384, 136);
        mouse (1, 420, 100);
        mouse (2, 420, 100);
        process (&inEv);
        if (ctx.edited != std::set<clap_id> {57, 58} || !ctx.openGestures.empty()
            || std::abs (value (57) - .8) > .001 || std::abs (value (58) - .8) > .001)
        {
            std::fprintf (stderr, "FAIL: motion pad gesture did not automate both axes\n");
            return false;
        }
        click (384, 136, 2);
        process (&inEv);
        if (value (57) != 0 || value (58) != 0) return false;

        mouse (0, 384, 136);
        mouse (1, 420, 100);
        process (&inEv);
        const double held57 = value (57), held58 = value (58);
        mouse (4, 420, 100);
        process (&inEv);
        if (!ctx.openGestures.empty())
        {
            std::fprintf (stderr, "FAIL: losing mouse capture left motion pad gestures open\n");
            return false;
        }
        mouse (1, 200, 40);
        process (&inEv);
        if (value (57) != held57 || value (58) != held58)
        {
            std::fprintf (stderr, "FAIL: a lost mouse capture kept dragging the motion pad\n");
            return false;
        }
        mouse (2, 200, 40);
        click (384, 136, 2);
        process (&inEv);
        if (value (57) != 0 || value (58) != 0) return false;

        // The wheel and the arrow keys leave a dragged control alone, and its gesture stays whole past the wheel's
        // 240 ms timeout. Cutoff (31) and resonance (32) share the filter response spot.
        ctx.edited.clear();
        mouse (1, 398, 243);
        mouse (0, 398, 243);
        mouse (1, 404, 240);
        process (&inEv);
        const double cutoff = value (31), resonance = value (32);
        dbg->ui_mouse (plug, 3, 404 * 1.5f, 240 * 1.5f, 0, 0, 1.0f, 1); // wheel
        dbg->ui_mouse (plug, 5, 0, 0, 0, 0, 1.0f, 1);                    // arrow key
        process (&inEv);
        std::this_thread::sleep_for (std::chrono::milliseconds (300));
        dbg->ui_render (plug, 960, 648, 1, &w, &h); // the editor's tick ends wheel gestures
        process (&inEv);
        if (ctx.edited != std::set<clap_id> {31, 32} || value (31) != cutoff || value (32) != resonance
            || ctx.openGestures != std::set<clap_id> {31, 32})
        {
            std::fprintf (stderr, "FAIL: the wheel or a key edited a dragged control (cutoff %g to %g, %zu edited, %zu open)\n",
                          cutoff, value (31), ctx.edited.size(), ctx.openGestures.size());
            return false;
        }
        // The host deactivates mid-drag (an audio device change). The drag keeps its gestures, and the release ends them.
        plug->stop_processing (plug);
        plug->deactivate (plug);
        if (!plug->activate (plug, 48000.0, 32, 512) || !plug->start_processing (plug)) return false;
        mouse (1, 410, 236);
        process (&inEv);
        if (ctx.openGestures != std::set<clap_id> {31, 32} || value (31) == cutoff)
        {
            std::fprintf (stderr, "FAIL: a deactivate split the filter drag's gestures\n");
            return false;
        }
        mouse (2, 410, 236);
        process (&inEv);
        if (!ctx.openGestures.empty())
        {
            std::fprintf (stderr, "FAIL: the filter drag's release after a deactivate left gestures open\n");
            return false;
        }
        click (398, 243, 2);
        process (&inEv);

        // A save can arrive between mouse-up and the next process or flush.
        auto centered = MemStream::save (plug, state);
        mouse (0, 384, 136);
        mouse (1, 420, 100);
        mouse (2, 420, 100);
        auto dragged = MemStream::save (plug, state);
        if (!centered.load (plug, state)) return false;
        process (&inEv);
        if (value (57) != 0 || value (58) != 0 || !dragged.load (plug, state) ||
            std::abs (value (57) - .8) > .001 || std::abs (value (58) - .8) > .001 ||
            !centered.load (plug, state))
        {
            std::fprintf (stderr, "FAIL: pending panel edits crossed a state boundary\n");
            return false;
        }

        // Picking a control for MIDI Learn only picks it, by a click or a double-click: Key keeps its value. Learn again
        // cancels the pick.
        ctx.edited.clear();
        const double key = value (1);
        click (465, 33);
        click (205, 112);
        dbg->ui_mouse (plug, 0, 205 * 1.5f, 112 * 1.5f, 0, 0, 0, 2); // a double-click's second press
        dbg->ui_mouse (plug, 2, 205 * 1.5f, 112 * 1.5f, 0, 0, 0, 2);
        process (&inEv);
        const bool picked = ctx.edited.empty() && value (1) == key;
        const double pickedKey = value (1);
        // While Learn waits for a controller, a later double-click still resets Key (its first press steps it).
        setParam (1, 5);
        click (205, 112);
        dbg->ui_mouse (plug, 0, 205 * 1.5f, 112 * 1.5f, 0, 0, 0, 2);
        dbg->ui_mouse (plug, 2, 205 * 1.5f, 112 * 1.5f, 0, 0, 0, 2);
        process (&inEv);
        const double later = value (1);
        setParam (1, key);
        click (465, 33);
        process (&inEv);
        if (!picked)
        {
            std::fprintf (stderr, "FAIL: picking Key for MIDI Learn changed it (%g to %g)\n", key, pickedKey);
            return false;
        }
        if (later != 0)
        {
            std::fprintf (stderr, "FAIL: a later double-click left Key, which MIDI Learn waits for, at %g\n", later);
            return false;
        }

        // Bind the X parameter using its masthead Learn and Clear CC buttons.
        click (465, 33);
        click (467, 89);
        clap_event_midi_t cc {};
        cc.header = { sizeof (cc), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
        cc.data[0] = 0xb0;
        clap_input_events_t ccIn { &cc, oneNoteSize, oneNoteGet };
        for (uint8_t mode = 120; mode < 128; ++mode)
        {
            cc.data[1] = mode;
            cc.data[2] = 0;
            process (&ccIn);
            if (value (57) != 0) { std::fprintf (stderr, "FAIL: MIDI Learn captured channel mode %d\n", mode); return false; }
        }
        plug->on_main_thread (plug);
        int dirty = ctx.stateDirtyCalls;
        cc.data[1] = 24;
        cc.data[2] = 127;
        process (&ccIn);
        plug->on_main_thread (plug);
        if (value (57) != 1 || ctx.stateDirtyCalls != dirty + 1)
        {
            std::fprintf (stderr, "FAIL: masthead MIDI Learn or dirty notification\n");
            return false;
        }

        // Every mapped CC must reach the instrument even beyond the former injection buffer.
        clap_event_midi_t low = cc;
        low.data[2] = 0;
        const clap_event_header_t* extremes[] = { &low.header, &cc.header };
        clap_input_events_t flood { extremes, [] (const clap_input_events_t*) -> uint32_t { return 3500; },
            [] (const clap_input_events_t* l, uint32_t i) { return static_cast<const clap_event_header_t* const*> (l->ctx)[i == 3499]; } };
        const int beforeFlood = ctx.outParamValues;
        process (&flood);
        if (ctx.outParamValues - beforeFlood != 3500 || ctx.lastOutputValue != 1 || value (57) != 1) return false;

        // A host can reject END after accepting BEGIN and VALUE. Recover during the
        // requested flush, even if there is no further audio or MIDI.
        ctx.rejectNextEnd = true;
        process (&ccIn);
        const int beforeRetry = ctx.flushRequests;
        plug->on_main_thread (plug);
        if (ctx.flushRequests == beforeRetry || ctx.openGestures != std::set<clap_id> {57}) return false;
        params->flush (plug, &inEv, nullptr);
        params->flush (plug, &inEv, &outEv);
        if (!ctx.openGestures.empty()) return false;

        dirty = ctx.stateDirtyCalls;
        click (575, 33);
        cc.data[2] = 0;
        process (&ccIn);
        plug->on_main_thread (plug);
        if (value (57) != 1 || ctx.stateDirtyCalls != dirty + 1)
        {
            std::fprintf (stderr, "FAIL: masthead Clear CC or dirty notification\n");
            return false;
        }
        click (575, 33);
        plug->on_main_thread (plug);
        if (ctx.stateDirtyCalls != dirty + 1) return false;
        click (467, 89, 2);
        process (&inEv);

        // Click the printed pad, then release it from the host with the printed pad's MIDI key.
        // The pressed face turns amber even under the translucent hover highlight.
        auto padLit = [&] (int x, int y) {
            const auto* px = dbg->ui_render (plug, 960, 648, 2, &w, &h);
            const uint32_t rgb = px[(y * 3) * w + x * 3];
            return ((rgb >> 16) & 255) > (rgb & 255) + 60;
        };
        auto mapped = centered;
        mapped.bindCc (124, 57);
        mapped.bindCc (24, 7);
        if (!mapped.load (plug, state) || MemStream::save (plug, state).data != mapped.data) return false;
        cc.data[1] = 124;
        cc.data[2] = 0;
        process (&ccIn);
        if (value (57) != 0) return false; // Omni Off is never a parameter edit.
        cc.data[2] = 127;
        process (&ccIn);
        if (value (57) != 1) return false; // Non-command values keep this saved legacy binding.

        cc.data[1] = 24; // Latch at the CC's original position relative to the note.
        testNote.key = 36;
        const clap_event_header_t* pair[] = { &cc.header, &testNote.header };
        clap_input_events_t tied { pair, [] (const clap_input_events_t*) -> uint32_t { return 2; },
            [] (const clap_input_events_t* l, uint32_t i) { return static_cast<const clap_event_header_t* const*> (l->ctx)[i]; } };
        for (int ccFirst = 1; ccFirst >= 0; --ccFirst)
        {
            plug->reset (plug);
            setParam (7, 0);
            testNote.header.type = CLAP_EVENT_NOTE_ON;
            process (&tied);
            testNote.header.type = CLAP_EVENT_NOTE_OFF;
            process (&noteIn);
            if (value (7) != 1 || padLit (26, 166) != bool (ccFirst)) return false;
            std::swap (pair[0], pair[1]);
        }
        if (!centered.load (plug, state)) return false;
        plug->reset (plug);
        // A DAW can call params.flush between any two audio blocks, even while an audition is held.
        mouse (0, 26, 166);
        params->flush (plug, &inEv, &outEv);
        process (&inEv);
        if (!padLit (26, 166)) { std::fprintf (stderr, "FAIL: flush ate mouse-down\n"); return false; }
        mouse (2, 26, 166);
        params->flush (plug, &inEv, &outEv);
        clap_input_events_t dense { &cc.header, [] (const clap_input_events_t*) -> uint32_t { return 8193; }, oneNoteGet };
        process (&dense);
        if (padLit (26, 166)) { std::fprintf (stderr, "FAIL: lost mouse-up during automation\n"); return false; }
        for (int i = 0; i < 300; ++i)
        {
            mouse (0, 26, 166);
            mouse (2, 26, 166);
        }
        process (&inEv);
        if (padLit (26, 166)) { std::fprintf (stderr, "FAIL: unpaired audition after queue filled\n"); return false; }
        // The host can use the pad's key number as the ID of a different note.
        mouse (0, 26, 166);
        process (&inEv);
        testNote.key = 36;
        testNote.note_id = -2;
        testNote.header.flags = CLAP_EVENT_IS_LIVE;
        testNote.header.type = CLAP_EVENT_NOTE_OFF;
        process (&noteIn);
        testNote.key = 37;
        testNote.header.type = CLAP_EVENT_NOTE_ON;
        process (&noteIn);
        if (!padLit (26, 166) || padLit (68, 166)) { std::fprintf (stderr, "FAIL: invalid public note ID accepted\n"); return false; }
        testNote.header.flags = 0;
        testNote.key = 37;
        testNote.note_id = 36;
        testNote.header.type = CLAP_EVENT_NOTE_ON;
        process (&noteIn);
        testNote.key = -1;
        testNote.header.type = CLAP_EVENT_NOTE_OFF;
        process (&noteIn);
        if (!padLit (26, 166) || padLit (68, 166)) { std::fprintf (stderr, "FAIL: audition collided with host ID\n"); return false; }

        // A later host attack of the same key owns the release, including when
        // the new attack and an old mouse-up share a block.
        mouse (2, 26, 166);
        testNote.key = 36;
        testNote.note_id = 501;
        testNote.header.type = CLAP_EVENT_NOTE_ON;
        process (&noteIn);
        if (!padLit (26, 166)) { std::fprintf (stderr, "FAIL: mouse-up cut host retrigger\n"); return false; }
        testNote.header.type = CLAP_EVENT_NOTE_OFF;
        process (&noteIn);
        if (padLit (26, 166)) { std::fprintf (stderr, "FAIL: host retrigger did not release\n"); return false; }
        testNote.note_id = -1;
        for (int slot = 0; slot < 16; ++slot)
        {
            const int x = 4 + slot % 4 * 42 + 22, y = 83 + (3 - slot / 4) * 25 + 8;
            mouse (0, x, y);
            process (&inEv);
            if (!padLit (x, y)) { std::fprintf (stderr, "FAIL: chord pad %d note on\n", slot + 1); return false; }
            testNote.header.type = CLAP_EVENT_NOTE_OFF;
            testNote.key = int16_t (36 + slot);
            process (&noteIn);
            if (padLit (x, y)) { std::fprintf (stderr, "FAIL: chord pad %d key mapping\n", slot + 1); return false; }
            mouse (2, x, y);
            process (&inEv);
        }
        // White and black key geometry spans six octaves. Mouse-up must release both.
        const struct { int x, y, key; } keys[] = {{14, 200, 24}, {19, 189, 25}, {304, 199, 95}};
        for (auto key : keys)
        {
            const int slot = (key.key - 36 + 128) % 16;
            const int x = 26 + slot % 4 * 42, y = 91 + (3 - slot / 4) * 25;
            mouse (0, key.x, key.y);
            process (&inEv);
            if (!padLit (x, y)) { std::fprintf (stderr, "FAIL: keyboard note %d\n", key.key); return false; }
            mouse (2, key.x, key.y);
            process (&inEv);
            if (padLit (x, y)) { std::fprintf (stderr, "FAIL: keyboard release %d\n", key.key); return false; }
        }
        // The input switch uses the same logical coordinates on the HiDPI editor.
        click (267, 73);
        process (&inEv);
        if (value (101) != 1 || !dbg->ui_render (plug, 960, 648, 2, &w, &h) || w != 1920 || h != 1296)
            return false;
        auto keyState = MemStream::save (plug, state);
        plug->reset (plug);
        auto silent = [&] {
            auto zero = [] (float sample) { return sample == 0.0f; };
            return std::all_of (std::begin (outL), std::end (outL), zero)
                && std::all_of (std::begin (outR), std::end (outR), zero);
        };
        mouse (0, 26, 166);
        process (&inEv);
        if (!silent()) { std::fputs ("FAIL: a disabled chord pad sounded in Key Mode\n", stderr); return false; }
        mouse (2, 26, 166);
        mouse (0, 14, 200);
        process (&inEv);
        if (silent()) { std::fputs ("FAIL: an onscreen key was silent in Key Mode\n", stderr); return false; }
        mouse (2, 14, 200);
        process (&inEv);
        plug->reset (plug);
        click (267, 73);
        process (&inEv);
        if (value (101) != 0 || !keyState.load (plug, state) || value (101) != 1)
            return false;
        if (!snapDir.empty())
        {
            const auto* keys = dbg->ui_render (plug, 1280, 864, 1, &w, &h);
            writePpm (snapDir + "/" + baseName + "-key-mode.ppm", keys, w, h);
            dbg->ui_render (plug, 960, 648, 2, &w, &h);
        }
        click (267, 73);
        process (&inEv);
        if (value (101) != 0) return false;

        // The preset controls run through the real host callback trampolines.
        int rescans = ctx.paramRescans;
        click (624, 14);
        plug->on_main_thread (plug);
        click (437, 14);
        plug->on_main_thread (plug);
        if (ctx.paramRescans != rescans + 2)
        {
            std::fprintf (stderr, "FAIL: preset arrows did not load two sounds\n");
            return false;
        }

        // Leave an active chord in the snapshot, as the instrument looks while playing.
        testNote.header.type = CLAP_EVENT_NOTE_ON;
        testNote.key = 36;
        process (&noteIn);
        mouse (1, 201, 40);
        int pw = 0, ph = 0;
        const uint32_t* px = dbg->ui_render (plug, int (gw), int (gh), 1, &pw, &ph);
        if (!px || pw != int (gw) || ph != int (gh))
        {
            std::fprintf (stderr, "FAIL: ui_render failed for %s\n", desc->id);
            return false;
        }
        renderMs = dbg->ms_per_full_render (plug, int (gw), int (gh), 1);

        if (!snapDir.empty())
            writePpm (snapDir + "/" + baseName + ".ppm", px, pw, ph);

        dbg->ui_close (plug);
        if (!testQueuedPanelEdits (plug, dbg, ctx, gw, gh))
            return false;
    }

    std::printf ("PASS  %-22s  gui=%s (%ux%u)  params=%3u  mods=%2zu  presets=%2d  render=%.1fms  rescans=%d\n",
                 desc->name, api, gw, gh, pCount, modules.size(), pPresets, renderMs, ctx.paramRescans);

    plug->stop_processing (plug);
    plug->deactivate (plug);
    plug->destroy (plug);
    entry->deinit();

#ifdef _WIN32
    FreeLibrary (lib);
#else
    dlclose (lib);
#endif
    return true;
}
} // namespace

int main (int argc, char** argv)
{
    std::string snapDir;
    bool checkFocus = false;
    std::vector<std::string> plugins;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp (argv[i], "--snap") == 0 && i + 1 < argc)
            snapDir = argv[++i];
        else if (std::strcmp (argv[i], "--check-focus") == 0)
            checkFocus = true;
        else
            plugins.push_back (argv[i]);
    }
    if (plugins.empty())
    {
        std::fprintf (stderr, "Usage: %s [--snap <dir>] [--check-focus] <plugin1.clap> ...\n", argv[0]);
        return 1;
    }
    if (!checkPanelScaling()) return 1;
    int failures = 0;
    for (const auto& p : plugins)
    {
        if (!testOnePlugin (p, snapDir, checkFocus))
            ++failures;
    }
    if (failures > 0)
    {
        std::fprintf (stderr, "%d plugin(s) failed.\n", failures);
        return 1;
    }
    std::printf ("All %zu plugins passed strict host, preset & UI tests!\n", plugins.size());
    return 0;
}
