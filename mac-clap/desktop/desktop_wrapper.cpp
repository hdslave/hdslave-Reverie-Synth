#include "desktop_wrapper.h"
#include "panel_ui.h"
#include "panel_note.h"
#include "desktop_input.h"
#include "vst3_input.h"
#include "../src/params.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

// Provided by compiling the inner MPC plugin's main .cpp with -Dclap_entry=hdslave_inner_clap_entry
extern "C" const clap_plugin_entry_t hdslave_inner_clap_entry;

namespace hdslave_desktop
{

#ifdef REVERIE_VST3
constexpr bool kVst3 = true; // this shell is inside the VST3 adapter
#else
constexpr bool kVst3 = false;
#endif

// The events the inner plug-in sees: the host's, plus the panel's edits and mapped CCs, in time order (CLAP's rule;
// the plug-ins cut their blocks at each event). Lives in the DesktopPlugin; process and flush never overlap.
struct MergedInputEvents
{
    // The panel's queues, the values that spilled past them (one per parameter), and the notes a zero-sample call
    // held over.
    static constexpr uint32_t kMaxInjected =
        DesktopPlugin::kControlQueueSize + DesktopPlugin::kNoteQueueSize + DesktopPlugin::kHeldEvents + 256;

    union InjectedEvent
    {
        clap_event_header_t header;
        reverie::PanelParameter param;
        PanelNote panel;
        DesktopPlugin::HeldEvent held;
    };

    const clap_input_events_t* hostIn = nullptr;
    uint32_t hostCount = 0;
    InjectedEvent injected[kMaxInjected] {};
    uint32_t injectedCount = 0;
    uint32_t heldCount = 0; // the first injected events: held over from before this block
    uint32_t insertionIndex = 0;
    // The host events kept when some are left out (VST3: a stale echo of a panel edit, a note a flush holds over).
    std::vector<uint32_t> kept;
    uint32_t keptCount = 0;
    bool filtered = false;

    MergedInputEvents() { if (kVst3) kept.resize (8192); }

    // Main thread, inactive: room for a host block of this many events.
    void reserve (size_t hostEvents)
    {
        if (kept.size() < hostEvents) kept.resize (hostEvents);
    }

    void reset (const clap_input_events_t* in)
    {
        hostIn = in;
        hostCount = (in && in->size) ? in->size (in) : 0;
        injectedCount = heldCount = 0;
        filtered = false;
    }

    bool full() const { return injectedCount >= kMaxInjected; }

    void addInjected (const UiParamEvent& control, const clap_plugin_t* owner)
    {
        if (full()) return;
        auto& param = injected[injectedCount++].param;
        param = {};
        param.sequence = control.sequence;
        param.owner = owner;
        auto& ev = param.event;
        ev.header = { sizeof (param), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, CLAP_EVENT_IS_LIVE };
        ev.param_id = control.paramId;
        ev.note_id = ev.port_index = ev.channel = ev.key = -1;
        ev.value = control.value;
    }

    void addInjectedNote (uint32_t time, bool on, int16_t key, double velocity, const clap_plugin_t* owner)
    {
        if (full()) return;
        auto& panel = injected[injectedCount++].panel;
        panel = {};
        panel.owner = owner;
        auto& ev = panel.note;
        ev.header.size = sizeof (PanelNote);
        ev.header.time = time;
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.header.type = on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF;
        ev.header.flags = CLAP_EVENT_IS_LIVE;
        ev.note_id = PanelNote::id;
        ev.port_index = 0;
        ev.channel = 0;
        ev.key = key;
        ev.velocity = velocity;
    }

    // Before any other injected event.
    void addHeld (const DesktopPlugin::HeldEvent& event)
    {
        if (full() || injectedCount != heldCount) return;
        auto& copy = injected[injectedCount++].held;
        copy = event;
        copy.header.time = 0;
        ++heldCount;
    }

    uint32_t hostSize() const { return filtered ? keptCount : hostCount; }
    const clap_event_header_t* host (uint32_t i) const { return hostIn->get (hostIn, filtered ? kept[i] : i); }

    // Held events come first: they are older than anything in this block. Panel events share frame zero; their FIFO
    // stays together after the host's frame-zero events. `drop`, if given, leaves host events out (when the list has
    // room to say which).
    void finish (bool (*drop) (void*, const clap_event_header_t*) = nullptr, void* context = nullptr)
    {
        if (drop && hostCount <= kept.size())
        {
            keptCount = 0;
            for (uint32_t h = 0; h < hostCount; ++h)
            {
                const auto* e = hostIn->get (hostIn, h);
                if (e && !drop (context, e)) kept[keptCount++] = h;
            }
            filtered = keptCount != hostCount;
        }
        insertionIndex = 0;
        if (injectedCount > heldCount)
            while (insertionIndex < hostSize() && host (insertionIndex)->time == 0) ++insertionIndex;
    }

    static uint32_t CLAP_ABI sizeCb (const clap_input_events_t* list)
    {
        const auto* self = static_cast<const MergedInputEvents*> (list->ctx);
        return self->hostSize() + self->injectedCount;
    }

    static const clap_event_header_t* CLAP_ABI getCb (const clap_input_events_t* list, uint32_t index)
    {
        const auto* self = static_cast<const MergedInputEvents*> (list->ctx);
        if (index >= self->hostSize() + self->injectedCount) return nullptr;
        if (index < self->heldCount) return &self->injected[index].header;
        index -= self->heldCount;
        const uint32_t panel = self->injectedCount - self->heldCount;
        if (index < self->insertionIndex) return self->host (index);
        if (index - self->insertionIndex < panel) return &self->injected[self->heldCount + index - self->insertionIndex].header;
        return self->host (index - panel);
    }

    clap_input_events_t asClapList() { return clap_input_events_t { this, sizeCb, getCb }; }
};

namespace
{

#ifdef REVERIE_VST3_INPUT
constexpr bool acceptsVst3Input = true;
#else
constexpr bool acceptsVst3Input = false;
#endif

DesktopPlugin& of (const clap_plugin_t* p) { return *static_cast<DesktopPlugin*> (p->plugin_data); }

// Proxy host callbacks ----------------------------------------------------------------------------------------

// The inner plug-in only ever sees proxyHost. Every host extension it asks for is a trampoline here that calls the
// real host's function with the real clap_host: handing the host's own vtable out with our proxy pointer would make
// the host read our struct as its own (FL Studio crashed in Fruity Wrapper on the first preset load that way).

DesktopPlugin* fromHost (const clap_host_t* host) { return host ? static_cast<DesktopPlugin*> (host->host_data) : nullptr; }

void proxyScreenRedraw (const void* host, uint32_t flags)
{
    auto* dp = fromHost (static_cast<const clap_host_t*> (host));
    if (!dp) return;
    if ((flags & MELODEE_SCREEN_RUN) && dp->realHost && dp->realHost->request_process)
        dp->realHost->request_process (dp->realHost);
}
const melodee_screen_host_t kProxyHostScreen { proxyScreenRedraw };

void scheduleMainThreadFlush (DesktopPlugin* dp)
{
    if (!dp || !dp->realHost) return;
    if (dp->realHost->request_callback)
    {
        dp->realHost->request_callback (dp->realHost);
    }
    else
    {
        // Minimal hosts without request_callback: flush immediately on main thread.
        const uint32_t flags = dp->pendingRescanFlags.exchange (0, std::memory_order_acq_rel);
        if (flags != 0 && dp->hostParams && dp->hostParams->rescan)
            dp->hostParams->rescan (dp->realHost, flags);
        if (dp->pendingStateDirty.exchange (false, std::memory_order_acq_rel) && dp->hostState && dp->hostState->mark_dirty)
            dp->hostState->mark_dirty (dp->realHost);
    }
}

void CLAP_ABI tParamsRescan (const clap_host_t* h, clap_param_rescan_flags flags)
{
    auto* dp = fromHost (h);
    if (!dp) return;
    // A text refresh must not wipe a drag's held value; ask the panel to redraw text instead.
    if (flags == CLAP_PARAM_RESCAN_TEXT)
        dp->pendingTextRefresh.store (true, std::memory_order_release);
    else
        dp->markAllDirty();
    dp->pendingRescanFlags.fetch_or (flags, std::memory_order_acq_rel);
    scheduleMainThreadFlush (dp);
}
void CLAP_ABI tParamsClear (const clap_host_t* h, clap_id id, clap_param_clear_flags flags)
{
    auto* dp = fromHost (h);
    if (dp && dp->hostParams && dp->hostParams->clear) dp->hostParams->clear (dp->realHost, id, flags);
}
void CLAP_ABI tParamsRequestFlush (const clap_host_t* h)
{
    auto* dp = fromHost (h);
    if (!dp) return;
    // Only request a host flush when inactive/sleeping; when actively processing audio, process() drains right away.
    if (dp->processing.load (std::memory_order_acquire) && (nowMs() - dp->lastProcessMs.load (std::memory_order_relaxed)) <= 40)
        return;
    if (dp->hostParams && dp->hostParams->request_flush) dp->hostParams->request_flush (dp->realHost);
}
const clap_host_params_t kProxyHostParams { tParamsRescan, tParamsClear, tParamsRequestFlush };

void CLAP_ABI tPresetOnError (const clap_host_t* h, uint32_t kind, const char* location, const char* key, int32_t err, const char* msg)
{
    auto* dp = fromHost (h);
    if (!dp || (dp->inInternalPresetLoad && !kVst3)) return;
    if (dp->hostPresetLoad && dp->hostPresetLoad->on_error)
        dp->hostPresetLoad->on_error (dp->realHost, kind, location ? location : "", key ? key : "", err, msg ? msg : "");
}
void CLAP_ABI tPresetLoaded (const clap_host_t* h, uint32_t kind, const char* location, const char* key)
{
    auto* dp = fromHost (h);
    // Never call host->loaded(..., nullptr, ...) during an internal GUI preset change: FL Studio did not initiate
    // the load and can crash dereferencing a null location pointer. rescan(VALUES) + mark_dirty already sync the host.
    // The VST3 adapter is no such host: told, it moves the host's program list to the panel's preset.
    if (!dp || (dp->inInternalPresetLoad && !kVst3)) return;
    if (dp->hostPresetLoad && dp->hostPresetLoad->loaded)
        dp->hostPresetLoad->loaded (dp->realHost, kind, location ? location : "", key ? key : "");
}
const clap_host_preset_load_t kProxyHostPresetLoad { tPresetOnError, tPresetLoaded };

void CLAP_ABI tStateMarkDirty (const clap_host_t* h)
{
    auto* dp = fromHost (h);
    if (!dp) return;
    dp->pendingStateDirty.store (true, std::memory_order_release);
    scheduleMainThreadFlush (dp);
}
const clap_host_state_t kProxyHostState { tStateMarkDirty };

void CLAP_ABI tLog (const clap_host_t* h, clap_log_severity severity, const char* msg)
{
    auto* dp = fromHost (h);
    if (dp && dp->hostLog && dp->hostLog->log) dp->hostLog->log (dp->realHost, severity, msg);
}
const clap_host_log_t kProxyHostLog { tLog };

bool CLAP_ABI tIsMainThread (const clap_host_t* h)
{
    auto* dp = fromHost (h);
    return dp && dp->hostThreadCheck && dp->hostThreadCheck->is_main_thread ? dp->hostThreadCheck->is_main_thread (dp->realHost) : true;
}
bool CLAP_ABI tIsAudioThread (const clap_host_t* h)
{
    auto* dp = fromHost (h);
    return dp && dp->hostThreadCheck && dp->hostThreadCheck->is_audio_thread ? dp->hostThreadCheck->is_audio_thread (dp->realHost) : true;
}
const clap_host_thread_check_t kProxyHostThreadCheck { tIsMainThread, tIsAudioThread };

void CLAP_ABI tTailChanged (const clap_host_t* h)
{
    auto* dp = fromHost (h);
    if (dp && dp->hostTail && dp->hostTail->changed) dp->hostTail->changed (dp->realHost);
}
const clap_host_tail_t kProxyHostTail { tTailChanged };

const void* CLAP_ABI proxyGetExtension (const clap_host_t* host, const char* extensionId)
{
    auto* dp = fromHost (host);
    if (!dp || !extensionId) return nullptr;
    dp->resolveHostExtensions();
    if (std::strcmp (extensionId, MELODEE_SCREEN_CLAP_HOST) == 0) return &kProxyHostScreen;
    if (std::strcmp (extensionId, CLAP_EXT_PARAMS) == 0) return dp->hostParams ? &kProxyHostParams : nullptr;
    if (std::strcmp (extensionId, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp (extensionId, CLAP_EXT_PRESET_LOAD_COMPAT) == 0)
        return dp->hostPresetLoad ? &kProxyHostPresetLoad : nullptr;
    if (std::strcmp (extensionId, CLAP_EXT_STATE) == 0) return dp->hostState ? &kProxyHostState : nullptr;
    if (std::strcmp (extensionId, CLAP_EXT_LOG) == 0) return dp->hostLog ? &kProxyHostLog : nullptr;
    if (std::strcmp (extensionId, CLAP_EXT_THREAD_CHECK) == 0) return dp->hostThreadCheck ? &kProxyHostThreadCheck : nullptr;
    // The VST3 adapter answers a changed tail with a latency restart, which can interrupt the sound at every turn of a
    // delay or reverb knob. Its host reads the tail itself when it needs it.
    if (std::strcmp (extensionId, CLAP_EXT_TAIL) == 0) return dp->hostTail && !kVst3 ? &kProxyHostTail : nullptr;
    return nullptr; // anything else: not offered (never the real host's vtable)
}

void CLAP_ABI proxyRequestRestart (const clap_host_t* host)
{
    auto* dp = static_cast<DesktopPlugin*> (host->host_data);
    if (dp && dp->realHost && dp->realHost->request_restart)
        dp->realHost->request_restart (dp->realHost);
}

void CLAP_ABI proxyRequestProcess (const clap_host_t* host)
{
    auto* dp = static_cast<DesktopPlugin*> (host->host_data);
    if (dp && dp->realHost && dp->realHost->request_process)
        dp->realHost->request_process (dp->realHost);
}

void CLAP_ABI proxyRequestCallback (const clap_host_t* host)
{
    auto* dp = static_cast<DesktopPlugin*> (host->host_data);
    if (dp && dp->realHost && dp->realHost->request_callback)
        dp->realHost->request_callback (dp->realHost);
}

// Preset discovery helper -------------------------------------------------------------------------------------

struct PresetCollector
{
    std::vector<PresetEntry> presets;
    bool inPreset = false;
    PresetEntry current;
};

void CLAP_ABI recvOnError (const clap_preset_discovery_metadata_receiver_t*, int32_t, const char*) {}

bool CLAP_ABI recvBeginPreset (const clap_preset_discovery_metadata_receiver_t* r, const char* name, const char* loadKey)
{
    auto* col = static_cast<PresetCollector*> (r->receiver_data);
    if (col->inPreset)
        col->presets.push_back (col->current);
    col->inPreset = true;
    col->current = { name ? name : "", loadKey ? loadKey : "" };
    return true;
}

void CLAP_ABI recvAddPluginId (const clap_preset_discovery_metadata_receiver_t*, const clap_universal_plugin_id_t*) {}
void CLAP_ABI recvSetSoundpackId (const clap_preset_discovery_metadata_receiver_t*, const char*) {}
void CLAP_ABI recvSetFlags (const clap_preset_discovery_metadata_receiver_t*, uint32_t) {}
void CLAP_ABI recvAddCreator (const clap_preset_discovery_metadata_receiver_t*, const char*) {}
void CLAP_ABI recvSetDescription (const clap_preset_discovery_metadata_receiver_t*, const char*) {}
void CLAP_ABI recvSetTimestamps (const clap_preset_discovery_metadata_receiver_t*, clap_timestamp, clap_timestamp) {}
void CLAP_ABI recvAddFeature (const clap_preset_discovery_metadata_receiver_t*, const char*) {}
void CLAP_ABI recvAddExtraInfo (const clap_preset_discovery_metadata_receiver_t*, const char*, const char*) {}

bool CLAP_ABI dummyDeclareFiletype (const clap_preset_discovery_indexer_t*, const clap_preset_discovery_filetype_t*) { return true; }
bool CLAP_ABI dummyDeclareLocation (const clap_preset_discovery_indexer_t*, const clap_preset_discovery_location_t*) { return true; }
bool CLAP_ABI dummyDeclareSoundpack (const clap_preset_discovery_indexer_t*, const clap_preset_discovery_soundpack_t*) { return true; }
const void* CLAP_ABI dummyIndexerExt (const clap_preset_discovery_indexer_t*, const char*) { return nullptr; }

void discoverFactoryPresets (DesktopPlugin& dp)
{
    dp.presets.clear();
    const auto* pf = static_cast<const clap_preset_discovery_factory_t*> (
        hdslave_inner_clap_entry.get_factory (CLAP_PRESET_DISCOVERY_FACTORY_ID));
    if (!pf)
        pf = static_cast<const clap_preset_discovery_factory_t*> (
            hdslave_inner_clap_entry.get_factory (CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT));
    if (!pf || pf->count (pf) == 0)
        return;

    const auto* desc = pf->get_descriptor (pf, 0);
    if (!desc) return;

    clap_preset_discovery_indexer_t indexer {
        CLAP_VERSION, "hdslave-desktop", "hdslave", "", "1.0.0", nullptr,
        dummyDeclareFiletype, dummyDeclareLocation, dummyDeclareSoundpack, dummyIndexerExt
    };

    const auto* prov = pf->create (pf, &indexer, desc->id);
    if (!prov) return;

    if (prov->init (prov))
    {
        PresetCollector col;
        clap_preset_discovery_metadata_receiver_t recv {
            &col, recvOnError, recvBeginPreset, recvAddPluginId, recvSetSoundpackId,
            recvSetFlags, recvAddCreator, recvSetDescription, recvSetTimestamps, recvAddFeature, recvAddExtraInfo
        };
        prov->get_metadata (prov, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &recv);
        if (col.inPreset)
            col.presets.push_back (col.current);
        dp.presets = std::move (col.presets);
    }
    prov->destroy (prov);
}

// Allocation-free merged input event list for audio thread / flush --------------------------------------------

// Wraps the host's clap_output_events so every CLAP_EVENT_PARAM_VALUE sent to FL Studio (from our UI, MIDI CC
// mapper, or any inner plug-in's tellHost/takeChange/button-release) has a valid param_id, finite clamped value,
// monotonic timestamp, and is ALWAYS bracketed by CLAP_EVENT_PARAM_GESTURE_BEGIN / END.
struct SafeOutputEvents
{
    DesktopPlugin* dp = nullptr;
    const clap_output_events_t* hostOut = nullptr;
    uint32_t maxTime = 0;
    uint32_t lastTime = 0;
    const clap_input_events_t* hostIn = nullptr; // the host's own events of this call

    // Whether the host sets `id` itself later in this call: after its event `from`, or, without one, after the first
    // frame, where the panel's edits go in. The plug-in ends on that value, so an older one is not told: the host would
    // show it, and record it, over its own. VST3: a panel edit wins until the host has handed it back (isStaleEcho).
    bool hostSetsLater (clap_id id, const clap_event_header_t* from = nullptr) const
    {
        const uint32_t time = from ? from->time : 0;
        for (uint32_t i = !kVst3 && hostIn && hostIn->size ? hostIn->size (hostIn) : 0; i-- > 0;)
        {
            const auto* h = hostIn->get (hostIn, i);
            if (!h) continue;
            if (h == from || h->time < time || (!from && h->time == time)) return false;
            if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE
                && reinterpret_cast<const clap_event_param_value_t*> (h)->param_id == id)
                return true;
        }
        return false;
    }

    // A value still held from an earlier call is older than one the host sets now: it is dropped, and only the release
    // behind it goes out.
    void dropHeldForHost()
    {
        if (!dp->heldEditsWaiting || kVst3) return;
        for (uint32_t i = 0, count = hostIn && hostIn->size ? hostIn->size (hostIn) : 0; i < count; ++i)
        {
            const auto* h = hostIn->get (hostIn, i);
            if (!h || h->space_id != CLAP_CORE_EVENT_SPACE_ID || h->type != CLAP_EVENT_PARAM_VALUE) continue;
            const int idx = dp->findParamIndex (reinterpret_cast<const clap_event_param_value_t*> (h)->param_id);
            if (idx >= 0) dp->valueHeld[size_t (idx)] = 0;
        }
    }

    bool pushRaw (const clap_event_header_t* h)
    {
        if (!hostOut || !hostOut->try_push || !h) return false;
        return hostOut->try_push (hostOut, h);
    }

    uint32_t clampTime (uint32_t t)
    {
        if (t > maxTime) t = maxTime;
        if (t < lastTime) t = lastTime;
        lastTime = t;
        return t;
    }

    bool pushGesture (uint32_t time, clap_id id, bool begin)
    {
        const int index = dp->findParamIndex (id);
        if (index < 0) return false;
        auto& state = dp->openGestures[size_t (index)];
        if (begin && state == GestureState::Ending && !pushGesture (time, id, false)) return false;
        if (state == GestureState::Lapsed)
        {
            // The adapter has ended it already. A begin opens it again for the rest of the drag.
            if (!begin)
            {
                state = GestureState::Closed;
                return true;
            }
        }
        else if (begin == (state != GestureState::Closed)) return true;
        clap_event_param_gesture_t ev {};
        ev.header.size = sizeof (ev);
        ev.header.time = clampTime (time);
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.header.type = begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END;
        ev.header.flags = 0;
        ev.param_id = id;
        const bool ok = pushRaw (&ev.header);
        if (ok)
            state = begin ? GestureState::Open : GestureState::Closed;
        else if (!begin)
        {
            state = GestureState::Ending;
            dp->retryGestureEnds = true;
            requestRetry();
        }
        return ok;
    }

    void requestRetry()
    {
        if (!dp->pendingGestureFlush.exchange (true, std::memory_order_acq_rel) && dp->realHost->request_callback)
            dp->realHost->request_callback (dp->realHost);
    }

    // The panel's edits, in their order. A begin the host has no room for leaves the drag's gesture lapsed: its next
    // value begins the edit. If the end of its last edit is still waiting, that edit goes on instead.
    void panelBegin (clap_id id)
    {
        const int idx = dp->findParamIndex (id);
        if (idx < 0) return;
        dp->endHeld[size_t (idx)] = 0; // a release still waiting behind a held value: the edit goes on
        if (pushGesture (0, id, true)) return;
        auto& state = dp->openGestures[size_t (idx)];
        if (state == GestureState::Closed) state = GestureState::Lapsed;
        else if (state == GestureState::Ending) state = GestureState::Open;
    }

    // A value is held until the host takes it. A newer value of the same parameter replaces it.
    void panelValue (clap_id id, double value, uint64_t sequence)
    {
        const int idx = dp->findParamIndex (id);
        if (idx < 0) return;
        dp->valueHeld[size_t (idx)] = 1;
        dp->heldValue[size_t (idx)] = value;
        dp->heldSequence[size_t (idx)] = sequence;
        retryHeld (size_t (idx));
    }

    // A release waits behind its parameter's held value.
    void panelEnd (clap_id id)
    {
        const int idx = dp->findParamIndex (id);
        if (idx < 0) return;
        if (dp->valueHeld[size_t (idx)])
        {
            dp->endHeld[size_t (idx)] = 1;
            retryHeld (size_t (idx));
        }
        else
            pushGesture (0, id, false);
    }

    bool retryHeld (size_t idx)
    {
        const clap_id id = dp->params[idx].id;
        if (dp->valueHeld[idx])
        {
            const bool current = dp->heldSequence[idx] ? reverie::currentPanelEdit (dp->inner, dp->heldSequence[idx])
                                                       : reverie::loadsSoFar (dp->inner) == dp->heldLoads[idx];
            if (current && !pushParamValue (0, id, dp->heldValue[idx]))
            {
                dp->heldEditsWaiting = true;
                requestRetry();
                return false;
            }
            dp->valueHeld[idx] = 0;
        }
        if (dp->endHeld[idx])
        {
            dp->endHeld[idx] = 0;
            pushGesture (0, id, false); // one the host refuses is retried as Ending
        }
        return true;
    }

    // A value the plug-in reported, held as its parameter's latest: a state or preset load after this drops it.
    void holdReported (size_t idx, double value)
    {
        dp->valueHeld[idx] = 1;
        dp->heldValue[idx] = value;
        dp->heldSequence[idx] = 0;
        dp->heldLoads[idx] = reverie::loadsSoFar (dp->inner);
    }

    void retryHeldEdits()
    {
        if (!dp->heldEditsWaiting || !hostOut) return;
        dp->heldEditsWaiting = false;
        for (size_t i = 0; i < dp->params.size(); ++i)
            if (dp->valueHeld[i] || dp->endHeld[i]) retryHeld (i);
    }

    void retryEnds()
    {
        if (!dp->retryGestureEnds || !hostOut) return;
        dp->retryGestureEnds = false;
        for (size_t i = 0; i < dp->openGestures.size(); ++i)
            if (dp->openGestures[i] == GestureState::Ending)
                pushGesture (0, dp->params[i].id, false);
    }

    bool pushParamValue (uint32_t time, clap_id id, double value)
    {
        if (!dp || !hostOut || !hostOut->try_push) return false;
        const int idx = dp->findParamIndex (id);
        if (idx < 0) return false;
        const auto& p = dp->params[size_t (idx)];
        if (!std::isfinite (value)) value = p.defVal;
        value = std::clamp (value, p.minVal, p.maxVal);

        const uint32_t t = clampTime (time);
        const bool alreadyOpen = dp->openGestures[size_t (idx)] == GestureState::Open;
        const bool lapsed = dp->openGestures[size_t (idx)] == GestureState::Lapsed; // the drag's release ends it
        if (!alreadyOpen && !pushGesture (t, id, true)) return false;

        clap_event_param_value_t ev {};
        ev.header.size = sizeof (ev);
        ev.header.time = t;
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.header.type = CLAP_EVENT_PARAM_VALUE;
        ev.header.flags = 0;
        ev.param_id = id;
        ev.cookie = nullptr;
        ev.note_id = -1;
        ev.port_index = -1;
        ev.channel = -1;
        ev.key = -1;
        ev.value = value;
        const bool ok = pushRaw (&ev.header);
        if (ok && kVst3 && size_t (idx) < dp->echoPending.size())
        {
            if (!dp->echoPending[size_t (idx)]) ++dp->echoes;
            dp->echoPending[size_t (idx)] = 1;
            dp->echoValue[size_t (idx)] = value;
            dp->echoUntilMs[size_t (idx)] = dp->echoSweepMs = nowMs() + 1000;
        }

        if (!alreadyOpen && !lapsed)
            pushGesture (t, id, false);
        return ok;
    }

    // A value the plug-in reports by itself (a CC mapped by MIDI Learn, a value the synth set). VST3: a plain output
    // value, no gesture. A gesture would make the host take it for a user edit and hand it back to the processor
    // blocks later, over newer values. CLAP: bracketed as one edit, as FL Studio needs to record it.
    bool pushReported (uint32_t time, clap_id id, double value)
    {
        if (!dp || !hostOut || !hostOut->try_push) return false;
        const int idx = dp->findParamIndex (id);
        if (idx < 0) return false;
        // A value of this parameter still waits for room: this newer value takes its place, so the host never ends
        // on the older one.
        if (dp->valueHeld[size_t (idx)])
        {
            holdReported (size_t (idx), value);
            retryHeld (size_t (idx));
            return true;
        }
        if (!kVst3) return pushParamValue (time, id, value);
        const auto& p = dp->params[size_t (idx)];
        clap_event_param_value_t ev {};
        ev.header = { sizeof (ev), clampTime (time), CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
        ev.param_id = id;
        ev.note_id = ev.port_index = ev.channel = ev.key = -1;
        ev.value = std::clamp (std::isfinite (value) ? value : p.defVal, p.minVal, p.maxVal);
        if (pushRaw (&ev.header)) return true;
        // A parameter in a host edit (the panel drags it, or the release that ends the edit still waits) has its
        // values go to the controller, whose queue can be full. The value is held then, as the edit's latest, and a
        // waiting end goes behind it.
        auto& state = dp->openGestures[size_t (idx)];
        if (state != GestureState::Open && state != GestureState::Ending) return false;
        if (state == GestureState::Ending)
        {
            state = GestureState::Open;
            dp->endHeld[size_t (idx)] = 1;
        }
        holdReported (size_t (idx), value);
        dp->heldEditsWaiting = true;
        requestRetry();
        return true;
    }

    static bool CLAP_ABI tryPushCb (const clap_output_events_t* list, const clap_event_header_t* h)
    {
        auto* self = static_cast<SafeOutputEvents*> (list->ctx);
        if (!self || !self->hostOut || !self->hostOut->try_push || !h) return false;
        if (h->space_id == CLAP_CORE_EVENT_SPACE_ID)
        {
            if (h->type == CLAP_EVENT_PARAM_VALUE)
            {
                const auto* pv = reinterpret_cast<const clap_event_param_value_t*> (h);
                return self->pushReported (h->time, pv->param_id, pv->value);
            }
            if (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN)
            {
                const auto* pg = reinterpret_cast<const clap_event_param_gesture_t*> (h);
                return self->pushGesture (h->time, pg->param_id, true);
            }
            if (h->type == CLAP_EVENT_PARAM_GESTURE_END)
            {
                const auto* pg = reinterpret_cast<const clap_event_param_gesture_t*> (h);
                return self->pushGesture (h->time, pg->param_id, false);
            }
        }
        return self->pushRaw (h);
    }

    clap_output_events_t asClapList() { return clap_output_events_t { this, tryPushCb }; }
};

// The host events a block or flush leaves out (VST3): the stale echoes of panel edits, and, in a flush, the notes
// and MIDI it holds over for the next block's start.
struct Filter
{
    DesktopPlugin* dp;
    bool holdNotes;
    uint64_t now;
    static bool drop (void* context, const clap_event_header_t* e)
    {
        auto& f = *static_cast<Filter*> (context);
        auto& dp = *f.dp;
        reverie::Vst3ExpandedEvent expanded;
        const auto* decoded = e->space_id == reverie::vst3InputSpace ? expanded.decode (e) : e;
        if (decoded->space_id != CLAP_CORE_EVENT_SPACE_ID) return false;
        if (decoded->type == CLAP_EVENT_PARAM_VALUE && dp.echoes)
        {
            const auto* pv = reinterpret_cast<const clap_event_param_value_t*> (decoded);
            return dp.isStaleEcho (pv->param_id, pv->value, f.now);
        }
        if (!f.holdNotes) return false;
        const bool note = decoded->type == CLAP_EVENT_NOTE_ON || decoded->type == CLAP_EVENT_NOTE_OFF
                       || decoded->type == CLAP_EVENT_NOTE_CHOKE;
        if (!note && decoded->type != CLAP_EVENT_MIDI) return false;
        // Held only while processing, for the block that follows; not processing, the flush has them, as before.
        if (!dp.processing.load (std::memory_order_acquire)) return false;
        if (decoded->type != CLAP_EVENT_NOTE_ON && note)
        {
            // The end of a note held since the last block: it never sounded, so neither is played (a block with no
            // output bus, which the adapter flushes, plays nothing, as before).
            const auto& off = *reinterpret_cast<const clap_event_note_t*> (decoded);
            for (size_t i = dp.heldCount; i-- > 0;)
            {
                const auto& h = dp.held[i];
                if (h.header.type == CLAP_EVENT_NOTE_ON && h.note.key == off.key && h.note.channel == off.channel
                    && h.note.port_index == off.port_index && (off.note_id < 0 || h.note.note_id == off.note_id))
                {
                    std::move (dp.held + i + 1, dp.held + dp.heldCount, dp.held + i);
                    --dp.heldCount;
                    return true;
                }
            }
        }
        if (dp.heldCount >= DesktopPlugin::kHeldEvents) return false;
        auto& copy = dp.held[dp.heldCount++];
        copy = {};
        if (note) copy.note = *reinterpret_cast<const clap_event_note_t*> (decoded);
        else copy.midi = *reinterpret_cast<const clap_event_midi_t*> (decoded);
        return true;
    }
};

void drainUiEvents (DesktopPlugin& dp, MergedInputEvents& merged, const clap_input_events_t* in, SafeOutputEvents& out,
                           bool processingAudio)
{
    out.retryEnds();
    out.dropHeldForHost();
    out.retryHeldEdits();
    merged.reset (in);

    // 0. Notes and MIDI a zero-sample VST3 call held over: at this block's start.
    if (processingAudio)
    {
        for (size_t i = 0; i < dp.heldCount; ++i)
            merged.addHeld (dp.held[i]);
        dp.heldCount = 0;
    }

    // 1. The panel's edits: to the inner plug-in, and to the host with their gestures (automation, Last Tweaked).
    const uint64_t sequence = dp.publishedUiSequence.load (std::memory_order_acquire);
    for (;;)
    {
        const auto* control = dp.uiToAudio.frontThrough (sequence);
        const auto* note = processingAudio ? dp.uiNotes.frontThrough (sequence) : nullptr;
        if (note && (!control || note->sequence < control->sequence))
        {
            merged.addInjectedNote (0, note->kind == UiEventKind::NoteOn, (int16_t) note->paramId, note->value, dp.inner);
            dp.uiNotes.pop();
            continue;
        }
        if (!control || merged.full()) break;
        const auto uev = *control;
        dp.uiToAudio.pop();
        if (uev.kind == UiEventKind::GestureBegin)
            out.panelBegin (uev.paramId);
        else if (uev.kind == UiEventKind::GestureEnd)
            out.panelEnd (uev.paramId);
        else if (reverie::currentPanelEdit (dp.inner, uev.sequence))
        {
            merged.addInjected (uev, dp.inner);
            if (!out.hostSetsLater (uev.paramId)) out.panelValue (uev.paramId, uev.value, uev.sequence);
        }
    }

    // 2. What the queue had no room for, once it is empty: each parameter's begin, latest value and end, in order.
    if (dp.uiSpilled.load (std::memory_order_acquire) && !dp.uiToAudio.frontThrough (~uint64_t (0)))
    {
        dp.uiSpilled.store (false, std::memory_order_release);
        for (size_t i = 0; i < dp.params.size(); ++i)
        {
            const uint8_t flags = dp.spillFlags[i].exchange (0, std::memory_order_acq_rel);
            if (!flags) continue;
            const clap_id id = dp.params[i].id;
            if (flags & 1) out.panelBegin (id);
            if (flags & 2)
            {
                // Seqlock read matching spill(Value): even sequence means committed (value, sequence) pair.
                uint64_t s1 = 0, s2 = 0;
                double val = 0.0;
                do
                {
                    s1 = dp.spillSequences[i].load (std::memory_order_acquire);
                    if (s1 & 1u) continue;
                    val = dp.spillValues[i].load (std::memory_order_relaxed);
                    std::atomic_thread_fence (std::memory_order_acquire);
                    s2 = dp.spillSequences[i].load (std::memory_order_relaxed);
                } while (s1 != s2);
                const UiParamEvent value { UiEventKind::Value, id, val, s1 >> 1u };
                if (reverie::currentPanelEdit (dp.inner, value.sequence))
                {
                    merged.addInjected (value, dp.inner);
                    if (!out.hostSetsLater (id)) out.panelValue (id, value.value, value.sequence);
                }
            }
            if (flags & 4) out.panelEnd (id);
        }
    }

    const uint64_t now = dp.echoes ? nowMs() : 0;
    if (dp.echoes && now > dp.echoSweepMs)
    {
        // Every wait has run out, with no value for its parameter since: the filter stops running.
        std::fill (dp.echoPending.begin(), dp.echoPending.end(), uint8_t (0));
        dp.echoes = 0;
    }
    Filter filter { &dp, kVst3 && !processingAudio, now };
    if (kVst3 && (dp.echoes || filter.holdNotes))
        merged.finish (Filter::drop, &filter);
    else
        merged.finish();
}

// All channel-mode numbers are reserved for new Learn assignments. Older saved maps
// can still use their non-command values while real MIDI mode messages pass untouched.
bool channelModeCommand (uint8_t cc, uint8_t value)
{
    return cc >= 120 && (value == 0 || (cc == 122 && value == 127) || (cc == 126 && value <= 16));
}

bool mapMidiCc (void* context, const clap_event_midi_t& midi, clap_event_param_value_t& event)
{
    auto& out = *static_cast<SafeOutputEvents*> (context);
    auto& dp = *out.dp;
    const uint8_t cc = midi.data[1] & 127, value = midi.data[2] & 127;
    if (channelModeCommand (cc, value)) return false;
    if (cc < 120)
    {
        auto target = dp.midiLearnTarget.load (std::memory_order_acquire);
        if (target != CLAP_INVALID_ID && target != DesktopPlugin::kLearnArmedNoParam &&
            dp.midiLearnTarget.compare_exchange_strong (target, CLAP_INVALID_ID, std::memory_order_acq_rel))
        {
            bool changed = dp.ccMap[cc].exchange (target, std::memory_order_acq_rel) != target;
            for (unsigned i = 0; i < 128; ++i)
            {
                if (i == cc) continue;
                uint32_t previous = target;
                if (dp.ccMap[i].compare_exchange_strong (previous, CLAP_INVALID_ID, std::memory_order_relaxed))
                    changed = true;
            }
            if (changed) dp.notifyMappingChanged();
        }
    }

    const clap_id id = dp.ccMap[cc].load (std::memory_order_acquire);
    if (id == CLAP_INVALID_ID) return false;
    const int index = dp.findParamIndex (id);
    if (index < 0) return false;
    const auto& param = dp.params[size_t (index)];
    double v = param.minVal + (double (value) / 127.0) * param.range();
    if (param.isStepped()) v = std::clamp (std::round (v), param.minVal, param.maxVal);
    event.header = { sizeof (event), midi.header.time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
    event.param_id = id;
    event.note_id = event.port_index = event.channel = event.key = -1;
    event.value = v;
    if (!out.hostSetsLater (id, &midi.header)) out.pushReported (midi.header.time, id, v);
    return true;
}

// Memory stream helpers for CLAP_EXT_STATE envelope -----------------------------------------------------------

struct MemOStream
{
    std::vector<uint8_t> data;
    static int64_t CLAP_ABI writeCb (const clap_ostream_t* s, const void* buf, uint64_t size)
    {
        auto* self = static_cast<MemOStream*> (s->ctx);
        const auto* bytes = static_cast<const uint8_t*> (buf);
        self->data.insert (self->data.end(), bytes, bytes + size);
        return int64_t (size);
    }
};

struct MemIStream
{
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    static int64_t CLAP_ABI readCb (const clap_istream_t* s, void* buf, uint64_t count)
    {
        auto* self = static_cast<MemIStream*> (s->ctx);
        size_t avail = (self->pos < self->size) ? (self->size - self->pos) : 0;
        size_t n = std::min (avail, size_t (count));
        if (n > 0)
        {
            std::memcpy (buf, self->data + self->pos, n);
            self->pos += n;
        }
        return int64_t (n);
    }
};

bool writeAll (const clap_ostream_t* out, const void* buf, size_t size)
{
    const auto* p = static_cast<const uint8_t*> (buf);
    size_t done = 0;
    while (done < size)
    {
        int64_t n = out->write (out, p + done, uint64_t (size - done));
        if (n <= 0) return false;
        done += size_t (n);
    }
    return true;
}

// Wrapped CLAP extensions -------------------------------------------------------------------------------------

// 1. Params extension
uint32_t CLAP_ABI wrapParamsCount (const clap_plugin_t* p)
{
    auto& dp = of (p);
    return dp.innerParams ? dp.innerParams->count (dp.inner) : 0;
}

bool CLAP_ABI wrapParamsInfo (const clap_plugin_t* p, uint32_t idx, clap_param_info_t* info)
{
    auto& dp = of (p);
    return dp.innerParams && dp.innerParams->get_info (dp.inner, idx, info);
}

bool CLAP_ABI wrapParamsValue (const clap_plugin_t* p, clap_id id, double* out)
{
    auto& dp = of (p);
    return dp.innerParams && dp.innerParams->get_value (dp.inner, id, out);
}

bool CLAP_ABI wrapParamsValueToText (const clap_plugin_t* p, clap_id id, double v, char* buf, uint32_t size)
{
    auto& dp = of (p);
    return dp.innerParams && dp.innerParams->value_to_text (dp.inner, id, v, buf, size);
}

bool CLAP_ABI wrapParamsTextToValue (const clap_plugin_t* p, clap_id id, const char* text, double* out)
{
    auto& dp = of (p);
    return dp.innerParams && dp.innerParams->text_to_value (dp.inner, id, text, out);
}

void CLAP_ABI wrapParamsFlush (const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
{
    auto& dp = of (p);
    if (!dp.innerParams) return;
    // Never race a main-thread flush against an in-flight audio-thread process() call.
    if (dp.inAudioCall.exchange (true, std::memory_order_acq_rel))
        return;
    SafeOutputEvents safeOut { &dp, out, 0, 0, in };
    drainUiEvents (dp, *dp.mergedFlush, in, safeOut, false);
    clap_input_events_t inList = dp.mergedFlush->asClapList();
    clap_output_events_t outList = safeOut.asClapList();
    reverie::flushMapped (dp.inner, &inList, out ? &outList : nullptr, { &safeOut, mapMidiCc, acceptsVst3Input });
    dp.inAudioCall.store (false, std::memory_order_release);
}

const clap_plugin_params_t kWrapParamsExt {
    wrapParamsCount, wrapParamsInfo, wrapParamsValue, wrapParamsValueToText, wrapParamsTextToValue, wrapParamsFlush
};

// 2. State extension (wraps inner state + 128-entry MIDI CC map with "HDSD" magic header)
bool CLAP_ABI wrapStateSave (const clap_plugin_t* p, const clap_ostream_t* stream)
{
    auto& dp = of (p);
    if (!dp.innerState) return false;

    MemOStream innerBuf;
    clap_ostream_t memStream { &innerBuf, MemOStream::writeCb };
    if (!dp.innerState->save (dp.inner, &memStream))
        return false;

    const uint8_t magic[4] = { 'H', 'D', 'S', 'D' };
    const uint32_t version = 1;
    const uint32_t innerSize = uint32_t (innerBuf.data.size());
    uint32_t ccTable[128];
    for (int i = 0; i < 128; ++i)
        ccTable[i] = dp.ccMap[i].load (std::memory_order_relaxed);

    if (!writeAll (stream, magic, 4)) return false;
    if (!writeAll (stream, &version, sizeof (version))) return false;
    if (!writeAll (stream, &innerSize, sizeof (innerSize))) return false;
    if (innerSize > 0 && !writeAll (stream, innerBuf.data.data(), innerSize)) return false;
    if (!writeAll (stream, ccTable, sizeof (ccTable))) return false;
    return true;
}

bool loadDesktopState (const clap_plugin_t* p, const clap_istream_t* stream)
{
    auto& dp = of (p);
    if (!dp.innerState) return false;

    std::vector<uint8_t> raw;
    uint8_t chunk[4096];
    for (;;)
    {
        int64_t n = stream->read (stream, chunk, sizeof (chunk));
        if (n < 0) return false;
        if (n == 0) break;
        raw.insert (raw.end(), chunk, chunk + size_t (n));
    }

    if (raw.size() >= 4 && std::memcmp (raw.data(), "HDSD", 4) == 0)
    {
        if (raw.size() < 12) return false;
        uint32_t version = 0, innerSize = 0;
        std::memcpy (&version, raw.data() + 4, 4);
        std::memcpy (&innerSize, raw.data() + 8, 4);
        uint32_t ccTable[128];
        if (version != 1 || innerSize > raw.size() - 12 || raw.size() - 12 - innerSize < sizeof (ccTable))
            return false;

        MemIStream innerIn { raw.data() + 12, innerSize, 0 };
        clap_istream_t memIn { &innerIn, MemIStream::readCb };
        if (!dp.innerState->load (dp.inner, &memIn)) return false;

        std::memcpy (ccTable, raw.data() + 12 + innerSize, sizeof (ccTable));
        for (int i = 0; i < 128; ++i)
            dp.ccMap[i].store (ccTable[i], std::memory_order_release);
        dp.currentPresetIndex = -1;
        if (dp.ui) dp.ui->cancelPointer(); // a drag held across the load does not write its old value back
        dp.markAllDirty();
        return true;
    }

    // Raw MPC state fallback
    MemIStream innerIn { raw.data(), raw.size(), 0 };
    clap_istream_t memIn { &innerIn, MemIStream::readCb };
    bool ok = dp.innerState->load (dp.inner, &memIn);
    if (ok)
    {
        dp.currentPresetIndex = -1;
        if (dp.ui) dp.ui->cancelPointer();
        dp.markAllDirty();
    }
    return ok;
}

// The host loaded a state (a project, a copied instance, its own preset): every value it holds may have moved, so it
// is told to read them again (rescan VALUES) on its next main-thread callback, as after a preset the panel loads.
// The state is not marked dirty: it is the one the host just gave, and it replaces a change still waiting to be
// reported (a panel preset pick whose callback has not come yet). That is dropped before the load, so a change made
// after it is kept, and put back if the load fails.
// The VST3 adapter brings the host's values up to date inside setState itself: there a rescan would only restart
// the host's parameters after a project opens.
bool CLAP_ABI wrapStateLoad (const clap_plugin_t* p, const clap_istream_t* stream)
{
    auto& dp = of (p);
    const bool waiting = dp.pendingStateDirty.exchange (false, std::memory_order_acq_rel);
    if (!loadDesktopState (p, stream))
    {
        if (waiting)
            dp.pendingStateDirty.store (true, std::memory_order_release);
        return false;
    }
    if (!kVst3)
    {
        dp.pendingRescanFlags.fetch_or (CLAP_PARAM_RESCAN_VALUES, std::memory_order_acq_rel);
        scheduleMainThreadFlush (&dp);
    }
    return true;
}

const clap_plugin_state_t kWrapStateExt { wrapStateSave, wrapStateLoad };

// 3. Preset load extension
bool CLAP_ABI wrapPresetLoadFromLocation (const clap_plugin_t* p, uint32_t locationKind, const char* location, const char* loadKey)
{
    auto& dp = of (p);
    if (!dp.innerPresetLoad) return false;
    bool ok = dp.innerPresetLoad->from_location (dp.inner, locationKind, location, loadKey);
    if (ok)
    {
        dp.currentPresetIndex = -1;
        for (size_t i = 0; loadKey && i < dp.presets.size(); ++i)
            if (dp.presets[i].loadKey == loadKey) { dp.currentPresetIndex = int (i); break; }
        if (dp.ui) dp.ui->cancelPointer();
        dp.markAllDirty();
    }
    return ok;
}

const clap_plugin_preset_load_t kWrapPresetLoadExt { wrapPresetLoadFromLocation };

uint32_t CLAP_ABI wrapTailGet (const clap_plugin_t* p)
{
    auto& dp = of (p);
    return dp.innerTail ? dp.innerTail->get (dp.inner) : 0;
}
const clap_plugin_tail_t kWrapTailExt { wrapTailGet };

// 4. Audio Ports / Note Ports / Note Name forwarding
uint32_t CLAP_ABI wrapAudioPortsCount (const clap_plugin_t* p, bool isInput)
{
    auto& dp = of (p);
    const auto* ext = static_cast<const clap_plugin_audio_ports_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_AUDIO_PORTS));
    return ext ? ext->count (dp.inner, isInput) : 0;
}

bool CLAP_ABI wrapAudioPortsGet (const clap_plugin_t* p, uint32_t idx, bool isInput, clap_audio_port_info_t* info)
{
    auto& dp = of (p);
    const auto* ext = static_cast<const clap_plugin_audio_ports_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_AUDIO_PORTS));
    return ext && ext->get (dp.inner, idx, isInput, info);
}

const clap_plugin_audio_ports_t kWrapAudioPortsExt { wrapAudioPortsCount, wrapAudioPortsGet };

uint32_t CLAP_ABI wrapNotePortsCount (const clap_plugin_t* p, bool isInput)
{
    auto& dp = of (p);
    const auto* ext = static_cast<const clap_plugin_note_ports_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_NOTE_PORTS));
    return ext ? ext->count (dp.inner, isInput) : 0;
}

bool CLAP_ABI wrapNotePortsGet (const clap_plugin_t* p, uint32_t idx, bool isInput, clap_note_port_info_t* info)
{
    auto& dp = of (p);
    const auto* ext = static_cast<const clap_plugin_note_ports_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_NOTE_PORTS));
    return ext && ext->get (dp.inner, idx, isInput, info);
}

const clap_plugin_note_ports_t kWrapNotePortsExt { wrapNotePortsCount, wrapNotePortsGet };

uint32_t CLAP_ABI wrapNoteNameCount (const clap_plugin_t* p)
{
    auto& dp = of (p);
    const auto* ext = static_cast<const clap_plugin_note_name_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_NOTE_NAME));
    return ext ? ext->count (dp.inner) : 0;
}

bool CLAP_ABI wrapNoteNameGet (const clap_plugin_t* p, uint32_t idx, clap_note_name_t* name)
{
    auto& dp = of (p);
    const auto* ext = static_cast<const clap_plugin_note_name_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_NOTE_NAME));
    return ext && ext->get (dp.inner, idx, name);
}

const clap_plugin_note_name_t kWrapNoteNameExt { wrapNoteNameCount, wrapNoteNameGet };

// 5. CLAP_EXT_GUI (macOS Cocoa / Windows Win32 expanded high-res control panel)
bool CLAP_ABI guiIsApiSupported (const clap_plugin_t*, const char* api, bool isFloating)
{
    if (isFloating || !api) return false;
    return std::strcmp (api, platformGuiApiName()) == 0;
}

bool CLAP_ABI guiGetPreferredApi (const clap_plugin_t*, const char** api, bool* isFloating)
{
    *api = platformGuiApiName();
    *isFloating = false;
    return true;
}

bool CLAP_ABI guiCreate (const clap_plugin_t* p, const char* api, bool isFloating)
{
    if (!guiIsApiSupported (p, api, isFloating))
        return false;
    auto& dp = of (p);
    if (!dp.ui)
        dp.ui = new (std::nothrow) PanelUI (&dp);
    if (!dp.platformGui)
        dp.platformGui = createPlatformGui (&dp);
    return dp.ui != nullptr && dp.platformGui != nullptr;
}

void CLAP_ABI guiDestroy (const clap_plugin_t* p)
{
    auto& dp = of (p);
    if (dp.platformGui)
    {
        destroyPlatformGui (dp.platformGui);
        dp.platformGui = nullptr;
    }
    delete dp.ui;
    dp.ui = nullptr;
}

bool CLAP_ABI guiSetScale (const clap_plugin_t*, double) { return false; }

bool CLAP_ABI guiGetSize (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
{
    auto& dp = of (p);
    *width = dp.guiWidth;
    *height = dp.guiHeight;
    return true;
}

bool CLAP_ABI guiCanResize (const clap_plugin_t*) { return true; }

bool CLAP_ABI guiGetResizeHints (const clap_plugin_t* p, clap_gui_resize_hints_t* hints)
{
    if (!hints) return false;
    hints->can_resize_horizontally = true;
    hints->can_resize_vertically = true;
    const auto* surface = of (p).surface;
    hints->preserve_aspect_ratio = surface != nullptr;
    hints->aspect_ratio_width = surface ? surface->metrics.width : 0;
    hints->aspect_ratio_height = surface ? surface->metrics.height : 0;
    return true;
}

bool CLAP_ABI guiAdjustSize (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
{
    if (!width || !height) return false;
    of (p).fitGuiSize (*width, *height);
    return true;
}

bool CLAP_ABI guiSetSize (const clap_plugin_t* p, uint32_t width, uint32_t height)
{
    auto& dp = of (p);
    if (!dp.acceptGuiSize (width, height)) return false;
    if (dp.ui)
        dp.ui->setSize (int (dp.guiWidth), int (dp.guiHeight), dp.ui->scale());
    if (dp.platformGui)
        return platformGuiSetSize (dp.platformGui, dp.guiWidth, dp.guiHeight);
    return true;
}

bool CLAP_ABI guiSetParent (const clap_plugin_t* p, const clap_window_t* window)
{
    auto& dp = of (p);
    return dp.platformGui && platformGuiSetParent (dp.platformGui, window);
}

bool CLAP_ABI guiSetTransient (const clap_plugin_t*, const clap_window_t*) { return false; }
void CLAP_ABI guiSuggestTitle (const clap_plugin_t*, const char*) {}

bool CLAP_ABI guiShow (const clap_plugin_t* p)
{
    auto& dp = of (p);
    return dp.platformGui && platformGuiShow (dp.platformGui);
}

bool CLAP_ABI guiHide (const clap_plugin_t* p)
{
    auto& dp = of (p);
    if (dp.ui) dp.ui->cancelInput();
    return dp.platformGui && platformGuiHide (dp.platformGui);
}

const clap_plugin_gui_t kWrapGuiExt {
    guiIsApiSupported, guiGetPreferredApi, guiCreate, guiDestroy, guiSetScale, guiGetSize,
    guiCanResize, guiGetResizeHints, guiAdjustSize, guiSetSize, guiSetParent, guiSetTransient,
    guiSuggestTitle, guiShow, guiHide
};

// Plugin lifecycle callbacks ----------------------------------------------------------------------------------

bool CLAP_ABI wrapInit (const clap_plugin_t* p)
{
    auto& dp = of (p);
    if (!dp.inner || !dp.inner->init (dp.inner))
        return false;

    dp.innerParams = static_cast<const clap_plugin_params_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_PARAMS));
    dp.innerState = static_cast<const clap_plugin_state_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_STATE));
    dp.innerPresetLoad = static_cast<const clap_plugin_preset_load_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_PRESET_LOAD));
    if (!dp.innerPresetLoad)
        dp.innerPresetLoad = static_cast<const clap_plugin_preset_load_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_PRESET_LOAD_COMPAT));
    dp.innerTail = static_cast<const clap_plugin_tail_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_TAIL));
    dp.innerScreen = static_cast<const melodee_screen_t*> (dp.inner->get_extension (dp.inner, MELODEE_SCREEN_CLAP));
    dp.surface = static_cast<const clap_plugin_hdslave_surface_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_HDSLAVE_SURFACE));
    dp.innerTiles = static_cast<const clap_plugin_hdslave_tiles_t*> (dp.inner->get_extension (dp.inner, CLAP_EXT_HDSLAVE_TILES));

    dp.resolveHostExtensions();

    // Cache all parameter descriptors
    dp.params.clear();
    if (dp.innerParams)
    {
        const uint32_t count = dp.innerParams->count (dp.inner);
        dp.params.reserve (count);
        for (uint32_t i = 0; i < count; ++i)
        {
            clap_param_info_t info {};
            // The statically linked engine enumerates its parameters in compact row order.
            if (!dp.innerParams->get_info (dp.inner, i, &info) || reverie::paramIndex (info.id) != static_cast<int> (i))
                return false;
            CachedParamInfo c;
            c.id = info.id;
            c.flags = info.flags;
            c.name = info.name;
            c.module = info.module;
            c.minVal = info.min_value;
            c.maxVal = info.max_value;
            c.defVal = info.default_value;
            dp.params.push_back (std::move (c));
        }
    }
    dp.openGestures.assign (dp.params.size(), GestureState::Closed);
    dp.valueHeld.assign (dp.params.size(), 0);
    dp.endHeld.assign (dp.params.size(), 0);
    dp.heldValue.assign (dp.params.size(), 0.0);
    dp.heldSequence.assign (dp.params.size(), 0);
    dp.heldLoads.assign (dp.params.size(), 0);
    dp.spillFlags.reset (new std::atomic<uint8_t>[dp.params.size()]);
    dp.spillValues.reset (new std::atomic<double>[dp.params.size()]);
    dp.spillSequences.reset (new std::atomic<uint64_t>[dp.params.size()]);
    for (size_t i = 0; i < dp.params.size(); ++i)
        dp.spillFlags[i].store (0), dp.spillValues[i].store (0.0), dp.spillSequences[i].store (0);
    dp.echoPending.assign (dp.params.size(), 0);
    dp.echoValue.assign (dp.params.size(), 0.0);
    dp.echoUntilMs.assign (dp.params.size(), 0);
    dp.uiValue.assign (dp.params.size(), 0.0);
    dp.uiHoldUntil.assign (dp.params.size(), 0);
    for (size_t i = 0; i < dp.params.size(); ++i)
        dp.uiValue[i] = dp.getParamValue (dp.params[i].id);

    discoverFactoryPresets (dp);

    if (dp.innerScreen)
    {
        dp.screenPixels.assign (size_t (MELODEE_SCREEN_WIDTH * MELODEE_SCREEN_PAGE_HEIGHT), 0xFF0A0C10u);
        dp.refreshScreenKnobs();
    }
    if (dp.surface)
    {
        dp.guiWidth = kMinGuiWidth;
        dp.guiHeight = kMinGuiHeight;
        dp.fitGuiSize (dp.guiWidth, dp.guiHeight);
    }
    else if (dp.innerTiles && dp.innerTiles->count)
    {
        dp.tileCount = dp.innerTiles->count (dp.inner, &dp.tileCols, &dp.tileRows);
        dp.tileScreenH = (dp.innerTiles->content_h >= 120 && dp.innerTiles->content_h <= MELODEE_SCREEN_PAGE_HEIGHT)
                             ? (int) dp.innerTiles->content_h
                             : MELODEE_SCREEN_PAGE_HEIGHT;
        dp.tilePixels.resize (dp.tileCount);
        for (uint32_t t = 0; t < dp.tileCount; ++t)
        {
            dp.tilePixels[t].assign (size_t (MELODEE_SCREEN_WIDTH * MELODEE_SCREEN_PAGE_HEIGHT), 0xFF0A0C10u);
            for (int k = 0; k < 3; ++k)
                dp.tileKnobIds[t][k] = CLAP_INVALID_ID;
        }
        const int cols = std::max (1, dp.tileCols);
        const int rows = std::max (1, dp.tileRows);
        int sw = 448; // 1.4x for 3x2
        if (cols >= 4 && rows >= 3)      sw = 352; // 4x3 (12 screens)
        else if (cols >= 4)              sw = 432; // 4x2 (7-8 screens)
        else if (rows >= 3)              sw = 400; // 3x3 (9 screens)
        const int sh = sw * dp.tileScreenH / MELODEE_SCREEN_WIDTH;
        dp.guiWidth  = std::clamp (uint32_t (cols * (sw + 8) + (cols - 1) * 8 + 16), uint32_t (1000), kMaxGuiWidth);
        dp.guiHeight = std::clamp (uint32_t (rows * (sh + 25) + (rows - 1) * 8 + 62), uint32_t (640), kMaxGuiHeight);
    }

    return true;
}

void CLAP_ABI wrapDestroy (const clap_plugin_t* p)
{
    auto* dp = static_cast<DesktopPlugin*> (p->plugin_data);
    if (!dp) return;
    guiDestroy (p);
    if (dp->inner)
    {
        dp->inner->destroy (dp->inner);
        dp->inner = nullptr;
    }
    delete dp;
}

bool CLAP_ABI wrapActivate (const clap_plugin_t* p, double sr, uint32_t minF, uint32_t maxF)
{
    auto& dp = of (p);
    // Room to filter a block holding a point at every sample for every parameter and a few controllers (the VST3
    // adapter sends that much automation); a larger block passes through unfiltered.
    if (kVst3) dp.mergedProcess->reserve (8192 + size_t (std::min<uint32_t> (maxF, 4096)) * (dp.params.size() + 4));
    const bool ok = dp.inner && dp.inner->activate (dp.inner, sr, minF, maxF);
    dp.heldCount = 0;
    return ok;
}

void CLAP_ABI wrapDeactivate (const clap_plugin_t* p)
{
    auto& dp = of (p);
    dp.processing.store (false, std::memory_order_release);
    // A CLAP host keeps a drag's gestures open across a deactivate (a device change): the drag's own end closes them
    // at the next flush or block, as it does an end the host refused. The VST3 adapter ends every edit itself, so a
    // drag still held there opens one new gesture with its next value.
    if (kVst3)
    {
        for (auto& g : dp.openGestures)
            g = g == GestureState::Open || g == GestureState::Lapsed ? GestureState::Lapsed : GestureState::Closed;
        dp.retryGestureEnds = false;
    }
    if (dp.inner) dp.inner->deactivate (dp.inner);
}

bool CLAP_ABI wrapStartProcessing (const clap_plugin_t* p)
{
    auto& dp = of (p);
    const bool ok = dp.inner && dp.inner->start_processing (dp.inner);
    dp.heldCount = 0; // nothing from before this run of processing
    dp.processing.store (ok, std::memory_order_release);
    return ok;
}

void CLAP_ABI wrapStopProcessing (const clap_plugin_t* p)
{
    auto& dp = of (p);
    dp.processing.store (false, std::memory_order_release);
    if (dp.inner) dp.inner->stop_processing (dp.inner);
}

void CLAP_ABI wrapReset (const clap_plugin_t* p)
{
    auto& dp = of (p);
    dp.heldCount = 0;
    if (dp.inner) dp.inner->reset (dp.inner);
}

clap_process_status CLAP_ABI wrapProcess (const clap_plugin_t* p, const clap_process_t* proc)
{
    auto& dp = of (p);
    if (!dp.inner) return CLAP_PROCESS_ERROR;

    dp.inAudioCall.store (true, std::memory_order_release);
    dp.lastProcessMs.store (nowMs(), std::memory_order_relaxed);

    if (proc->transport)
        dp.transportPlaying.store ((proc->transport->flags & CLAP_TRANSPORT_IS_PLAYING) != 0, std::memory_order_relaxed);

    const uint32_t maxTime = proc->frames_count > 0 ? proc->frames_count - 1 : 0;
    SafeOutputEvents safeOut { &dp, proc->out_events, maxTime, 0, proc->in_events };
    drainUiEvents (dp, *dp.mergedProcess, proc->in_events, safeOut, true);

    clap_process_t wrapped = *proc;
    clap_input_events_t inList = dp.mergedProcess->asClapList();
    clap_output_events_t outList = safeOut.asClapList();
    wrapped.in_events = &inList;
    wrapped.out_events = proc->out_events ? &outList : nullptr;
    const clap_process_status st = reverie::processMapped (dp.inner, &wrapped, { &safeOut, mapMidiCc, acceptsVst3Input });
    dp.inAudioCall.store (false, std::memory_order_release);
    return st;
}

// Test hook (com.hdslave.desktop.debug/1) for off-screen rendering & input tests in tests/host_test.cpp
bool debugUiOpen (const clap_plugin_t* p)
{
    auto& dp = of (p);
    if (!dp.ui) dp.ui = new (std::nothrow) PanelUI (&dp);
    return dp.ui != nullptr;
}
void debugUiClose (const clap_plugin_t* p)
{
    auto& dp = of (p);
    delete dp.ui;
    dp.ui = nullptr;
}
const uint32_t* debugUiRender (const clap_plugin_t* p, int w, int h, int scale, int* physW, int* physH)
{
    auto& dp = of (p);
    if (!dp.ui) return nullptr;
    dp.ui->setSize (w, h, scale);
    dp.ui->update (nowMs());
    if (physW) *physW = dp.ui->physWidth();
    if (physH) *physH = dp.ui->physHeight();
    return dp.ui->pixels();
}
void debugUiMouse (const clap_plugin_t* p, int kind, float x, float y, int button, uint32_t mods, float delta, int clicks)
{
    auto& dp = of (p);
    if (!dp.ui) return;
    if (kind == 0) dp.ui->mouseDown (x, y, button, mods, clicks);
    else if (kind == 1) dp.ui->mouseMove (x, y, mods);
    else if (kind == 2) dp.ui->mouseUp (x, y, button, mods);
    else if (kind == 3) dp.ui->wheel (x, y, 0.0f, delta, false, mods);
    else if (kind == 4) dp.ui->lostCapture();
    else if (kind == 5) dp.ui->key (int (delta));
}
int debugPresetCount (const clap_plugin_t* p) { return int (of (p).presets.size()); }
bool debugPresetLoad (const clap_plugin_t* p, int index) { return of (p).loadPresetByIndex (index); }
double debugMsPerRender (const clap_plugin_t* p, int w, int h, int scale)
{
    auto& dp = of (p);
    if (!dp.ui) return 0.0;
    dp.ui->setSize (w, h, scale);
    dp.ui->invalidateAll();
    dp.ui->update (nowMs());
    return dp.ui->lastRenderMs();
}
void debugPanelSet (const clap_plugin_t* p, clap_id id, double value)
{
    auto& dp = of (p);
    dp.setValueOnce (dp.findParamIndex (id), value);
}
const char* debugPresetKey (const clap_plugin_t* p, int index)
{
    auto& dp = of (p);
    return index >= 0 && index < int (dp.presets.size()) ? dp.presets[size_t (index)].loadKey.c_str() : nullptr;
}
clap_id debugUiHoverParam (const clap_plugin_t* p)
{
    auto& dp = of (p);
    const int index = dp.ui ? dp.ui->hoverParam() : -1;
    return index >= 0 && index < int (dp.params.size()) ? dp.params[size_t (index)].id : CLAP_INVALID_ID;
}
const hdslave_desktop_debug_api_t kDebugApi {
    2, debugUiOpen, debugUiClose, debugUiRender, debugUiMouse, debugPresetCount, debugPresetLoad, debugMsPerRender,
    debugPanelSet, debugPresetKey, debugUiHoverParam
};

const void* CLAP_ABI wrapGetExtension (const clap_plugin_t* p, const char* id)
{
    auto& dp = of (p);
    if (!id) return nullptr;
    if (std::strcmp (id, "com.hdslave.desktop.debug/1") == 0) return &kDebugApi;
    if (std::strcmp (id, CLAP_EXT_GUI) == 0) return &kWrapGuiExt;
    if (std::strcmp (id, CLAP_EXT_PARAMS) == 0) return &kWrapParamsExt;
    if (std::strcmp (id, CLAP_EXT_STATE) == 0) return &kWrapStateExt;
    if (std::strcmp (id, CLAP_EXT_AUDIO_PORTS) == 0) return &kWrapAudioPortsExt;
    if (std::strcmp (id, CLAP_EXT_TAIL) == 0) return dp.innerTail ? &kWrapTailExt : nullptr;
    if (std::strcmp (id, CLAP_EXT_NOTE_PORTS) == 0)
    {
        if (dp.inner && dp.inner->get_extension (dp.inner, CLAP_EXT_NOTE_PORTS))
            return &kWrapNotePortsExt;
        return nullptr;
    }
    if (std::strcmp (id, CLAP_EXT_NOTE_NAME) == 0)
    {
        if (dp.inner && dp.inner->get_extension (dp.inner, CLAP_EXT_NOTE_NAME))
            return &kWrapNoteNameExt;
        return nullptr;
    }
    if (std::strcmp (id, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp (id, CLAP_EXT_PRESET_LOAD_COMPAT) == 0)
    {
        if (dp.innerPresetLoad)
            return &kWrapPresetLoadExt;
        return nullptr;
    }
    return nullptr;
}

void CLAP_ABI wrapOnMainThread (const clap_plugin_t* p)
{
    auto& dp = of (p);
    if (dp.inner && dp.inner->on_main_thread)
        dp.inner->on_main_thread (dp.inner);

    if (dp.pendingGestureFlush.exchange (false, std::memory_order_acq_rel))
    {
        if (dp.hostParams && dp.hostParams->request_flush) dp.hostParams->request_flush (dp.realHost);
        else if (dp.realHost->request_process) dp.realHost->request_process (dp.realHost);
    }

    // Deliver any deferred host notifications safely on the host's own main-thread callback tick.
    const uint32_t rescanFlags = dp.pendingRescanFlags.exchange (0, std::memory_order_acq_rel);
    if (rescanFlags != 0 && dp.hostParams && dp.hostParams->rescan)
        dp.hostParams->rescan (dp.realHost, rescanFlags);
    if (dp.pendingStateDirty.exchange (false, std::memory_order_acq_rel) && dp.hostState && dp.hostState->mark_dirty)
        dp.hostState->mark_dirty (dp.realHost);
}

// Wrapped Factory ---------------------------------------------------------------------------------------------

const clap_plugin_factory_t* innerPluginFactory()
{
    return static_cast<const clap_plugin_factory_t*> (hdslave_inner_clap_entry.get_factory (CLAP_PLUGIN_FACTORY_ID));
}

uint32_t CLAP_ABI wrapFactoryCount (const clap_plugin_factory_t*)
{
    const auto* f = innerPluginFactory();
    return f ? f->get_plugin_count (f) : 0;
}

const clap_plugin_descriptor_t* CLAP_ABI wrapFactoryDescriptor (const clap_plugin_factory_t*, uint32_t idx)
{
    const auto* f = innerPluginFactory();
    return f ? f->get_plugin_descriptor (f, idx) : nullptr;
}

const clap_plugin_t* CLAP_ABI wrapFactoryCreate (const clap_plugin_factory_t*, const clap_host_t* host, const char* pluginId)
{
    if (!host || !clap_version_is_compatible (host->clap_version))
        return nullptr;
    const auto* f = innerPluginFactory();
    if (!f) return nullptr;

    const clap_plugin_descriptor_t* desc = nullptr;
    const uint32_t count = f->get_plugin_count (f);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* d = f->get_plugin_descriptor (f, i);
        if (d && std::strcmp (d->id, pluginId) == 0)
        {
            desc = d;
            break;
        }
    }
    if (!desc) return nullptr;

    auto* dp = new (std::nothrow) DesktopPlugin();
    if (!dp) return nullptr;

    dp->realHost = host;
    dp->proxyHost = *host;
    dp->proxyHost.host_data = dp;
    dp->proxyHost.get_extension = proxyGetExtension;
    dp->proxyHost.request_restart = proxyRequestRestart;
    dp->proxyHost.request_process = proxyRequestProcess;
    dp->proxyHost.request_callback = proxyRequestCallback;

    dp->inner = f->create_plugin (f, &dp->proxyHost, pluginId);
    if (!dp->inner)
    {
        delete dp;
        return nullptr;
    }

    dp->theme = themeForPluginId (desc->id);
    dp->pluginId = desc->id ? desc->id : "";
    dp->pluginName = desc->name ? desc->name : "hdslave";
    dp->pluginVersion = desc->version ? desc->version : "1.0.0";

    dp->clap = clap_plugin_t {
        desc, dp, wrapInit, wrapDestroy, wrapActivate, wrapDeactivate,
        wrapStartProcessing, wrapStopProcessing, wrapReset, wrapProcess,
        wrapGetExtension, wrapOnMainThread
    };
    return &dp->clap;
}

const clap_plugin_factory_t kWrapFactory { wrapFactoryCount, wrapFactoryDescriptor, wrapFactoryCreate };

bool CLAP_ABI wrapEntryInit (const char* path)
{
    return hdslave_inner_clap_entry.init (path);
}

void CLAP_ABI wrapEntryDeinit()
{
    hdslave_inner_clap_entry.deinit();
}

const void* CLAP_ABI wrapEntryGetFactory (const char* factoryId)
{
    if (!factoryId) return nullptr;
    if (std::strcmp (factoryId, CLAP_PLUGIN_FACTORY_ID) == 0)
        return &kWrapFactory;
    return hdslave_inner_clap_entry.get_factory (factoryId);
}

} // namespace

// DesktopPlugin methods ---------------------------------------------------------------------------------------

uint64_t nowMs()
{
    using namespace std::chrono;
    return uint64_t (duration_cast<milliseconds> (steady_clock::now().time_since_epoch()).count());
}

DesktopPlugin::DesktopPlugin()
{
    mergedProcess = new MergedInputEvents();
    mergedFlush = new MergedInputEvents();
    for (int i = 0; i < 128; ++i)
        ccMap[i].store (CLAP_INVALID_ID, std::memory_order_relaxed);
}

DesktopPlugin::~DesktopPlugin()
{
    delete mergedProcess;
    mergedProcess = nullptr;
    delete mergedFlush;
    mergedFlush = nullptr;
}

void DesktopPlugin::fitGuiSize (uint32_t& width, uint32_t& height) const
{
    width = std::clamp (width, kMinGuiWidth, kMaxGuiWidth);
    height = std::clamp (height, kMinGuiHeight, kMaxGuiHeight);
    if (!surface) return;

    const double aspect = double (surface->metrics.width) / surface->metrics.height;
    // Accept the rounding of either dimension, including a repeated host negotiation.
    if (height == std::lround (width / aspect) || width == std::lround (height * aspect))
        return;
    const double minWidth = std::max (double (kMinGuiWidth), kMinGuiHeight * aspect);
    const double fitWidth = std::max (minWidth, std::min (double (width), height * aspect));
    width = uint32_t (std::lround (fitWidth));
    height = uint32_t (std::lround (fitWidth / aspect));
}

bool DesktopPlugin::acceptGuiSize (uint32_t width, uint32_t height)
{
    uint32_t w = width, h = height;
    fitGuiSize (w, h);
    if (surface && (w != width || h != height))
    {
        // Some hosts resize the parent directly or restore an old rectangular editor.
        // For an edge drag, let the dimension the user moved drive the other one.
        if (height == guiHeight && width != guiWidth) { w = width; h = kMaxGuiHeight; }
        else if (width == guiWidth && height != guiHeight) { w = kMaxGuiWidth; h = height; }
        fitGuiSize (w, h);
        if (requestingResize || !hostGui || !hostGui->request_resize) return false;
        requestingResize = true;
        const bool accepted = hostGui->request_resize (realHost, w, h);
        requestingResize = false;
        if (!accepted) return false;
    }
    guiWidth = w;
    guiHeight = h;
    return true;
}

void DesktopPlugin::resolveHostExtensions()
{
    if (hostExtsResolved || !realHost || !realHost->get_extension)
        return;
    hostExtsResolved = true;
    hostParams = static_cast<const clap_host_params_t*> (realHost->get_extension (realHost, CLAP_EXT_PARAMS));
    hostPresetLoad = static_cast<const clap_host_preset_load_t*> (realHost->get_extension (realHost, CLAP_EXT_PRESET_LOAD));
    if (!hostPresetLoad)
        hostPresetLoad = static_cast<const clap_host_preset_load_t*> (realHost->get_extension (realHost, CLAP_EXT_PRESET_LOAD_COMPAT));
    hostGui = static_cast<const clap_host_gui_t*> (realHost->get_extension (realHost, CLAP_EXT_GUI));
    hostState = static_cast<const clap_host_state_t*> (realHost->get_extension (realHost, CLAP_EXT_STATE));
    hostLog = static_cast<const clap_host_log_t*> (realHost->get_extension (realHost, CLAP_EXT_LOG));
    hostThreadCheck = static_cast<const clap_host_thread_check_t*> (realHost->get_extension (realHost, CLAP_EXT_THREAD_CHECK));
    hostTail = static_cast<const clap_host_tail_t*> (realHost->get_extension (realHost, CLAP_EXT_TAIL));
}

int DesktopPlugin::findParamIndex (clap_id id) const
{
    const int index = reverie::paramIndex (id);
    return index >= 0 && static_cast<size_t> (index) < params.size() ? index : -1;
}

double DesktopPlugin::getParamValue (clap_id id) const
{
    double v = 0.0;
    if (innerParams && innerParams->get_value (inner, id, &v))
        return v;
    return 0.0;
}

double DesktopPlugin::displayValue (int index) const
{
    if (index < 0 || index >= int (params.size()))
        return 0.0;
    if (size_t (index) < uiHoldUntil.size() && nowMs() < uiHoldUntil[size_t (index)])
        return uiValue[size_t (index)];
    return getParamValue (params[size_t (index)].id);
}

std::string DesktopPlugin::formatParamValue (clap_id id, double value) const
{
    char buf[96] {};
    if (innerParams && innerParams->value_to_text (inner, id, value, buf, sizeof (buf)))
        return std::string (buf);
    std::snprintf (buf, sizeof (buf), "%.2f", value);
    return std::string (buf);
}

void DesktopPlugin::enqueue (UiEventKind kind, clap_id id, double value)
{
    const uint64_t sequence = publishedUiSequence.load (std::memory_order_relaxed) + 1;
    // Published before the audio thread can take it, so its acknowledgement always finds the ticket.
    if (kind == UiEventKind::Value)
        reverie::publishPanelValue (inner, id, value, sequence);
    if (uiSpilled.load (std::memory_order_acquire) || !uiToAudio.push ({ kind, id, value, sequence }))
        spill (kind, id, value, sequence);
    publishedUiSequence.store (sequence, std::memory_order_release);
    // When the audio thread is actively running process(), it drains uiToAudio on the very next audio block;
    // avoid spamming request_flush() mid-stream (which can trigger concurrent main-thread flush in some hosts).
    // The VST3 adapter only sets a flag, and flushes from its idle tick when the host stops calling process.
    const bool audioTicking = processing.load (std::memory_order_acquire)
                           && (nowMs() - lastProcessMs.load (std::memory_order_relaxed)) <= 40;
    if (kVst3 || !audioTicking)
    {
        if (hostParams && hostParams->request_flush)
            hostParams->request_flush (realHost);
        else if (realHost && realHost->request_process)
            realHost->request_process (realHost);
    }
}

void DesktopPlugin::spill (UiEventKind kind, clap_id id, double value, uint64_t sequence)
{
    const int index = findParamIndex (id);
    if (index < 0 || !spillFlags) return;
    auto& flags = spillFlags[size_t (index)];
    switch (kind)
    {
        case UiEventKind::GestureBegin:
            // A begin right after a spilled end continues that gesture.
            if ((flags.fetch_and (uint8_t (~4u), std::memory_order_acq_rel) & 4u) == 0)
                flags.fetch_or (1, std::memory_order_acq_rel);
            break;
        case UiEventKind::Value:
        {
            const uint64_t encoded = sequence << 1u;
            spillSequences[size_t (index)].store (encoded | 1u, std::memory_order_relaxed);
            std::atomic_thread_fence (std::memory_order_release);
            spillValues[size_t (index)].store (value, std::memory_order_relaxed);
            spillSequences[size_t (index)].store (encoded, std::memory_order_release);
            flags.fetch_or (2, std::memory_order_acq_rel);
            break;
        }
        case UiEventKind::GestureEnd:
            flags.fetch_or (4, std::memory_order_acq_rel);
            break;
        default:
            break;
    }
    uiSpilled.store (true, std::memory_order_release);
}

bool DesktopPlugin::isStaleEcho (clap_id id, double value, uint64_t now)
{
    const int index = findParamIndex (id);
    if (index < 0 || size_t (index) >= echoPending.size() || !echoPending[size_t (index)]) return false;
    auto clear = [&] { echoPending[size_t (index)] = 0, --echoes; };
    if (now > echoUntilMs[size_t (index)])
    {
        clear();
        return false;
    }
    // The echo of the last edit ends the wait; it is dropped too, the plug-in has that value.
    if (std::fabs (value - echoValue[size_t (index)]) <= 1.0e-5 * params[size_t (index)].range()) clear();
    return true;
}

void DesktopPlugin::beginEdit (int index)
{
    if (index < 0 || index >= int (params.size())) return;
    const double cur = displayValue (index);
    if (size_t (index) < uiValue.size())
    {
        uiValue[size_t (index)] = cur;
        uiHoldUntil[size_t (index)] = nowMs() + 250;
    }
    enqueue (UiEventKind::GestureBegin, params[size_t (index)].id, cur);
}

void DesktopPlugin::setEdit (int index, double value)
{
    if (index < 0 || index >= int (params.size())) return;
    const auto& p = params[size_t (index)];
    value = std::clamp (value, p.minVal, p.maxVal);
    if (p.isStepped()) value = std::clamp (std::round (value), p.minVal, p.maxVal);
    if (size_t (index) < uiValue.size())
    {
        uiValue[size_t (index)] = value;
        uiHoldUntil[size_t (index)] = nowMs() + 250;
    }
    enqueue (UiEventKind::Value, p.id, value);
}

void DesktopPlugin::endEdit (int index)
{
    if (index < 0 || index >= int (params.size())) return;
    const double cur = displayValue (index);
    if (size_t (index) < uiHoldUntil.size())
        uiHoldUntil[size_t (index)] = nowMs() + 150;
    enqueue (UiEventKind::GestureEnd, params[size_t (index)].id, cur);
}

void DesktopPlugin::setValueOnce (int index, double value)
{
    if (index < 0 || index >= int (params.size())) return;
    beginEdit (index);
    setEdit (index, value);
    endEdit (index);
}

bool DesktopPlugin::loadPresetByIndex (int idx)
{
    if (!innerPresetLoad || idx < 0 || idx >= int (presets.size()))
        return false;
    resolveHostExtensions();
    inInternalPresetLoad = true;
    const bool ok = innerPresetLoad->from_location (inner, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN,
                                                    nullptr, presets[size_t (idx)].loadKey.c_str());
    inInternalPresetLoad = false;
    if (ok)
    {
        currentPresetIndex = idx;
        if (ui) ui->cancelPointer();
        markAllDirty();
        refreshScreenKnobs();
        pendingRescanFlags.fetch_or (CLAP_PARAM_RESCAN_VALUES, std::memory_order_acq_rel);
        pendingStateDirty.store (true, std::memory_order_release);
        scheduleMainThreadFlush (this);
    }
    return ok;
}

int DesktopPlugin::findCcForParam (clap_id id) const
{
    for (int c = 0; c < 128; ++c)
    {
        if (ccMap[c].load (std::memory_order_relaxed) == id)
            return c;
    }
    return -1;
}

void DesktopPlugin::notifyMappingChanged()
{
    // Learning runs on the audio thread. Deliver mark_dirty only from on_main_thread.
    if (!pendingStateDirty.exchange (true, std::memory_order_acq_rel) && realHost->request_callback)
        realHost->request_callback (realHost);
}

void DesktopPlugin::clearCcForParam (clap_id id)
{
    bool changed = false;
    for (auto& mapping : ccMap)
    {
        uint32_t previous = id;
        if (mapping.compare_exchange_strong (previous, CLAP_INVALID_ID, std::memory_order_relaxed))
            changed = true;
    }
    if (changed) notifyMappingChanged();
}

void DesktopPlugin::clearAllCc()
{
    bool changed = false;
    for (auto& mapping : ccMap)
        if (mapping.exchange (CLAP_INVALID_ID, std::memory_order_acq_rel) != CLAP_INVALID_ID)
            changed = true;
    if (changed) notifyMappingChanged();
}

int DesktopPlugin::countMappedCc() const
{
    int n = 0;
    for (int c = 0; c < 128; ++c)
    {
        if (ccMap[c].load (std::memory_order_relaxed) != CLAP_INVALID_ID)
            ++n;
    }
    return n;
}

void DesktopPlugin::refreshScreenKnobs()
{
    if (!innerScreen || !innerScreen->controls)
        return;
    uint32_t ids[3] { MELODEE_SCREEN_NO_CONTROL, MELODEE_SCREEN_NO_CONTROL, MELODEE_SCREEN_NO_CONTROL };
    innerScreen->controls (inner, ids);
    for (int i = 0; i < 3; ++i)
        screenKnobIds[i] = ids[i] == MELODEE_SCREEN_NO_CONTROL ? CLAP_INVALID_ID : ids[i];
}

void DesktopPlugin::sendNote (int midiNote, bool on, double velocity)
{
    const int clamped = std::clamp (midiNote, 0, 127);
    const uint64_t sequence = publishedUiSequence.load (std::memory_order_relaxed) + 1;
    // Reserve the mouse-up slot before accepting the mouse-down. If the host is
    // stopped long enough to fill the queue, omit whole auditions in pairs.
    if (on)
    {
        if (!uiNotes.push ({ UiEventKind::NoteOn, (clap_id) clamped, velocity, sequence }, 1)) return;
        admittedPad = clamped;
    }
    else
    {
        if (admittedPad != clamped) return;
        uiNotes.push ({ UiEventKind::NoteOff, (clap_id) clamped, velocity, sequence });
        admittedPad = -1;
    }
    publishedUiSequence.store (sequence, std::memory_order_release);
    if (realHost && realHost->request_process)
        realHost->request_process (realHost);
}

bool DesktopPlugin::paintAllTiles (uint64_t now)
{
    if (!innerTiles || !innerTiles->paint || tileCount == 0)
        return paintScreen (now);

    if (tilePixels.size() != tileCount)
    {
        tilePixels.resize (tileCount);
        for (uint32_t t = 0; t < tileCount; ++t)
            tilePixels[t].assign (size_t (MELODEE_SCREEN_WIDTH * MELODEE_SCREEN_PAGE_HEIGHT), 0xFF0A0C10u);
    }

    bool anyDrew = false;
    for (uint32_t t = 0; t < tileCount && t < 16; ++t)
    {
        melodee_screen_frame_t frame {};
        frame.pixels = tilePixels[t].data();
        frame.width = MELODEE_SCREEN_WIDTH;
        frame.height = MELODEE_SCREEN_PAGE_HEIGHT;
        frame.stride = MELODEE_SCREEN_WIDTH;
        frame.area = MELODEE_SCREEN_PAGE;
        frame.redraw_all = 1;
        frame.colour = theme.accent & 0x00FFFFFFu;
        frame.time_ms = now;
        frame.playing = transportPlaying.load (std::memory_order_relaxed) ? 1 : 0;
        frame.shift = screenShift ? 1 : 0;
        for (int i = 0; i < 3; ++i)
        {
            const int idx = (tileKnobIds[t][i] != CLAP_INVALID_ID) ? findParamIndex (tileKnobIds[t][i]) : -1;
            if (idx >= 0)
            {
                const auto& p = params[size_t (idx)];
                const double r = p.range();
                const double n = r > 0.0 ? std::clamp ((displayValue (idx) - p.minVal) / r, 0.0, 1.0) : 0.0;
                frame.pots[i] = int16_t (std::round (n * 127.0));
                frame.pots_live[i] = 1;
            }
            else
            {
                frame.pots[i] = -1;
                frame.pots_live[i] = 0;
            }
        }

        anyDrew |= innerTiles->paint (inner, t, &frame, tileKnobIds[t]);
    }
    screenWholeNeeded = false;
    return anyDrew;
}

bool DesktopPlugin::paintScreen (uint64_t now)
{
    if (!innerScreen || !innerScreen->draw) return false;
    if (screenPixels.size() != size_t (MELODEE_SCREEN_WIDTH * MELODEE_SCREEN_PAGE_HEIGHT))
    {
        screenPixels.assign (size_t (MELODEE_SCREEN_WIDTH * MELODEE_SCREEN_PAGE_HEIGHT), 0xFF0A0C10u);
        screenWholeNeeded = true;
    }

    refreshScreenKnobs();

    melodee_screen_frame_t frame {};
    frame.pixels = screenPixels.data();
    frame.width = MELODEE_SCREEN_WIDTH;
    frame.height = MELODEE_SCREEN_PAGE_HEIGHT;
    frame.stride = MELODEE_SCREEN_WIDTH;
    frame.area = MELODEE_SCREEN_PAGE;
    frame.redraw_all = screenWholeNeeded ? 1u : 0u;
    frame.colour = theme.accent & 0x00FFFFFFu;
    frame.time_ms = now;
    frame.playing = transportPlaying.load (std::memory_order_relaxed) ? 1 : 0;
    frame.shift = screenShift ? 1 : 0;
    for (int i = 0; i < 3; ++i)
    {
        const int idx = (screenKnobIds[i] != CLAP_INVALID_ID) ? findParamIndex (screenKnobIds[i]) : -1;
        if (idx >= 0)
        {
            const auto& p = params[size_t (idx)];
            const double r = p.range();
            const double n = r > 0.0 ? std::clamp ((displayValue (idx) - p.minVal) / r, 0.0, 1.0) : 0.0;
            frame.pots[i] = int16_t (std::round (n * 127.0));
            frame.pots_live[i] = 1;
        }
        else
        {
            frame.pots[i] = -1;
            frame.pots_live[i] = 0;
        }
    }

    const bool drew = innerScreen->draw (inner, &frame);
    screenWholeNeeded = false;
    refreshScreenKnobs();
    return drew;
}

void DesktopPlugin::markAllDirty()
{
    std::fill (uiHoldUntil.begin(), uiHoldUntil.end(), 0);
    screenWholeNeeded = true;
    if (ui) ui->invalidateAll();
}

} // namespace hdslave_desktop

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION,
    hdslave_desktop::wrapEntryInit,
    hdslave_desktop::wrapEntryDeinit,
    hdslave_desktop::wrapEntryGetFactory,
};
