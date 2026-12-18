// Reality's in-game menu. See game_menu.h.
//
// The main page is the Arcadia game menu, built as Coppermine builds it
// (ui/xui/popup-menu.cc, RootPopupMenu): a 720-pixel cream card; "Game menu" in
// Roboto Condensed 26 with a close button; the "ARCADIA / ..." caption; tiles in
// Roboto Condensed 34 with Font Awesome icons, 1.85 lines tall: Resume game; Save
// state, Load state; Controllers, Settings; Change disc, Screenshot; Restart game,
// Manage saves; and, below a rule, a borderless blue "Return to library". The N64
// has no discs, so Change disc is shown greyed out to keep the layout.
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

constexpr ImWchar kIconRanges[] = {
	kIconPlay, kIconPlay, kIconSave, kIconSave, kIconFolderOpen, kIconFolderOpen, kIconSlot, kIconSlot,
	kIconCamera, kIconCamera, kIconRestart, kIconRestart, kIconFullscreen, kIconFullscreen,
	kIconVolumeUp, kIconVolumeUp, kIconVolumeOff, kIconVolumeOff, kIconFastForward, kIconFastForward,
	kIconBack, kIconBack, kIconLogout, kIconLogout, kIconSettings, kIconSettings,
	kIconControllers, kIconControllers, kIconChevronLeft, kIconChevronRight, kIconLock, kIconLock, 0,
};

// Font Awesome 6 code points, as Coppermine's menu uses them (IconsFontAwesome6.h).
constexpr ImWchar kFaCirclePlay = 0xf144;
constexpr ImWchar kFaDownload = 0xf019;
constexpr ImWchar kFaClockRotateLeft = 0xf1da;
constexpr ImWchar kFaGamepad = 0xf11b;
constexpr ImWchar kFaGears = 0xf085;
constexpr ImWchar kFaCompactDisc = 0xf51f;
constexpr ImWchar kFaCamera = 0xf030;
constexpr ImWchar kFaArrowsRotate = 0xf021;
constexpr ImWchar kFaFloppyDisk = 0xf0c7;
constexpr ImWchar kFaArrowLeft = 0xf060;
constexpr ImWchar kFaRanges[] = {0xf000, 0xf8ff, 0}; // ICON_MIN_FA .. ICON_MAX_FA

// Main page: tile 0 spans the card, tiles 1-8 are two columns, the footer is below a rule.
constexpr int kLastTile = 8;
constexpr int kFooter = kLastTile + 1;
enum Tile
{
	TileResume, TileSave, TileLoad, TileControllers, TileSettings, TileChangeDisc, TileScreenshot,
	TileRestart, TileManageSaves,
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
	ImFont *caption = nullptr; // Roboto Medium 16
	ImFont *medium = nullptr;  // Roboto Condensed 26
	ImFont *tiles = nullptr;   // Roboto Condensed 34 + Font Awesome 18
	bool has_fa = false;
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
	int file_row = 0, previous_file_row = -1;
	bool confirm_delete = false;
	int slot_chosen = 0;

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

	void build_fonts(float px, float scale)
	{
		ImGuiIO &io = ImGui::GetIO();
		io.Fonts->Clear();
		auto font_file = [&](const char *name) { return menu_fonts + name; };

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

		// The Arcadia game menu, at Coppermine's sizes (FontManager::Rebuild).
		auto menu_font = [&](const char *file, float size) -> ImFont * {
			const std::string path = font_file(file);
			if (file_exists(path))
				if (ImFont *f = io.Fonts->AddFontFromFileTTF(path.c_str(), size * scale))
					return f;
			return body;
		};
		caption = menu_font("Roboto-Medium.ttf", 16.0f);
		medium = menu_font("RobotoCondensed-Regular.ttf", 26.0f);
		tiles = menu_font("RobotoCondensed-Regular.ttf", 34.0f);
		has_fa = false;
		const std::string fa = font_file("font_awesome_6_1_1_solid.min.otf");
		if (tiles != body && file_exists(fa))
		{
			ImFontConfig icons;
			icons.MergeMode = true;
			icons.GlyphOffset = ImVec2(0, -3 * scale);
			icons.GlyphMinAdvanceX = 32.0f * scale;
			has_fa = io.Fonts->AddFontFromFileTTF(fa.c_str(), 18.0f * scale, &icons, kFaRanges) != nullptr;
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
		ImGui::StyleColorsLight(&style);
	}

	std::string fa_label(ImWchar icon, const char *text) const
	{
		return has_fa ? utf8(icon) + "  " + text : std::string(text);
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
		// Change disc is greyed out on the N64: step past it, or stay put.
		if (item == TileChangeDisc)
		{
			if (dy > 0)
				item = TileRestart;
			else if (dy < 0)
				item = TileControllers;
			else
				item = i;
		}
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
		previous_file_row = -1;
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
				confirm_delete = true;
		}
		return 0;
	}

	void draw_files(float line, float full, float card_height)
	{
		ImGuiIO &io = ImGui::GetIO();
		const bool states = page_kind == Page::States;
		if (files.empty())
			ImGui::TextWrapped("%s", "There are no saves for this game yet.");
		else
		{
			const float row_h = line * 1.5f;
			const float wanted = (row_h + ImGui::GetStyle().ItemSpacing.y) * float(files.size());
			const float list_h = std::max(row_h * 3.0f, std::min(wanted, card_height - line * 9.5f));
			ImGui::BeginChild("files", ImVec2(full, list_h));
			const float row_w = ImGui::GetContentRegionAvail().x;
			for (int i = 0; i < int(files.size()); i++)
			{
				const SaveFile &f = files[size_t(i)];
				const bool focused = i == file_row;
				std::string value = f.detail;
				if (focused && confirm_delete)
					value = "A delete   B keep";
				if (focused)
				{
					ImGui::PushStyleColor(ImGuiCol_Button, confirm_delete ? IM_COL32(160, 30, 30, 255) : kBlue);
					ImGui::PushStyleColor(ImGuiCol_ButtonHovered, confirm_delete ? IM_COL32(160, 30, 30, 255) : kBlue);
					ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
				}
				ImGui::PushID(i);
				const ImVec2 pos = ImGui::GetCursorScreenPos();
				if (ImGui::Button(f.label.c_str(), ImVec2(row_w, row_h)) && !confirm_delete)
				{
					file_row = i;
					MenuInput click;
					click.accept = true;
					pending_click = files_input(click);
				}
				if (ImGui::IsItemHovered() && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f) && !confirm_delete)
					file_row = i;
				const float vw = ImGui::CalcTextSize(value.c_str()).x;
				ImGui::GetWindowDrawList()->AddText(
				    ImVec2(pos.x + row_w - line * 0.6f - vw, pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f),
				    focused ? IM_COL32_WHITE : (f.path.empty() ? IM_COL32(120, 120, 120, 255) : kBlue), value.c_str());
				ImGui::PopID();
				if (focused)
				{
					ImGui::PopStyleColor(3);
					if (file_row != previous_file_row)
						ImGui::SetScrollHereY();
				}
			}
			previous_file_row = file_row;
			ImGui::EndChild();
		}
		ImGui::PushTextWrapPos(0.0f);
		if (!message.empty())
			ImGui::TextColored(kGrey, "%s", message.c_str());
		else if (states)
			ImGui::TextColored(kGrey, "%s", "Loading a state replaces the game's progress since then.");
		else
			ImGui::TextColored(kGrey, "%s",
			                   "Deleting a cartridge save or Controller Pak takes effect when the game next starts; "
			                   "until then the game keeps what it has loaded.");
		ImGui::PopTextWrapPos();
		ImGui::TextColored(kGrey, "%s", states ? "A load   B back" : "A delete   B back");
	}

	int pending_click = 0;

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

	// Settings pages: text about 1/36 of the output height. The game menu: Coppermine's
	// sizes times its scale.
	const float px = std::round(std::clamp(float(height) / 36.0f, 15.0f, 60.0f));
	const float scale = std::max(1.0f, state.ui_scale);
	if (std::fabs(px - d.font_px) > 0.5f || std::fabs(scale - d.font_scale) > 0.01f)
		d.build_fonts(px, scale);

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

	using Page = Impl::Page;
	int chosen = -1;
	bool close_requested = false;
	MenuAction result = MenuAction::None;
	if (d.open && d.settings)
	{
		if (d.settings_input(input))
			d.close_settings();
	}
	else if (d.open && d.page_kind != Page::Main)
	{
		const int r = d.files_input(input);
		if (r == 2)
			result = MenuAction::LoadState;
		else if (r == 1)
			d.page_kind = Page::Main;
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
	if (d.open && !d.settings && d.page_kind == Page::Main)
	{
		// The Arcadia game menu, as Coppermine draws it (PopupMenu::Draw, RootPopupMenu).
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * scale, 12 * scale));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * scale, 5 * scale));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6 * scale);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * scale, 8 * scale));
		ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
		ImGui::PushStyleColor(ImGuiCol_WindowBg, kPaper);
		ImGui::PushStyleColor(ImGuiCol_Text, kInk);
		ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(238, 233, 226, 255));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(210, 217, 250, 255));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(181, 193, 249, 255));
		ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
		                        ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSize(ImVec2(std::max(1.0f, std::min(720.0f * scale, io.DisplaySize.x - 16.0f)), 0),
		                         ImGuiCond_Always);
		ImGui::SetNextWindowBgAlpha(0.98f);
		ImGui::PushFont(d.caption);
		if (ImGui::Begin("###PopupMenu", nullptr,
		                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
		                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav))
		{
			const float panel_width = ImGui::GetContentRegionAvail().x;
			const float gap = ImGui::GetStyle().ItemSpacing.x;
			const float tile_width = (panel_width - gap) / 2.0f;

			ImGui::PushFont(d.medium);
			ImGui::TextUnformatted("Game menu");
			ImGui::PopFont();
			ImGui::SameLine();
			const float close_width = ImGui::CalcTextSize("x").x + 2.0f * ImGui::GetStyle().FramePadding.x;
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - close_width));
			if (ImGui::Button("x##CloseGameMenu"))
				close_requested = true;
			ImGui::TextColored(kGrey, "%s", state.launched_by_arcadia ? "ARCADIA / REALITY" : "REALITY");
			ImGui::PushFont(d.tiles);
			const float tile_height = ImGui::GetTextLineHeightWithSpacing() * 1.85f;
			ImGui::PopFont();

			auto tile = [&](int index, const std::string &label, float width, bool footer = false,
			                bool disabled = false) {
				ImGui::PushFont(d.tiles);
				ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, footer ? 0.0f : 1.0f);
				ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(179, 174, 165, 255));
				const bool focused = d.item == index;
				ImGui::PushStyleColor(ImGuiCol_Button, focused ? kBlue : kPaper);
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, focused ? kBlue : IM_COL32(226, 231, 252, 255));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, kBlue);
				ImGui::PushStyleColor(ImGuiCol_Text, focused ? IM_COL32_WHITE
				                                     : footer ? kBlue
				                                     : disabled ? IM_COL32(160, 156, 150, 255)
				                                                : kInk);
				if (disabled)
				{
					ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kPaper);
					ImGui::PushStyleColor(ImGuiCol_ButtonActive, kPaper);
				}
				ImGui::PushID(index);
				const bool pressed = ImGui::Button(label.c_str(), ImVec2(width, tile_height)) && !disabled;
				if (!disabled && ImGui::IsItemHovered() && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f))
					d.item = index;
				ImGui::PopID();
				ImGui::PopStyleColor(disabled ? 7 : 5);
				ImGui::PopStyleVar();
				ImGui::PopFont();
				if (pressed)
					chosen = index;
			};

			tile(TileResume, d.fa_label(kFaCirclePlay, "Resume game"), panel_width);
			tile(TileSave, d.fa_label(kFaDownload, "Save state"), tile_width);
			ImGui::SameLine();
			tile(TileLoad, d.fa_label(kFaClockRotateLeft, "Load state"), tile_width);
			tile(TileControllers, d.fa_label(kFaGamepad, "Controllers"), tile_width);
			ImGui::SameLine();
			tile(TileSettings, d.fa_label(kFaGears, "Settings"), tile_width);
			tile(TileChangeDisc, d.fa_label(kFaCompactDisc, "Change disc"), tile_width, false, true);
			ImGui::SameLine();
			tile(TileScreenshot, d.fa_label(kFaCamera, "Screenshot"), tile_width);
			tile(TileRestart, d.fa_label(kFaArrowsRotate, "Restart game"), tile_width);
			ImGui::SameLine();
			tile(TileManageSaves, d.fa_label(kFaFloppyDisk, "Manage saves"), tile_width);
			ImGui::Spacing();
			ImGui::Separator();
			tile(kFooter, d.fa_label(kFaArrowLeft, state.launched_by_arcadia ? "Return to library" : "Quit Reality"),
			     panel_width, true);
		}
		ImGui::End();
		ImGui::PopFont();
		ImGui::PopStyleColor(5);
		ImGui::PopStyleVar(7);
	}
	else if (d.open)
	{
		// Reality's own pages: Settings, Load state, Manage saves.
		ImGui::PushFont(d.body);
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
		if (ImGui::Begin("Reality page###RealityPage", nullptr,
		                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
		                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
		                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
		                     ImGuiWindowFlags_NoScrollbar))
		{
			const char *title = d.settings ? "Settings" : d.page_kind == Page::States ? "Load state" : "Manage saves";
			ImGui::TextUnformatted(title);
			ImGui::SameLine();
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - line));
			if (ImGui::SmallButton("x##ClosePage"))
			{
				if (d.settings)
					d.close_settings();
				else
					d.page_kind = Page::Main;
			}
			ImGui::TextColored(kGrey, "%s", state.launched_by_arcadia ? "ARCADIA / REALITY" : "REALITY");
			const float full = ImGui::GetContentRegionAvail().x;
			if (d.settings)
			{
				const float top = ImGui::GetCursorPosY();
				ImGui::PushTextWrapPos(0.0f);
				ImGui::TextColored(kGrey, "%s", "N64 core: Mupen64Plus (GPL-2.0+)\nParaLLEl-RDP (MIT)  /  cxd4 (CC0)");
				ImGui::PopTextWrapPos();
				d.draw_settings(state, line, full, card_height - (ImGui::GetCursorPosY() - top));
			}
			else
				d.draw_files(line, full, card_height);
		}
		ImGui::End();
		ImGui::PopStyleColor(7);
		ImGui::PopStyleVar(6);
		ImGui::PopFont();
		if (d.pending_click == 2)
			result = MenuAction::LoadState;
		else if (d.pending_click == 1)
			d.page_kind = Page::Main;
		d.pending_click = 0;
	}
	ImGui::Render();
	ImGui::SetCurrentContext(previous);

	if (result != MenuAction::None)
	{
		d.page_kind = Page::Main;
		return result;
	}
	if (close_requested && chosen < 0)
	{
		d.open = false;
		return MenuAction::Resume;
	}
	switch (chosen)
	{
	case TileResume: return MenuAction::Resume;
	case TileSave: return MenuAction::SaveState;
	case TileLoad: d.open_files_page(Page::States, state.slot); return MenuAction::None;
	case TileControllers: d.open_settings("Input-Reality"); return MenuAction::None;
	case TileSettings: d.open_settings(nullptr); return MenuAction::None;
	case TileScreenshot: return MenuAction::Screenshot;
	case TileRestart: return MenuAction::Restart;
	case TileManageSaves: d.open_files_page(Page::Saves, state.slot); return MenuAction::None;
	case kFooter: return MenuAction::Quit;
	default: return MenuAction::None;
	}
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
	// Coppermine leaves the game picture as it is behind the game menu; the busier
	// Settings pages get a light veil so their text stays easy to read.
	if (d.open && d.font_image && (d.settings || d.page_kind != Impl::Page::Main))
		quad(d.font_image->get_view(), 0, 0, float(width), float(height), IM_COL32(0, 0, 0, 90));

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
