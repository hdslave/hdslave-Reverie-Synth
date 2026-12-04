#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <clap/clap.h>
#include <cstdio>

bool checkEditorFocus (const clap_plugin_t* plugin, const clap_plugin_gui_t* gui)
{
    HWND host = CreateWindowW (L"STATIC", L"Reverie focus test", WS_POPUP,
                              0, 0, 960, 648, nullptr, nullptr, GetModuleHandleW (nullptr), nullptr);
    if (!host) return false;
    if (!gui->create (plugin, CLAP_WINDOW_API_WIN32, false)) { DestroyWindow (host); return false; }
    clap_window_t parent {};
    parent.api = CLAP_WINDOW_API_WIN32;
    parent.win32 = host;
    bool ok = gui->set_parent (plugin, &parent) && gui->show (plugin);
    HWND panel = GetWindow (host, GW_CHILD);
    SetFocus (host);
    ok = ok && panel && GetFocus() == host;
    const UINT clicks[] = { WM_LBUTTONDOWN, WM_LBUTTONUP, WM_RBUTTONDOWN, WM_RBUTTONUP };
    for (UINT message : clicks)
    {
        if (!ok) break;
        SendMessageW (panel, message, 0, MAKELPARAM (880, 18));
        ok = GetFocus() == host;
    }
    ok = ok && GetNextDlgTabItem (host, nullptr, FALSE) == panel;
    gui->destroy (plugin);
    DestroyWindow (host);
    return ok;
}

namespace
{
int forwardedKeys = 0;
LRESULT CALLBACK countKeys (HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_KEYDOWN) ++forwardedKeys;
    return DefWindowProcW (hwnd, msg, wParam, lParam);
}
}

// Every press takes the mouse, the second press of a double-click (left or right) included, so a release outside the
// editor still reaches it. A cancelled mode (a dialog opening mid-drag) gives the mouse back. An arrow key pressed
// while a control is held stays with the editor rather than moving the host's selection.
bool checkEditorCapture (const clap_plugin_t* plugin, const clap_plugin_gui_t* gui)
{
    HWND host = CreateWindowW (L"STATIC", L"Reverie capture test", WS_POPUP,
                              0, 0, 960, 648, nullptr, nullptr, GetModuleHandleW (nullptr), nullptr);
    if (!host) return false;
    if (!gui->create (plugin, CLAP_WINDOW_API_WIN32, false)) { DestroyWindow (host); return false; }
    clap_window_t parent {};
    parent.api = CLAP_WINDOW_API_WIN32;
    parent.win32 = host;
    bool ok = gui->set_parent (plugin, &parent) && gui->show (plugin);
    HWND panel = GetWindow (host, GW_CHILD);
    ok = ok && panel;
    struct Step { UINT message; WPARAM buttons; bool captured; };
    const Step steps[] = {
        { WM_LBUTTONDOWN, MK_LBUTTON, true }, { WM_LBUTTONUP, 0, false },
        { WM_LBUTTONDBLCLK, MK_LBUTTON, true }, { WM_LBUTTONUP, 0, false },
        { WM_RBUTTONDOWN, MK_RBUTTON, true }, { WM_RBUTTONUP, 0, false },
        { WM_RBUTTONDBLCLK, MK_RBUTTON, true }, { WM_RBUTTONUP, 0, false },
        { WM_LBUTTONDOWN, MK_LBUTTON, true }, { WM_CANCELMODE, MK_LBUTTON, false },
    };
    for (size_t i = 0; ok && i < sizeof (steps) / sizeof (steps[0]); ++i)
    {
        SendMessageW (panel, steps[i].message, steps[i].buttons, MAKELPARAM (4, 644)); // bare art: no control or note
        ok = (GetCapture() == panel) == steps[i].captured;
        if (!ok) std::fprintf (stderr, "capture step %zu: message 0x%04x left capture %s\n", i, steps[i].message,
                               GetCapture() == panel ? "held" : "free");
    }
    // Hold the filter response control with the right button (its menu waits for the release) and press Left.
    const auto previous = SetWindowLongPtrW (host, GWLP_WNDPROC, reinterpret_cast<LONG_PTR> (&countKeys));
    const LPARAM filter = MAKELPARAM (597, 364);
    if (ok)
    {
        // The panel lays out its controls on its first tick, which runs only while the window is shown: off screen.
        SetWindowPos (host, nullptr, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SendMessageW (panel, WM_TIMER, 1, 0);
        SendMessageW (panel, WM_RBUTTONDOWN, MK_RBUTTON, filter);
        SendMessageW (panel, WM_KEYDOWN, VK_LEFT, 0);
        SendMessageW (panel, WM_KEYUP, VK_LEFT, 0);
        ok = forwardedKeys == 0;
        if (!ok) std::fprintf (stderr, "an arrow key pressed while holding a control reached the host window\n");
        SendMessageW (panel, WM_KEYDOWN, VK_ESCAPE, 0); // an Escape with nothing to cancel goes on to the host
        ok = ok && forwardedKeys == 1;
        SendMessageW (panel, WM_RBUTTONUP, 0, filter);
    }
    SetWindowLongPtrW (host, GWLP_WNDPROC, previous);
    if (GetCapture() == panel) ReleaseCapture();
    gui->destroy (plugin);
    DestroyWindow (host);
    return ok;
}
