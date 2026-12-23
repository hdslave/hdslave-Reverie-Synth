#pragma once

#include "screen.h"
#include <sixteen/screen.h>
#include <sixteen/screen-v1.h>

namespace reverie
{
class Sp16Screen final
{
public:
    static constexpr uint32_t remotePageCount = 18;

    Sp16Screen (const std::atomic<float>* values, const Telemetry& telemetry, const Screen& plots)
        : values (values), telemetry (telemetry), plots (plots) {}

    void open() { dirty = true; }
    uint32_t renderV2 (uint32_t* dstPixels, uint16_t width, uint16_t height, uint16_t stride, uint32_t nowMs,
                       bool full, sixteen_screen_rect_t* dirtyOut, uint32_t maxDirty, bool* stillMoving = nullptr);
    bool render (const sixteen_screen_surface_v1_t& surface, bool full);
    void knobs (uint32_t ids[6], char name[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE]) const;
    bool remotePageInfo (uint32_t index, uint32_t ids[6], const char*& section, const char*& name) const;
    uint32_t currentPageId() const;
    bool draggingMotion() const { return gesture == Gesture::motion; }
    bool turn (int delta);
    void soundLoaded (int index);
    int push();

    struct Touch
    {
        bool used = false;
        int pad = -1;
        int sound = -1;
        bool release = false;
        bool tab = false; // a view, section or bank was tapped, the shown one included
        hdui::Edits edits;
    };
    Touch touch (int phase, int x, int y);
    void close() { gesture = Gesture::none; soundsOpen = false; dirty = true; }

private:
    enum class Gesture { none, pad, motion };
    using Raster = hdui::Raster;

    void header (const Raster& r, int sound, int slot) const;
    void sounds (const Raster& r) const;
    void performance (const Raster& r, uint32_t sounding, uint32_t held, int lastSlot) const;
    void performanceLights (const Raster& r, uint32_t sounding) const;
    bool performanceChanged (uint32_t sounding);
    void synthesis (const Raster& r, bool sounding) const;
    void output (const Raster& r, bool sounding) const;
    void field (const Raster& r, int x, int y, int width, const char* label, uint32_t id) const;
    int matchingSound (const float* snapshot) const;
    float value (uint32_t id) const { return values[id].load (std::memory_order_relaxed); }
    int shownChoice (uint32_t id) const { return static_cast<int> (std::lround (seen[id])); }

    const std::atomic<float>* values;
    const Telemetry& telemetry;
    const Screen& plots;
    std::array<uint32_t, SIXTEEN_SCREEN_DEFAULT_WIDTH * SIXTEEN_SCREEN_DEFAULT_HEIGHT> pixels {};
    std::array<float, paramCount> seen {};
    std::array<int, Screen::pageCount> banks {};
    int page = Screen::chordsPage;
    int focusedSound = 0, lastFactory = 0;
    bool soundsOpen = false;
    Gesture gesture = Gesture::none;
    bool dirty = true, wasMoving = false;
    uint32_t shownHeld = 0, shownSounding = 0, shownStrikes = 0, frameAt = 0;
    struct VoiceLight { int note = -1, x = 0, y = 0; float level = 0; };
    std::array<VoiceLight, maxVoices> shownLights {};
    Screen::MotionCursor shownCursor;
    int shownSlot = -1;
};
}
