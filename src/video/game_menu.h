// Reality's in-game menu: the Arcadia two-column game menu that Titan and Coppermine
// show, drawn with Dear ImGui through ParaLLEl-RDP's Vulkan device.
//
// The menu knows nothing about windows or controllers: the video plugin feeds it
// navigation input and the emulator's state, and carries out the action it returns.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#pragma once

#include <memory>
#include <string>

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
};

// One frame of input. Directions and buttons are presses (edges), not held state.
struct MenuInput
{
	bool up = false, down = false, left = false, right = false;
	bool accept = false; // A / Enter
	bool cancel = false; // B / Esc: close the menu
	bool mouse_valid = false;
	float mouse_x = 0.0f, mouse_y = 0.0f; // in output pixels
	bool mouse_down = false;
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
	bool init(Vulkan::Device &device, const std::string &text_font, const std::string &icon_font);

	void open();
	void close();
	bool is_open() const;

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
