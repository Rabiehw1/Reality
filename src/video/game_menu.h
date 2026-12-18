// Reality's in-game menu: the Arcadia game menu that Coppermine and Titan show (same
// tiles, order, fonts, sizes and colours as Coppermine's), drawn with Dear ImGui
// through ParaLLEl-RDP's Vulkan device. Its Settings, Load state and Manage saves
// pages are Reality's own.
//
// The menu knows nothing about windows or controllers: the video plugin feeds it
// navigation input and the emulator's state, and carries out the action it returns.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#pragma once

#include <functional>
#include <memory>
#include <string>

#include "m64p_config.h"
#include "m64p_types.h"

namespace Vulkan
{
class Device;
class CommandBuffer;
class ImageView;
} // namespace Vulkan

namespace Reality
{
enum class MenuAction
{
	None,
	Resume,
	SaveState,
	LoadState,
	Settings,
	Controllers,
	NextSlot,
	Screenshot,
	Restart,
	Fullscreen,
	Sound,
	FastForward,
	Quit,
};

// What the tiles show; read from the emulator each frame.
struct MenuState
{
	int slot = 0;
	bool muted = false;
	bool fast_forward = false;
	bool fullscreen = false;
	bool launched_by_arcadia = false;
	// Interface scale, as Coppermine works it out: the display's DPI over 96, at least 1.
	float ui_scale = 1.0f;
};

// One frame of input. Directions and buttons are presses (edges), not held state.
struct MenuInput
{
	bool up = false, down = false, left = false, right = false;
	bool accept = false; // A / Enter
	bool menu = false; // Guide / Escape always cancel binding capture
	bool cancel = false; // B / Esc: close the menu, or leave Settings
	bool page_prev = false, page_next = false; // LB / RB, Page Up / Page Down: settings sections
	// For settings that take a controller button or a key: the control pressed this frame.
	std::string pad_control;  // SDL controller name ("a", "lefttrigger"...), empty if none
	int key = 0;              // SDL keycode, 0 if none
	// Text typed this frame (UTF-8) and Backspace, for text settings.
	std::string text;
	bool backspace = false;
	float wheel = 0.0f;
	bool mouse_valid = false;
	float mouse_x = 0.0f, mouse_y = 0.0f; // in output pixels
	bool mouse_down = false;
};

// The emulator's settings registry (Mupen64Plus's configuration API), which the
// Settings page shows in full.
struct ConfigApi
{
	ptr_ConfigListSections list_sections = nullptr;
	ptr_ConfigOpenSection open_section = nullptr;
	ptr_ConfigListParameters list_parameters = nullptr;
	ptr_ConfigGetParameter get_parameter = nullptr;
	ptr_ConfigSetParameter set_parameter = nullptr;
	ptr_ConfigGetParameterHelp get_help = nullptr;
	ptr_ConfigSaveFile save_file = nullptr;
	// Name of an SDL keycode, for keyboard hotkeys.
	std::function<std::string(int)> key_name;
	// Called after a setting changes, so the emulator can apply it straight away.
	std::function<void(const std::string &section, const std::string &key)> changed;
};

class GameMenu
{
public:
	GameMenu();
	~GameMenu();
	GameMenu(const GameMenu &) = delete;
	GameMenu &operator=(const GameMenu &) = delete;

	// text_font and icon_font are TrueType files; a missing text font falls back to
	// ImGui's built-in font, a missing icon font just drops the icons.
	// text_font: the Settings page's text (Segoe UI); icon_font: its icons (Material
	// Symbols); menu_fonts: the folder with the Arcadia menu's fonts (Roboto Condensed,
	// Roboto Medium and Font Awesome, as Coppermine ships them).
	bool init(Vulkan::Device &device, const std::string &text_font, const std::string &icon_font,
	          const std::string &menu_fonts);
	// The save-state slot chosen in Load state (for MenuAction::LoadState).
	int chosen_slot() const;
	void set_config(const ConfigApi &config);

	void open();
	void close();
	bool is_open() const;
	// The Settings page is taking typed text (the plugin then turns on text input).
	bool wants_text() const;
	// The Settings page is waiting for a button, key or text, so plain directions and
	// B / Esc should not be treated as navigation.
	bool capturing() const;

	// Lays out one frame for an output of width x height pixels and returns the tile
	// that was chosen this frame, if any.
	MenuAction update(const MenuInput &input, const MenuState &state, unsigned width, unsigned height,
	                  float seconds);

	// Records the frame laid out by update(): the game picture (letterboxed to 4:3 and
	// dimmed) and the menu. Must be inside a render pass the size of the output.
	// `game` must be in SHADER_READ_ONLY_OPTIMAL layout, or null.
	void draw(Vulkan::CommandBuffer &cmd, const Vulkan::ImageView *game, unsigned width, unsigned height);

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};
} // namespace Reality
