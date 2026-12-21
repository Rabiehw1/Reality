// Reality input: N64 controllers from SDL2 game controllers and the keyboard.
//
// Each port's buttons are set in [Input-Reality-PortN] (Arcadia edits them); the
// left stick is the N64 stick and the right stick always works as the C buttons.
// Default layout for Xbox-style pads: A -> A, X -> B, Left trigger -> Z,
//   Left/Right bumper -> L/R, Y -> C-up, Start -> Start, D-pad -> D-pad.
// Paks per port in [Input-Reality] PortN: auto picks the Rumble Pak for games
// that use it (from the ROM database) and the Controller Pak otherwise.
// Hotkeys: Back + LB / RB saves / loads the state. Guide, Escape or Back + Start opens the
// game menu (in the video plugin).
// Keyboard (port 1): arrows = stick, X = A, C = B, Z = Z, A/S = L/R,
//   I/J/K/L = C buttons, Enter = Start.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include <SDL.h>
#include "../../shared/tv_pad.h"
#include "../startup_gate.h"

#include "voice_recognition.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#define M64P_PLUGIN_PROTOTYPES 1
#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_plugin.h"
#include "m64p_types.h"

#include <windows.h>
#define GET_PROC(h, n) reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(h), n))

namespace
{
constexpr int kPorts = 4;
void (*g_debug)(void *, int, const char *) = nullptr;
void *g_debug_ctx = nullptr;
ptr_CoreDoCommand g_core_command = nullptr;
ptr_ConfigOpenSection g_open_section = nullptr;
ptr_ConfigGetParamString g_get_string = nullptr;
ptr_ConfigGetParamFloat g_get_float = nullptr;
ptr_ConfigGetParameter g_get_parameter = nullptr; // no error message when a setting is missing
ptr_ConfigGetParamBool g_get_bool = nullptr;
ptr_ConfigSetDefaultString g_default_string = nullptr;
ptr_ConfigSetDefaultFloat g_default_float = nullptr;
CONTROL *g_controls = nullptr;
SDL_GameController *g_pads[kPorts] = {};
float g_deadzone = 0.15f;
BUTTONS g_scripted[kPorts];   // automated tests: buttons forced by the front end
bool g_has_scripted = false;

// N64 controls a pad button (or trigger) can be bound to, in config key order.
enum Action { A, B, Z, Start, L, R, DUp, DDown, DLeft, DRight, CUp, CDown, CLeft, CRight, kActions };
constexpr const char *kActionKeys[kActions] = {"A", "B", "Z", "Start", "L", "R", "DUp", "DDown", "DLeft", "DRight",
                                               "CUp", "CDown", "CLeft", "CRight"};
// Defaults use SDL's controller names: Xbox-style layout, N64 B on X (left of A).
constexpr const char *kActionDefaults[kActions] = {"a", "x", "lefttrigger", "start", "leftshoulder", "rightshoulder",
                                                   "dpup", "dpdown", "dpleft", "dpright", "y", "none", "none", "none"};

// A binding: a controller button, a trigger, or nothing.
struct Binding
{
	int button = SDL_CONTROLLER_BUTTON_INVALID;
	int axis = SDL_CONTROLLER_AXIS_INVALID;
};
Binding g_bind[kPorts][kActions];

enum class Port { Auto, ControllerPak, RumblePak, NoPak, Disconnected };
Port g_port[kPorts] = {};
bool g_game_has_rumble = false;
bool g_game_uses_controller_pak = false;
bool g_voice_recognition = false;
bool g_voice_error_logged = false;
bool g_rumbling[kPorts] = {};
bool g_shortcut_armed[kPorts] = {true, true, true, true};
std::atomic<bool> g_pads_changed{false};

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

Binding parse_binding(const char *name)
{
	Binding b;
	if (!name || !*name || !std::strcmp(name, "none"))
		return b;
	b.button = SDL_GameControllerGetButtonFromString(name);
	if (b.button == SDL_CONTROLLER_BUTTON_GUIDE)
		return {}; // Reserved for the game menu, including in hand-edited profiles.
	if (b.button == SDL_CONTROLLER_BUTTON_INVALID)
	{
		const int axis = SDL_GameControllerGetAxisFromString(name);
		if (axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
			b.axis = axis;
		else
			log_message(M64MSG_WARNING, "input: unknown control \"%s\" in a binding", name);
	}
	return b;
}

Port parse_port(const char *v)
{
	if (!v) return Port::Auto;
	if (!std::strcmp(v, "controller-pak")) return Port::ControllerPak;
	if (!std::strcmp(v, "rumble-pak")) return Port::RumblePak;
	if (!std::strcmp(v, "no-pak")) return Port::NoPak;
	if (!std::strcmp(v, "disconnected")) return Port::Disconnected;
	return Port::Auto;
}

// Registers defaults and reads the settings; called at startup and when a game starts.
void load_settings()
{
	if (!g_open_section)
		return;
	m64p_handle section = nullptr;
	if (g_open_section("Input-Reality", &section) == M64ERR_SUCCESS)
	{
		g_default_float(section, "Deadzone", 0.15f, "Analog stick deadzone, 0-0.5");
		for (int i = 0; i < kPorts; i++)
		{
			const std::string key = "Port" + std::to_string(i + 1);
			g_default_string(section, key.c_str(), "auto",
			                 "auto (Rumble Pak for games that use it, else Controller Pak), controller-pak, "
			                 "rumble-pak, no-pak or disconnected");
			g_port[i] = parse_port(g_get_string(section, key.c_str()));
		}
		g_deadzone = std::clamp(g_get_float(section, "Deadzone"), 0.0f, 0.5f);
	}
	for (int i = 0; i < kPorts; i++)
	{
		const std::string name = "Input-Reality-Port" + std::to_string(i + 1);
		if (g_open_section(name.c_str(), &section) != M64ERR_SUCCESS)
			continue;
		for (int a = 0; a < kActions; a++)
		{
			g_default_string(section, kActionKeys[a], kActionDefaults[a],
			                 "SDL controller button or trigger (a, b, x, y, start, leftshoulder, rightshoulder, "
			                 "lefttrigger, righttrigger, dpup, ...) or none");
			g_bind[i][a] = parse_binding(g_get_string(section, kActionKeys[a]));
		}
	}
}

// SDL may call an event watch from another thread. Only the emulation
// thread, including its paused menu loop, owns the controller handles.
int SDLCALL controller_change(void *, SDL_Event *event)
{
	if (event->type == SDL_CONTROLLERDEVICEADDED || event->type == SDL_CONTROLLERDEVICEREMOVED)
		g_pads_changed.store(true);
	return 1;
}

void open_pads()
{
	if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER))
		SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
	for (int port = 0; port < kPorts; ++port)
	{
		auto &p = g_pads[port];
		if (p && !SDL_GameControllerGetAttached(p))
		{
			SDL_GameControllerClose(p);
			p = nullptr;
			g_rumbling[port] = false;
			g_shortcut_armed[port] = true;
		}
	}
	for (int i = 0; i < SDL_NumJoysticks(); i++)
	{
		if (!SDL_IsGameController(i) || !tv_pad::allow(i))
			continue;
		SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
		bool open = false;
		for (auto *p : g_pads)
			open |= p && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(p)) == id;
		if (open)
			continue;
		for (int port = 0; port < kPorts; port++)
		{
			if (!g_pads[port] && g_port[port] != Port::Disconnected && !(port == 3 && g_voice_recognition))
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

bool held(SDL_GameController *p, const Binding &b)
{
	if (b.button != SDL_CONTROLLER_BUTTON_INVALID)
		return SDL_GameControllerGetButton(p, SDL_GameControllerButton(b.button)) != 0;
	if (b.axis != SDL_CONTROLLER_AXIS_INVALID)
		return SDL_GameControllerGetAxis(p, SDL_GameControllerAxis(b.axis)) > 16000;
	return false;
}

// Back + left/right bumper saves/loads the state (Back + Start opens the game menu,
// which the video plugin handles). While Back is held the pad sends nothing to the game.
bool hotkeys(int port, SDL_GameController *p)
{
	auto &armed = g_shortcut_armed[port];
	if (!SDL_GameControllerGetButton(p, SDL_CONTROLLER_BUTTON_BACK))
	{
		armed = true;
		return false;
	}
	auto btn = [&](SDL_GameControllerButton x) { return SDL_GameControllerGetButton(p, x) != 0; };
	const bool start = btn(SDL_CONTROLLER_BUTTON_START), lb = btn(SDL_CONTROLLER_BUTTON_LEFTSHOULDER),
	           rb = btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
	if (armed && g_core_command && !start && (lb || rb))
	{
		armed = false;
		if (lb)
			g_core_command(M64CMD_STATE_SAVE, 0, nullptr);
		else
			g_core_command(M64CMD_STATE_LOAD, 0, nullptr);
	}
	else if (!start && !lb && !rb)
		armed = true;
	return true;
}

void read_pad(int port, SDL_GameController *p, BUTTONS &b)
{
	if (hotkeys(port, p))
		return;
	const Binding *k = g_bind[port];
	b.A_BUTTON |= held(p, k[A]);
	b.B_BUTTON |= held(p, k[B]);
	b.Z_TRIG |= held(p, k[Z]);
	b.START_BUTTON |= held(p, k[Start]);
	b.L_TRIG |= held(p, k[L]);
	b.R_TRIG |= held(p, k[R]);
	b.U_DPAD |= held(p, k[DUp]);
	b.D_DPAD |= held(p, k[DDown]);
	b.L_DPAD |= held(p, k[DLeft]);
	b.R_DPAD |= held(p, k[DRight]);
	// The right stick always works as the C buttons, as well as any bound buttons.
	auto axis = [&](SDL_GameControllerAxis x) { return SDL_GameControllerGetAxis(p, x); };
	const Sint16 rx = axis(SDL_CONTROLLER_AXIS_RIGHTX), ry = axis(SDL_CONTROLLER_AXIS_RIGHTY);
	b.U_CBUTTON |= ry < -16000 || held(p, k[CUp]);
	b.D_CBUTTON |= ry > 16000 || held(p, k[CDown]);
	b.L_CBUTTON |= rx < -16000 || held(p, k[CLeft]);
	b.R_CBUTTON |= rx > 16000 || held(p, k[CRight]);
	const int x = stick_value(axis(SDL_CONTROLLER_AXIS_LEFTX));
	const int y = -stick_value(axis(SDL_CONTROLLER_AXIS_LEFTY));
	if (x) b.X_AXIS = x;
	if (y) b.Y_AXIS = y;
}

int pak_for(int port)
{
	switch (g_port[port])
	{
	case Port::ControllerPak: return PLUGIN_MEMPAK;
	case Port::RumblePak: return PLUGIN_RUMBLE_PAK;
	case Port::NoPak: return PLUGIN_NONE;
	default: return g_game_has_rumble && !g_game_uses_controller_pak ? PLUGIN_RUMBLE_PAK : PLUGIN_MEMPAK;
	}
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

static StartupGate *boot = nullptr;

extern "C" {

EXPORT void CALL RealitySetStartupGate(StartupGate *gate)
{
	boot = gate;
}

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle core, void *ctx, void (*debug)(void *, int, const char *))
{
	g_debug = debug;
	g_debug_ctx = ctx;
	g_core_command = (ptr_CoreDoCommand)GET_PROC(core, "CoreDoCommand");
	g_open_section = (ptr_ConfigOpenSection)GET_PROC(core, "ConfigOpenSection");
	g_get_string = (ptr_ConfigGetParamString)GET_PROC(core, "ConfigGetParamString");
	g_get_float = (ptr_ConfigGetParamFloat)GET_PROC(core, "ConfigGetParamFloat");
	g_get_bool = (ptr_ConfigGetParamBool)GET_PROC(core, "ConfigGetParamBool");
	g_default_string = (ptr_ConfigSetDefaultString)GET_PROC(core, "ConfigSetDefaultString");
	g_default_float = (ptr_ConfigSetDefaultFloat)GET_PROC(core, "ConfigSetDefaultFloat");
	g_get_parameter = (ptr_ConfigGetParameter)GET_PROC(core, "ConfigGetParameter");
	if (!g_open_section || !g_get_string || !g_get_float || !g_get_bool || !g_default_string || !g_default_float)
		return M64ERR_INCOMPATIBLE;
	load_settings();
	SDL_AddEventWatch(controller_change, nullptr);
	return M64ERR_SUCCESS;
}

EXPORT void CALL RealityRefreshControllers(void)
{
	if (g_pads_changed.exchange(false))
		open_pads();
}

EXPORT m64p_error CALL PluginShutdown(void)
{
	SDL_DelEventWatch(controller_change, nullptr);
	g_pads_changed.store(false);
	for (auto &p : g_pads)
	{
		if (p)
			SDL_GameControllerClose(p);
		p = nullptr;
	}
	g_open_section = nullptr;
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
	load_settings();
	m64p_handle section = nullptr;
	g_game_has_rumble = false;
	g_game_uses_controller_pak = false;
	g_voice_recognition = false;
	g_voice_error_logged = false;
	if (g_open_section("Reality-Session", &section) == M64ERR_SUCCESS)
	{
		g_game_has_rumble = g_get_bool(section, "GameHasRumble") != 0;
		g_game_uses_controller_pak = g_get_bool(section, "GameUsesControllerPak") != 0;
		g_voice_recognition = g_port[3] == Port::Auto && g_get_bool(section, "GameUsesVoiceRecognition") != 0;
		voice_recognition::allow_test_audio(g_get_bool(section, "VoiceTestAudio") != 0);
	}
	open_pads();
	for (int i = 0; i < kPorts; i++)
	{
		if (i == 3 && g_voice_recognition)
		{
			g_controls[i].Present = 1;
			g_controls[i].RawData = 0;
			g_controls[i].Plugin = PLUGIN_NONE;
			g_controls[i].Type = CONT_TYPE_VRU;
			log_message(M64MSG_INFO, "input: port 4 has a Voice Recognition Unit");
			continue;
		}
		// Port 1 is always connected (keyboard or pad); others when a pad is there.
		const bool present = g_port[i] != Port::Disconnected && (i == 0 || g_pads[i]);
		g_controls[i].Present = present ? 1 : 0;
		g_controls[i].RawData = 0;
		g_controls[i].Plugin = pak_for(i);
		g_controls[i].Type = CONT_TYPE_STANDARD;
		if (present)
			log_message(M64MSG_INFO, "input: port %d has %s", i + 1,
			            g_controls[i].Plugin == PLUGIN_RUMBLE_PAK ? "a Rumble Pak"
			            : g_controls[i].Plugin == PLUGIN_MEMPAK  ? "a Controller Pak"
			                                                     : "no pak");
	}
}

EXPORT void CALL GetKeys(int port, BUTTONS *keys)
{
	keys->Value = 0;
	if (boot && boot->active) return;
	if (port < 0 || port >= kPorts)
		return;
	// The game menu's Settings page bumps this when controller settings change.
	if (port == 0 && g_open_section)
	{
		static int seen = 0;
		m64p_handle session = nullptr;
		if (g_open_section("Reality-Session", &session) == M64ERR_SUCCESS)
		{
			int version = 0;
			if (g_get_parameter && g_get_parameter(session, "InputSettingsVersion", M64TYPE_INT, &version,
			                                       sizeof(version)) == M64ERR_SUCCESS &&
			    version != seen)
			{
				seen = version;
				load_settings();
			}
		}
	}
	if (port == 3 && g_voice_recognition)
	{
		BUTTONS primary{};
		GetKeys(0, &primary);
		keys->Z_TRIG = voice_recognition::is_speaking(primary.Z_TRIG != 0) ? 1 : 0;
		return;
	}
	if (g_has_scripted)
	{
		*keys = g_scripted[port];
		return;
	}
	if (g_pads[port])
		read_pad(port, g_pads[port], *keys);
	if (port == 0 && !tv_pad::private_session())
		read_keyboard(*keys);
}

EXPORT int CALL RomOpen(void)
{
	open_pads();
	return 1;
}

EXPORT void CALL RomClosed(void)
{
	voice_recognition::close();
	for (int i = 0; i < kPorts; i++)
		if (g_pads[i] && g_rumbling[i])
		{
			SDL_GameControllerRumble(g_pads[i], 0, 0, 0);
			g_rumbling[i] = false;
		}
}

// The core sends Rumble Pak writes here: a pak write (0x03) to 0xC000 with the motor state.
EXPORT void CALL ControllerCommand(int port, unsigned char *cmd)
{
	if (boot && boot->active) return;
	if (port < 0 || port >= kPorts || !cmd || !g_pads[port] || cmd[2] != 0x03 || cmd[3] < 0xc0)
		return;
	const bool on = cmd[5] != 0;
	if (on == g_rumbling[port])
		return;
	g_rumbling[port] = on;
	// A long duration: the game turns the motor off itself.
	SDL_GameControllerRumble(g_pads[port], on ? 0xc000 : 0, on ? 0xc000 : 0, on ? 5000 : 0);
}
EXPORT void CALL ClearVRUWords(uint8_t count)
{
	voice_recognition::clear_words(count);
}

EXPORT void CALL SendVRUWord(uint16_t length, uint16_t *word, uint8_t japanese)
{
	voice_recognition::add_word(length, word, japanese != 0);
}

EXPORT void CALL SetMicState(int state)
{
	if (!voice_recognition::set_mic(state != 0) && !g_voice_error_logged)
	{
		log_message(M64MSG_WARNING, "VRU cannot arm Windows speech recognition for this dictionary");
		g_voice_error_logged = true;
	}
}

EXPORT void CALL ReadVRUResults(uint16_t *flags, uint16_t *count, uint16_t *mic_level,
                                uint16_t *voice_level, uint16_t *length, uint16_t *matches)
{
	uint16_t match = 0;
	const bool found = voice_recognition::read_match(match);
	*flags = found ? 0 : 0x4000;
	*count = found ? 1 : 0;
	*mic_level = *voice_level = found ? 0x0a00 : 0;
	*length = found ? 0x0400 : 0;
	for (int i = 0; i < 10; i += 2)
	{
		matches[i] = 0x7fff;
		matches[i + 1] = 0;
	}
	if (found)
	{
		matches[0] = match;
		log_message(M64MSG_INFO, "VRU recognized dictionary word %u", static_cast<unsigned>(match));
	}
}

EXPORT void CALL SetVRUWordMask(uint8_t, uint8_t *) {}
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
