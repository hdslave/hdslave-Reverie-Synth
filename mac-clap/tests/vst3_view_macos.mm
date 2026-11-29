// The VST3 editor in a host's window (macOS): attaching, sizing, removal and reuse, and Cocoa mouse events sent to
// the panel the way AppKit delivers them, for tests/vst3_test.cpp.
#import <Cocoa/Cocoa.h>
#include <pluginterfaces/gui/iplugview.h>
#include <cstdio>

using namespace Steinberg;

#define STEP(condition) \
    do { if (ok && !(condition)) { std::fprintf (stderr, "FAIL vst3_view_macos.mm:%d: %s\n", __LINE__, #condition); ok = false; } } while (false)

namespace
{
NSWindow* window (int w, int h)
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    return [[NSWindow alloc] initWithContentRect:NSMakeRect (0, 0, w, h) styleMask:NSWindowStyleMaskBorderless
                                         backing:NSBackingStoreBuffered defer:NO];
}

bool frameIs (NSView* v, const ViewRect& r) { return v && NSEqualSizes (v.frame.size, NSMakeSize (r.getWidth(), r.getHeight())); }

NSWindow* panelWindow = nil;
NSView* panelView = nil;
int panelHeight = 0;
}

// Attached at the size the editor asks for; resized to the smallest it allows; removed (the panel leaves the host's
// window); attached again elsewhere at the last size.
bool testVst3View (IPlugView* view)
{
    @autoreleasepool
    {
        bool ok = true;
        STEP (view->isPlatformTypeSupported (kPlatformTypeNSView) == kResultTrue);
        ViewRect size;
        STEP (view->getSize (&size) == kResultOk && size.getWidth() > 0 && size.getHeight() > 0);
        NSWindow* first = window (size.getWidth(), size.getHeight());
        NSView* parent = first.contentView;
        STEP (view->attached ((__bridge void*) parent, kPlatformTypeNSView) == kResultOk);
        NSView* child = parent.subviews.lastObject;
        STEP (frameIs (child, size));
        STEP (view->canResize() == kResultTrue);

        // A size within the editor's limits, as the host's window asks for it, and one far below them.
        ViewRect smaller (0, 0, size.getWidth() * 3 / 2, size.getHeight() * 3 / 2);
        STEP (view->checkSizeConstraint (&smaller) == kResultTrue && smaller.getWidth() > size.getWidth());
        STEP (view->onSize (&smaller) == kResultOk && frameIs (child, smaller));
        ViewRect tiny (0, 0, 200, 100);
        view->checkSizeConstraint (&tiny);
        STEP (tiny.getWidth() >= 200 && tiny.getHeight() >= 100);

        STEP (view->removed() == kResultOk && parent.subviews.count == 0);
        NSWindow* second = window (smaller.getWidth(), smaller.getHeight());
        ViewRect again;
        STEP (view->getSize (&again) == kResultOk && again.getWidth() == smaller.getWidth() && again.getHeight() == smaller.getHeight());
        STEP (view->attached ((__bridge void*) second.contentView, kPlatformTypeNSView) == kResultOk);
        STEP (second.contentView.subviews.count == 1 && frameIs (second.contentView.subviews.lastObject, smaller)
              && !second.contentView.subviews.lastObject.hidden);
        STEP (view->removed() == kResultOk && second.contentView.subviews.count == 0);
        [second release];
        [first release];
        return ok;
    }
}

// A host that attaches a fresh editor without asking its size first: the panel opens at its own size.
bool testVst3AttachUnsized (IPlugView* view, int width, int height)
{
    @autoreleasepool
    {
        bool ok = true;
        NSWindow* w = window (width, height);
        STEP (view->attached ((__bridge void*) w.contentView, kPlatformTypeNSView) == kResultOk);
        ViewRect size;
        STEP (view->getSize (&size) == kResultOk && size.getWidth() == width && size.getHeight() == height);
        STEP (frameIs (w.contentView.subviews.lastObject, size));
        STEP (view->removed() == kResultOk);
        [w release];
        return ok;
    }
}

bool panelOpen (IPlugView* view, int w, int h)
{
    panelWindow = window (w, h);
    panelHeight = h;
    ViewRect size;
    if (view->getSize (&size) != kResultOk) return false;
    if (view->attached ((__bridge void*) panelWindow.contentView, kPlatformTypeNSView) != kResultOk) return false;
    ViewRect wanted (0, 0, w, h);
    view->onSize (&wanted);
    panelView = panelWindow.contentView.subviews.lastObject;
    return panelView != nil && NSEqualSizes (panelView.frame.size, NSMakeSize (w, h));
}

void panelClose (IPlugView* view)
{
    view->removed();
    panelView = nil;
    [panelWindow release];
    panelWindow = nil;
}

// kind: 0 press, 1 drag, 2 release; x and y in the panel's points from its top left.
void panelMouse (int kind, float x, float y)
{
    const NSEventType type = kind == 0 ? NSEventTypeLeftMouseDown : kind == 1 ? NSEventTypeLeftMouseDragged : NSEventTypeLeftMouseUp;
    NSEvent* e = [NSEvent mouseEventWithType:type location:NSMakePoint (x, panelHeight - y) modifierFlags:0 timestamp:0
                                windowNumber:panelWindow.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1.0];
    if (kind == 0) [panelView mouseDown:e];
    else if (kind == 1) [panelView mouseDragged:e];
    else [panelView mouseUp:e];
}
