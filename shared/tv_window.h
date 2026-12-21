// SPDX-License-Identifier: MIT
#pragma once
#include "private_display.h"
#include <SDL.h>
#include <SDL_syswm.h>

namespace private_tv {
// Moonlight may reconnect at another size while the library is behind a
// paused game. Resize on the SDL owner thread without taking keyboard focus.
inline void follow_display(SDL_Window *window) {
    static thread_local Uint64 next = 0;
    const auto now = SDL_GetTicks64();
    if (!window || now < next) return;
    next = now + 150;
    SDL_SysWMinfo wm {};
    SDL_VERSION(&wm.version);
    if (!SDL_GetWindowWMInfo(window, &wm) || wm.subsystem != SDL_SYSWM_WINDOWS) return;
    HWND hwnd = wm.info.win.window;
    RECT bounds {};
    MONITORINFO mi {};
    mi.cbSize = sizeof(mi);
    if (!GetWindowRect(hwnd, &bounds)) return;
    int width = 0, height = 0;
    SDL_GetWindowSize(window, &width, &height);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL), &mi) &&
        EqualRect(&mi.rcMonitor, &bounds) && width == bounds.right-bounds.left &&
        height == bounds.bottom-bounds.top && !(mi.dwFlags & MONITORINFOF_PRIMARY)) return;

    MONITORINFOEXW tv {};
    if (!locate(tv)) return;
    const RECT &r = tv.rcMonitor;
    if (width != r.right-r.left || height != r.bottom-r.top)
        SDL_SetWindowSize(window, r.right-r.left, r.bottom-r.top);
    // SDL_SetWindowSize can clear the Win32 topmost style. Restore it on the visible surface.
    SetWindowPos(hwnd, HWND_TOPMOST, r.left, r.top, r.right-r.left, r.bottom-r.top,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}
}
