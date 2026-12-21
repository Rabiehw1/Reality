// SPDX-License-Identifier: MIT
#pragma once
#include <SDL.h>
#ifdef _WIN32
#include <windows.h>
#include <cfgmgr32.h>
#include <string>
#include <algorithm>

namespace tv_pad {
// Index, display name and USB vendor/product are shared with physical pads.
// Accept only an SDL HID path parented by the virtual bus, never "first available".
inline bool virtual_pad(int index) {
    const char *path = SDL_JoystickPathForIndex(index);
    if (!path || _strnicmp(path, "\\\\?\\HID#", 8)) return false;
    std::string id(path + 4);
    auto end = id.find("#{");
    if (end == std::string::npos) return false;
    id.resize(end);
    std::replace(id.begin(), id.end(), '#', '\\');
    static auto lib = LoadLibraryExW(L"cfgmgr32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static auto locate = reinterpret_cast<decltype(&CM_Locate_DevNodeA)>(GetProcAddress(lib,"CM_Locate_DevNodeA"));
    static auto parent = reinterpret_cast<decltype(&CM_Get_Parent)>(GetProcAddress(lib,"CM_Get_Parent"));
    static auto prop = reinterpret_cast<decltype(&CM_Get_DevNode_Registry_PropertyA)>(GetProcAddress(lib,"CM_Get_DevNode_Registry_PropertyA"));
    DEVINST dev;
    if (!locate || !parent || !prop || locate(&dev, id.data(), 0) != CR_SUCCESS) return false;
    for (int i = 0; i < 6; ++i) {
        char ids[4098]{};
        ULONG size = sizeof(ids) - 2, type = 0;
        if (prop(dev, CM_DRP_HARDWAREID, &type, ids, &size, 0) == CR_SUCCESS && type == REG_MULTI_SZ)
            for (auto p = ids; *p; p += strlen(p) + 1)
                if (!_stricmp(p, "Nefarius\\ViGEmBus\\Gen1") || !_stricmp(p,"ROOT\\ViGEmBus")) return true;
        DEVINST up;
        if (parent(&up, dev, 0) != CR_SUCCESS) break;
        dev = up;
    }
    return false;
}
inline bool private_session() { return GetEnvironmentVariableW(L"ARCADIA_PRIVATE_TV", nullptr, 0) != 0; }
inline bool allow(int index) {
    if (!private_session()) return true;
    static thread_local SDL_JoystickID selected = -1;
    auto id = SDL_JoystickGetDeviceInstanceID(index);
    if (id < 0) return false;
    if (id == selected) return true;
    if (selected >= 0 && SDL_GameControllerFromInstanceID(selected)) return false;
    if (!virtual_pad(index)) return false;
    selected = id;
    return true;
}
inline bool event_allowed(SDL_JoystickID id) {
    if (!private_session()) return true;
    for (int i=0; i<SDL_NumJoysticks(); ++i)
        if (SDL_JoystickGetDeviceInstanceID(i)==id) return allow(i);
    return false;
}
}
#else
namespace tv_pad {
inline bool private_session(){ return false; }
inline bool allow(int){ return true; }
inline bool event_allowed(SDL_JoystickID){ return true; }
}
#endif
