// Windows-only DLL regression. All test pads exist solely inside this SDL process.
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <windows.h>
#include "m64p_common.h"
#include "m64p_frontend.h"
#include "m64p_plugin.h"
#include <cstdio>
#include <filesystem>
#include <stdexcept>

#define REQUIRE(test) do { if (!(test)) throw std::runtime_error(#test); } while (false)

template<class T>
static T load(HMODULE module, const char *name)
{
	auto fn = reinterpret_cast<T>(GetProcAddress(module, name));
	if (!fn) throw std::runtime_error(name);
	return fn;
}

static SDL_JoystickID add_pad()
{
	const int index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 21, 0);
	REQUIRE(index >= 0);
	SDL_PumpEvents();
	return SDL_JoystickGetDeviceInstanceID(index);
}

static void press(SDL_JoystickID id, SDL_GameControllerButton button, bool down)
{
	auto *pad = SDL_GameControllerFromInstanceID(id);
	REQUIRE(pad);
	REQUIRE(!SDL_JoystickSetVirtualButton(SDL_GameControllerGetJoystick(pad), int(button), down));
	SDL_PumpEvents();
	REQUIRE(bool(SDL_GameControllerGetButton(pad, button)) == down);
}

static void exercise(HMODULE plugin)
{
	const auto initiate = load<ptr_InitiateControllers>(plugin, "InitiateControllers");
	const auto read = load<ptr_GetKeys>(plugin, "GetKeys");
	const auto refresh = load<void (CALL *)()>(plugin, "RealityRefreshControllers");
	auto keys = [&](int port) {
		BUTTONS b{};
		read(port, &b);
		return b;
	};
	const auto p1 = add_pad();
	const auto p2 = add_pad();
	CONTROL ports[4]{};
	initiate(CONTROL_INFO{ports});
	refresh();
	REQUIRE(ports[0].Present && ports[1].Present);
	press(p1, SDL_CONTROLLER_BUTTON_A, true);
	press(p2, SDL_CONTROLLER_BUTTON_X, true);
	REQUIRE(keys(0).A_BUTTON && !keys(0).B_BUTTON);
	REQUIRE(keys(1).B_BUTTON && !keys(1).A_BUTTON);
	REQUIRE(SDL_JoystickDetachVirtual(0) == 0);
	SDL_PumpEvents();
	refresh();
	REQUIRE(!keys(0).A_BUTTON && keys(1).B_BUTTON);
	const auto replacement = add_pad();
	// No GetKeys call while paused. The menu must already see the replacement.
	refresh();
	press(replacement, SDL_CONTROLLER_BUTTON_A, true);
	REQUIRE(keys(0).A_BUTTON && !keys(0).B_BUTTON);
	REQUIRE(keys(1).B_BUTTON && !keys(1).A_BUTTON);
	press(replacement, SDL_CONTROLLER_BUTTON_A, false);
	REQUIRE(!keys(0).A_BUTTON && keys(1).B_BUTTON);
}

int main()
{
	namespace fs = std::filesystem;
	SDL_SetMainReady();
	// Restrict this test's SDL instance to the virtual backend, even on a
	// workstation where the player has a controller plugged in.
	for (const char *driver : {SDL_HINT_XINPUT_ENABLED, SDL_HINT_DIRECTINPUT_ENABLED,
	                           SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_RAWINPUT, SDL_HINT_JOYSTICK_WGI})
		SDL_SetHintWithPriority(driver, "0", SDL_HINT_OVERRIDE);
	SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	HMODULE core = nullptr, input = nullptr;
	ptr_CoreShutdown stop = nullptr;
	ptr_PluginShutdown unload = nullptr;
	int result = 1;
	try
	{
		REQUIRE(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) == 0);
		REQUIRE(SDL_NumJoysticks() == 0); // isolated run, no physical inputs
		const auto profile = fs::temp_directory_path() / ("Reality-tv-pads-" + std::to_string(GetCurrentProcessId()));
		REQUIRE(fs::create_directory(profile));
		core = LoadLibraryW(L"reality-core.dll");
		input = LoadLibraryW(L"reality-input.dll");
		REQUIRE(core && input);
		const auto start = load<ptr_CoreStartup>(core, "CoreStartup");
		const auto init = load<ptr_PluginStartup>(input, "PluginStartup");
		REQUIRE(start(0x020106, profile.u8string().c_str(), "data", nullptr, nullptr, nullptr, nullptr) == M64ERR_SUCCESS);
		stop = load<ptr_CoreShutdown>(core, "CoreShutdown");
		REQUIRE(init(core, nullptr, nullptr) == M64ERR_SUCCESS);
		unload = load<ptr_PluginShutdown>(input, "PluginShutdown");
		exercise(input);
		std::puts("Passed P1 hotplug, paused menu input and P2 continuity");
		result = 0;
	}
	catch (const std::exception &e)
	{
		std::fprintf(stderr, "Failed %s (%s)\n", e.what(), SDL_GetError());
	}
	if (unload) unload();
	if (stop) stop();
	SDL_Quit();
	if (input) FreeLibrary(input);
	if (core) FreeLibrary(core);
	return result;
}
