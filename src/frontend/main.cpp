// Reality: Nintendo 64 emulator front end.
//
//   reality [options] <game.z64|.n64|.v64|.zip>
//
// Options:
//   --fullscreen / --windowed   override the saved full-screen setting for this run
//   --upscale N             internal resolution 1, 2, 4 or 8 for this run
// Settings are kept in <config>/reality.cfg: [Video-Reality], [Audio-Reality],
// [Input-Reality] (ports and paks) and [Input-Reality-Port1..4] (buttons).
//   --config-dir DIR        settings, saves and screenshots (default: %APPDATA%\Reality)
//   --log FILE              also write the log to FILE
// Launcher conventions (Arcadia):
//   -config_path DIR        same as --config-dir
//   -logs_path DIR          write reality.log (previous run kept as reality.prev.log)
//                           and last-session.json there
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
#include "../../shared/tv_pad.h"
#include "../startup_gate.h"
#include <png.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <mutex>
#include <process.h>
#include <io.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_types.h"

#include <windows.h>
#include <shlobj.h>
#include <dbghelp.h>
using LibHandle = HMODULE;
static LibHandle open_lib(const std::filesystem::path &p) { return LoadLibraryW(p.wstring().c_str()); }
static void *get_proc(LibHandle h, const char *n) { return reinterpret_cast<void *>(GetProcAddress(h, n)); }
static void close_lib(LibHandle h) { FreeLibrary(h); }
static const char *kLibExt = ".dll";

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

// A message repeated over and over (a plugin complaining every frame) is logged
// three times, then counted, with a count line every 10 seconds and when another
// message arrives, so the log stays readable and cheap to write.
struct Repeats
{
	std::mutex lock;
	std::string last, last_prefix;
	unsigned seen = 0, hidden = 0;
	std::chrono::steady_clock::time_point counted;
} g_repeats;

void flush_repeats_locked()
{
	if (g_repeats.hidden)
	{
		char text[96];
		std::snprintf(text, sizeof(text), "(the message above repeated %u more times)", g_repeats.hidden);
		log_line(g_repeats.last_prefix.c_str(), text);
		g_repeats.hidden = 0;
	}
	g_repeats.counted = std::chrono::steady_clock::now();
}

void debug_callback(void *context, int level, const char *message)
{
	if (level >= M64MSG_VERBOSE && !g_verbose)
		return;
	const char *who = static_cast<const char *>(context);
	char prefix[48];
	const char *kind = level == M64MSG_ERROR ? "error: " : level == M64MSG_WARNING ? "warning: " : "";
	std::snprintf(prefix, sizeof(prefix), "[%s] %s", who, kind);

	std::lock_guard lk(g_repeats.lock);
	const std::string full = std::string(prefix) + message;
	if (full == g_repeats.last)
	{
		if (++g_repeats.seen <= 3)
			log_line(prefix, message);
		else
		{
			g_repeats.hidden++;
			if (std::chrono::steady_clock::now() - g_repeats.counted >= std::chrono::seconds(10))
				flush_repeats_locked();
		}
		return;
	}
	flush_repeats_locked();
	g_repeats.last = full;
	g_repeats.last_prefix = std::string("[") + who + "] ";
	g_repeats.seen = 1;
	log_line(prefix, message);
}

// last-session.json for launchers: running, then exited / failed / crashed.
namespace session
{
std::mutex g_lock;
fs::path g_dir;
std::string g_started, g_state, g_detail, g_game;

std::string now()
{
	const std::time_t t = std::time(nullptr);
	std::tm tm{};
	gmtime_s(&tm, &t);
	char buf[32];
	std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
	return buf;
}

std::string utf8(const fs::path &p)
{
	const auto u = p.u8string();
	return std::string(u.begin(), u.end());
}

std::string quote(const std::string &v)
{
	std::string out = "\"";
	for (const unsigned char c : v)
	{
		if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
		else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
		else out += char(c);
	}
	return out + "\"";
}

void write(const std::string &ended)
{
	if (g_dir.empty())
		return;
	const std::string body = "{\n  \"schema\": 1,\n  \"version\": " + quote(REALITY_VERSION) +
	                         ",\n  \"commit\": " + quote(REALITY_COMMIT) +
	                         ",\n  \"pid\": " + std::to_string(_getpid()) +
	                         ",\n  \"started\": " + quote(g_started) +
	                         ",\n  \"ended\": " + (ended.empty() ? std::string("null") : quote(ended)) +
	                         ",\n  \"state\": " + quote(g_state) + ",\n  \"detail\": " + quote(g_detail) +
	                         ",\n  \"game\": " + quote(g_game) + ",\n  \"log\": \"reality.log\"\n}\n";
	const fs::path tmp = g_dir / "last-session.json.new";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f)
			return;
		f.write(body.data(), std::streamsize(body.size()));
	}
	std::error_code ec;
	fs::rename(tmp, g_dir / "last-session.json", ec);
}

void rotate(const char *name, const char *prev)
{
	std::error_code ec;
	if (!fs::exists(g_dir / name, ec))
		return;
	fs::remove(g_dir / prev, ec);
	fs::rename(g_dir / name, g_dir / prev, ec);
}

// Ends the session as "failed" or "crashed" (first call wins). Safe in a crash handler.
void fail(const char *state, const std::string &detail)
{
	std::unique_lock lk(g_lock, std::try_to_lock);
	if (g_dir.empty() || g_state != "running")
		return;
	g_state = state;
	g_detail = detail;
	write(now());
}

bool g_hung = false;

// The emulator stopped making progress. Arcadia keeps a "crashed" report with its
// detail even if the process is then ended from outside.
void hung(const std::string &detail)
{
	std::lock_guard lk(g_lock);
	if (g_dir.empty() || g_state != "running")
		return;
	g_hung = true;
	g_state = "crashed";
	g_detail = detail;
	write("");
}

void recovered()
{
	std::lock_guard lk(g_lock);
	if (g_dir.empty() || !g_hung)
		return;
	g_hung = false;
	g_state = "running";
	g_detail.clear();
	write("");
}

void finish()
{
	std::lock_guard lk(g_lock);
	if (g_dir.empty() || (g_state != "running" && !g_hung))
		return;
	g_state = "exited";
	write(now());
}

void set_game(const fs::path &game)
{
	std::lock_guard lk(g_lock);
	g_game = utf8(game);
	if (g_state == "running")
		write("");
}

LPTOP_LEVEL_EXCEPTION_FILTER g_previous_filter = nullptr;
fs::path g_hang_dump; // where the freeze detector saves a dump
LONG WINAPI crash_filter(EXCEPTION_POINTERS *info)
{
	char buf[96];
	std::snprintf(buf, sizeof(buf), "exception %08lx at %p", (unsigned long)info->ExceptionRecord->ExceptionCode,
	              info->ExceptionRecord->ExceptionAddress);
	fail("crashed", buf);
	return g_previous_filter ? g_previous_filter(info) : EXCEPTION_CONTINUE_SEARCH;
}

std::terminate_handler g_previous_terminate = nullptr;
void on_terminate()
{
	fail("crashed", "unhandled C++ exception");
	if (g_previous_terminate)
		g_previous_terminate();
	std::abort();
}

// Returns the log file to use in `dir`, after keeping the previous run's files.
fs::path start(const fs::path &dir)
{
	std::error_code ec;
	fs::create_directories(dir, ec);
	if (!fs::is_directory(dir, ec))
		return {};
	g_dir = dir;
	rotate("reality.log", "reality.prev.log");
	rotate("last-session.json", "last-session.prev.json");
	g_hang_dump = dir / "reality-hang.dmp";
	g_started = now();
	g_state = "running";
	write("");
	g_previous_filter = SetUnhandledExceptionFilter(crash_filter);
	g_previous_terminate = std::set_terminate(on_terminate);
	return dir / "reality.log";
}
} // namespace session

// The freeze detector. Reality's emulation runs on one thread, which also runs the
// window, so if anything there gets stuck the window stops responding and Windows
// offers to close it, which leaves no crash dump and no reason in the log. This
// thread watches the video plugin's frame count; if it stops for 10 seconds while
// the game is not paused and the game menu is not open, it logs what the graphics
// plugin and the RSP were doing, saves a dump of every thread, and marks the session.
namespace watchdog
{
using ActivityFn = void (*)(unsigned *, int *);
using StateFn = void (*)(char *, int);

std::atomic<bool> g_stop{false};
std::thread g_thread;
constexpr auto kLimit = std::chrono::seconds(10);

bool write_dump(const fs::path &file)
{
	HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE)
		return false;
	const auto type = MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory |
	                                MiniDumpWithUnloadedModules | MiniDumpWithProcessThreadData);
	const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), h, type, nullptr, nullptr, nullptr);
	CloseHandle(h);
	return ok != FALSE;
}

void run(ActivityFn activity, StateFn video_state, StateFn rsp_state, int (*paused)())
{
	using clock = std::chrono::steady_clock;
	unsigned last_frames = 0;
	auto last_progress = clock::now();
	bool reported = false;
	while (!g_stop.load())
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
		unsigned frames = 0;
		int menu = 0;
		activity(&frames, &menu);
		const auto now = clock::now();
		const bool moved = frames != last_frames;
		if (moved || frames == 0 || menu || paused())
		{
			if (reported && moved)
			{
				const auto secs = std::chrono::duration_cast<std::chrono::seconds>(now - last_progress).count();
				logf("Reality is responding again after %lld s", static_cast<long long>(secs));
				session::recovered();
				reported = false;
			}
			last_frames = frames;
			last_progress = now;
			continue;
		}
		if (reported || now - last_progress < kLimit)
			continue;
		reported = true;
		char video[512] = "", rsp[256] = "";
		if (video_state)
			video_state(video, sizeof(video));
		if (rsp_state)
			rsp_state(rsp, sizeof(rsp));
		logf("Reality has stopped responding: no new frame for 10 s, after %u frames", frames);
		logf("  graphics: %s", video[0] ? video : "unknown");
		logf("  RSP: %s", rsp[0] ? rsp : "unknown");
		const bool dumped = !session::g_hang_dump.empty() && write_dump(session::g_hang_dump);
		if (dumped)
			logf("  saved a dump of every thread: %s", session::utf8(session::g_hang_dump).c_str());
		session::hung("stopped responding: no new frame for 10 s. reality.log has the details" +
		              std::string(dumped ? ", and reality-hang.dmp the threads." : "."));
	}
}

void start(ActivityFn activity, StateFn video_state, StateFn rsp_state, int (*paused)())
{
	if (!activity || g_thread.joinable())
		return;
	g_stop.store(false);
	g_thread = std::thread(run, activity, video_state, rsp_state, paused);
}

void stop()
{
	g_stop.store(true);
	if (g_thread.joinable())
		g_thread.join();
}
} // namespace watchdog

fs::path exe_dir()
{
	wchar_t buf[MAX_PATH];
	GetModuleFileNameW(nullptr, buf, MAX_PATH);
	return fs::path(buf).parent_path();
}

fs::path default_config_dir()
{
	wchar_t *appdata = nullptr;
	if (SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata) == S_OK)
	{
		fs::path p = fs::path(appdata) / "Reality";
		CoTaskMemFree(appdata);
		return p;
	}
	return exe_dir() / "user";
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
	FILE *f = _wfopen(path.c_str(), L"wb");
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
	std::fprintf(stderr, "usage: reality [--fullscreen|--windowed] [--upscale N] [--config-dir DIR] [--log FILE] [-logs_path DIR] "
	                     "[--headless --frames N --dump DIR --dump-every N --input f:BTN:len,...] game\n");
}
} // namespace

int main(int argc, char **argv)
{
	// Reuse a terminal that launched Reality, if present. Desktop launches use the session log.
	if (_fileno(stderr) < 0 && AttachConsole(ATTACH_PARENT_PROCESS))
	{
		FILE *console = nullptr;
		freopen_s(&console, "CONOUT$", "w", stderr);
	}
	fs::path rom_path, config_dir = default_config_dir(), log_path, logs_dir;
	bool arcadia_config = false;
	fs::path startup_movie;
	uintptr_t launcher_cover = 0;
	int fullscreen = -1, upscale = 0;   // from the command line; otherwise the saved settings
	for (int i = 1; i < argc; i++)
	{
		// SDL2main converts GetCommandLineW to UTF-8, including Arcadia launches.
		const std::string a = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
		if (a == "--fullscreen") fullscreen = 1;
		else if (a == "--windowed") fullscreen = 0;
		else if (a == "--upscale") upscale = std::atoi(next().c_str());
		else if (a == "--config-dir") config_dir = fs::u8path(next());
		else if (a == "-config_path")
		{
			config_dir = fs::u8path(next());
			arcadia_config = true;
		}
		else if (a == "-logs_path") logs_dir = fs::u8path(next());
		else if (a == "--log") log_path = fs::u8path(next());
		else if (a == "--verbose") g_verbose = true;
		else if (a == "--headless") g_test.headless = true;
		else if (a == "--arcadia-startup-v1")
		{
			if (i + 2 >= argc) return 1;
			startup_movie = fs::u8path(next());
			launcher_cover = std::strtoull(next().c_str(), nullptr, 10);
		}
		else if (a == "--frames") g_test.frames = unsigned(std::atoi(next().c_str()));
		else if (a == "--dump") g_test.dump_dir = fs::u8path(next());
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
			rom_path = fs::u8path(a);
	}
	std::error_code ec;
	fs::create_directories(config_dir, ec);
	if (!logs_dir.empty())
	{
		const fs::path session_log = session::start(logs_dir);
		if (log_path.empty())
			log_path = session_log;
	}
	if (log_path.empty())
		log_path = config_dir / "reality.log";
	g_log_file = _wfopen(log_path.wstring().c_str(), L"w");
	logf("Reality %s (%s)", REALITY_VERSION, REALITY_COMMIT);

	if (rom_path.empty())
	{
		logf("no game chosen");
		session::finish();
		if (g_test.headless)
		{
			usage();
			return 1;
		}
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Reality",
		                         "Reality plays Nintendo 64 games.\n\nChoose a game in Arcadia, or start Reality "
		                         "with a game file:\n  reality.exe game.z64",
		                         nullptr);
		return 0;
	}
	session::set_game(rom_path);
	logf("game: %s", session::utf8(rom_path).c_str());

	if (tv_pad::private_session()) {
		SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
		SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
		SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
	}
	if (!g_test.headless && SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO) != 0)
		logf("error: SDL: %s", SDL_GetError());
	if (g_test.headless)
		SDL_Init(SDL_INIT_GAMECONTROLLER);
	if (tv_pad::private_session()) {
		SDL_EventState(SDL_KEYDOWN, SDL_IGNORE);
		SDL_EventState(SDL_KEYUP, SDL_IGNORE);
		SDL_EventState(SDL_TEXTINPUT, SDL_IGNORE);
	}

	const fs::path dir = exe_dir();
	auto lib = [&](const char *name) { return dir / (std::string(name) + kLibExt); };
	LibHandle core = open_lib(lib("reality-core"));
	if (!core)
	{
		logf("error: could not load %s", session::utf8(lib("reality-core")).c_str());
		session::fail("failed", "could not load reality-core.dll");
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
	if (CoreStartup(0x020106, session::utf8(config_dir).c_str(), session::utf8(data_dir).c_str(), const_cast<char *>(kCore),
	                debug_callback, nullptr, nullptr) != M64ERR_SUCCESS)
	{
		logf("error: the emulation core did not start");
		session::fail("failed", "the emulation core did not start");
		return 2;
	}

	// Keep the core's configured CPU mode and put saves under the config folder.
	set_bool("Core", "OnScreenDisplay", false);
	set_string("Core", "SaveStatePath", session::utf8(config_dir / "states") + "/");
	set_string("Core", "SaveSRAMPath", session::utf8(config_dir / "saves") + "/");
	set_string("Core", "ScreenshotPath", session::utf8(config_dir / "screenshots") + "/");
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
			logf("error: could not load %s", session::utf8(lib(p.file)).c_str());
			session::fail("failed", std::string("could not load ") + p.file + ".dll");
			return 2;
		}
	}

	// Settings live in reality.cfg (Arcadia edits it); the command line only
	// overrides them for this run, and test runs never save.
	if (!g_test.headless)
		ConfigSaveFile();
	set_bool("Video-Reality", "Headless", g_test.headless);
	set_bool("Audio-Reality", "Silent", g_test.headless && !tv_pad::private_session());
	// Open a replacement virtual pad even when the video plugin owns the
	// paused menu and the core is not asking for input.
	using RefreshControllers = void (CALL *)();
	using SetRefresh = void (CALL *)(RefreshControllers);
	if (auto set_refresh = (SetRefresh)get_proc(plugins[0].handle, "RealitySetControllerRefresh"))
		set_refresh((RefreshControllers)get_proc(plugins[2].handle, "RealityRefreshControllers"));

	// Saving an unrelated menu edit writes the whole config. Pass the
	// temporary TV/window override to video without editing the profile.
	using SetFullscreen = void (CALL *)(int);
	if (auto set_mode = (SetFullscreen)get_proc(plugins[0].handle, "RealitySetStartupFullscreen"))
		set_mode(fullscreen);
	else if (fullscreen >= 0)
		set_bool("Video-Reality", "Fullscreen", fullscreen != 0);
	if (upscale > 0)
		set_int("Video-Reality", "Upscale", upscale);

	std::vector<uint8_t> rom;
	if (!read_file(rom_path, rom))
	{
		logf("error: could not read %s", session::utf8(rom_path).c_str());
		session::fail("failed", "could not read the game file");
		return 3;
	}
	if (CoreDoCommand(M64CMD_ROM_OPEN, int(rom.size()), rom.data()) != M64ERR_SUCCESS)
	{
		logf("error: this file is not an N64 game the core can open");
		session::fail("failed", "not an N64 game the core can open");
		return 3;
	}
	m64p_rom_settings settings = {};
	if (CoreDoCommand(M64CMD_ROM_GET_SETTINGS, sizeof(settings), &settings) == M64ERR_SUCCESS)
	{
		logf("title: %s (%s), save type %d%s", settings.goodname, settings.MD5, settings.savetype,
		     settings.rumble ? ", uses the Rumble Pak" : "");
		set_bool("Reality-Session", "GameHasRumble", settings.rumble != 0);
		const bool pak_saves = settings.savetype == SAVETYPE_CONTROLLER_PAK ||
		                       (settings.savetype == SAVETYPE_NONE && settings.mempak);
		set_bool("Reality-Session", "GameUsesControllerPak", pak_saves);
		const std::string_view title(settings.goodname);
		set_bool("Reality-Session", "GameUsesVoiceRecognition",
		         title.compare(0, 16, "Hey You, Pikachu") == 0 ||
		         title.compare(0, 19, "Pikachu Genki Dechu") == 0);
		set_bool("Reality-Session", "VoiceTestAudio", g_test.headless && !g_test.presses.empty());
		// As Titan decides it: Arcadia passes both its folders and a game. The game menu
		// then offers "Return to library" instead of "Quit Reality".
		set_bool("Reality-Session", "LaunchedByArcadia", arcadia_config && !logs_dir.empty());

		// Where this game's saves are, for the game menu's Load state and Manage saves.
		// The core names save files after the game's database name, or (depending on
		// SaveFilenameFormat) its header name, or a shortened name plus the MD5's start.
		{
			auto sanitize = [](std::string v) {
				for (char &c : v)
					if (std::strchr(":<>\"/\\|?*", c))
						c = '_';
				return v;
			};
			m64p_rom_header header = {};
			std::string header_name;
			if (CoreDoCommand(M64CMD_ROM_GET_HEADER, sizeof(header), &header) == M64ERR_SUCCESS)
			{
				header_name.assign(reinterpret_cast<const char *>(header.Name),
				                   strnlen(reinterpret_cast<const char *>(header.Name), sizeof(header.Name)));
				while (!header_name.empty() && std::isspace(static_cast<unsigned char>(header_name.back())))
					header_name.pop_back();
			}
			const std::string good(settings.goodname);
			const std::string md5(settings.MD5, strnlen(settings.MD5, 8));
			std::string names = good + "|" + sanitize(header_name);
			if (good.find("(unknown rom)") == std::string::npos)
				names += "|" + sanitize(good.substr(0, 32) + "-" + md5);
			else if (!header_name.empty())
				names += "|" + sanitize(header_name + "-" + md5);
			else
				names += "|unknown-" + md5;
			set_string("Reality-Session", "SaveFolder", session::utf8(config_dir / "saves") + "/");
			set_string("Reality-Session", "StateFolder", session::utf8(config_dir / "states") + "/");
			set_string("Reality-Session", "SaveNames", names);
		}
	}

	for (auto &p : plugins)
	{
		if (CoreAttachPlugin(p.type, p.handle) != M64ERR_SUCCESS)
		{
			logf("error: could not attach the %s plugin", p.tag);
			CoreDoCommand(M64CMD_ROM_CLOSE, 0, nullptr);
			session::fail("failed", std::string("could not attach the ") + p.tag + " plugin");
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
		if (g_test.headless && !tv_pad::private_session())
		{
			int off = 0;
			CoreDoCommand(M64CMD_CORE_STATE_SET, M64CORE_SPEED_LIMITER, &off);
		}
	}

	// Older launchers already played the movie. Only a v1 request transfers
	// ownership. Standalone interactive launches use the packaged copy.
	int intro_cancelled = 0;
	StartupGate gate;
	if (!g_test.headless)
	{
		const fs::path bundled = data_dir / "branding" / "power-on.mp4";
		if (!arcadia_config && startup_movie.empty() && !g_test.frames && g_test.dump_dir.empty() && g_test.presses.empty())
			startup_movie = bundled;
		if (!startup_movie.empty())
		{
			if (!fs::is_regular_file(startup_movie, ec)) startup_movie = bundled;
			using StartFn = void (*)(const wchar_t *, uintptr_t, int *);
			if (auto setup = (StartFn)get_proc(plugins[0].handle, "RealitySetPowerOn"))
			{
				// A mixed or older installation must play serially if any plugin
				// cannot hold its output during boot.
				auto video = (SetStartupGate)get_proc(plugins[0].handle, "RealitySetStartupGate");
				auto audio = (SetStartupGate)get_proc(plugins[1].handle, "RealitySetStartupGate");
				auto input = (SetStartupGate)get_proc(plugins[2].handle, "RealitySetStartupGate");
				if (video && audio && input)
				{
					video(&gate);
					audio(&gate);
					input(&gate);
				}
				setup(startup_movie.c_str(), launcher_cover, &intro_cancelled);
			}
		}
	}

	// The freeze detector reads the video plugin's frame count and the plugins'
	// register state; it is stopped before the plugins are shut down.
	auto activity = (watchdog::ActivityFn)get_proc(plugins[0].handle, "RealityActivity");
	if (!g_test.headless)
		watchdog::start(activity, (watchdog::StateFn)get_proc(plugins[0].handle, "RealityVideoState"),
		                (watchdog::StateFn)get_proc(plugins[3].handle, "RealityRspState"), [] {
			                int state = 0;
			                CoreDoCommand(M64CMD_CORE_STATE_QUERY, M64CORE_EMU_STATE, &state);
			                return state == M64EMU_PAUSED ? 1 : 0;
		                });

	logf("running");
	m64p_error run = CoreDoCommand(M64CMD_EXECUTE, 0, nullptr);
	if (intro_cancelled) run = M64ERR_SUCCESS;
	watchdog::stop();
	unsigned frames = g_frame;
	if (activity)
		activity(&frames, nullptr);
	{
		std::lock_guard lk(g_repeats.lock);
		flush_repeats_locked();
	}
	logf("stopped (%d) after %u frames", int(run), frames);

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
	// SDL still owns the core's event filter until shutdown.
	SDL_Quit();
	close_lib(core);
	if (run == M64ERR_SUCCESS)
		session::finish();
	else
		session::fail("failed", "emulation stopped with error " + std::to_string(int(run)));
	if (g_log_file)
		std::fclose(g_log_file);
	return run == M64ERR_SUCCESS ? 0 : 5;
}
