// Reality's in-game menu. See game_menu.h.
//
// Layout, colours and navigation match the Arcadia game menu in Titan and
// Coppermine: a cream card with "Resume game" across the top, two columns of tiles,
// and "Return to library" below a rule. The focused tile is Arcadia blue.
//
// The Settings page lists every setting in the emulator's registry (Mupen64Plus's
// configuration API): the core's, the hotkeys, the RSP's and Reality's plugins'. A
// small catalogue below gives the better-known ones a label and a proper control;
// anything else is shown under its own name with a control that fits its type.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include "game_menu.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

constexpr ImWchar kIconRanges[] = {
	kIconPlay, kIconPlay, kIconSave, kIconSave, kIconFolderOpen, kIconFolderOpen, kIconSlot, kIconSlot,
	kIconCamera, kIconCamera, kIconRestart, kIconRestart, kIconFullscreen, kIconFullscreen,
	kIconVolumeUp, kIconVolumeUp, kIconVolumeOff, kIconVolumeOff, kIconFastForward, kIconFastForward,
	kIconBack, kIconBack, kIconLogout, kIconLogout, kIconSettings, kIconSettings,
	kIconControllers, kIconControllers, kIconChevronLeft, kIconChevronRight, kIconLock, kIconLock, 0,
};

// Main page: tile 0 spans the card, tiles 1-10 are two columns, the footer is below a rule.
constexpr int kLastTile = 10;
constexpr int kFooter = kLastTile + 1;
enum Tile
{
	TileResume, TileSave, TileLoad, TileControllers, TileSettings, TileSlot, TileScreenshot,
	TileRestart, TileFullscreen, TileSound, TileFastForward,
};

constexpr ImU32 kBlue = IM_COL32(15, 35, 173, 255);
constexpr ImU32 kPaper = IM_COL32(249, 246, 241, 255);
constexpr ImU32 kInk = IM_COL32(24, 24, 25, 255);
const ImVec4 kGrey(0.4f, 0.4f, 0.4f, 1.0f);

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
		       "Reality is built without Mupen64Plus's on-screen display, so this has no effect.");
		toggle("Core", "EnableDebugger", "Debugger", false,
		       "Reality is built without Mupen64Plus's debugger, so this has no effect.");
		for (const char *path : {"SharedDataPath", "SaveStatePath", "ScreenshotPath", "SaveSRAMPath"})
			fixed("Core", path, "", "Reality sets this at every launch from Arcadia's folders.", C::ReadOnly);
		toggle("Core", "GbCameraVideoCaptureBackend1", "Game Boy Camera capture backend");
		// Hotkeys
		fixed("CoreEvents", "Kbd Mapping *", "", "", C::Key);
		fixed("CoreEvents", "Joy Mapping *", "",
		      "A Mupen64Plus joystick event, such as J0B6 (joystick 0, button 6). Reality's own controller hotkeys "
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
	std::string text_font, icon_font;
	ImGuiContext *context = nullptr;
	float font_px = 0.0f; // size the atlas was built for
	bool has_icons = false;
	bool open = false;
	int item = 0;
	bool mouse_was_down = false;

	// Settings page
	ConfigApi config;
	bool settings = false;
	std::vector<Section> sections;
	int section = 0;
	int row = 0;
	int previous_row = -1;
	Mode mode = Mode::Browse;
	std::string edit_text;
	bool dirty = false;
	std::string message;

	~Impl()
	{
		if (context)
			ImGui::DestroyContext(context);
	}

	void build_fonts(float px)
	{
		ImGuiIO &io = ImGui::GetIO();
		io.Fonts->Clear();
		ImFontConfig text;
		text.OversampleH = 2;
		text.OversampleV = 2;
		ImFont *font = nullptr;
		if (file_exists(text_font))
			font = io.Fonts->AddFontFromFileTTF(text_font.c_str(), px, &text);
		if (!font)
		{
			ImFontConfig fallback;
			fallback.SizePixels = px;
			font = io.Fonts->AddFontDefault(&fallback);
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
		io.FontDefault = font;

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

		ImGuiStyle &style = ImGui::GetStyle();
		style = ImGuiStyle();
		ImGui::StyleColorsLight(&style);
	}

	std::string label(ImWchar icon, const char *text) const
	{
		return has_icons ? utf8(icon) + "  " + text : std::string(text);
	}

	void move(int dx, int dy)
	{
		const int i = item;
		if (dy < 0 && i > 0)
			item = i == kFooter ? kLastTile - 1 : std::max(0, i - 2);
		else if (dy > 0 && i < kFooter)
			item = i == 0 ? 1 : std::min(kFooter, i + 2);
		else if (dx < 0 && i > 0 && i <= kLastTile && i % 2 == 0)
			--item;
		else if (dx > 0 && i > 0 && i < kLastTile && i % 2 == 1)
			++item;
	}

	// ----- settings model -----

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

	void changed(const Section &s, const Entry &e)
	{
		dirty = true;
		if (config.changed)
			config.changed(s.name, e.key);
	}

	void set_int(const Section &s, const Entry &e, int v)
	{
		if (e.type == M64TYPE_FLOAT)
		{
			const float f = float(v);
			config.set_parameter(s.handle, e.key.c_str(), M64TYPE_FLOAT, &f);
		}
		else
			config.set_parameter(s.handle, e.key.c_str(), e.type == M64TYPE_BOOL ? M64TYPE_BOOL : M64TYPE_INT, &v);
		changed(s, e);
	}

	void set_float(const Section &s, const Entry &e, float v)
	{
		if (e.type != M64TYPE_FLOAT)
			return set_int(s, e, int(std::lround(v)));
		config.set_parameter(s.handle, e.key.c_str(), M64TYPE_FLOAT, &v);
		changed(s, e);
	}

	void set_string(const Section &s, const Entry &e, const std::string &v)
	{
		if (e.type == M64TYPE_STRING)
		{
			config.set_parameter(s.handle, e.key.c_str(), M64TYPE_STRING, v.c_str());
			changed(s, e);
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
			if (code == 0)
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
			set_int(s, e, int(std::lround(v)));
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

	void open_settings(const char *first_section)
	{
		load_sections();
		settings = true;
		section = 0;
		for (size_t i = 0; i < sections.size(); i++)
			if (first_section && sections[i].name == first_section)
				section = int(i);
		row = 0;
		previous_row = -1;
		mode = Mode::Browse;
		message.clear();
	}

	void close_settings()
	{
		if (dirty && config.save_file)
			config.save_file();
		dirty = false;
		settings = false;
		mode = Mode::Browse;
	}

	void change_section(int dir)
	{
		const int n = int(sections.size());
		if (n == 0)
			return;
		section = (section + dir + n) % n;
		row = 0;
		previous_row = -1;
		message.clear();
	}

	// One frame of input on the Settings page; returns true when it should close.
	bool settings_input(const MenuInput &in)
	{
		if (sections.empty())
			return in.cancel;
		section = std::clamp(section, 0, int(sections.size()) - 1);
		const Section &sec = sections[size_t(section)];
		row = std::clamp(row, 0, int(sec.entries.size()) - 1);
		const Entry &e = sec.entries[size_t(row)];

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
			else if (in.key == 27)
				mode = Mode::Browse;
			return false;
		case Mode::CaptureKey:
			// Any key becomes the hotkey (Esc included); B on the controller cancels.
			if (in.key)
			{
				set_int(sec, e, in.key);
				mode = Mode::Browse;
			}
			else if (in.pad_control == "b" || in.pad_control == "back")
				mode = Mode::Browse;
			return false;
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
				set_string(sec, e, edit_text);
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
			return false;
		case Mode::Browse:
			break;
		}

		if (in.cancel)
			return true;
		if (in.page_prev || in.page_next)
		{
			change_section(in.page_next ? 1 : -1);
			return false;
		}
		if (in.up && row > 0)
			row--;
		if (in.down && row + 1 < int(sec.entries.size()))
			row++;
		if (in.up || in.down)
			message.clear();
		const Entry &cur = sec.entries[size_t(row)];
		if (in.left)
			adjust(sec, cur, -1);
		if (in.right)
			adjust(sec, cur, 1);
		if (in.accept)
			activate(sec, cur);
		return false;
	}

	void draw_settings(const MenuState &state, float line, float full, float card_height)
	{
		(void)state;
		ImGuiIO &io = ImGui::GetIO();
		if (sections.empty())
		{
			ImGui::TextWrapped("%s", "The emulator's settings could not be read.");
			ImGui::TextColored(kGrey, "%s", "B back");
			return;
		}
		const Section &sec = sections[size_t(section)];

		// Section switcher: < LB   Video (1 of 12)   RB >
		const std::string left = has_icons ? utf8(kIconChevronLeft) + " LB" : "< LB";
		const std::string right = has_icons ? "RB " + utf8(kIconChevronRight) : "RB >";
		char title[128];
		std::snprintf(title, sizeof(title), "%s   (%d of %d)", sec.label.c_str(), section + 1, int(sections.size()));
		const float arrow_w = line * 3.2f;
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		int page = 0;
		if (ImGui::Button(left.c_str(), ImVec2(arrow_w, line * 1.6f)))
			page = -1;
		ImGui::SameLine();
		ImGui::PushStyleColor(ImGuiCol_Button, kBlue);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kBlue);
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, kBlue);
		ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
		ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.5f, 0.5f));
		ImGui::Button(title, ImVec2(std::max(1.0f, full - 2.0f * (arrow_w + spacing)), line * 1.6f));
		ImGui::PopStyleVar();
		ImGui::PopStyleColor(4);
		ImGui::SameLine();
		if (ImGui::Button(right.c_str(), ImVec2(arrow_w, line * 1.6f)))
			page = 1;

		// Rows: label on the left, value on the right.
		const float row_h = line * 1.5f;
		const float wanted = (row_h + ImGui::GetStyle().ItemSpacing.y) * float(sec.entries.size());
		const float list_h = std::max(row_h * 3.0f, std::min(wanted, card_height - line * 12.5f));
		ImGui::BeginChild("rows", ImVec2(full, list_h), ImGuiChildFlags_None, ImGuiWindowFlags_None);
		const float row_w = ImGui::GetContentRegionAvail().x;
		for (int i = 0; i < int(sec.entries.size()); i++)
		{
			const Entry &e = sec.entries[size_t(i)];
			const bool focused = i == row;
			const bool locked = read_only(e);
			std::string value = value_text(sec, e);
			if (focused && mode == Mode::CapturePad)
				value = "Press a button...";
			else if (focused && mode == Mode::CaptureKey)
				value = "Press a key...";
			else if (focused && mode == Mode::EditText)
				value = edit_text + "_";
			if (locked && has_icons)
				value = utf8(kIconLock) + " " + value;
			if (focused)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, kBlue);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kBlue);
				ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
			}
			ImGui::PushID(i);
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			if (ImGui::Button(entry_label(e).c_str(), ImVec2(row_w, row_h)) && mode == Mode::Browse)
			{
				row = i;
				activate(sec, e);
			}
			if (ImGui::IsItemHovered() && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f) &&
			    mode == Mode::Browse)
				row = i;
			const float vw = ImGui::CalcTextSize(value.c_str()).x;
			const float max_vw = row_w * 0.5f;
			auto *dl = ImGui::GetWindowDrawList();
			dl->PushClipRect(ImVec2(pos.x + row_w - max_vw - line * 0.6f, pos.y),
			                 ImVec2(pos.x + row_w - line * 0.4f, pos.y + row_h), true);
			dl->AddText(ImVec2(pos.x + row_w - line * 0.6f - std::min(vw, max_vw),
			                   pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f),
			            focused ? IM_COL32_WHITE : (locked ? IM_COL32(120, 120, 120, 255) : kBlue), value.c_str());
			dl->PopClipRect();
			ImGui::PopID();
			if (focused)
			{
				ImGui::PopStyleColor(3);
				if (row != previous_row)
					ImGui::SetScrollHereY();
			}
		}
		previous_row = row;
		ImGui::EndChild();

		// Help for the focused setting, in a fixed-height box so the card doesn't jump.
		const Entry &e = sec.entries[size_t(std::clamp(row, 0, int(sec.entries.size()) - 1))];
		std::string help = e.help;
		if (e.spec && !e.spec->note.empty())
			help = help.empty() ? e.spec->note : help + " " + e.spec->note;
		if (!message.empty())
			help = message;
		const char *when = read_only(e) ? "Set by Reality."
		                   : (e.spec && e.spec->live) ? "Applies now."
		                                              : "Applies the next time a game starts.";
		ImGui::BeginChild("help", ImVec2(full, line * 3.3f), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextColored(kGrey, "%s %s  (%s: %s)", when, help.c_str(), sec.name.c_str(), e.key.c_str());
		ImGui::PopTextWrapPos();
		ImGui::EndChild();

		const char *hint = "A change   Left / right adjust   LB / RB section   B back";
		if (mode == Mode::CapturePad)
			hint = "Press the button or trigger to use   Back cancels";
		else if (mode == Mode::CaptureKey)
			hint = "Press the key to use   B on the controller cancels";
		else if (mode == Mode::EditText)
			hint = "Type, then Enter   Esc cancels";
		ImGui::TextColored(kGrey, "%s", hint);

		if (page != 0 && mode == Mode::Browse)
			change_section(page);
	}
};

GameMenu::GameMenu() : impl(new Impl)
{
}

GameMenu::~GameMenu() = default;

bool GameMenu::init(Vulkan::Device &device, const std::string &text_font, const std::string &icon_font)
{
	auto &d = *impl;
	d.device = &device;
	d.text_font = text_font;
	d.icon_font = icon_font;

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
	impl->item = 0;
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

	// Size the text to the output: about 1/36 of its height, as Titan's menu is on a
	// 1080p screen.
	const float px = std::round(std::clamp(float(height) / 36.0f, 15.0f, 60.0f));
	if (std::fabs(px - d.font_px) > 0.5f)
		d.build_fonts(px);

	ImGuiIO &io = ImGui::GetIO();
	io.DisplaySize = ImVec2(float(width), float(height));
	io.DeltaTime = std::max(seconds, 1.0f / 1000.0f);
	if (input.mouse_valid)
		io.AddMousePosEvent(input.mouse_x, input.mouse_y);
	else
		io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
	if (input.mouse_down != d.mouse_was_down)
	{
		io.AddMouseButtonEvent(0, input.mouse_down);
		d.mouse_was_down = input.mouse_down;
	}
	if (input.wheel != 0.0f)
		io.AddMouseWheelEvent(0.0f, input.wheel);

	int chosen = -1;
	bool close_requested = false;
	if (d.open && d.settings)
	{
		if (d.settings_input(input))
			d.close_settings();
	}
	else if (d.open)
	{
		if (input.up) d.move(0, -1);
		if (input.down) d.move(0, 1);
		if (input.left) d.move(-1, 0);
		if (input.right) d.move(1, 0);
		if (input.accept) chosen = d.item;
		close_requested = input.cancel;
	}

	ImGui::NewFrame();
	if (d.open)
	{
		const float line = ImGui::GetTextLineHeightWithSpacing();
		const float card_width = std::max(1.0f, std::min(line * 39.0f, io.DisplaySize.x - line));
		const float card_height = std::max(1.0f, io.DisplaySize.y - line);
		ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
		                        ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSizeConstraints(ImVec2(card_width, 0), ImVec2(card_width, card_height));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, line * 0.55f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(line * 0.65f, line * 0.65f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(line * 0.45f, line * 0.4f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, line * 0.3f);
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, kPaper);
		ImGui::PushStyleColor(ImGuiCol_ChildBg, kPaper);
		ImGui::PushStyleColor(ImGuiCol_Text, kInk);
		ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(179, 174, 165, 255));
		ImGui::PushStyleColor(ImGuiCol_Button, kPaper);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(226, 231, 252, 255));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(210, 218, 252, 255));
		if (ImGui::Begin("Game menu###RealityGameMenu", nullptr,
		                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
		                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
		                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
		                     ImGuiWindowFlags_NoScrollbar))
		{
			ImGui::TextUnformatted(d.settings ? "Settings" : "Game menu");
			ImGui::SameLine();
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - line));
			if (ImGui::SmallButton("x##CloseGameMenu"))
			{
				if (d.settings)
					d.close_settings();
				else
					close_requested = true;
			}
			ImGui::TextColored(kGrey, "%s", state.launched_by_arcadia ? "ARCADIA / REALITY" : "REALITY");

			const float full = ImGui::GetContentRegionAvail().x;
			if (d.settings)
				d.draw_settings(state, line, full, card_height);
			else
			{
				char slot_text[32];
				std::snprintf(slot_text, sizeof(slot_text), "State slot %d", state.slot);
				const std::string labels[kFooter + 1] = {
					d.label(kIconPlay, "Resume game"),
					d.label(kIconSave, "Save state"),
					d.label(kIconFolderOpen, "Load state"),
					d.label(kIconControllers, "Controllers"),
					d.label(kIconSettings, "Settings"),
					d.label(kIconSlot, slot_text),
					d.label(kIconCamera, "Screenshot"),
					d.label(kIconRestart, "Restart game"),
					d.label(kIconFullscreen, state.fullscreen ? "Windowed" : "Full screen"),
					d.label(state.muted ? kIconVolumeOff : kIconVolumeUp, state.muted ? "Sound off" : "Sound on"),
					d.label(kIconFastForward, state.fast_forward ? "Fast forward on" : "Fast forward off"),
					state.launched_by_arcadia ? d.label(kIconBack, "Return to library")
					                          : d.label(kIconLogout, "Quit Reality"),
				};
				const float tile = (full - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
				for (int i = 0; i <= kFooter; ++i)
				{
					if (i == kFooter)
					{
						ImGui::Spacing();
						ImGui::Separator();
					}
					else if (i > 0 && i % 2 == 0)
						ImGui::SameLine();
					const bool focused = i == d.item;
					if (focused)
					{
						ImGui::PushStyleColor(ImGuiCol_Button, kBlue);
						ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kBlue);
						ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
					}
					else if (i == kFooter)
						ImGui::PushStyleColor(ImGuiCol_Text, kBlue);
					ImGui::PushID(i);
					if (ImGui::Button(labels[i].c_str(), ImVec2(i == 0 || i == kFooter ? full : tile, line * 2.0f)))
						chosen = i;
					if (ImGui::IsItemHovered() && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f))
						d.item = i;
					ImGui::PopID();
					if (focused)
						ImGui::PopStyleColor(3);
					else if (i == kFooter)
						ImGui::PopStyleColor();
				}
				ImGui::Spacing();
				ImGui::TextColored(kGrey, "%s", "A select   B close   Back + LB / RB quick save / load");
			}
		}
		ImGui::End();
		ImGui::PopStyleColor(7);
		ImGui::PopStyleVar(6);
	}
	ImGui::Render();
	ImGui::SetCurrentContext(previous);

	if (close_requested && chosen < 0)
	{
		d.open = false;
		return MenuAction::Resume;
	}
	switch (chosen)
	{
	case TileResume: return MenuAction::Resume;
	case TileSave: return MenuAction::SaveState;
	case TileLoad: return MenuAction::LoadState;
	case TileControllers: d.open_settings("Input-Reality"); return MenuAction::None;
	case TileSettings: d.open_settings(nullptr); return MenuAction::None;
	case TileSlot: return MenuAction::NextSlot;
	case TileScreenshot: return MenuAction::Screenshot;
	case TileRestart: return MenuAction::Restart;
	case TileFullscreen: return MenuAction::Fullscreen;
	case TileSound: return MenuAction::Sound;
	case TileFastForward: return MenuAction::FastForward;
	case kFooter: return MenuAction::Quit;
	default: return MenuAction::None;
	}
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
	if (d.open && d.font_image)
		quad(d.font_image->get_view(), 0, 0, float(width), float(height), IM_COL32(0, 0, 0, 120));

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
