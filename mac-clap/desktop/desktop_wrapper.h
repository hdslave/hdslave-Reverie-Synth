#pragma once

#include <clap/clap.h>

#include <atomic>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

#define HDSLAVE_DESKTOP_SHELL 1
#include "hdslave_surface.h"
#include "plugin_theme.h"

namespace hdslave_desktop
{

constexpr uint32_t kDefaultGuiWidth = 1352;
constexpr uint32_t kDefaultGuiHeight = 708;
constexpr uint32_t kMinGuiWidth = 960;
constexpr uint32_t kMinGuiHeight = 540;
constexpr uint32_t kMaxGuiWidth = 3200;
constexpr uint32_t kMaxGuiHeight = 2000;

uint64_t nowMs();

enum class UiEventKind : uint8_t
{
    GestureBegin = 0,
    Value = 1,
    GestureEnd = 2,
    NoteOn = 3,
    NoteOff = 4,
};

struct UiParamEvent
{
    UiEventKind kind;
    clap_id paramId;
    double value;
    uint64_t sequence;
};

// Single producer (main thread) / single consumer (process or flush, never both at once) queue.
template <size_t Capacity>
class SpscQueue
{
public:
    bool push (const UiParamEvent& item, size_t reserve = 0)
    {
        const size_t w = writeIdx_.load (std::memory_order_relaxed);
        const size_t next = (w + 1) % Capacity;
        const size_t r = readIdx_.load (std::memory_order_acquire);
        if ((r + Capacity - next) % Capacity <= reserve) return false;
        buf_[w] = item;
        writeIdx_.store (next, std::memory_order_release);
        return true;
    }
    const UiParamEvent* frontThrough (uint64_t sequence) const
    {
        const size_t r = readIdx_.load (std::memory_order_relaxed);
        if (r == writeIdx_.load (std::memory_order_acquire) || buf_[r].sequence > sequence) return nullptr;
        return &buf_[r];
    }
    void pop()
    {
        const size_t r = readIdx_.load (std::memory_order_relaxed);
        readIdx_.store ((r + 1) % Capacity, std::memory_order_release);
    }

private:
    UiParamEvent buf_[Capacity] {};
    std::atomic<size_t> readIdx_ { 0 };
    std::atomic<size_t> writeIdx_ { 0 };
};

struct CachedParamInfo
{
    clap_id id = CLAP_INVALID_ID;
    uint32_t flags = 0;
    std::string name;
    std::string module;
    double minVal = 0.0;
    double maxVal = 1.0;
    double defVal = 0.0;

    bool isStepped() const { return (flags & CLAP_PARAM_IS_STEPPED) != 0; }
    bool isEnum() const { return (flags & CLAP_PARAM_IS_ENUM) != 0; }
    bool isBool() const { return isStepped() && minVal == 0.0 && maxVal == 1.0; }
    bool isBipolar() const { return minVal < 0.0 && maxVal > 0.0 && (minVal + maxVal) == 0.0; }
    double range() const { return maxVal - minVal; }
};

struct PresetEntry
{
    std::string name;
    std::string loadKey;
};

class PanelUI;
struct PlatformGui;
struct MergedInputEvents;

// Lapsed: a drag holds this gesture, but the host has no edit open for it: the VST3 adapter ended it when the host
// deactivated, or the host had no room for its begin. The drag's next value begins an edit, and its release ends one
// only if it began.
enum class GestureState : uint8_t { Closed, Open, Ending, Lapsed };

struct DesktopPlugin
{
    clap_plugin_t clap {};
    const clap_host_t* realHost = nullptr;
    clap_host_t proxyHost {}; // what the inner plug-in sees; host_data points back here
    MergedInputEvents* mergedProcess = nullptr;
    MergedInputEvents* mergedFlush = nullptr;

    // Lifecycle / thread guards for safe FL Studio interop
    std::atomic<bool> processing { false };
    std::atomic<bool> inAudioCall { false };
    std::atomic<uint64_t> lastProcessMs { 0 };
    std::atomic<uint32_t> pendingRescanFlags { 0 };
    std::atomic<bool> pendingTextRefresh { false };
    std::atomic<bool> pendingStateDirty { false };
    bool inInternalPresetLoad = false;
    bool retryGestureEnds = false;
    std::atomic<bool> pendingGestureFlush { false };
    std::vector<GestureState> openGestures; // one host automation gesture per parameter, including both X/Y axes
    // A value the host had no room for (the VST3 adapter's queue to the controller can fill), and a release that
    // waits behind it: the latest value per parameter, sent again before anything after it, unless a state or preset
    // load has discarded it since. A panel value keeps its panel edit's sequence (0 for a value the plug-in reported,
    // a learned CC), a reported value the load count when it was held. Used by process and flush, which never run at
    // once.
    bool heldEditsWaiting = false;
    std::vector<uint8_t> valueHeld, endHeld;
    std::vector<double> heldValue;
    std::vector<uint64_t> heldSequence, heldLoads;

    const clap_plugin_t* inner = nullptr;
    const clap_plugin_params_t* innerParams = nullptr;
    const clap_plugin_state_t* innerState = nullptr;
    const clap_plugin_preset_load_t* innerPresetLoad = nullptr;
    const clap_plugin_tail_t* innerTail = nullptr;
    const melodee_screen_t* innerScreen = nullptr;
    const clap_plugin_hdslave_surface_t* surface = nullptr;
    const clap_plugin_hdslave_tiles_t* innerTiles = nullptr;

    // The real host's extensions, always called with realHost.
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_preset_load_t* hostPresetLoad = nullptr;
    const clap_host_gui_t* hostGui = nullptr;
    const clap_host_state_t* hostState = nullptr;
    const clap_host_log_t* hostLog = nullptr;
    const clap_host_thread_check_t* hostThreadCheck = nullptr;
    const clap_host_tail_t* hostTail = nullptr;
    bool hostExtsResolved = false;
    void resolveHostExtensions();

    PluginTheme theme {};
    std::string pluginId;
    std::string pluginName;
    std::string pluginVersion;

    std::vector<CachedParamInfo> params;
    int findParamIndex (clap_id id) const;

    std::vector<PresetEntry> presets;
    int currentPresetIndex = -1;

    // MIDI CC map: CC number -> param id (CLAP_INVALID_ID when unmapped).
    std::atomic<uint32_t> ccMap[128];
    static constexpr uint32_t kLearnArmedNoParam = 0xFFFFFFFEu;
    std::atomic<uint32_t> midiLearnTarget { CLAP_INVALID_ID };

    static constexpr size_t kControlQueueSize = 2048, kNoteQueueSize = 256;
    SpscQueue<kControlQueueSize> uiToAudio;
    SpscQueue<kNoteQueueSize> uiNotes; // Only process consumes notes. A parameter flush cannot play one.
    std::atomic<uint64_t> publishedUiSequence { 0 }; // single producer, both queues

    // Edits the control queue had no room for (the host processing nothing for a while): each parameter's
    // gesture edges and latest value, delivered in order after the queue, so a gesture end is never lost.
    // spillFlags: 1 begin, 2 value, 4 end. Once anything spills, everything after it spills until it is taken.
    std::atomic<bool> uiSpilled { false };
    std::unique_ptr<std::atomic<uint8_t>[]> spillFlags;
    std::unique_ptr<std::atomic<double>[]> spillValues;
    std::unique_ptr<std::atomic<uint64_t>[]> spillSequences;
    void spill (UiEventKind kind, clap_id id, double value, uint64_t sequence);

    // VST3 (audio thread, or whichever thread flushes; the adapter never runs both at once).
    // A panel edit goes to the host as a user edit, and the host hands each one back to the processor some blocks
    // later. Until the last one comes back (or a second passes), the host's older values for that parameter are not
    // applied over the newer one the plug-in already has.
    std::vector<uint8_t> echoPending;
    std::vector<double> echoValue;
    std::vector<uint64_t> echoUntilMs;
    uint32_t echoes = 0;
    uint64_t echoSweepMs = 0; // when the last wait runs out
    bool isStaleEcho (clap_id id, double value, uint64_t now);
    // Notes and MIDI a zero-sample VST3 call brought while processing, held for the next block's start (ahead of
    // that block's own events), as a CLAP host sends them. Cleared when processing starts again and on reset.
    union HeldEvent
    {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_midi_t midi;
    };
    static constexpr size_t kHeldEvents = 1024;
    HeldEvent held[kHeldEvents] {};
    size_t heldCount = 0;
    int admittedPad = -1; // the panel has one mouse audition at a time

    // What the panel shows while the user drags: the value it sent, until the plug-in has caught up. Main thread.
    std::vector<double> uiValue;
    std::vector<uint64_t> uiHoldUntil;

    // The live MPC pages (single active page + all multi-screen tiles).
    std::vector<uint32_t> screenPixels;
    uint32_t tileCount = 0;
    int tileCols = 3;
    int tileRows = 2;
    int tileScreenH = MELODEE_SCREEN_PAGE_HEIGHT;
    std::vector<std::vector<uint32_t>> tilePixels;
    clap_id tileKnobIds[16][3] {};
    bool screenWholeNeeded = true;
    std::atomic<bool> transportPlaying { false };
    clap_id screenKnobIds[3] { CLAP_INVALID_ID, CLAP_INVALID_ID, CLAP_INVALID_ID };
    bool screenShift = false;

    PanelUI* ui = nullptr;
    PlatformGui* platformGui = nullptr;
    uint32_t guiWidth = kDefaultGuiWidth;
    uint32_t guiHeight = kDefaultGuiHeight;

    bool requestingResize = false;
    void fitGuiSize (uint32_t& width, uint32_t& height) const;
    bool acceptGuiSize (uint32_t width, uint32_t height);

    DesktopPlugin();
    ~DesktopPlugin();

    // Main-thread helpers for the panel.
    double getParamValue (clap_id id) const;
    double displayValue (int index) const; // the drag value while held, else the plug-in's
    std::string formatParamValue (clap_id id, double value) const;
    void beginEdit (int index);
    void setEdit (int index, double value);
    void endEdit (int index);
    void setValueOnce (int index, double value); // begin + value + end
    bool loadPresetByIndex (int idx);
    int findCcForParam (clap_id id) const;
    void clearCcForParam (clap_id id);
    void clearAllCc();
    void notifyMappingChanged();
    int countMappedCc() const;
    void sendNote (int midiNote, bool on, double velocity = 0.85);
    bool paintScreen (uint64_t now); // true when the page changed
    bool paintAllTiles (uint64_t now); // paints all MPC screen tiles
    void refreshScreenKnobs();
    void markAllDirty();

private:
    void enqueue (UiEventKind kind, clap_id id, double value);
};

// Platform GUI (gui_macos.mm / gui_win32.cpp).
PlatformGui* createPlatformGui (DesktopPlugin* plugin);
void destroyPlatformGui (PlatformGui* gui);
bool platformGuiSetParent (PlatformGui* gui, const clap_window_t* window);
bool platformGuiShow (PlatformGui* gui);
bool platformGuiHide (PlatformGui* gui);
bool platformGuiSetSize (PlatformGui* gui, uint32_t width, uint32_t height);
const char* platformGuiApiName();

} // namespace hdslave_desktop

// Test hook (tests/host_test.cpp): drives the panel off-screen to render snapshots and simulate input.
extern "C"
{
typedef struct hdslave_desktop_debug_api
{
    uint32_t version;
    bool (*ui_open) (const clap_plugin_t* plugin);
    void (*ui_close) (const clap_plugin_t* plugin);
    // Renders the whole panel at logical w x h and device scale; returns the physical pixels (owned by the panel).
    const uint32_t* (*ui_render) (const clap_plugin_t* plugin, int w, int h, int scale, int* physW, int* physH);
    // kind: 0 down, 1 move/drag, 2 up, 3 wheel, 4 cancel (lost capture), 5 key (delta = PanelUI::key code). mods: bit0 shift, bit1 alt/cmd (fine / reset).
    void (*ui_mouse) (const clap_plugin_t* plugin, int kind, float x, float y, int button, uint32_t mods, float delta, int clicks);
    int (*preset_count) (const clap_plugin_t* plugin);
    bool (*preset_load) (const clap_plugin_t* plugin, int index);
    double (*ms_per_full_render) (const clap_plugin_t* plugin, int w, int h, int scale);
    // Version 2: an edit of parameter `id` from the panel (gesture begin, the value, gesture end), as a click on its
    // control makes it: queued for the next block or flush.
    void (*panel_set) (const clap_plugin_t* plugin, clap_id id, double value);
    // The load key of panel preset `index`, for the preset-load extension, or null.
    const char* (*preset_key) (const clap_plugin_t* plugin, int index);
    // The one parameter under the pointer after a ui_mouse move: CLAP_INVALID_ID over none, or a two-axis field.
    clap_id (*ui_hover_param) (const clap_plugin_t* plugin);
} hdslave_desktop_debug_api_t;
}
