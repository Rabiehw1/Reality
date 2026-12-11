// Reality: Nintendo 64 emulator front end.
//
//   reality [options] <game.z64|.n64|.v64|.zip>
//
// Options:
//   --fullscreen            start in full screen
//   --upscale N             internal resolution 1, 2, 4 or 8 (default 1)
//   --config-dir DIR        settings, saves and screenshots (default: %APPDATA%\Reality)
//   --log FILE              also write the log to FILE
//   --verbose               more detail in the log
// Automated testing:
//   --headless              no window and no sound
//   --frames N              stop after N frames
//   --dump DIR              save frames as PNG to DIR
//   --dump-every N          save every Nth frame (default 60)
//   --input f:BUTTONS:len,...  press buttons on port 1 at frame f for len frames
//                           (A B Z S=Start L R U D < > = D-pad, cu cd cl cr = C buttons,
//                            x+NN / x-NN / y+NN / y-NN = stick)
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include <SDL.h>
#include <png.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_types.h"

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
using LibHandle = HMODULE;
static LibHandle open_lib(const std::filesystem::path &p) { return LoadLibraryW(p.wstring().c_str()); }
static void *get_proc(LibHandle h, const char *n) { return reinterpret_cast<void *>(GetProcAddress(h, n)); }
static void close_lib(LibHandle h) { FreeLibrary(h); }
static const char *kLibExt = ".dll";
#else
#include <dlfcn.h>
#include <unistd.h>
using LibHandle = void *;
static LibHandle open_lib(const std::filesystem::path &p) { return dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL); }
static void *get_proc(LibHandle h, const char *n) { return dlsym(h, n); }
static void close_lib(LibHandle h) { dlclose(h); }
static const char *kLibExt = ".so";
#endif

#ifndef REALITY_VERSION
#define REALITY_VERSION "0.0.0"
#endif
#ifndef REALITY_COMMIT
#define REALITY_COMMIT "unknown"
#endif

namespace fs = std::filesystem;

namespace
{
FILE *g_log_file = nullptr;
bool g_verbose = false;

void log_line(const char *prefix, const char *text)
{
	std::fprintf(stderr, "%s%s\n", prefix, text);
	if (g_log_file)
	{
		std::fprintf(g_log_file, "%s%s\n", prefix, text);
		std::fflush(g_log_file);
	}
}

void logf(const char *fmt, ...)
{
	char buffer[2048];
	va_list args;
	va_start(args, fmt);
	std::vsnprintf(buffer, sizeof(buffer), fmt, args);
	va_end(args);
	log_line("", buffer);
}

void debug_callback(void *context, int level, const char *message)
{
	if (level >= M64MSG_VERBOSE && !g_verbose)
		return;
	const char *who = static_cast<const char *>(context);
	char prefix[48];
	const char *kind = level == M64MSG_ERROR ? "error: " : level == M64MSG_WARNING ? "warning: " : "";
	std::snprintf(prefix, sizeof(prefix), "[%s] %s", who, kind);
	log_line(prefix, message);
}

fs::path exe_dir()
{
#ifdef _WIN32
	wchar_t buf[MAX_PATH];
	GetModuleFileNameW(nullptr, buf, MAX_PATH);
	return fs::path(buf).parent_path();
#else
	char buf[4096];
	const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	if (n <= 0)
		return fs::current_path();
	buf[n] = 0;
	return fs::path(buf).parent_path();
#endif
}

fs::path default_config_dir()
{
#ifdef _WIN32
	wchar_t *appdata = nullptr;
	if (SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata) == S_OK)
	{
		fs::path p = fs::path(appdata) / "Reality";
		CoTaskMemFree(appdata);
		return p;
	}
	return exe_dir() / "user";
#else
	const char *xdg = std::getenv("XDG_CONFIG_HOME");
	const char *home = std::getenv("HOME");
	if (xdg && *xdg)
		return fs::path(xdg) / "reality";
	return fs::path(home ? home : ".") / ".config" / "reality";
#endif
}

// Core functions.
ptr_CoreStartup CoreStartup;
ptr_CoreShutdown CoreShutdown;
ptr_CoreAttachPlugin CoreAttachPlugin;
ptr_CoreDetachPlugin CoreDetachPlugin;
ptr_CoreDoCommand CoreDoCommand;
ptr_ConfigOpenSection ConfigOpenSection;
ptr_ConfigSetParameter ConfigSetParameter;
ptr_ConfigSaveFile ConfigSaveFile;
ptr_ConfigSetDefaultBool ConfigSetDefaultBool;

void set_param(const char *section, const char *name, m64p_type type, const void *value)
{
	m64p_handle h = nullptr;
	if (ConfigOpenSection(section, &h) == M64ERR_SUCCESS)
		ConfigSetParameter(h, name, type, value);
}
void set_bool(const char *s, const char *n, bool v) { int i = v ? 1 : 0; set_param(s, n, M64TYPE_BOOL, &i); }
void set_int(const char *s, const char *n, int v) { set_param(s, n, M64TYPE_INT, &v); }
void set_string(const char *s, const char *n, const std::string &v) { set_param(s, n, M64TYPE_STRING, v.c_str()); }

// Automated test options.
struct Press
{
	unsigned frame, length, value;
};
struct TestOptions
{
	bool headless = false;
	unsigned frames = 0;
	fs::path dump_dir;
	unsigned dump_every = 60;
	std::vector<Press> presses;
} g_test;

using ReadScreenFn = void (*)(void *, int *, int *, int);
using ScriptedInputFn = void (*)(int, unsigned int);
ReadScreenFn g_read_screen = nullptr;
ScriptedInputFn g_scripted_input = nullptr;
unsigned g_frame = 0;

unsigned parse_buttons(const std::string &s)
{
	// BUTTONS bit layout from m64p_plugin.h.
	unsigned v = 0;
	size_t i = 0;
	auto take = [&](const char *t) {
		const size_t n = std::strlen(t);
		if (s.compare(i, n, t) == 0)
		{
			i += n;
			return true;
		}
		return false;
	};
	while (i < s.size())
	{
		if (take("cu")) v |= 1u << 11;
		else if (take("cd")) v |= 1u << 10;
		else if (take("cl")) v |= 1u << 9;
		else if (take("cr")) v |= 1u << 8;
		else if (s[i] == 'x' || s[i] == 'y')
		{
			const bool is_x = s[i] == 'x';
			const int value = std::atoi(s.c_str() + i + 1);
			i++;
			while (i < s.size() && (s[i] == '+' || s[i] == '-' || (s[i] >= '0' && s[i] <= '9')))
				i++;
			v |= (unsigned(value) & 0xff) << (is_x ? 16 : 24);
		}
		else
		{
			switch (s[i++])
			{
			case 'A': v |= 1u << 7; break;
			case 'B': v |= 1u << 6; break;
			case 'Z': v |= 1u << 5; break;
			case 'S': v |= 1u << 4; break;
			case 'U': v |= 1u << 3; break;
			case 'D': v |= 1u << 2; break;
			case '<': v |= 1u << 1; break;
			case '>': v |= 1u << 0; break;
			case 'L': v |= 1u << 13; break;
			case 'R': v |= 1u << 12; break;
			default: break;
			}
		}
	}
	return v;
}

bool write_png(const fs::path &path, const std::vector<uint8_t> &rgb_bottom_up, int w, int h)
{
	FILE *f = std::fopen(path.string().c_str(), "wb");
	if (!f)
		return false;
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
	png_infop info = png_create_info_struct(png);
	if (setjmp(png_jmpbuf(png)))
	{
		png_destroy_write_struct(&png, &info);
		std::fclose(f);
		return false;
	}
	png_init_io(png, f);
	png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
	             PNG_FILTER_TYPE_DEFAULT);
	png_write_info(png, info);
	for (int y = 0; y < h; y++)
		png_write_row(png, const_cast<png_bytep>(&rgb_bottom_up[size_t(h - 1 - y) * w * 3]));
	png_write_end(png, nullptr);
	png_destroy_write_struct(&png, &info);
	std::fclose(f);
	return true;
}

// Called by the video plugin at every vertical interrupt; returns 1 to get the picture.
void dump_frame(unsigned frame);
int g_pending_dump = -1;

int vi_hook(unsigned vi)
{
	g_frame = vi + 1;
	// The picture asked for at the previous VI has been read back by now.
	if (g_pending_dump >= 0)
	{
		dump_frame(unsigned(g_pending_dump));
		g_pending_dump = -1;
	}
	if (g_test.frames && vi >= g_test.frames)
	{
		CoreDoCommand(M64CMD_STOP, 0, nullptr);
		return 0;
	}
	if (g_scripted_input)
	{
		unsigned value = 0;
		for (const auto &p : g_test.presses)
			if (vi >= p.frame && vi < p.frame + p.length)
				value |= p.value;
		g_scripted_input(0, value);
	}
	const bool want = !g_test.dump_dir.empty() && vi % g_test.dump_every == 0;
	if (want)
		g_pending_dump = int(vi);
	return want;
}

void dump_frame(unsigned frame)
{
	if (!g_test.dump_dir.empty() && g_read_screen)
	{
		int w = 0, h = 0;
		g_read_screen(nullptr, &w, &h, 1);
		if (w > 0 && h > 0)
		{
			std::vector<uint8_t> rgb(size_t(w) * h * 3);
			g_read_screen(rgb.data(), &w, &h, 1);
			char name[32];
			std::snprintf(name, sizeof(name), "%06u.png", frame);
			write_png(g_test.dump_dir / name, rgb, w, h);
		}
	}
}

bool read_file(const fs::path &p, std::vector<uint8_t> &out)
{
	std::ifstream in(p, std::ios::binary);
	if (!in)
		return false;
	out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return !out.empty();
}

void usage()
{
	std::fprintf(stderr, "usage: reality [--fullscreen] [--upscale N] [--config-dir DIR] [--log FILE] "
	                     "[--headless --frames N --dump DIR --dump-every N --input f:BTN:len,...] game\n");
}
} // namespace

int main(int argc, char **argv)
{
	fs::path rom_path, config_dir = default_config_dir(), log_path;
	bool fullscreen = false;
	int upscale = 1;
	for (int i = 1; i < argc; i++)
	{
		const std::string a = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
		if (a == "--fullscreen") fullscreen = true;
		else if (a == "--upscale") upscale = std::atoi(next().c_str());
		else if (a == "--config-dir") config_dir = next();
		else if (a == "--log") log_path = next();
		else if (a == "--verbose") g_verbose = true;
		else if (a == "--headless") g_test.headless = true;
		else if (a == "--frames") g_test.frames = unsigned(std::atoi(next().c_str()));
		else if (a == "--dump") g_test.dump_dir = next();
		else if (a == "--dump-every") g_test.dump_every = std::max(1, std::atoi(next().c_str()));
		else if (a == "--input")
		{
			const std::string v = next();
			size_t pos = 0;
			while (pos < v.size())
			{
				size_t end = v.find(',', pos);
				if (end == std::string::npos)
					end = v.size();
				const std::string item = v.substr(pos, end - pos);
				const size_t c1 = item.find(':'), c2 = item.rfind(':');
				if (c1 != std::string::npos && c2 != c1)
					g_test.presses.push_back({unsigned(std::stoul(item.substr(0, c1))),
					                          unsigned(std::stoul(item.substr(c2 + 1))),
					                          parse_buttons(item.substr(c1 + 1, c2 - c1 - 1))});
				pos = end + 1;
			}
		}
		else if (a == "--help" || a == "-h")
		{
			usage();
			return 0;
		}
		else if (!a.empty() && a[0] == '-')
		{
			std::fprintf(stderr, "unknown option %s\n", a.c_str());
			usage();
			return 1;
		}
		else
			rom_path = a;
	}
	if (rom_path.empty())
	{
		usage();
		return 1;
	}

	std::error_code ec;
	fs::create_directories(config_dir, ec);
	if (log_path.empty())
		log_path = config_dir / "reality.log";
	g_log_file = std::fopen(log_path.string().c_str(), "w");
	logf("Reality %s (%s)", REALITY_VERSION, REALITY_COMMIT);
	logf("game: %s", rom_path.string().c_str());

	if (!g_test.headless && SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO) != 0)
		logf("error: SDL: %s", SDL_GetError());
	if (g_test.headless)
		SDL_Init(SDL_INIT_GAMECONTROLLER);

	const fs::path dir = exe_dir();
	auto lib = [&](const char *name) { return dir / (std::string(name) + kLibExt); };
	LibHandle core = open_lib(lib("reality-core"));
	if (!core)
	{
		logf("error: could not load %s", lib("reality-core").string().c_str());
		return 2;
	}
	CoreStartup = (ptr_CoreStartup)get_proc(core, "CoreStartup");
	CoreShutdown = (ptr_CoreShutdown)get_proc(core, "CoreShutdown");
	CoreAttachPlugin = (ptr_CoreAttachPlugin)get_proc(core, "CoreAttachPlugin");
	CoreDetachPlugin = (ptr_CoreDetachPlugin)get_proc(core, "CoreDetachPlugin");
	CoreDoCommand = (ptr_CoreDoCommand)get_proc(core, "CoreDoCommand");
	ConfigOpenSection = (ptr_ConfigOpenSection)get_proc(core, "ConfigOpenSection");
	ConfigSetParameter = (ptr_ConfigSetParameter)get_proc(core, "ConfigSetParameter");
	ConfigSaveFile = (ptr_ConfigSaveFile)get_proc(core, "ConfigSaveFile");
	ConfigSetDefaultBool = (ptr_ConfigSetDefaultBool)get_proc(core, "ConfigSetDefaultBool");

	// Data files (ROM database with per-game settings, cheats) ship next to the program.
	const fs::path data_dir = dir / "data";
	static const char kCore[] = "core";
	if (CoreStartup(0x020106, config_dir.string().c_str(), data_dir.string().c_str(), const_cast<char *>(kCore),
	                debug_callback, nullptr, nullptr) != M64ERR_SUCCESS)
	{
		logf("error: the emulation core did not start");
		return 2;
	}

	// Core settings: dynamic recompiler, saves and screenshots under the config folder.
	set_int("Core", "R4300Emulator", 2);
	set_bool("Core", "OnScreenDisplay", false);
	set_string("Core", "SaveStatePath", (config_dir / "states").string() + "/");
	set_string("Core", "SaveSRAMPath", (config_dir / "saves").string() + "/");
	set_string("Core", "ScreenshotPath", (config_dir / "screenshots").string() + "/");
	fs::create_directories(config_dir / "states", ec);
	fs::create_directories(config_dir / "saves", ec);
	fs::create_directories(config_dir / "screenshots", ec);

	// Load plugins (their startup registers their settings with defaults).
	struct Plugin
	{
		const char *file;
		const char *tag;
		m64p_plugin_type type;
		LibHandle handle = nullptr;
	};
	Plugin plugins[] = {
	    {"reality-video", "video", M64PLUGIN_GFX},
	    {"reality-audio", "audio", M64PLUGIN_AUDIO},
	    {"reality-input", "input", M64PLUGIN_INPUT},
	    {"reality-rsp", "rsp", M64PLUGIN_RSP},
	};
	for (auto &p : plugins)
	{
		p.handle = open_lib(lib(p.file));
		auto startup = p.handle ? (ptr_PluginStartup)get_proc(p.handle, "PluginStartup") : nullptr;
		if (!startup || startup(core, const_cast<char *>(p.tag), debug_callback) != M64ERR_SUCCESS)
		{
			logf("error: could not load %s", lib(p.file).string().c_str());
			return 2;
		}
	}

	set_bool("Video-Reality", "Headless", g_test.headless);
	set_bool("Video-Reality", "Fullscreen", fullscreen);
	set_int("Video-Reality", "Upscale", upscale);
	set_bool("Audio-Reality", "Silent", g_test.headless);
	if (!g_test.headless)
		ConfigSaveFile();

	std::vector<uint8_t> rom;
	if (!read_file(rom_path, rom))
	{
		logf("error: could not read %s", rom_path.string().c_str());
		return 3;
	}
	if (CoreDoCommand(M64CMD_ROM_OPEN, int(rom.size()), rom.data()) != M64ERR_SUCCESS)
	{
		logf("error: this file is not an N64 game the core can open");
		return 3;
	}
	m64p_rom_settings settings = {};
	if (CoreDoCommand(M64CMD_ROM_GET_SETTINGS, sizeof(settings), &settings) == M64ERR_SUCCESS)
		logf("title: %s (%s), save type %d", settings.goodname, settings.MD5, settings.savetype);

	for (auto &p : plugins)
	{
		if (CoreAttachPlugin(p.type, p.handle) != M64ERR_SUCCESS)
		{
			logf("error: could not attach the %s plugin", p.tag);
			CoreDoCommand(M64CMD_ROM_CLOSE, 0, nullptr);
			return 4;
		}
	}

	if (g_test.headless || !g_test.dump_dir.empty() || g_test.frames || !g_test.presses.empty())
	{
		if (!g_test.dump_dir.empty())
			fs::create_directories(g_test.dump_dir, ec);
		g_read_screen = (ReadScreenFn)get_proc(plugins[0].handle, "ReadScreen2");
		if (!g_test.presses.empty())
			g_scripted_input = (ScriptedInputFn)get_proc(plugins[2].handle, "RealitySetScriptedInput");
		using SetHookFn = void (*)(int (*)(unsigned));
		if (auto set_hook = (SetHookFn)get_proc(plugins[0].handle, "RealitySetVIHook"))
			set_hook(&vi_hook);
		if (g_test.headless)
		{
			int off = 0;
			CoreDoCommand(M64CMD_CORE_STATE_SET, M64CORE_SPEED_LIMITER, &off);
		}
	}

	logf("running");
	const m64p_error run = CoreDoCommand(M64CMD_EXECUTE, 0, nullptr);
	logf("stopped (%d) after %u frames", int(run), g_frame);

	for (auto &p : plugins)
		CoreDetachPlugin(p.type);
	CoreDoCommand(M64CMD_ROM_CLOSE, 0, nullptr);
	for (auto &p : plugins)
	{
		auto shutdown = (ptr_PluginShutdown)get_proc(p.handle, "PluginShutdown");
		if (shutdown)
			shutdown();
		close_lib(p.handle);
	}
	CoreShutdown();
	close_lib(core);
	SDL_Quit();
	if (g_log_file)
		std::fclose(g_log_file);
	return run == M64ERR_SUCCESS ? 0 : 5;
}
