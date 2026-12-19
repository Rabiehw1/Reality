// Reality's in-game menu. See game_menu.h.
//
// The Settings page lists every setting in the emulator's registry (Mupen64Plus's
// configuration API): the core's, the hotkeys, the RSP's and Reality's plugins'. A
// small catalogue below gives the better-known ones a label and a proper control;
// anything else is shown under its own name with a control that fits its type.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include "game_menu.h"

#include <algorithm>
#include <png.h>
#include <cerrno>
#include <climits>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <vector>

#include "imgui.h"

#include "command_buffer.hpp"
#include "device.hpp"
#include "image.hpp"
#include "shader.hpp"

#include "menu_shaders.h"

namespace Reality
{
namespace
{
// Material Symbols code points (the same icons Titan's menu uses).
constexpr ImWchar kIconPlay = 0xe037;
constexpr ImWchar kIconSave = 0xe161;
constexpr ImWchar kIconFolderOpen = 0xe2c8;
constexpr ImWchar kIconSlot = 0xf500; // stacks
constexpr ImWchar kIconCamera = 0xe412;
constexpr ImWchar kIconRestart = 0xf053;
constexpr ImWchar kIconFullscreen = 0xe5d0;
constexpr ImWchar kIconVolumeUp = 0xe050;
constexpr ImWchar kIconVolumeOff = 0xe04f;
constexpr ImWchar kIconFastForward = 0xe01f;
constexpr ImWchar kIconBack = 0xf43a; // arrow_back_2
constexpr ImWchar kIconLogout = 0xe9ba;
constexpr ImWchar kIconSettings = 0xe8b8;
constexpr ImWchar kIconControllers = 0xea28; // sports_esports
constexpr ImWchar kIconChevronLeft = 0xe5cb;
constexpr ImWchar kIconChevronRight = 0xe5cc;
constexpr ImWchar kIconLock = 0xe899;
constexpr ImWchar kIconDisplay = 0xe30a;
constexpr ImWchar kIconSync = 0xe627;
constexpr ImWchar kIconCrop = 0xe3be;
constexpr ImWchar kIconGrid = 0xe3ec;
constexpr ImWchar kIconChip = 0xe322;
constexpr ImWchar kIconTune = 0xe429;

constexpr ImWchar kIconRanges[] = {
	kIconPlay, kIconPlay, kIconSave, kIconSave, kIconFolderOpen, kIconFolderOpen, kIconSlot, kIconSlot,
	kIconCamera, kIconCamera, kIconRestart, kIconRestart, kIconFullscreen, kIconFullscreen,
	kIconVolumeUp, kIconVolumeUp, kIconVolumeOff, kIconVolumeOff, kIconFastForward, kIconFastForward,
	kIconBack, kIconBack, kIconLogout, kIconLogout, kIconSettings, kIconSettings,
	kIconControllers, kIconControllers, kIconChevronLeft, kIconChevronRight, kIconLock, kIconLock,
	kIconDisplay,kIconDisplay,kIconSync,kIconSync,kIconCrop,kIconCrop,kIconGrid,kIconGrid,
	kIconChip,kIconChip,kIconTune,kIconTune,0,
};

std::string utf8(ImWchar cp)
{
	char out[4] = {};
	if (cp < 0x80)
		return std::string(1, char(cp));
	if (cp < 0x800)
	{
		out[0] = char(0xc0 | (cp >> 6));
		out[1] = char(0x80 | (cp & 0x3f));
		return std::string(out, 2);
	}
	out[0] = char(0xe0 | (cp >> 12));
	out[1] = char(0x80 | ((cp >> 6) & 0x3f));
	out[2] = char(0x80 | (cp & 0x3f));
	return std::string(out, 3);
}

bool file_exists(const std::string &path)
{
	if (path.empty())
		return false;
	std::ifstream f(path, std::ios::binary);
	return f.good();
}

struct PushConstants
{
	float scale[2];
	float translate[2];
};

// ---------------------------------------------------------------------------------
// Settings catalogue

enum class Control
{
	Automatic, // by type: toggle, number, text
	Choice,    // one of a list of values
	Range,     // a number between min and max
	PadButton, // an SDL controller button or trigger name (also cycles through choices)
	Key,       // an SDL keycode, captured from the keyboard
	ReadOnly,  // shown, but Reality sets it itself at every launch
};

using Choices = std::vector<std::pair<std::string, std::string>>; // value, label

struct Spec
{
	std::string section; // a trailing '*' matches any ending
	std::string key;     // a trailing '*' matches any ending
	std::string label;   // empty: made from the key
	Control control = Control::Automatic;
	Choices choices;
	double min = 0, max = 0, step = 1;
	bool live = false; // takes effect straight away (otherwise from the next game)
	std::string note;
};

const Choices &pad_choices()
{
	static const Choices c = {
		{"none", "Not bound"}, {"a", "A"}, {"b", "B"}, {"x", "X"}, {"y", "Y"},
		{"leftshoulder", "Left bumper"}, {"rightshoulder", "Right bumper"},
		{"lefttrigger", "Left trigger"}, {"righttrigger", "Right trigger"},
		{"start", "Start"}, {"leftstick", "Left stick press"}, {"rightstick", "Right stick press"},
		{"dpup", "D-pad up"}, {"dpdown", "D-pad down"}, {"dpleft", "D-pad left"}, {"dpright", "D-pad right"},
	};
	return c;
}

const std::vector<Spec> &catalogue()
{
	using C = Control;
	static const std::vector<Spec> specs = [] {
		std::vector<Spec> s;
		auto toggle = [&](const char *sec, const char *key, const char *label, bool live = false,
		                  const char *note = "") {
			Spec spec;
			spec.section = sec;
			spec.key = key;
			spec.label = label;
			spec.live = live;
			spec.note = note;
			s.push_back(spec);
		};
		auto range = [&](const char *sec, const char *key, const char *label, double mn, double mx, double step,
		                 bool live = false, const char *note = "") {
			Spec spec;
			spec.section = sec;
			spec.key = key;
			spec.label = label;
			spec.control = C::Range;
			spec.min = mn;
			spec.max = mx;
			spec.step = step;
			spec.live = live;
			spec.note = note;
			s.push_back(spec);
		};
		auto choice = [&](const char *sec, const char *key, const char *label, Choices choices, bool live = false,
		                  C control = C::Choice) {
			Spec spec;
			spec.section = sec;
			spec.key = key;
			spec.label = label;
			spec.control = control;
			spec.choices = std::move(choices);
			spec.live = live;
			s.push_back(spec);
		};
		auto fixed = [&](const char *sec, const char *key, const char *label, const char *note, C control) {
			Spec spec;
			spec.section = sec;
			spec.key = key;
			spec.label = label;
			spec.control = control;
			spec.note = note;
			s.push_back(spec);
		};

		// Video
		toggle("Video-Reality", "Fullscreen", "Start in full screen");
		range("Video-Reality", "WindowWidth", "Window width", 320, 7680, 40);
		range("Video-Reality", "WindowHeight", "Window height", 240, 4320, 30);
		choice("Video-Reality", "Upscale", "Internal resolution",
		       {{"1", "Native (1x)"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}});
		toggle("Video-Reality", "VSync", "Vertical sync", true);
		toggle("Video-Reality", "VIFilters", "Console video filters", true);
		toggle("Video-Reality", "VIAntiAliasing", "Anti-aliasing", true);
		toggle("Video-Reality", "VIDitherFilter", "Dither filter", true);
		toggle("Video-Reality", "VIDivotFilter", "Divot filter", true);
		toggle("Video-Reality", "VIGammaDither", "Gamma dither", true);
		toggle("Video-Reality", "VIScale", "Video interface scaling", true);
		toggle("Video-Reality", "VISerrate", "Interlaced output", true);
		toggle("Video-Reality", "CropOverscan", "Crop the overscan border", true);
		range("Video-Reality", "DownscaleSteps", "Downscale steps", 0, 3, 1, true);
		toggle("Video-Reality", "UpscaleDeinterlacing", "Upscale deinterlacing", true);
		toggle("Video-Reality", "PersistFrameOnInvalidInput", "Keep the picture on invalid video modes", true);
		toggle("Video-Reality", "NativeTextureLOD", "Native texture LOD", true);
		toggle("Video-Reality", "NativeResolutionTexRect", "Native-resolution 2D rectangles", true);
		toggle("Video-Reality", "SuperSampledReadback", "Super-sampled readback");
		toggle("Video-Reality", "SuperSampledDither", "Super-sampled dither");
		toggle("Video-Reality", "SynchronousRDP", "Synchronous graphics chip", true);
		toggle("Video-Reality", "Headless", "Headless (automated tests)", false,
		       "For automated test runs: renders without a window.");
		// Audio
		range("Audio-Reality", "Volume", "Volume", 0, 100, 5, true);
		toggle("Audio-Reality", "Mute", "Muted", true);
		toggle("Audio-Reality", "Silent", "Silent (automated tests)", false,
		       "For automated test runs: no audio device is opened.");
		// Controllers
		const Choices paks = {{"auto", "Automatic (per game)"}, {"controller-pak", "Controller Pak"},
		                      {"rumble-pak", "Rumble Pak"}, {"no-pak", "No pak"}, {"disconnected", "Disconnected"}};
		choice("Input-Reality", "Port1", "Port 1", paks);
		choice("Input-Reality", "Port2", "Port 2", paks);
		choice("Input-Reality", "Port3", "Port 3", paks);
		choice("Input-Reality", "Port4", "Port 4", paks);
		range("Input-Reality", "Deadzone", "Stick deadzone", 0, 0.5, 0.05, true);
		const char *n64_names[][2] = {{"A", "A"}, {"B", "B"}, {"Z", "Z"}, {"Start", "Start"}, {"L", "L"}, {"R", "R"},
		                              {"DUp", "D-pad up"}, {"DDown", "D-pad down"}, {"DLeft", "D-pad left"},
		                              {"DRight", "D-pad right"}, {"CUp", "C-up"}, {"CDown", "C-down"},
		                              {"CLeft", "C-left"}, {"CRight", "C-right"}};
		for (auto &n : n64_names)
			choice("Input-Reality-Port*", n[0], n[1], pad_choices(), true, C::PadButton);
		// Emulation core
		choice("Core", "R4300Emulator", "CPU emulation",
		       {{"0", "Interpreter"}, {"1", "Cached interpreter"}, {"2", "Dynamic recompiler"}});
		range("Core", "CountPerOp", "CPU cycles per instruction", 0, 10, 1, false,
		      "0 uses the value from the game database.");
		range("Core", "CountPerOpDenomPot", "Overclock (power of two)", 0, 3, 1);
		range("Core", "SiDmaDuration", "SI DMA duration", -1, 100000, 100);
		toggle("Core", "DisableExtraMem", "Disable the Expansion Pak");
		toggle("Core", "RandomizeInterrupt", "Randomise interrupt timing");
		toggle("Core", "NoCompiledJump", "Disable compiled jumps");
		toggle("Core", "AutoStateSlotIncrement", "Next slot after saving a state");
		range("Core", "CurrentStateSlot", "Save state slot", 0, 9, 1, true);
		choice("Core", "SaveFilenameFormat", "Save file names", {{"0", "Game's internal name"}, {"1", "Name and checksum"}});
		choice("Core", "SaveDiskFormat", "64DD save format", {{"0", "Full disk copy"}, {"1", "Changes only"}});
		toggle("Core", "OnScreenDisplay", "On-screen display", false,
		       "Reality is built without the core's on-screen display, so this has no effect.");
		toggle("Core", "EnableDebugger", "Debugger", false,
		       "Reality is built without the core's debugger, so this has no effect.");
		for (const char *path : {"SharedDataPath", "SaveStatePath", "ScreenshotPath", "SaveSRAMPath"})
			fixed("Core", path, "", "Reality sets this at every launch from Arcadia's folders.", C::ReadOnly);
		toggle("Core", "GbCameraVideoCaptureBackend1", "Game Boy Camera capture backend");
		// Hotkeys
		fixed("CoreEvents", "Kbd Mapping *", "", "", C::Key);
		fixed("CoreEvents", "Joy Mapping *", "",
		      "A joystick event, such as J0B6 (joystick 0, button 6). Reality's own controller hotkeys "
		      "are Guide or Back + Start for this menu and Back + LB / RB for states.",
		      C::Automatic);
		// RSP
		toggle("rsp-cxd4", "DisplayListToGraphicsPlugin", "Send display lists to the graphics plugin", false,
		       "Warning: Reality draws at the hardware level and ignores display lists. Turning this on means "
		       "nothing is drawn.");
		toggle("rsp-cxd4", "AudioListToAudioPlugin", "Send audio lists to the audio plugin", false,
		       "Warning: Reality's audio plays what the RSP produces. Turning this on means no sound.");
		toggle("rsp-cxd4", "SupportCPUSemaphoreLock", "Support CPU semaphore lock");
		toggle("rsp-cxd4", "WaitForCPUHost", "Wait for the CPU host");
		// Everywhere
		fixed("*", "Version", "Settings version",
		      "The version of this group of settings, used for upgrades. Not meant to be changed.", C::ReadOnly);
		fixed("Reality-Session", "*", "", "Reality works this out for each game at launch.", C::ReadOnly);
		return s;
	}();
	return specs;
}

bool wildcard(const std::string &pattern, const std::string &text)
{
	if (!pattern.empty() && pattern.back() == '*')
		return text.compare(0, pattern.size() - 1, pattern, 0, pattern.size() - 1) == 0;
	return text == pattern;
}

const Spec *find_spec(const std::string &section, const std::string &key)
{
	for (const auto &spec : catalogue())
		if (wildcard(spec.section, section) && wildcard(spec.key, key))
			return &spec;
	return nullptr;
}

// "R4300Emulator" -> "R4300 emulator". Keys with spaces are left as they are.
std::string readable(const std::string &key)
{
	if (key.find(' ') != std::string::npos)
		return key;
	std::string out;
	for (size_t i = 0; i < key.size(); i++)
	{
		const char c = key[i];
		const bool upper = c >= 'A' && c <= 'Z';
		const bool prev_lower = i > 0 && key[i - 1] >= 'a' && key[i - 1] <= 'z';
		if (upper && prev_lower)
		{
			out += ' ';
			out += char(c - 'A' + 'a');
		}
		else
			out += c;
	}
	return out;
}

struct SectionInfo
{
	const char *name;
	const char *label;
};
// Preferred order; sections not listed follow in the registry's order.
constexpr SectionInfo kSectionOrder[] = {
	{"Video-Reality", "Video"},
	{"Audio-Reality", "Audio"},
	{"Input-Reality", "Controllers"},
	{"Input-Reality-Port1", "Port 1 buttons"},
	{"Input-Reality-Port2", "Port 2 buttons"},
	{"Input-Reality-Port3", "Port 3 buttons"},
	{"Input-Reality-Port4", "Port 4 buttons"},
	{"Core", "Emulation"},
	{"CoreEvents", "Hotkeys"},
	{"rsp-cxd4", "RSP"},
	{"Video-General", "Window"},
	{"Reality-Session", "This game"},
};

struct Entry
{
	std::string key;
	m64p_type type = M64TYPE_INT;
	std::string help;
	const Spec *spec = nullptr;
};

struct Section
{
	std::string name, label;
	m64p_handle handle = nullptr;
	std::vector<Entry> entries;
};

enum class Mode
{
	Browse,
	CapturePad,
	CaptureKey,
	EditText,
};
} // namespace

struct GameMenu::Impl
{
	Vulkan::Device *device = nullptr;
	Vulkan::Program *program = nullptr;
	Vulkan::ImageHandle font_image;
	std::string text_font, icon_font, menu_fonts;
	ImGuiContext *context = nullptr;
	float font_px = 0.0f;    // Settings text size the atlas was built for
	float font_scale = 0.0f; // menu scale the atlas was built for
	ImFont *body = nullptr;    // Settings pages: Segoe UI + Material Symbols
	Vulkan::ImageHandle logo;
	bool has_icons = false;
	bool open = false;
	int item = 0;
	bool mouse_was_down = false;

	// Load state and Manage saves pages
	enum class Page { Main, Settings, States, Saves } page_kind = Page::Main;
	struct SaveFile
	{
		std::filesystem::path path;
		std::string label, detail;
		int slot = -1; // save states
	};
	std::vector<SaveFile> files;
	int file_row = 0;
	bool confirm_delete = false;
	int slot_chosen = 0;

	// Settings page
	ConfigApi config;
	bool settings = false;
	std::vector<Section> sections;
	float file_scroll = 0;
	Mode mode = Mode::Browse;
	std::string edit_text;
	bool dirty = false;
	std::string message;

	~Impl()
	{
		if (context)
			ImGui::DestroyContext(context);
	}

	void build_fonts(float px, float scale)
	{
		ImGuiIO &io = ImGui::GetIO();
		io.Fonts->Clear();
		// Settings pages: Segoe UI with Material Symbols.
		ImFontConfig text;
		text.OversampleH = 2;
		text.OversampleV = 2;
		body = nullptr;
		if (file_exists(text_font))
			body = io.Fonts->AddFontFromFileTTF(text_font.c_str(), px, &text);
		if (!body)
		{
			ImFontConfig fallback;
			fallback.SizePixels = px;
			body = io.Fonts->AddFontDefault(&fallback);
		}
		has_icons = false;
		if (file_exists(icon_font))
		{
			ImFontConfig icons;
			icons.MergeMode = true;
			icons.PixelSnapH = true;
			icons.GlyphOffset = ImVec2(0.0f, px * 0.2f);
			icons.GlyphMinAdvanceX = px * 1.2f;
			has_icons = io.Fonts->AddFontFromFileTTF(icon_font.c_str(), px * 1.15f, &icons, kIconRanges) != nullptr;
		}

		io.FontDefault = body;

		unsigned char *pixels = nullptr;
		int w = 0, h = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
		auto info = Vulkan::ImageCreateInfo::immutable_2d_image(unsigned(w), unsigned(h), VK_FORMAT_R8G8B8A8_UNORM);
		info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
		info.initial_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		Vulkan::ImageInitialData data = {pixels, 0, 0};
		font_image = device->create_image(info, &data);
		io.Fonts->SetTexID(ImTextureID(reinterpret_cast<uintptr_t>(&font_image->get_view())));
		io.Fonts->ClearTexData();
		font_px = px;
		font_scale = scale;

		ImGuiStyle &style = ImGui::GetStyle();
		style = ImGuiStyle();
		ImGui::StyleColorsDark(&style);
	}

	std::string label(ImWchar icon, const char *text) const
	{
		return has_icons ? utf8(icon) + "  " + text : std::string(text);
	}

	bool have_config() const
	{
		return config.list_sections && config.open_section && config.list_parameters && config.get_parameter &&
		       config.set_parameter;
	}

	void load_sections()
	{
		sections.clear();
		if (!have_config())
			return;
		std::vector<std::string> names;
		config.list_sections(&names, [](void *ctx, const char *name) {
			static_cast<std::vector<std::string> *>(ctx)->push_back(name);
		});
		std::vector<std::string> ordered;
		for (const auto &info : kSectionOrder)
			if (std::find(names.begin(), names.end(), info.name) != names.end())
				ordered.push_back(info.name);
		for (const auto &n : names)
			if (std::find(ordered.begin(), ordered.end(), n) == ordered.end())
				ordered.push_back(n);
		for (const auto &name : ordered)
		{
			Section sec;
			sec.name = name;
			sec.label = name;
			for (const auto &info : kSectionOrder)
				if (name == info.name)
					sec.label = info.label;
			if (config.open_section(name.c_str(), &sec.handle) != M64ERR_SUCCESS)
				continue;
			config.list_parameters(sec.handle, &sec.entries, [](void *ctx, const char *key, m64p_type type) {
				Entry e;
				e.key = key;
				e.type = type;
				static_cast<std::vector<Entry> *>(ctx)->push_back(std::move(e));
			});
			for (auto &e : sec.entries)
			{
				e.spec = find_spec(name, e.key);
				if (config.get_help)
					if (const char *help = config.get_help(sec.handle, e.key.c_str()))
						e.help = help;
			}
			// Catalogue order first (the everyday settings), the rest as registered, and
			// settings for automated tests and Reality's own bookkeeping last.
			auto rank = [](const Entry &e) {
				if (!e.spec)
					return 100000;
				const int at = int(e.spec - catalogue().data());
				const bool tail = e.spec->label.find("(automated tests)") != std::string::npos ||
				                  e.spec->control == Control::ReadOnly;
				return tail ? 200000 + at : at;
			};
			std::stable_sort(sec.entries.begin(), sec.entries.end(),
			                 [&](const Entry &a, const Entry &b) { return rank(a) < rank(b); });
			if (!sec.entries.empty())
				sections.push_back(std::move(sec));
		}
	}

	static Control control(const Entry &e)
	{
		return e.spec ? e.spec->control : Control::Automatic;
	}

	static bool read_only(const Entry &e)
	{
		return control(e) == Control::ReadOnly;
	}

	static std::string entry_label(const Entry &e)
	{
		if (e.spec && !e.spec->label.empty())
			return e.spec->label;
		if (e.key.compare(0, 12, "Kbd Mapping ") == 0)
			return "Key: " + e.key.substr(12);
		if (e.key.compare(0, 12, "Joy Mapping ") == 0)
			return "Joystick: " + e.key.substr(12);
		return readable(e.key);
	}

	int get_int(const Section &s, const Entry &e) const
	{
		if (e.type == M64TYPE_FLOAT)
			return int(get_float(s, e));
		int v = 0;
		config.get_parameter(s.handle, e.key.c_str(), e.type == M64TYPE_BOOL ? M64TYPE_BOOL : M64TYPE_INT, &v,
		                     int(sizeof(v)));
		return v;
	}

	float get_float(const Section &s, const Entry &e) const
	{
		if (e.type != M64TYPE_FLOAT)
			return float(get_int(s, e));
		float f = 0;
		config.get_parameter(s.handle, e.key.c_str(), M64TYPE_FLOAT, &f, int(sizeof(f)));
		return f;
	}

	std::string get_string(const Section &s, const Entry &e) const
	{
		char buf[1024] = {};
		if (e.type == M64TYPE_STRING)
			config.get_parameter(s.handle, e.key.c_str(), M64TYPE_STRING, buf, int(sizeof(buf)));
		else if (e.type == M64TYPE_FLOAT)
			std::snprintf(buf, sizeof(buf), "%g", double(get_float(s, e)));
		else
			std::snprintf(buf, sizeof(buf), "%d", get_int(s, e));
		return buf;
	}

	void write_value(const Section &s, const Entry &e, m64p_type type, const void *value)
	{
		if (config.set_parameter(s.handle, e.key.c_str(), type, value) != M64ERR_SUCCESS)
		{
			message = "Reality could not apply this value.";
			return;
		}
		message.clear();
		dirty = true;
		if (config.changed)
			config.changed(s.name, e.key);
	}

	void set_int(const Section &s, const Entry &e, int v)
	{
		if (e.type == M64TYPE_FLOAT)
		{
			const float f = float(v);
			write_value(s, e, M64TYPE_FLOAT, &f);
		}
		else
			write_value(s, e, e.type == M64TYPE_BOOL ? M64TYPE_BOOL : M64TYPE_INT, &v);
	}

	void set_float(const Section &s, const Entry &e, float v)
	{
		if (e.type != M64TYPE_FLOAT)
			return set_int(s, e, int(std::lround(v)));
		write_value(s, e, M64TYPE_FLOAT, &v);
	}

	void set_string(const Section &s, const Entry &e, const std::string &v)
	{
		if (e.type == M64TYPE_STRING)
		{
			write_value(s, e, M64TYPE_STRING, v.c_str());
		}
		else if (e.type == M64TYPE_FLOAT)
			set_float(s, e, std::strtof(v.c_str(), nullptr));
		else
			set_int(s, e, std::atoi(v.c_str()));
	}

	std::string value_text(const Section &s, const Entry &e) const
	{
		const Control c = control(e);
		const std::string raw = get_string(s, e);
		if (c == Control::Key)
		{
			const int code = get_int(s, e);
			if (code == 0 || code == 27) // Escape is reserved, even in old profiles.
				return "Not set";
			const std::string name = config.key_name ? config.key_name(code) : std::string();
			return name.empty() ? raw : name;
		}
		if (e.spec)
			for (const auto &choice : e.spec->choices)
				if (choice.first == raw)
					return choice.second;
		if (e.type == M64TYPE_BOOL)
			return get_int(s, e) ? "On" : "Off";
		if (e.type == M64TYPE_STRING && raw.empty())
			return "(empty)";
		return raw;
	}

	// Left / right: step the value.
	void adjust(const Section &s, const Entry &e, int dir)
	{
		if (read_only(e))
			return;
		const Control c = control(e);
		if (e.spec && !e.spec->choices.empty())
		{
			const auto &choices = e.spec->choices;
			const std::string cur = get_string(s, e);
			int at = -1;
			for (size_t i = 0; i < choices.size(); i++)
				if (choices[i].first == cur)
					at = int(i);
			const int n = int(choices.size());
			at = at < 0 ? (dir > 0 ? 0 : n - 1) : (at + dir + n) % n;
			set_string(s, e, choices[size_t(at)].first);
			return;
		}
		if (e.type == M64TYPE_BOOL)
		{
			set_int(s, e, get_int(s, e) ? 0 : 1);
			return;
		}
		if (c == Control::Key || e.type == M64TYPE_STRING)
			return;
		const double step = e.spec && c == Control::Range ? e.spec->step : (e.type == M64TYPE_FLOAT ? 0.05 : 1.0);
		double v = e.type == M64TYPE_FLOAT ? double(get_float(s, e)) : double(get_int(s, e));
		v += step * dir;
		if (e.spec && c == Control::Range)
			v = std::clamp(v, e.spec->min, e.spec->max);
		if (e.type == M64TYPE_FLOAT)
			set_float(s, e, float(std::round(v * 1000.0) / 1000.0));
		else
			set_int(s, e, int(std::lround(std::clamp(v, double(INT_MIN), double(INT_MAX)))));
	}

	// A / Enter: toggle, next choice, or start capturing / typing.
	void activate(const Section &s, const Entry &e)
	{
		message.clear();
		if (read_only(e))
		{
			message = "Reality sets this itself, so it can't be changed here.";
			return;
		}
		const Control c = control(e);
		if (c == Control::PadButton)
			mode = Mode::CapturePad;
		else if (c == Control::Key)
			mode = Mode::CaptureKey;
		else if (e.type == M64TYPE_BOOL || c == Control::Choice)
			adjust(s, e, 1);
		else
		{
			// Numbers and text: type a value.
			mode = Mode::EditText;
			edit_text = get_string(s, e);
		}
	}

	enum class Command { Setting, Screenshot, Disc, Restart, Saves };
	struct Row
	{
		std::string group;
		Command command;
		int section = -1, entry = -1;
	};
	struct Tab
	{
		std::vector<Row> rows;
		int selected = 0;
		float scroll = 0;
	};
	Tab tabs[5];
	int tab = 0;
	bool reveal = true;
	bool confirm_restart = false, destructive = false;

	void open_settings()
	{
		load_sections();
		for (auto &t : tabs)
			t.rows.clear();
		auto &general = tabs[0].rows;
		general.push_back({"Game session", Command::Screenshot});
		general.push_back({"Game session", Command::Disc});
		general.push_back({"Game session", Command::Restart});
		general.push_back({"Saves & storage", Command::Saves});

		// Every registered entry gets exactly one row. Unknown plugin sections
		// retain their own group on the console tab.
		for (int si = 0; si < int(sections.size()); ++si)
		{
			const auto &s = sections[si];
			for (int ei = 0; ei < int(s.entries.size()); ++ei)
			{
				const auto &key = s.entries[ei].key;
				int target = 4;
				std::string group = s.label;
				if (s.name == "Core" || s.name == "CoreEvents")
					target = 0;
				else if (s.name == "Video-Reality" || s.name == "Video-General")
					target = 1;
				else if (s.name == "Audio-Reality")
					target = 2;
				else if (s.name.find("Input-Reality") == 0)
					target = 3;

				if (s.name == "Core" && key == "CurrentStateSlot")
				{
					general.insert(general.begin() + 4, {"Saves & storage", Command::Setting, si, ei});
					continue;
				}
				if (s.name == "Video-Reality")
				{
					if (key == "Upscale" || key == "VSync" || key == "CropOverscan")
						group = "Display";
					else if (key.find("VI") == 0 || key == "DownscaleSteps" || key == "UpscaleDeinterlacing")
						group = "Video interface";
					else if (key == "Fullscreen" || key.find("Window") == 0)
						group = "Window";
					else
						group = "Renderer";
				}
				tabs[target].rows.push_back({group, Command::Setting, si, ei});
			}
		}
		auto &video = tabs[1].rows;
		auto rank = [&](const Row &r) {
			auto &key = sections[r.section].entries[r.entry].key;
			if (r.group == "Display") return 0;
			if (key == "VIFilters") return 1;
			if (key == "DownscaleSteps") return 2;
			if (key == "UpscaleDeinterlacing") return 3;
			if (r.group == "Video interface") return 4;
			return r.group == "Window" ? 5 : 6;
		};
		std::stable_sort(video.begin(), video.end(), [&](const Row &a, const Row &b) { return rank(a) < rank(b); });
		for (auto &t : tabs)
			t.selected = std::clamp(t.selected, 0, std::max(0, int(t.rows.size()) - 1));
		if (config.coverage)
		{
			int registered = 0, mapped = 0;
			for (int si = 0; si < int(sections.size()); ++si)
			{
				std::vector<bool> seen(sections[si].entries.size());
				for (const auto &t : tabs)
					for (const auto &r : t.rows)
						if (r.section == si && r.command == Command::Setting)
							seen[r.entry] = true;
				registered += int(seen.size());
				mapped += int(std::count(seen.begin(), seen.end(), true));
			}
			config.coverage(mapped, registered);
		}
		settings = reveal = true;
		mode = Mode::Browse;
		message.clear();
	}

	void close_settings()
	{
		if (dirty && config.save_file && config.save_file() != M64ERR_SUCCESS)
		{
			message = "Could not save settings. Check profile permissions and retry.";
			return;
		}
		dirty = settings = confirm_restart = false;
		mode = Mode::Browse;
	}

	void select_tab(int index)
	{
		tab = (index + 5) % 5;
		reveal = true;
		message.clear();
	}

	MenuAction settings_input(const MenuInput &in, int slot)
	{
		auto &t = tabs[tab];
		if (mode == Mode::Browse)
		{
			if (in.cancel)
				close_settings();
			else if (in.page_prev || in.page_next)
				select_tab(tab + (in.page_next ? 1 : -1));
			else if (in.up || in.down)
			{
				const int step = in.up ? -1 : 1;
				int next = t.selected + step;
				if (next >= 0 && next < int(t.rows.size()) && t.rows[next].command == Command::Disc)
					next += step;
				if (next >= 0 && next < int(t.rows.size()))
					t.selected = next;
				reveal = true;
				message.clear();
			}
			else if (!t.rows.empty())
			{
				const Row &r = t.rows[t.selected];
				if (r.command == Command::Setting)
				{
					auto &s = sections[r.section];
					auto &e = s.entries[r.entry];
					if (in.left || in.right)
						adjust(s, e, in.left ? -1 : 1);
					else if (in.accept)
						activate(s, e);
				}
				else if (in.accept)
				{
					if (r.command == Command::Screenshot) return MenuAction::Screenshot;
					if (r.command == Command::Restart)
					{
						confirm_restart = true;
						destructive = false;
					}
					if (r.command == Command::Saves)
						open_files_page(Page::Saves, slot);
				}
			}
		}
		else
		{
			const Row &r = t.rows[t.selected];
			auto &s = sections[r.section];
			edit_input(in, s, s.entries[r.entry]);
		}
		return MenuAction::None;
	}

	void edit_input(const MenuInput &in, const Section &sec, const Entry &e)
	{
		if (in.menu || in.disconnected)
		{
			mode = Mode::Browse;
			return;
		}
		switch (mode)
		{
		case Mode::CapturePad:
			// Any button or trigger becomes the binding; Back (or Esc) cancels.
			if (!in.pad_control.empty())
			{
				if (in.pad_control != "back")
					set_string(sec, e, in.pad_control);
				mode = Mode::Browse;
			}
			return;
		case Mode::CaptureKey:
			// Guide and Escape are reserved for the game menu.
			if (in.key)
			{
				set_int(sec, e, in.key);
				mode = Mode::Browse;
			}
			else if (in.pad_control == "b" || in.pad_control == "back")
				mode = Mode::Browse;
			return;
		case Mode::EditText:
			edit_text += in.text;
			if (in.backspace && !edit_text.empty())
			{
				size_t n = edit_text.size() - 1;
				while (n > 0 && (static_cast<unsigned char>(edit_text[n]) & 0xc0) == 0x80)
					n--;
				edit_text.erase(n);
			}
			if (in.accept)
			{
				if (e.type == M64TYPE_INT || e.type == M64TYPE_FLOAT)
				{
					char *end = nullptr;
					errno = 0;
					const double v = std::strtod(edit_text.c_str(), &end);
					if (end == edit_text.c_str() || *end || errno || !std::isfinite(v) ||
					    (e.type == M64TYPE_INT && (v != std::trunc(v) || v < INT_MIN || v > INT_MAX)) ||
					    std::fabs(v) > FLT_MAX ||
					    (control(e) == Control::Range && (v < e.spec->min || v > e.spec->max)))
					{
						message = "Enter a valid value within the allowed range.";
						return;
					}
					if (e.type == M64TYPE_INT) set_int(sec, e, int(v));
					else set_float(sec, e, float(v));
				}
				else set_string(sec, e, edit_text);
				mode = Mode::Browse;
			}
			else if (in.cancel)
				mode = Mode::Browse;
			else if (e.type != M64TYPE_STRING && (in.left || in.right))
			{
				// Numbers can still be stepped with left / right.
				mode = Mode::Browse;
				adjust(sec, e, in.left ? -1 : 1);
			}
			return;
		case Mode::Browse:
			break;
		}

	}

	// ----- Load state and Manage saves -----

	std::string session_string(const char *key) const
	{
		if (!have_config())
			return {};
		m64p_handle section = nullptr;
		if (config.open_section("Reality-Session", &section) != M64ERR_SUCCESS)
			return {};
		char buf[1024] = {};
		if (config.get_parameter(section, key, M64TYPE_STRING, buf, int(sizeof(buf))) != M64ERR_SUCCESS)
			return {};
		return buf;
	}

	static std::string when(const std::filesystem::path &p)
	{
		std::error_code ec;
		const auto t = std::filesystem::last_write_time(p, ec);
		if (ec)
			return {};
		const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
		    t - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
		const std::time_t tt = std::chrono::system_clock::to_time_t(sys);
		std::tm tm{};
#ifdef _WIN32
		localtime_s(&tm, &tt);
#else
		localtime_r(&tt, &tm);
#endif
		char buf[64];
		std::strftime(buf, sizeof(buf), "%d %b %Y  %H:%M", &tm);
		return buf;
	}

	// This game's save files. The front end records the folders and the names the
	// core can use for this game (Reality-Session SaveFolder, StateFolder, SaveNames).
	void load_files(bool states_only)
	{
		files.clear();
		std::vector<std::string> names;
		const std::string joined = session_string("SaveNames");
		size_t start = 0;
		while (start <= joined.size())
		{
			const size_t bar = joined.find('|', start);
			const std::string name = joined.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
			if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end())
				names.push_back(name);
			if (bar == std::string::npos)
				break;
			start = bar + 1;
		}
		const auto saves = std::filesystem::u8path(session_string("SaveFolder"));
		const auto states = std::filesystem::u8path(session_string("StateFolder"));
		std::error_code ec;
		if (!states_only)
		{
			const std::pair<const char *, const char *> kinds[] = {
				{".eep", "Cartridge save (EEPROM)"}, {".sra", "Cartridge save (SRAM)"},
				{".fla", "Cartridge save (FlashRAM)"}, {".mpk", "Controller Pak"}};
			for (const auto &name : names)
				for (const auto &k : kinds)
				{
					const auto path = saves / std::filesystem::u8path(name + k.first);
					if (std::filesystem::is_regular_file(path, ec))
					{
						const auto bytes = std::filesystem::file_size(path, ec);
						files.push_back({path, k.second, when(path) + "   " + std::to_string(bytes / 1024) + " KB"});
					}
				}
		}
		for (int slot = 0; slot < 10; slot++)
		{
			SaveFile f;
			f.slot = slot;
			f.label = "Save state, slot " + std::to_string(slot);
			for (const auto &name : names)
			{
				const auto path = states / std::filesystem::u8path(name + ".st" + std::to_string(slot));
				if (std::filesystem::is_regular_file(path, ec))
				{
					f.path = path;
					f.detail = when(path);
				}
			}
			if (!f.path.empty() || states_only)
			{
				if (f.path.empty())
					f.detail = "Empty";
				files.push_back(std::move(f));
			}
		}
		file_row = std::clamp(file_row, 0, std::max(0, int(files.size()) - 1));
		reveal = true;
		confirm_delete = false;
	}

	void open_files_page(Page kind, int current_slot)
	{
		page_kind = kind;
		message.clear();
		file_row = 0;
		load_files(kind == Page::States);
		if (kind == Page::States)
			file_row = std::clamp(current_slot, 0, 9);
	}

	// One frame of input on Load state / Manage saves. Returns 1 to close the page,
	// 2 when a state was chosen to load.
	int files_input(const MenuInput &in)
	{
		if (confirm_delete)
		{
			if (in.accept && file_row < int(files.size()))
			{
				std::error_code ec;
				std::filesystem::remove(files[size_t(file_row)].path, ec);
				message = ec ? "Could not delete it: " + ec.message() : "Deleted " + files[size_t(file_row)].label + ".";
				load_files(false);
			}
			else if (in.cancel || in.accept)
				confirm_delete = false;
			return 0;
		}
		if (in.cancel)
			return 1;
		if (in.up && file_row > 0)
			file_row--;
		if (in.down && file_row + 1 < int(files.size()))
			file_row++;
		if (in.up || in.down)
			message.clear();
		if (in.accept && file_row < int(files.size()))
		{
			const SaveFile &f = files[size_t(file_row)];
			if (page_kind == Page::States)
			{
				if (f.path.empty())
					message = "Slot " + std::to_string(f.slot) + " is empty.";
				else
				{
					slot_chosen = f.slot;
					return 2;
				}
			}
			else
			{
				confirm_delete = true;
				destructive = false;
			}
		}
		return 0;
	}

	// Drawing and hit testing share the same coordinates, in reference pixels.
	struct Canvas
	{
		ImDrawList *dl;
		float scale;
		const MenuInput &input;
		bool click;
		ImVec2 pt(float x, float y) const { return {x * scale, y * scale}; }
		bool hit(float x, float y, float w, float h) const
		{
			return click && input.mouse_x >= x * scale && input.mouse_x < (x+w)*scale &&
			       input.mouse_y >= y * scale && input.mouse_y < (y+h)*scale;
		}
		void box(float x, float y, float w, float h, ImU32 color, float radius = 0, float stroke = 0)
		{
			if (stroke)
				dl->AddRect(pt(x,y), pt(x+w,y+h), color, radius*scale, 0, stroke*scale);
			else
				dl->AddRectFilled(pt(x,y), pt(x+w,y+h), color, radius*scale);
		}
		void text(float x, float y, float w, float size, ImU32 color, const std::string &s,
		          float align = 0, bool tail = false)
		{
			ImFont *f = ImGui::GetFont();
			float width = f->CalcTextSizeA(size, FLT_MAX, 0, s.c_str()).x;
			if (width > w)
			{
				size = std::max(size * .78f, size * w / width);
				width = f->CalcTextSizeA(size, FLT_MAX, 0, s.c_str()).x;
			}
			dl->PushClipRect(pt(x,y-size), pt(x+w,y+size), true);
			dl->AddText(f, size*scale, pt(x+(tail ? w-width : std::max(0.f,w-width)*align), y-size*.5f),
			            color, s.c_str());
			dl->PopClipRect();
		}
	};

	static constexpr ImU32 white = IM_COL32(244,247,255,255);
	static constexpr ImU32 dim = IM_COL32(181,193,212,255);
	static constexpr ImU32 blue = IM_COL32(111,199,255,255);
	static constexpr ImU32 mint = IM_COL32(89,240,182,255);
	static constexpr ImU32 line = IM_COL32(209,225,255,34);
	static constexpr ImU32 panel = IM_COL32(17,26,41,255);

	void card(Canvas &c, float x, float y, float w, float h)
	{
		c.box(x,y+8,w,h,IM_COL32(0,0,0,65),26);
		c.box(x,y,w,h,panel,26);
		c.box(x,y,w,h,IM_COL32(205,225,255,56),26,1);
	}

	void focus(Canvas &c, float x, float y, float w, float h)
	{
		c.box(x,y,w,h,IM_COL32(41,75,103,230),13);
		c.box(x,y,w,h,blue,13,2);
	}

	int draw_root(Canvas &c, float x, float y, float h, const MenuState &state, bool active)
	{
		card(c,x,y,438,h);
		const float hero = h - 438;
		if (logo && hero >= 160)
		{
			const float w = std::min(630.f, hero * 1.82f);
			c.dl->PushClipRect(c.pt(x+2,y+2), c.pt(x+436,y+hero), true);
			c.dl->AddImageRounded(ImTextureID(reinterpret_cast<uintptr_t>(&logo->get_view())),
			                      c.pt(x+219-w/2,y+2), c.pt(x+219+w/2,y+2+w*.5625f),
			                      {0,0}, {1,1}, IM_COL32_WHITE, 24*c.scale);
			c.dl->AddRectFilledMultiColor(c.pt(x+2,y+hero*.89f),c.pt(x+436,y+hero),0,0,panel,panel);
			c.dl->PopClipRect();
		}
		else
		{
			c.text(x,y+hero*.39f,438,34,white,"R E A L I T Y",.5f);
			c.text(x,y+hero*.72f,438,17,blue,"NINTENDO 64",.5f);
		}
		const char *names[] = {"Resume game","Save state","Load state","Settings",
		                       state.launched_by_arcadia ? "Return to library" : "Quit Reality"};
		const ImWchar icons[] = {kIconPlay,kIconSave,kIconFolderOpen,kIconSettings,kIconBack};
		int chosen = -1;
		for (int i = 0; i < 5; ++i)
		{
			const float top = y + hero + 4 + 74*i + (i==4 ? 24 : 0);
			if (i == 4) c.box(x+24,top-15,390,1,line);
			if (item == i) focus(c,x+24,top,390,70);
			c.text(x+44,top+35,36,25,item==i ? blue : dim,has_icons ? utf8(icons[i]) : ">",.5f);
			c.text(x+94,top+35,270,25,white,names[i]);
			if (i==3) c.text(x+370,top+35,35,24,blue,has_icons ? utf8(kIconChevronRight) : ">");
			if (active && c.hit(x+24,top,390,70)) chosen = i;
		}
		return chosen;
	}

	ImWchar setting_icon(const Entry &e) const
	{
		if (read_only(e)) return kIconLock;
		if (tab == 3) return kIconControllers;
		if (tab == 2) return e.key == "Mute" ? kIconVolumeOff : kIconVolumeUp;
		if (tab == 4) return kIconChip;
		if (e.key == "CurrentStateSlot") return kIconSave;
		if (e.key == "VSync") return kIconSync;
		if (e.key == "CropOverscan") return kIconCrop;
		if (e.key == "DownscaleSteps") return kIconGrid;
		if (e.key == "VIFilters") return kIconSlot;
		if (e.key == "Upscale" || e.key == "Fullscreen") return kIconFullscreen;
		return tab == 1 ? kIconDisplay : kIconTune;
	}

	void draw_setting(Canvas &c, const Row &r, float x, float y, float w, bool selected, std::string &hint)
	{
		const float mid = y+30;
		if (r.command != Command::Setting)
		{
			const bool disabled = r.command == Command::Disc;
			const char *name = disabled ? "Change disc" : r.command == Command::Screenshot ? "Screenshot" :
			                   r.command == Command::Saves ? "Manage saves" : "Restart game";
			ImWchar icon = disabled ? kIconLock : r.command == Command::Screenshot ? kIconCamera :
			               r.command == Command::Saves ? kIconFolderOpen : kIconRestart;
			c.text(x+22,mid,w-44,22,disabled ? IM_COL32(140,152,171,255) : white,label(icon,name));
			c.text(x+w-230,mid,202,19,dim,disabled ? "Cartridge only" : ">",1);
			if (selected)
				hint = r.command == Command::Screenshot ? "Capture the game without this menu." :
				       r.command == Command::Saves ? "Browse cartridge saves, Controller Pak files and save states." :
				                                    "Reset the Nintendo 64. Unsaved progress will be lost.";
			return;
		}
		const auto &s = sections[r.section];
		const auto &e = s.entries[r.entry];
		const bool editing = selected && mode != Mode::Browse;
		const bool toggle = e.type == M64TYPE_BOOL && !read_only(e);
		const std::string value = !editing ? value_text(s,e) : mode == Mode::EditText ? edit_text + "|" :
		                          mode == Mode::CaptureKey ? "Press a key" : "Press a button";
		const float split = w * (toggle ? .76f : .57f);
		c.text(x+18,mid,33,21,dim,has_icons ? utf8(setting_icon(e)) : "",.5f);
		c.text(x+62,mid,split-68,22,white,entry_label(e));
		if (toggle)
		{
			const bool on = get_int(s,e)!=0;
			c.text(x+split,mid,w-split-98,20,dim,value,1);
			c.box(x+w-78,mid-14,54,28,on ? blue : IM_COL32(87,102,124,255),14);
			c.dl->AddCircleFilled(c.pt(x+w-(on ? 39 : 63),mid),10*c.scale,on ? panel : white);
		}
		else
		{
			const bool arrows = !editing && !read_only(e) && control(e)!=Control::Key &&
			                    (e.type!=M64TYPE_STRING || (e.spec && !e.spec->choices.empty()));
			if (arrows)
			{
				c.text(x+split,mid,32,22,blue,"<",.5f);
				c.text(x+w-51,mid,32,22,blue,">",.5f);
			}
			c.text(x+split+34,mid,w-split-88,21,editing ? mint : white,value,.5f,editing && mode==Mode::EditText);
		}
		if (selected)
		{
			hint = read_only(e) ? "Set by Reality" : (e.spec && e.spec->live ? "Applies now" : "Next game");
			hint += "   /   " + (e.spec && !e.spec->note.empty() ? e.spec->note : e.help.empty() ? e.key : e.help);
		}
	}
	MenuAction draw_panel(Canvas &c, float x, float y, float w, float h, int slot)
	{
		card(c,x,y,w,h);
		const bool files_page = page_kind != Page::Main;
		const bool states = page_kind == Page::States;
		const bool modal = confirm_delete || confirm_restart;
		const bool browse = mode == Mode::Browse && !modal;
		const char *title = !files_page ? "Settings" : states ? "Load state" : "Manage saves";
		for (int j=0; j<4; ++j)
		{
			const ImU32 accents[] = {blue,mint,IM_COL32(255,206,97,255),IM_COL32(255,105,104,255)};
			c.box(x+35+j*41,y,41,3,accents[j]);
		}
		if (has_icons)
			c.text(x+38,y+54,46,35,blue,utf8(files_page ? kIconFolderOpen : kIconSettings),.5f);
		c.text(x+(has_icons ? 98 : 38),y+54,w-185,40,white,title);
		c.dl->AddCircle(c.pt(x+w-51,y+54),23*c.scale,line,32,2*c.scale);
		c.text(x+w-75,y+52,48,26,white,"x",.5f);
		if (browse && c.hit(x+w-78,y+26,54,56)) return MenuAction::Resume;

		if (!files_page)
		{
			const char *names[] = {"General","Video","Audio","Controllers","Nintendo 64"};
			const ImWchar icons[] = {kIconTune,kIconDisplay,kIconVolumeUp,kIconControllers,kIconChip};
			c.box(x,y+105,w,72,IM_COL32(0,0,0,32));
			const float tw = (w-44)/5;
			for (int j=0; j<5; ++j)
			{
				float tx = x+22+j*tw;
				if (browse && c.hit(tx,y+105,tw,72)) select_tab(j);
				if (j==tab)
				{
					c.box(tx+6,y+105,tw-12,72,IM_COL32(111,199,255,15));
					c.box(tx+6,y+174,tw-12,3,blue);
				}
				c.text(tx+4,y+140,tw-8,21,j==tab ? blue : dim,tw>155 ? label(icons[j],names[j]) : names[j],.5f);
			}
		}
		auto &t = tabs[tab];
		int &pos = files_page ? file_row : t.selected;
		float &scroll = files_page ? file_scroll : t.scroll;
		const int count = files_page ? int(files.size()) : int(t.rows.size());
		const float top = y+(files_page ? 110 : 184), bottom = y+h-146;
		const float area = bottom-top;
		const float left = x+32, width = w-64;
		auto heading = [&](int i) { return !files_page && (!i || t.rows[i].group != t.rows[i-1].group); };
		float total=0;
		for (int i=0; i<count; ++i)
		{
			float start=total;
			if (heading(i)) total+=44;
			total+=62;
			if (i==pos && reveal)
				scroll = std::max(total-area, std::min(scroll,start));
		}
		reveal=false;
		if (browse && c.input.wheel != 0)
		{
			// Keep controller focus visible after switching from the mouse.
			const int step = c.input.wheel > 0 ? -1 : 1;
			for (int n=0; n<count && n<std::abs(c.input.wheel); ++n)
			{
				int next = pos + step;
				if (!files_page && next >= 0 && next < count && t.rows[next].command == Command::Disc)
					next += step;
				if (next >= 0 && next < count) pos = next;
			}
			reveal = true;
			message.clear();
		}
		scroll=std::clamp(scroll,0.f,std::max(0.f,total-area));
		if (total>area)
			c.box(x+w-18,top+scroll*area/total,5,area*area/total,IM_COL32(129,159,189,146),3);
		std::string hint = files_page ? (states ? "Loading replaces your current progress." :
		                   "Cartridge and Controller Pak changes take effect on the next launch.") : "";
		c.dl->PushClipRect(c.pt(x,top),c.pt(x+w,bottom),true);
		float ry=top-scroll;
		int clicked=-1;
		if (!count)
			c.text(left,top+46,width,22,dim,files_page ? "No saves for this game yet." : "No settings registered.");
		for (int i=0; i<count; ++i)
		{
			if (heading(i))
			{
				auto group=t.rows[i].group;
				for (char &ch : group) if (ch>='a' && ch<='z') ch-=32;
				c.text(left+4,ry+22,width-8,18,mint,group);
				ry+=44;
			}
			if (i==pos) focus(c,left,ry+1,width,59);
			else c.box(left,ry+1,width,59,IM_COL32(255,255,255,9),9);
			if (files_page)
			{
				c.text(left+20,ry+30,width*.6f-24,22,white,files[i].label);
				c.text(left+width*.6f,ry+30,width*.4f-20,19,dim,files[i].detail,1);
			}
			else draw_setting(c,t.rows[i],left,ry,width,i==pos,hint);
			if (browse && c.hit(left,ry,width,61) && c.hit(x,top,w,area) &&
			    (files_page || t.rows[i].command != Command::Disc)) clicked=i;
			ry+=62;
		}
		c.dl->PopClipRect();
		c.box(x,y+h-142,w,1,line);
		const std::string &help = message.empty() ? hint : message;
		c.dl->PushClipRect(c.pt(left,y+h-137),c.pt(left+width,y+h-62),true);
		c.dl->AddText(ImGui::GetFont(),18*c.scale,c.pt(left,y+h-129),message.empty()?dim:mint,
		              help.c_str(),nullptr,width*c.scale);
		c.dl->PopClipRect();
		c.box(x,y+h-62,w,1,line);
		std::string keys = files_page ? (states ? "A  Load       B  Back" : "A  Delete       B  Back") :
		                   mode==Mode::EditText ? "Enter  Apply       Esc  Cancel" :
		                   !browse ? "Guide / Esc  Cancel capture" :
		                   w<750 ? "LB/RB  Tabs     D-pad  Move     A  Select     B  Back" :
		                   "LB / RB   Tabs             D-pad   Navigate             A   Select             B   Back";
		if (modal) keys = "Left / right   Choose        A   Confirm        B   Cancel";
		c.text(left,y+h-32,width,20,blue,keys,.5f);
		if (modal)
		{
			c.box(x,y,w,h,IM_COL32(4,8,15,200),26);
			float cy=y+h/2;
			card(c,x+35,cy-112,w-70,224);
			c.text(x+50,cy-58,w-100,25,white,confirm_restart ? "Restart game and lose unsaved progress?" :
			       "Delete " + files[file_row].label + "?",.5f);
			for (int i=0;i<2;i++)
			{
				float bw=(w-160)/2, bx=x+70+i*(bw+20);
				if (destructive==bool(i)) focus(c,bx,cy,bw,70);
				c.text(bx,cy+35,bw,23,white,i ? (confirm_restart ? "Restart" : "Delete") : "Cancel",.5f);
				if (c.hit(bx,cy,bw,70)) return confirm(i!=0);
			}
		}
		if (clicked>=0)
		{
			pos=clicked;
			reveal=true;
			message.clear();
			MenuInput press;
			press.accept=true;
			if (files_page)
				return files_input(press)==2 ? MenuAction::LoadState : MenuAction::None;
			const auto &r=t.rows[pos];
			if (r.command==Command::Setting)
			{
				const auto &e=sections[r.section].entries[r.entry];
				if (e.type!=M64TYPE_BOOL && (e.type!=M64TYPE_STRING || (e.spec && !e.spec->choices.empty())))
				{
					press.left=c.hit(left+width*.57f,top,35,area);
					press.right=c.hit(left+width-55,top,55,area);
				}
			}
			return settings_input(press,slot);
		}
		return MenuAction::None;
	}

	MenuAction confirm(bool yes)
	{
		if (confirm_restart)
		{
			confirm_restart=false;
			return yes ? MenuAction::Restart : MenuAction::None;
		}
		MenuInput press;
		press.accept=yes;
		press.cancel=!yes;
		files_input(press);
		reveal=true;
		return MenuAction::None;
	}

	void load_logo()
	{
		const auto path = std::filesystem::u8path(menu_fonts).parent_path().parent_path() / "branding" / "reality-menu.png";
		std::ifstream file(path, std::ios::binary);
		if (!file) return;
		std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		png_image image{};
		image.version=PNG_IMAGE_VERSION;
		if (!png_image_begin_read_from_memory(&image, bytes.data(), bytes.size())) return;
		if (image.width!=1344 || image.height!=756)
		{
			png_image_free(&image);
			return;
		}
		image.format=PNG_FORMAT_RGBA;
		std::vector<unsigned char> pixels(PNG_IMAGE_SIZE(image));
		if (!png_image_finish_read(&image,nullptr,pixels.data(),0,nullptr)) return;
		auto info=Vulkan::ImageCreateInfo::immutable_2d_image(image.width,image.height,VK_FORMAT_R8G8B8A8_UNORM);
		info.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
		info.initial_layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		Vulkan::ImageInitialData data={pixels.data(),0,0};
		logo=device->create_image(info,&data);
	}
};

GameMenu::GameMenu() : impl(new Impl)
{
}

GameMenu::~GameMenu() = default;

bool GameMenu::init(Vulkan::Device &device, const std::string &text_font, const std::string &icon_font,
                    const std::string &menu_fonts)
{
	auto &d = *impl;
	d.device = &device;
	d.text_font = text_font;
	d.icon_font = icon_font;
	d.menu_fonts = menu_fonts;
	if (!d.menu_fonts.empty() && d.menu_fonts.back() != '/' && d.menu_fonts.back() != '\\')
		d.menu_fonts += '/';

	Vulkan::ResourceLayout vertex_layout;
	vertex_layout.input_mask = 0x7;  // position, uv, colour
	vertex_layout.output_mask = 0x1; // colour + uv block
	vertex_layout.push_constant_size = sizeof(PushConstants);
	Vulkan::ResourceLayout fragment_layout;
	fragment_layout.input_mask = 0x1;
	fragment_layout.output_mask = 0x1;
	fragment_layout.sets[0].sampled_image_mask = 0x1;
	fragment_layout.sets[0].fp_mask = 0x1;
	fragment_layout.sets[0].array_size[0] = 1;
	d.program = device.request_program(RealityMenuShaders::__glsl_shader_vert_spv,
	                                   sizeof(RealityMenuShaders::__glsl_shader_vert_spv),
	                                   RealityMenuShaders::__glsl_shader_frag_spv,
	                                   sizeof(RealityMenuShaders::__glsl_shader_frag_spv), &vertex_layout,
	                                   &fragment_layout);
	if (!d.program)
		return false;

	ImGuiContext *previous = ImGui::GetCurrentContext();
	d.context = ImGui::CreateContext();
	d.load_logo();
	ImGui::SetCurrentContext(d.context);
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.LogFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
	ImGui::SetCurrentContext(previous);
	return true;
}

void GameMenu::set_config(const ConfigApi &config)
{
	impl->config = config;
}

void GameMenu::open()
{
	impl->open = true;
	impl->settings = false;
	impl->page_kind = Impl::Page::Main;
	impl->item = 0;
	impl->confirm_restart = impl->confirm_delete = false;
	impl->message.clear();
}

void GameMenu::close()
{
	if (impl->settings)
		impl->close_settings();
	impl->open = false;
}

bool GameMenu::is_open() const
{
	return impl->open;
}

bool GameMenu::wants_text() const
{
	return impl->open && impl->settings && impl->mode == Mode::EditText;
}

bool GameMenu::capturing() const
{
	return impl->open && impl->settings && impl->mode != Mode::Browse;
}

MenuAction GameMenu::update(const MenuInput &input, const MenuState &state, unsigned width, unsigned height,
                            float seconds)
{
	auto &d = *impl;
	if (!d.context || width == 0 || height == 0)
		return MenuAction::None;
	ImGuiContext *previous = ImGui::GetCurrentContext();
	ImGui::SetCurrentContext(d.context);

	// Collapse to a single card before shrinking below a readable scale.
	const float fit = std::min(float(width)/590.f, float(height)/600.f);
	const float scale = std::min(fit, std::max({.8f, float(height)/960.f, state.ui_scale*.82f}));
	const float px = std::round(std::max(12.f,22.f*scale));
	if (std::fabs(px - d.font_px) > 0.5f || std::fabs(scale - d.font_scale) > 0.01f)
		d.build_fonts(px, scale);

	ImGuiIO &io = ImGui::GetIO();
	io.DisplaySize = ImVec2(float(width), float(height));
	io.DeltaTime = std::max(seconds, 1.0f / 1000.0f);
	using Page = Impl::Page;
	MenuAction result = MenuAction::None;
	const bool click = input.mouse_valid && input.mouse_down && !d.mouse_was_down;
	d.mouse_was_down = input.mouse_down;
	int chosen = -1;
	if (d.open)
	{
		if (d.confirm_restart || d.confirm_delete)
		{
			if (input.cancel || input.accept)
				result = d.confirm(!input.cancel && d.destructive);
			else if (input.left || input.right)
				d.destructive = input.right;
		}
		else if (d.page_kind != Page::Main)
		{
			const int r = d.files_input(input);
			if (input.up || input.down) d.reveal = true;
			if (r == 2) result = MenuAction::LoadState;
			if (r == 1)
			{
				d.page_kind = Page::Main;
				d.message.clear();
				d.reveal = true;
			}
		}
		else if (d.settings)
			result = d.settings_input(input, state.slot);
		else if (input.cancel)
			result = MenuAction::Resume;
		else if (input.up || input.down)
			d.item = std::clamp(d.item + (input.up ? -1 : 1), 0, 4);
		else if (input.accept)
			chosen = d.item;
	}

	ImGui::NewFrame();
	if (d.open)
	{
		Impl::Canvas c{ImGui::GetBackgroundDrawList(), scale, input, click};
		const float w = width/scale, h = height/scale;
		const bool panel = d.settings || d.page_kind != Page::Main;
		const bool split = panel && w >= 1470;
		const float card_h = std::min(792.f,h-32);
		const float panel_w = std::min(966.f,w-32);
		const float left = (w-(split ? 1438.f : panel ? panel_w : 438.f))/2;
		const float top = (h-card_h)/2;
		c.box(0,0,w,h,IM_COL32(6,12,24,212));
		for (int j = -8; j <= 8; ++j)
			c.dl->AddLine(c.pt(w/2+w*j*.14f,0),c.pt(w/2-w*j*.14f,h),IM_COL32(100,190,255,32));
		for (float r=.92f; r>.12f; r*=.79f)
			c.box(w*(1-r)/2,h*(1-r)/2,w*r,h*r,IM_COL32(100,190,255,32),0,1);

		if (!panel || split)
		{
			const bool active = !d.confirm_restart && !d.confirm_delete && d.mode == Mode::Browse;
			int hit = d.draw_root(c,left,top,card_h,state,active);
			if (hit >= 0)
			{
				if (d.settings) d.close_settings();
				if (!d.settings)
				{
					d.page_kind = Page::Main;
					chosen = hit;
				}
			}
		}
		if (panel && chosen < 0)
		{
			const auto action = d.draw_panel(c,left+(split ? 472 : 0),top,panel_w,card_h,state.slot);
			if (result==MenuAction::None) result=action;
		}
	}
	ImGui::Render();
	ImGui::SetCurrentContext(previous);
	if (result!=MenuAction::None) return result;
	if (chosen>=0) d.item=chosen;
	switch (chosen)
	{
	case 0: return MenuAction::Resume;
	case 1: return MenuAction::SaveState;
	case 2: d.open_files_page(Page::States,state.slot); break;
	case 3: d.open_settings(); break;
	case 4: return MenuAction::Quit;
	}
	return MenuAction::None;
}

int GameMenu::chosen_slot() const
{
	return impl->slot_chosen;
}

void GameMenu::draw(Vulkan::CommandBuffer &cmd, const Vulkan::ImageView *game, unsigned width, unsigned height)
{
	auto &d = *impl;
	if (!d.context || !d.program)
		return;
	ImGuiContext *previous = ImGui::GetCurrentContext();
	ImGui::SetCurrentContext(d.context);
	ImDrawData *data = ImGui::GetDrawData();

	cmd.set_program(d.program);
	cmd.set_opaque_state();
	cmd.set_depth_test(false, false);
	cmd.set_cull_mode(VK_CULL_MODE_NONE);
	cmd.set_primitive_topology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	cmd.set_blend_enable(true);
	cmd.set_blend_factors(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
	                      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
	cmd.set_blend_op(VK_BLEND_OP_ADD);
	cmd.set_vertex_attrib(0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, pos));
	cmd.set_vertex_attrib(1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, uv));
	cmd.set_vertex_attrib(2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ImDrawVert, col));
	VkViewport viewport = {0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
	cmd.set_viewport(viewport);
	PushConstants pc = {{2.0f / float(width), 2.0f / float(height)}, {-1.0f, -1.0f}};
	cmd.push_constants(&pc, 0, sizeof(pc));

	// The game picture, letterboxed to 4:3 and dimmed behind the card.
	auto quad = [&](const Vulkan::ImageView &view, float x0, float y0, float x1, float y1, ImU32 colour) {
		auto *v = static_cast<ImDrawVert *>(cmd.allocate_vertex_data(0, 4 * sizeof(ImDrawVert), sizeof(ImDrawVert)));
		const ImVec2 white_uv = ImGui::GetIO().Fonts->TexUvWhitePixel;
		const bool textured = &view != &d.font_image->get_view();
		v[0] = {ImVec2(x0, y0), textured ? ImVec2(0, 0) : white_uv, colour};
		v[1] = {ImVec2(x1, y0), textured ? ImVec2(1, 0) : white_uv, colour};
		v[2] = {ImVec2(x1, y1), textured ? ImVec2(1, 1) : white_uv, colour};
		v[3] = {ImVec2(x0, y1), textured ? ImVec2(0, 1) : white_uv, colour};
		auto *idx = static_cast<uint16_t *>(cmd.allocate_index_data(6 * sizeof(uint16_t), VK_INDEX_TYPE_UINT16));
		const uint16_t order[6] = {0, 1, 2, 0, 2, 3};
		std::memcpy(idx, order, sizeof(order));
		cmd.set_texture(0, 0, view, Vulkan::StockSampler::LinearClamp);
		cmd.set_scissor({{0, 0}, {width, height}});
		cmd.draw_indexed(6);
	};
	if (game)
	{
		float w = float(width), h = float(width) * 3.0f / 4.0f;
		if (h > float(height))
		{
			h = float(height);
			w = h * 4.0f / 3.0f;
		}
		const float x = (float(width) - w) * 0.5f, y = (float(height) - h) * 0.5f;
		quad(*game, x, y, x + w, y + h, IM_COL32_WHITE);
	}
	if (data && data->TotalVtxCount > 0)
	{
		const ImVec2 scale(2.0f / data->DisplaySize.x, 2.0f / data->DisplaySize.y);
		PushConstants ui = {{scale.x, scale.y},
		                    {-1.0f - data->DisplayPos.x * scale.x, -1.0f - data->DisplayPos.y * scale.y}};
		cmd.push_constants(&ui, 0, sizeof(ui));
		for (int n = 0; n < data->CmdListsCount; ++n)
		{
			const ImDrawList *list = data->CmdLists[n];
			auto *vtx = cmd.allocate_vertex_data(0, size_t(list->VtxBuffer.Size) * sizeof(ImDrawVert),
			                                     sizeof(ImDrawVert));
			std::memcpy(vtx, list->VtxBuffer.Data, size_t(list->VtxBuffer.Size) * sizeof(ImDrawVert));
			auto *idx = cmd.allocate_index_data(size_t(list->IdxBuffer.Size) * sizeof(ImDrawIdx),
			                                    sizeof(ImDrawIdx) == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
			std::memcpy(idx, list->IdxBuffer.Data, size_t(list->IdxBuffer.Size) * sizeof(ImDrawIdx));
			for (const ImDrawCmd &c : list->CmdBuffer)
			{
				if (c.UserCallback || c.ElemCount == 0)
					continue;
				const float x0 = std::max(0.0f, c.ClipRect.x - data->DisplayPos.x);
				const float y0 = std::max(0.0f, c.ClipRect.y - data->DisplayPos.y);
				const float x1 = std::min(float(width), c.ClipRect.z - data->DisplayPos.x);
				const float y1 = std::min(float(height), c.ClipRect.w - data->DisplayPos.y);
				if (x1 <= x0 || y1 <= y0)
					continue;
				const auto *view = reinterpret_cast<const Vulkan::ImageView *>(uintptr_t(c.GetTexID()));
				cmd.set_texture(0, 0, view ? *view : d.font_image->get_view(), Vulkan::StockSampler::LinearClamp);
				cmd.set_scissor({{int32_t(x0), int32_t(y0)}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}});
				cmd.draw_indexed(c.ElemCount, 1, c.IdxOffset, int32_t(c.VtxOffset));
			}
		}
	}
	ImGui::SetCurrentContext(previous);
}
} // namespace Reality
