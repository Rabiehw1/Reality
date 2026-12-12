// Reality's in-game menu. See game_menu.h.
//
// Layout, colours and navigation match the Arcadia game menu in Titan and
// Coppermine: a cream card with "Resume game" across the top, two columns of tiles,
// and "Return to library" below a rule. The focused tile is Arcadia blue.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include "game_menu.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>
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

constexpr ImWchar kIconRanges[] = {
	kIconPlay, kIconPlay, kIconSave, kIconSave, kIconFolderOpen, kIconFolderOpen, kIconSlot, kIconSlot,
	kIconCamera, kIconCamera, kIconRestart, kIconRestart, kIconFullscreen, kIconFullscreen,
	kIconVolumeUp, kIconVolumeUp, kIconVolumeOff, kIconVolumeOff, kIconFastForward, kIconFastForward,
	kIconBack, kIconBack, kIconLogout, kIconLogout, 0,
};

// Tile 0 spans the card; tiles 1-8 are two columns; the footer is below a rule.
constexpr int kLastTile = 8;
constexpr int kFooter = kLastTile + 1;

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
	int previous_item = -1;
	bool mouse_was_down = false;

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

void GameMenu::open()
{
	impl->open = true;
	impl->item = 0;
	impl->previous_item = -1;
}

void GameMenu::close()
{
	impl->open = false;
}

bool GameMenu::is_open() const
{
	return impl->open;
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

	int chosen = -1;
	if (d.open)
	{
		if (input.up) d.move(0, -1);
		if (input.down) d.move(0, 1);
		if (input.left) d.move(-1, 0);
		if (input.right) d.move(1, 0);
		if (input.accept) chosen = d.item;
	}
	bool close_requested = d.open && input.cancel;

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
		ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(249, 246, 241, 255));
		ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(24, 24, 25, 255));
		ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(179, 174, 165, 255));
		ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(249, 246, 241, 255));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(226, 231, 252, 255));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(210, 218, 252, 255));
		if (ImGui::Begin("Game menu###RealityGameMenu", nullptr,
		                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
		                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
		                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
		                     ImGuiWindowFlags_NoScrollbar))
		{
			ImGui::TextUnformatted("Game menu");
			ImGui::SameLine();
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - line));
			if (ImGui::SmallButton("x##CloseGameMenu"))
				close_requested = true;
			ImGui::TextColored(ImVec4(0.4f, 0.4f, 0.4f, 1.0f), "%s",
			                   state.launched_by_arcadia ? "ARCADIA / REALITY" : "REALITY");

			char slot_text[32];
			std::snprintf(slot_text, sizeof(slot_text), "State slot %d", state.slot);
			const std::string labels[kFooter + 1] = {
				d.label(kIconPlay, "Resume game"),
				d.label(kIconSave, "Save state"),
				d.label(kIconFolderOpen, "Load state"),
				d.label(kIconSlot, slot_text),
				d.label(kIconCamera, "Screenshot"),
				d.label(kIconRestart, "Restart game"),
				d.label(kIconFullscreen, state.fullscreen ? "Windowed" : "Full screen"),
				d.label(state.muted ? kIconVolumeOff : kIconVolumeUp, state.muted ? "Sound off" : "Sound on"),
				d.label(kIconFastForward, state.fast_forward ? "Fast forward on" : "Fast forward off"),
				state.launched_by_arcadia ? d.label(kIconBack, "Return to library") : d.label(kIconLogout, "Quit Reality"),
			};

			const float full = ImGui::GetContentRegionAvail().x;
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
					ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(15, 35, 173, 255));
					ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(15, 35, 173, 255));
					ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
				}
				else if (i == kFooter)
					ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(15, 35, 173, 255));
				ImGui::PushID(i);
				if (ImGui::Button(labels[i].c_str(), ImVec2(i == 0 || i == kFooter ? full : tile, line * 2.0f)))
					chosen = i;
				if (ImGui::IsItemHovered() && ImGui::GetIO().MouseDelta.x * ImGui::GetIO().MouseDelta.x +
				                                      ImGui::GetIO().MouseDelta.y * ImGui::GetIO().MouseDelta.y > 0.0f)
					d.item = i;
				ImGui::PopID();
				if (focused)
				{
					ImGui::PopStyleColor(3);
					if (d.item != d.previous_item)
						ImGui::SetScrollHereY();
				}
				else if (i == kFooter)
					ImGui::PopStyleColor();
			}
			d.previous_item = d.item;
			ImGui::Spacing();
			ImGui::TextColored(ImVec4(0.4f, 0.4f, 0.4f, 1.0f), "%s",
			                   "A select   B close   Back + LB / RB quick save / load");
		}
		ImGui::End();
		ImGui::PopStyleColor(6);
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
	case 0: return MenuAction::Resume;
	case 1: return MenuAction::SaveState;
	case 2: return MenuAction::LoadState;
	case 3: return MenuAction::NextSlot;
	case 4: return MenuAction::Screenshot;
	case 5: return MenuAction::Restart;
	case 6: return MenuAction::Fullscreen;
	case 7: return MenuAction::Sound;
	case 8: return MenuAction::FastForward;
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
