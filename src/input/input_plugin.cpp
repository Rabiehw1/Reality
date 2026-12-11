// Reality input: N64 controllers from SDL2 game controllers and the keyboard.
//
// Default layout for Xbox-style pads (left stick and D-pad as on the N64):
//   A -> A, X -> B, B -> B, Left trigger -> Z, Left/Right bumper -> L/R,
//   Right stick and Y -> C buttons (Y = C-up), Start -> Start.
// Keyboard (port 1): arrows = stick, X = A, C = B, Z = Z, A/S = L/R,
//   I/J/K/L = C buttons, Enter = Start.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#define M64P_PLUGIN_PROTOTYPES 1
#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_plugin.h"
#include "m64p_types.h"

#ifdef _WIN32
#include <windows.h>
#define GET_PROC(h, n) reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(h), n))
#else
#include <dlfcn.h>
#define GET_PROC(h, n) dlsym(h, n)
#endif

namespace
{
constexpr int kPorts = 4;
void (*g_debug)(void *, int, const char *) = nullptr;
void *g_debug_ctx = nullptr;
CONTROL *g_controls = nullptr;
SDL_GameController *g_pads[kPorts] = {};
int g_pak = PLUGIN_MEMPAK;
float g_deadzone = 0.15f;
BUTTONS g_scripted[kPorts];   // automated tests: buttons forced by the front end
bool g_has_scripted = false;

void log_message(int level, const char *fmt, ...)
{
	char buffer[512];
	va_list args;
	va_start(args, fmt);
	std::vsnprintf(buffer, sizeof(buffer), fmt, args);
	va_end(args);
	if (g_debug)
		g_debug(g_debug_ctx, level, buffer);
}

void open_pads()
{
	if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER))
		SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
	for (auto &p : g_pads)
	{
		if (p && !SDL_GameControllerGetAttached(p))
		{
			SDL_GameControllerClose(p);
			p = nullptr;
		}
	}
	for (int i = 0; i < SDL_NumJoysticks(); i++)
	{
		if (!SDL_IsGameController(i))
			continue;
		SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
		bool open = false;
		for (auto *p : g_pads)
			open |= p && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(p)) == id;
		if (open)
			continue;
		for (int port = 0; port < kPorts; port++)
		{
			if (!g_pads[port])
			{
				g_pads[port] = SDL_GameControllerOpen(i);
				if (g_pads[port])
					log_message(M64MSG_INFO, "input: controller \"%s\" on port %d",
					            SDL_GameControllerName(g_pads[port]), port + 1);
				break;
			}
		}
	}
}

int stick_value(Sint16 raw)
{
	float v = raw / 32767.0f;
	const float m = std::fabs(v);
	if (m < g_deadzone)
		return 0;
	v = std::copysign((m - g_deadzone) / (1.0f - g_deadzone), v);
	// A real N64 stick reaches about +/-80 along each axis.
	return std::clamp(int(std::lround(v * 80.0f)), -80, 80);
}

void read_pad(SDL_GameController *p, BUTTONS &b)
{
	auto btn = [&](SDL_GameControllerButton x) { return SDL_GameControllerGetButton(p, x) != 0; };
	auto axis = [&](SDL_GameControllerAxis x) { return SDL_GameControllerGetAxis(p, x); };
	b.A_BUTTON |= btn(SDL_CONTROLLER_BUTTON_A);
	b.B_BUTTON |= btn(SDL_CONTROLLER_BUTTON_X) || btn(SDL_CONTROLLER_BUTTON_B);
	b.START_BUTTON |= btn(SDL_CONTROLLER_BUTTON_START);
	b.L_TRIG |= btn(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
	b.R_TRIG |= btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) || axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000;
	b.Z_TRIG |= axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000;
	b.U_DPAD |= btn(SDL_CONTROLLER_BUTTON_DPAD_UP);
	b.D_DPAD |= btn(SDL_CONTROLLER_BUTTON_DPAD_DOWN);
	b.L_DPAD |= btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT);
	b.R_DPAD |= btn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
	const Sint16 rx = axis(SDL_CONTROLLER_AXIS_RIGHTX), ry = axis(SDL_CONTROLLER_AXIS_RIGHTY);
	b.U_CBUTTON |= ry < -16000 || btn(SDL_CONTROLLER_BUTTON_Y);
	b.D_CBUTTON |= ry > 16000;
	b.L_CBUTTON |= rx < -16000;
	b.R_CBUTTON |= rx > 16000;
	const int x = stick_value(axis(SDL_CONTROLLER_AXIS_LEFTX));
	const int y = -stick_value(axis(SDL_CONTROLLER_AXIS_LEFTY));
	if (x) b.X_AXIS = x;
	if (y) b.Y_AXIS = y;
}

void read_keyboard(BUTTONS &b)
{
	const Uint8 *k = SDL_GetKeyboardState(nullptr);
	if (!k)
		return;
	b.A_BUTTON |= k[SDL_SCANCODE_X];
	b.B_BUTTON |= k[SDL_SCANCODE_C];
	b.Z_TRIG |= k[SDL_SCANCODE_Z];
	b.L_TRIG |= k[SDL_SCANCODE_A];
	b.R_TRIG |= k[SDL_SCANCODE_S];
	b.START_BUTTON |= k[SDL_SCANCODE_RETURN];
	b.U_CBUTTON |= k[SDL_SCANCODE_I];
	b.D_CBUTTON |= k[SDL_SCANCODE_K];
	b.L_CBUTTON |= k[SDL_SCANCODE_J];
	b.R_CBUTTON |= k[SDL_SCANCODE_L];
	if (k[SDL_SCANCODE_LEFT]) b.X_AXIS = -80;
	if (k[SDL_SCANCODE_RIGHT]) b.X_AXIS = 80;
	if (k[SDL_SCANCODE_UP]) b.Y_AXIS = 80;
	if (k[SDL_SCANCODE_DOWN]) b.Y_AXIS = -80;
}
} // namespace

extern "C" {

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle core, void *ctx, void (*debug)(void *, int, const char *))
{
	g_debug = debug;
	g_debug_ctx = ctx;
	auto ConfigOpenSection = (ptr_ConfigOpenSection)GET_PROC(core, "ConfigOpenSection");
	auto ConfigSetDefaultInt = (ptr_ConfigSetDefaultInt)GET_PROC(core, "ConfigSetDefaultInt");
	auto ConfigSetDefaultFloat = (ptr_ConfigSetDefaultFloat)GET_PROC(core, "ConfigSetDefaultFloat");
	auto ConfigGetParamInt = (ptr_ConfigGetParamInt)GET_PROC(core, "ConfigGetParamInt");
	auto ConfigGetParamFloat = (ptr_ConfigGetParamFloat)GET_PROC(core, "ConfigGetParamFloat");
	m64p_handle section = nullptr;
	if (ConfigOpenSection && ConfigOpenSection("Input-Reality", &section) == M64ERR_SUCCESS)
	{
		ConfigSetDefaultInt(section, "Pak", 1, "Controller accessory: 0 none, 1 Controller Pak (saves)");
		ConfigSetDefaultFloat(section, "Deadzone", 0.15f, "Analog stick deadzone, 0-0.5");
		g_pak = ConfigGetParamInt(section, "Pak") == 0 ? PLUGIN_NONE : PLUGIN_MEMPAK;
		g_deadzone = std::clamp(ConfigGetParamFloat(section, "Deadzone"), 0.0f, 0.5f);
	}
	return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
	for (auto &p : g_pads)
	{
		if (p)
			SDL_GameControllerClose(p);
		p = nullptr;
	}
	return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type *type, int *version, int *api, const char **name, int *caps)
{
	if (type) *type = M64PLUGIN_INPUT;
	if (version) *version = 0x000100;
	if (api) *api = 0x020101;
	if (name) *name = "Reality Input";
	if (caps) *caps = 0;
	return M64ERR_SUCCESS;
}

EXPORT void CALL InitiateControllers(CONTROL_INFO info)
{
	g_controls = info.Controls;
	open_pads();
	for (int i = 0; i < kPorts; i++)
	{
		// Port 1 is always connected (keyboard or pad); others when a pad is there.
		g_controls[i].Present = (i == 0 || g_pads[i]) ? 1 : 0;
		g_controls[i].RawData = 0;
		g_controls[i].Plugin = g_pak;
		g_controls[i].Type = CONT_TYPE_STANDARD;
	}
}

EXPORT void CALL GetKeys(int port, BUTTONS *keys)
{
	keys->Value = 0;
	if (port < 0 || port >= kPorts)
		return;
	if (g_has_scripted)
	{
		*keys = g_scripted[port];
		return;
	}
	if (g_pads[port])
		read_pad(g_pads[port], *keys);
	if (port == 0)
		read_keyboard(*keys);
}

EXPORT int CALL RomOpen(void)
{
	open_pads();
	return 1;
}

EXPORT void CALL RomClosed(void) {}
EXPORT void CALL ControllerCommand(int, unsigned char *) {}
EXPORT void CALL ReadController(int, unsigned char *) {}
EXPORT void CALL SDL_KeyDown(int, int) {}
EXPORT void CALL SDL_KeyUp(int, int) {}

// Reality extension for automated tests: the front end forces a port's buttons.
EXPORT void CALL RealitySetScriptedInput(int port, unsigned int value)
{
	if (port >= 0 && port < kPorts)
	{
		g_scripted[port].Value = value;
		g_has_scripted = true;
	}
}

} // extern "C"
