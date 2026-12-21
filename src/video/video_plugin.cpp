// Reality video: the Mupen64Plus graphics plugin that drives ParaLLEl-RDP.
//
// The N64's RDP (graphics chip) is emulated at the hardware level on the GPU with
// Vulkan compute. There is no high-level graphics path and no per-game hack: every
// RDP command the game's own microcode produces is executed as the chip would.
//
// RDP command lists are processed synchronously: when a game asks the RDP to sync
// (SyncFull), we wait for the GPU so RDRAM holds the finished frame before the CPU
// can look at it. That costs some speed and buys correctness for the many games
// that read or modify rendered images.
//
// In a window, the controller's Guide button, Back + Start, or Escape opens the Arcadia game
// menu (game_menu.cpp) over the paused game.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#define M64P_PLUGIN_PROTOTYPES 1
#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_plugin.h"
#include "m64p_types.h"
#include "m64p_vidext.h"

#include "context.hpp"
#include "device.hpp"
#include "logging.hpp"
#include "rdp_device.hpp"
#include "wsi.hpp"

#include "game_menu.h"
#include "arcadia_startup.h"

#include <SDL.h>
#include "../startup_gate.h"
#include <SDL_syswm.h>
#include "../../shared/tv_pad.h"
#include "../../shared/tv_window.h"
#include <SDL_vulkan.h>

#include <windows.h>
#define GET_PROC(h, n) reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(h), n))

namespace
{
constexpr int kPluginVersion = 0x000100;
constexpr int kGfxApiVersion = 0x020200;
constexpr const char *kPluginName = "Reality ParaLLEl-RDP";

// Core callbacks and functions.
void (*g_debug_callback)(void *, int, const char *) = nullptr;
void *g_debug_context = nullptr;
GFX_INFO g_gfx = {};

ptr_CoreDoCommand CoreDoCommand;
ptr_ConfigOpenSection ConfigOpenSection;
ptr_ConfigSetDefaultInt ConfigSetDefaultInt;
ptr_ConfigSetDefaultBool ConfigSetDefaultBool;
ptr_ConfigGetParamInt ConfigGetParamInt;
ptr_ConfigGetParamBool ConfigGetParamBool;
ptr_VidExt_InitWithRenderMode VidExt_InitWithRenderMode;
ptr_VidExt_Quit VidExt_Quit;
ptr_VidExt_SetVideoMode VidExt_SetVideoMode;
ptr_VidExt_SetCaption VidExt_SetCaption;
ptr_VidExt_ToggleFullScreen VidExt_ToggleFullScreen;
ptr_VidExt_ResizeWindow VidExt_ResizeWindow;
ptr_VidExt_VK_GetSurface VidExt_VK_GetSurface;
ptr_VidExt_VK_GetInstanceExtensions VidExt_VK_GetInstanceExtensions;

m64p_handle g_config = nullptr;

void log_message(int level, const char *fmt, ...)
{
	char buffer[1024];
	va_list args;
	va_start(args, fmt);
	std::vsnprintf(buffer, sizeof(buffer), fmt, args);
	va_end(args);
	if (g_debug_callback)
		g_debug_callback(g_debug_context, level, buffer);
}

class VulkanStartupLog final : public Util::LoggingInterface
{
public:
	VulkanStartupLog() { Util::set_thread_logging_interface(this); }
	~VulkanStartupLog() override { Util::set_thread_logging_interface(nullptr); }

	bool log(const char *tag, const char *fmt, va_list args) override
	{
		char message[2048];
		std::vsnprintf(message, sizeof(message), fmt, args);
		message[std::strcspn(message, "\r\n")] = '\0';
		const int level = std::strcmp(tag, "[ERROR]: ") == 0 ? M64MSG_ERROR :
		                  std::strcmp(tag, "[WARN]: ") == 0 ? M64MSG_WARNING : M64MSG_INFO;
		log_message(level, "%s", message);
		return true;
	}
};

// Settings (section "Video-Reality").
struct Settings
{
	bool headless = false;    // render without a window (tests)
	bool fullscreen = false;
	int window_width = 960;
	int window_height = 720;
	int upscale = 1;          // 1, 2, 4 or 8
	bool vi_filters = true;   // master switch for the console's own video filters
	bool vi_aa = true, vi_dither_filter = true, vi_divot_filter = true, vi_gamma_dither = true;
	bool vi_scale = true, vi_serrate = true;
	bool crop_overscan = false;
	int downscale_steps = 0;
	bool upscale_deinterlacing = true;
	bool persist_frame = true;
	bool vsync = true;
	bool native_texture_lod = false;
	bool native_resolution_tex_rect = true;
	bool super_sampled_readback = false;
	bool super_sampled_dither = true;
	bool synchronous_rdp = true;
} g_settings;
int startup_fullscreen = -1; // A TV launch must not change the saved desktop preference.

void load_settings()
{
	if (!ConfigOpenSection || ConfigOpenSection("Video-Reality", &g_config) != M64ERR_SUCCESS)
		return;
	ConfigSetDefaultBool(g_config, "Headless", false, "Render without a window (automated tests)");
	ConfigSetDefaultBool(g_config, "Fullscreen", false, "Start in full screen");
	ConfigSetDefaultInt(g_config, "WindowWidth", 960, "Window width");
	ConfigSetDefaultInt(g_config, "WindowHeight", 720, "Window height");
	ConfigSetDefaultInt(g_config, "Upscale", 1, "Internal resolution: 1, 2, 4 or 8 times the console's");
	ConfigSetDefaultBool(g_config, "VIFilters", true, "Apply the console's video output filters");
	ConfigSetDefaultBool(g_config, "CropOverscan", false, "Crop the black overscan border");
	ConfigSetDefaultBool(g_config, "VSync", true, "Wait for the display's refresh");
	// ParaLLEl-RDP's own options.
	ConfigSetDefaultBool(g_config, "VIAntiAliasing", true,
	                     "The console's anti-aliasing of polygon edges at video output (with VIFilters on)");
	ConfigSetDefaultBool(g_config, "VIDitherFilter", true,
	                     "The console's dither filter, which smooths 16-bit colour banding (with VIFilters on)");
	ConfigSetDefaultBool(g_config, "VIDivotFilter", true,
	                     "The console's divot filter, which removes single-pixel gaps on edges (with VIFilters on)");
	ConfigSetDefaultBool(g_config, "VIGammaDither", true, "The console's gamma dithering (with VIFilters on)");
	ConfigSetDefaultBool(g_config, "VIScale", true, "Scale the picture as the console's video interface does");
	ConfigSetDefaultBool(g_config, "VISerrate", true, "Interlaced output in games that use it");
	ConfigSetDefaultInt(g_config, "DownscaleSteps", 0,
	                    "Halve an upscaled picture this many times before display (0-3); sharper anti-aliasing");
	ConfigSetDefaultBool(g_config, "UpscaleDeinterlacing", true,
	                     "Deinterlace by upscaling each field (off: weave, only for test suites)");
	ConfigSetDefaultBool(g_config, "PersistFrameOnInvalidInput", true,
	                     "Keep showing the last picture when a game briefly sets an invalid video mode");
	ConfigSetDefaultBool(g_config, "NativeTextureLOD", false,
	                     "Choose mipmap levels as at native resolution when upscaling (fixes some games' textures)");
	ConfigSetDefaultBool(g_config, "NativeResolutionTexRect", true,
	                     "Draw 2D rectangles at native resolution when upscaling (avoids filtering seams)");
	ConfigSetDefaultBool(g_config, "SuperSampledReadback", false,
	                     "When upscaling, let games read back the full-resolution picture (slower)");
	ConfigSetDefaultBool(g_config, "SuperSampledDither", true, "When upscaling, dither at the higher resolution");
	ConfigSetDefaultBool(g_config, "SynchronousRDP", true,
	                     "Wait for the GPU when a game syncs the graphics chip (accurate; off is faster but "
	                     "breaks games that read their own frames)");
	g_settings.headless = ConfigGetParamBool(g_config, "Headless");
	g_settings.fullscreen = startup_fullscreen < 0 ? ConfigGetParamBool(g_config, "Fullscreen") : startup_fullscreen != 0;
	g_settings.window_width = std::max(320, ConfigGetParamInt(g_config, "WindowWidth"));
	g_settings.window_height = std::max(240, ConfigGetParamInt(g_config, "WindowHeight"));
	int up = ConfigGetParamInt(g_config, "Upscale");
	g_settings.upscale = up >= 8 ? 8 : up >= 4 ? 4 : up >= 2 ? 2 : 1;
	g_settings.vi_filters = ConfigGetParamBool(g_config, "VIFilters");
	g_settings.crop_overscan = ConfigGetParamBool(g_config, "CropOverscan");
	g_settings.vsync = ConfigGetParamBool(g_config, "VSync");
	g_settings.vi_aa = ConfigGetParamBool(g_config, "VIAntiAliasing");
	g_settings.vi_dither_filter = ConfigGetParamBool(g_config, "VIDitherFilter");
	g_settings.vi_divot_filter = ConfigGetParamBool(g_config, "VIDivotFilter");
	g_settings.vi_gamma_dither = ConfigGetParamBool(g_config, "VIGammaDither");
	g_settings.vi_scale = ConfigGetParamBool(g_config, "VIScale");
	g_settings.vi_serrate = ConfigGetParamBool(g_config, "VISerrate");
	g_settings.downscale_steps = std::clamp(ConfigGetParamInt(g_config, "DownscaleSteps"), 0, 3);
	g_settings.upscale_deinterlacing = ConfigGetParamBool(g_config, "UpscaleDeinterlacing");
	g_settings.persist_frame = ConfigGetParamBool(g_config, "PersistFrameOnInvalidInput");
	g_settings.native_texture_lod = ConfigGetParamBool(g_config, "NativeTextureLOD");
	g_settings.native_resolution_tex_rect = ConfigGetParamBool(g_config, "NativeResolutionTexRect");
	g_settings.super_sampled_readback = ConfigGetParamBool(g_config, "SuperSampledReadback");
	g_settings.super_sampled_dither = ConfigGetParamBool(g_config, "SuperSampledDither");
	g_settings.synchronous_rdp = ConfigGetParamBool(g_config, "SynchronousRDP");
}

// For Reality's freeze detector, which reads these from another thread: a count
// that moves on every VI and every game-menu frame, whether the menu is open, and
// what the plugin is busy with right now (nullptr when it is not inside a call).
std::atomic<unsigned> g_activity{0};
std::atomic<bool> g_menu_open{false};
void (CALL *refresh_controllers)() = nullptr;
std::atomic<const char *> g_busy{nullptr};
std::atomic<unsigned> g_last_command{0xffffffffu};

int core_state(m64p_core_param param);

// The core's game window (it makes the one SDL window, for Vulkan).
SDL_Window *game_window()
{
	if (SDL_Window *w = SDL_GetKeyboardFocus())
		return w;
	if (SDL_Window *w = SDL_GetMouseFocus())
		return w;
	// Not focused, for example minimized or behind another window.
	for (Uint32 id = 1; id < 64; id++)
		if (SDL_Window *w = SDL_GetWindowFromID(id))
			if (SDL_GetWindowFlags(w) & SDL_WINDOW_VULKAN)
				return w;
	return nullptr;
}

// False while the game window has nothing to draw into: minimized, hidden, or no
// area. Windows gives a minimized window's surface a size of 0 x 0, and asking for
// a swapchain then waits for the window to come back. The window is run by this
// same thread, so that wait used to last forever (Reality froze when minimized).
bool window_can_present()
{
	SDL_Window *w = game_window();
	if (tv_pad::private_session()) private_tv::follow_display(w);
	if (!w)
		return true;
	if (SDL_GetWindowFlags(w) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN))
		return false;
	SDL_SysWMinfo info;
	SDL_VERSION(&info.version);
	if (SDL_GetWindowWMInfo(w, &info) && info.subsystem == SDL_SYSWM_WINDOWS)
	{
		HWND hwnd = info.info.win.window;
		RECT rc{};
		if (IsIconic(hwnd) || !IsWindowVisible(hwnd) || !GetClientRect(hwnd, &rc) || rc.right <= rc.left ||
		    rc.bottom <= rc.top)
			return false;
	}
	return true;
}

// Window system glue: the core's video extension owns the SDL window and gives us a
// Vulkan surface for it.
class CoreWSIPlatform : public Vulkan::WSIPlatform
{
public:
	VkSurfaceKHR create_surface(VkInstance instance, VkPhysicalDevice) override
	{
		VkSurfaceKHR surface = VK_NULL_HANDLE;
		if (VidExt_VK_GetSurface(reinterpret_cast<void **>(&surface), instance) != M64ERR_SUCCESS)
		{
			log_message(M64MSG_ERROR, "could not get a Vulkan surface for the window");
			return VK_NULL_HANDLE;
		}
		return surface;
	}

	void destroy_surface(VkInstance, VkSurfaceKHR) override
	{
		// The core's window code owns the surface.
	}

	std::vector<const char *> get_instance_extensions() override
	{
		const char **list = nullptr;
		uint32_t count = 0;
		std::vector<const char *> out;
		if (VidExt_VK_GetInstanceExtensions(&list, &count) == M64ERR_SUCCESS)
			out.assign(list, list + count);
		return out;
	}

	uint32_t get_surface_width() override { return width; }
	uint32_t get_surface_height() override { return height; }
	bool alive(Vulkan::WSI &) override { return true; }
	void poll_input() override { SDL_PumpEvents(); }
	void poll_input_async(Granite::InputTrackerHandler *) override {}

	// Granite calls this when the window has no area to draw into. Reality skips
	// drawing while minimized, so this is a fallback: keep the window's messages
	// flowing so it can be restored (or closed), and wait for it to have an area.
	void block_until_wsi_forward_progress(Vulkan::WSI &) override
	{
		get_frame_timer().enter_idle();
		while (!window_can_present() && core_state(M64CORE_EMU_STATE) != M64EMU_STOPPED)
		{
			SDL_PumpEvents();
			g_activity.fetch_add(1); // waiting on the window, not frozen
			SDL_Delay(10);
		}
		SDL_Delay(10);
		get_frame_timer().leave_idle();
	}

	void set_size(unsigned w, unsigned h)
	{
		if (w != width || h != height)
		{
			width = w;
			height = h;
			resize = true;
		}
	}

	unsigned width = 960;
	unsigned height = 720;
};

// A request means "show the paused menu", never "toggle". The event lives
// exactly as long as this renderer. No synthetic keyboard or Guide input.
class TvPauseRequest
{
	HANDLE event = nullptr;

public:
	TvPauseRequest() = default;
	TvPauseRequest(const TvPauseRequest &) = delete;
	TvPauseRequest &operator=(const TvPauseRequest &) = delete;
	~TvPauseRequest() { if (event) CloseHandle(event); }

	bool listen()
	{
		const auto name = L"Local\\Arcadia.GameMenu.Pause.v1." + std::to_wstring(GetCurrentProcessId());
		event = CreateEventW(nullptr, FALSE, FALSE, name.c_str());
		if (event && GetLastError() == ERROR_ALREADY_EXISTS)
		{
			CloseHandle(event);
			event = nullptr;
		}
		return event != nullptr;
	}

	bool consume() const
	{
		return event && WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
	}
};

struct Renderer
{
	private_tv::ActivationGuard activation;
	std::unique_ptr<CoreWSIPlatform> platform;
	std::unique_ptr<Vulkan::WSI> wsi;            // windowed
	std::unique_ptr<Vulkan::Context> context;    // headless
	std::unique_ptr<Vulkan::Device> device;      // headless
	std::unique_ptr<RDP::CommandProcessor> processor;
	Vulkan::Device *active_device = nullptr;
	bool windowed = false;

	// The in-game menu and the picture it is drawn over.
	std::unique_ptr<Reality::GameMenu> menu;
	TvPauseRequest tv_pause;
	bool menu_ready = false;
	bool menu_failed = false;
	Vulkan::ImageHandle shown;
	bool fast_forward = false;
	unsigned skipped = 0;

	// Last scanned-out frame, for screenshots and test dumps (RGBA8).
	std::vector<RDP::RGBA> last_frame;
	unsigned last_width = 0;
	unsigned last_height = 0;
};
std::unique_ptr<Renderer> g_renderer;
std::filesystem::path startup_movie;
uintptr_t launcher_cover = 0;
int *startup_cancelled = nullptr;
bool trace_first_game_frame = false;

// RDP command list state. Commands can straddle two ProcessRDPList calls.
std::vector<uint32_t> g_cmd_words;
void (*g_render_callback)(int) = nullptr;
// Front-end hook, called once per vertical interrupt (VI). It returns non-zero when it
// wants this frame's picture (headless runs only read back the frames they keep).
int (*g_vi_hook)(unsigned vi) = nullptr;
unsigned g_vi_count = 0;


struct BusyScope
{
	const char *previous;
	explicit BusyScope(const char *what) : previous(g_busy.exchange(what)) {}
	~BusyScope() { g_busy.store(previous); }
};

void apply_quirks(RDP::CommandProcessor &p)
{
	RDP::Quirks quirks;
	quirks.set_native_texture_lod(g_settings.native_texture_lod);
	quirks.set_native_resolution_tex_rect(g_settings.native_resolution_tex_rect);
	p.set_quirks(quirks);
}

bool create_processor(Renderer &r)
{
	// ParaLLEl-RDP imports the emulated RDRAM directly into the GPU's address space,
	// which needs a page-aligned pointer.
	const size_t rdram_size = (g_gfx.version >= 2 && g_gfx.RDRAM_SIZE) ? *g_gfx.RDRAM_SIZE : 0x800000;
	const uintptr_t align = r.active_device->get_device_features().host_memory_properties.minImportedHostPointerAlignment;
	const uintptr_t base = reinterpret_cast<uintptr_t>(g_gfx.RDRAM);
	const uintptr_t aligned_base = base & ~(uintptr_t(align ? align : 4096) - 1);
	const size_t offset = base - aligned_base;
	size_t span = rdram_size + offset;
	const size_t a = align ? align : 4096;
	span = (span + a - 1) & ~(a - 1);

	RDP::CommandProcessorFlags flags = 0;
	switch (g_settings.upscale)
	{
	case 2: flags |= RDP::COMMAND_PROCESSOR_FLAG_UPSCALING_2X_BIT; break;
	case 4: flags |= RDP::COMMAND_PROCESSOR_FLAG_UPSCALING_4X_BIT; break;
	case 8: flags |= RDP::COMMAND_PROCESSOR_FLAG_UPSCALING_8X_BIT; break;
	default: break;
	}
	if (g_settings.upscale > 1 && g_settings.super_sampled_dither)
		flags |= RDP::COMMAND_PROCESSOR_FLAG_SUPER_SAMPLED_DITHER_BIT;
	if (g_settings.upscale > 1 && g_settings.super_sampled_readback)
		flags |= RDP::COMMAND_PROCESSOR_FLAG_SUPER_SAMPLED_READ_BACK_BIT;

	r.processor = std::make_unique<RDP::CommandProcessor>(*r.active_device, reinterpret_cast<void *>(aligned_base),
	                                                      offset, rdram_size, rdram_size / 2, flags);
	if (!r.processor->device_is_supported())
	{
		log_message(M64MSG_ERROR, "this GPU or driver cannot run ParaLLEl-RDP (Vulkan 1.1 with "
		                          "external host memory is required)");
		r.processor.reset();
		return false;
	}
	(void)span;
	apply_quirks(*r.processor);
	return true;
}

bool init_headless(Renderer &r)
{
	if (!Vulkan::Context::init_loader(nullptr))
	{
		log_message(M64MSG_ERROR, "Vulkan loader not found");
		return false;
	}
	r.context = std::make_unique<Vulkan::Context>();
	if (!r.context->init_instance_and_device(nullptr, 0, nullptr, 0))
	{
		log_message(M64MSG_ERROR, "could not create a Vulkan device");
		return false;
	}
	r.device = std::make_unique<Vulkan::Device>();
	r.device->set_context(*r.context);
	r.active_device = r.device.get();
	return true;
}

bool init_windowed(Renderer &r)
{
	if (VidExt_InitWithRenderMode(M64P_RENDER_VULKAN) != M64ERR_SUCCESS)
	{
		log_message(M64MSG_ERROR, "could not start the video window in Vulkan mode");
		return false;
	}
	if (tv_pad::private_session()) {
		MONITORINFOEXW tv {};
		if (!private_tv::locate(tv) || !r.activation.install()) return false;
		g_settings.window_width = tv.rcMonitor.right - tv.rcMonitor.left;
		g_settings.window_height = tv.rcMonitor.bottom - tv.rcMonitor.top;
	}
	const m64p_video_mode mode = !tv_pad::private_session() && g_settings.fullscreen ? M64VIDEO_FULLSCREEN : M64VIDEO_WINDOWED;
	if (VidExt_SetVideoMode(g_settings.window_width, g_settings.window_height, 0, mode, M64VIDEOFLAG_SUPPORT_RESIZING) !=
	    M64ERR_SUCCESS)
	{
		log_message(M64MSG_ERROR, "could not open the video window");
		return false;
	}
	if (tv_pad::private_session()) {
		SDL_Window *win = game_window();
		SDL_SysWMinfo info {};
		SDL_VERSION(&info.version);
		if (!win) return false;
		SDL_SetWindowBordered(win, SDL_FALSE);
		if (!SDL_GetWindowWMInfo(win, &info) || !private_tv::place(info.info.win.window)) return false;
	}
	if (VidExt_SetCaption)
		VidExt_SetCaption("Reality");

	r.platform = std::make_unique<CoreWSIPlatform>();
	r.platform->set_size(g_settings.window_width, g_settings.window_height);
	if (!Vulkan::Context::init_loader(nullptr))
	{
		log_message(M64MSG_ERROR, "Vulkan loader not found");
		return false;
	}
	r.wsi = std::make_unique<Vulkan::WSI>();
	r.wsi->set_platform(r.platform.get());
	r.wsi->set_present_mode(g_settings.vsync ? Vulkan::PresentMode::SyncToVBlank : Vulkan::PresentMode::UnlockedMaybeTear);
	r.wsi->set_backbuffer_srgb(false);
	r.wsi->set_extra_usage_flags(VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	Vulkan::Context::SystemHandles handles = {};
	if (!r.wsi->init_simple(1, handles))
	{
		log_message(M64MSG_ERROR, "could not set up Vulkan output for the window");
		return false;
	}
	r.active_device = &r.wsi->get_device();
	r.windowed = true;
	return true;
}

void set_vi_registers(RDP::CommandProcessor &p)
{
	using R = RDP::VIRegister;
	p.set_vi_register(R::Control, *g_gfx.VI_STATUS_REG);
	p.set_vi_register(R::Origin, *g_gfx.VI_ORIGIN_REG);
	p.set_vi_register(R::Width, *g_gfx.VI_WIDTH_REG);
	p.set_vi_register(R::Intr, *g_gfx.VI_INTR_REG);
	p.set_vi_register(R::VCurrentLine, *g_gfx.VI_V_CURRENT_LINE_REG);
	p.set_vi_register(R::Timing, *g_gfx.VI_TIMING_REG);
	p.set_vi_register(R::VSync, *g_gfx.VI_V_SYNC_REG);
	p.set_vi_register(R::HSync, *g_gfx.VI_H_SYNC_REG);
	p.set_vi_register(R::Leap, *g_gfx.VI_LEAP_REG);
	p.set_vi_register(R::HStart, *g_gfx.VI_H_START_REG);
	p.set_vi_register(R::VStart, *g_gfx.VI_V_START_REG);
	p.set_vi_register(R::VBurst, *g_gfx.VI_V_BURST_REG);
	p.set_vi_register(R::XScale, *g_gfx.VI_X_SCALE_REG);
	p.set_vi_register(R::YScale, *g_gfx.VI_Y_SCALE_REG);
}

RDP::ScanoutOptions scanout_options()
{
	RDP::ScanoutOptions opts = {};
	opts.persist_frame_on_invalid_input = g_settings.persist_frame;
	opts.upscale_deinterlacing = g_settings.upscale_deinterlacing;
	opts.downscale_steps = unsigned(g_settings.downscale_steps);
	opts.vi.aa = g_settings.vi_filters && g_settings.vi_aa;
	opts.vi.scale = g_settings.vi_scale;
	opts.vi.serrate = g_settings.vi_serrate;
	opts.vi.dither_filter = g_settings.vi_filters && g_settings.vi_dither_filter;
	opts.vi.divot_filter = g_settings.vi_filters && g_settings.vi_divot_filter;
	opts.vi.gamma_dither = g_settings.vi_filters && g_settings.vi_gamma_dither;
	opts.crop_overscan_pixels = g_settings.crop_overscan ? 8 : 0;
	return opts;
}

// Draw the scanned-out image into the window, letterboxed to 4:3.
void present(Renderer &r, const Vulkan::ImageHandle &image, const uint8_t *movie = nullptr)
{
	BusyScope busy("presenting the frame");
	if (!window_can_present())
		return; // minimized: the game keeps running, nothing is drawn
	auto &wsi = *r.wsi;
	if (!wsi.begin_frame())
		return;
	auto &device = wsi.get_device();
	auto cmd = device.request_command_buffer();
	auto &backbuffer = device.get_swapchain_view().get_image();
	const unsigned bw = backbuffer.get_width();
	const unsigned bh = backbuffer.get_height();

	cmd->image_barrier(backbuffer, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	                   VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT,
	                   VK_ACCESS_2_TRANSFER_WRITE_BIT);
	VkClearColorValue black = {};
	cmd->clear_image(backbuffer, {});
	(void)black;

	if (image)
	{
		const unsigned iw = image->get_width();
		const unsigned ih = image->get_height();
		// Preserve the movie's 16:9 aspect ratio. Gameplay remains 4:3.
		const unsigned aspect_w = movie ? iw : 4;
		const unsigned aspect_h = movie ? ih : 3;
		unsigned w = bw, h = bw * aspect_h / aspect_w;
		if (h > bh)
		{
			h = bh;
			w = bh * aspect_w / aspect_h;
		}
		const int x = int(bw - w) / 2;
		const int y = int(bh - h) / 2;
		cmd->barrier(VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT,
		             VK_ACCESS_2_TRANSFER_WRITE_BIT);
		if (movie)
		{
			// One texture for the whole movie. The previous blit must finish
			// reading it before the next frame can replace its contents.
			cmd->image_barrier(*image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			                   VK_PIPELINE_STAGE_2_BLIT_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
			                   VK_ACCESS_2_TRANSFER_WRITE_BIT);
			std::memcpy(cmd->update_image(*image), movie, size_t(iw) * ih * 4);
			cmd->image_barrier(*image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
			                   VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
		}
		else
			cmd->image_barrier(*image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_BLIT_BIT,
			                   VK_ACCESS_2_TRANSFER_READ_BIT);
		cmd->blit_image(backbuffer, *image, {x, y, 0}, {int(w), int(h), 1}, {0, 0, 0}, {int(iw), int(ih), 1}, 0, 0);
	}
	cmd->image_barrier(backbuffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
	                   VK_PIPELINE_STAGE_2_BLIT_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
	                   VK_PIPELINE_STAGE_2_NONE, 0);
	cmd->swapchain_touch_in_stages(VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT);
	device.submit(cmd);
	wsi.end_frame();
}

// Draw the scanned-out image with the game menu over it.
void present_menu(Renderer &r)
{
	if (!window_can_present())
		return;
	auto &wsi = *r.wsi;
	if (!wsi.begin_frame())
		return;
	auto &device = wsi.get_device();
	auto cmd = device.request_command_buffer();
	auto rp = device.get_swapchain_render_pass(Vulkan::SwapchainRenderPass::ColorOnly);
	rp.clear_attachments = 1;
	rp.store_attachments = 1;
	rp.clear_color[0] = {};
	rp.clear_color[0].float32[3] = 1.0f;
	const auto &backbuffer = device.get_swapchain_view().get_image();
	if (r.shown)
		cmd->image_barrier(*r.shown, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
		                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
	cmd->begin_render_pass(rp);
	r.menu->draw(*cmd, r.shown ? &r.shown->get_view() : nullptr, backbuffer.get_width(), backbuffer.get_height());
	cmd->end_render_pass();
	device.submit(cmd);
	wsi.end_frame();
}

// The window's size in pixels, which the swapchain follows.
void follow_window_size(Renderer &r)
{
	if (SDL_Window *w = game_window())
	{
		int pw = 0, ph = 0;
		SDL_Vulkan_GetDrawableSize(w, &pw, &ph);
		if (pw > 0 && ph > 0)
			r.platform->set_size(unsigned(pw), unsigned(ph));
	}
}

void startup_trace(const char *event)
{
	log_message(M64MSG_INFO, "Power On %s tick=%llu window=%u", event,
	            static_cast<unsigned long long>(GetTickCount64()), SDL_GetWindowID(game_window()));
}

struct StartupOutput
{
	Renderer &renderer;
	Vulkan::ImageHandle texture;

	static bool draw(void *ctx, const uint8_t *rgba, unsigned width, unsigned height)
	{
		auto &out = *static_cast<StartupOutput *>(ctx);
		auto &r = out.renderer;
		if (!window_can_present()) return true;
		follow_window_size(r);
		if (rgba && !out.texture)
		{
			auto info = Vulkan::ImageCreateInfo::immutable_2d_image(width, height, VK_FORMAT_R8G8B8A8_UNORM);
			info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
			out.texture = r.active_device->create_image(info);
			if (!out.texture) return false;
		}
		if (rgba) present(r, out.texture, rgba);
		else present(r, {});
		return true;
	}
};

int startup_volume()
{
	m64p_handle audio = nullptr;
	if (ConfigOpenSection("Audio-Reality", &audio) != M64ERR_SUCCESS) return 80;
	if (ConfigGetParamBool(audio, "Mute") || ConfigGetParamBool(audio, "Silent")) return 0;
	return ConfigGetParamInt(audio, "Volume");
}

std::string utf8_path(const std::wstring &w)
{
	if (w.empty())
		return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
	std::string out(size_t(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), out.data(), n, nullptr, nullptr);
	return out;
}

bool init_menu(Renderer &r)
{
	if (r.menu_ready || r.menu_failed)
		return r.menu_ready;
	// Text: Segoe UI Semibold, as Arcadia uses Segoe UI. Icons: Material Symbols,
	// shipped in data\fonts beside reality.exe.
	std::wstring fonts;
	if (const wchar_t *windir = _wgetenv(L"WINDIR"))
		fonts = std::wstring(windir) + L"\\Fonts\\";
	std::string text = utf8_path(fonts + L"seguisb.ttf");
	if (GetFileAttributesW((fonts + L"seguisb.ttf").c_str()) == INVALID_FILE_ATTRIBUTES)
		text = utf8_path(fonts + L"segoeui.ttf");
	wchar_t exe[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir(exe);
	dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
	const std::string icons = utf8_path(dir + L"data\\fonts\\MaterialSymbolsOutlined_Filled-Regular.ttf");
	const std::string menu_fonts = utf8_path(dir + L"data\\fonts\\");
	r.menu = std::make_unique<Reality::GameMenu>();
	r.menu_ready = r.menu->init(*r.active_device, text, icons, menu_fonts);
	if (!r.menu_ready)
		r.menu.reset();
	r.menu_failed = !r.menu_ready;
	if (!r.menu_ready)
		log_message(M64MSG_WARNING, "the game menu could not start");
	return r.menu_ready;
}

int core_state(m64p_core_param param)
{
	int value = 0;
	if (CoreDoCommand)
		CoreDoCommand(M64CMD_CORE_STATE_QUERY, param, &value);
	return value;
}

void set_core_state(m64p_core_param param, int value)
{
	if (CoreDoCommand)
		CoreDoCommand(M64CMD_CORE_STATE_SET, param, &value);
}

bool launched_by_arcadia()
{
	m64p_handle section = nullptr;
	return ConfigOpenSection && ConfigOpenSection("Reality-Session", &section) == M64ERR_SUCCESS &&
	       ConfigGetParamBool(section, "LaunchedByArcadia");
}

// Guide, Back + Start, or Escape, as a press (not held).
bool menu_requested()
{
	static bool was_down = true; // ignore a press held from before the game started
	bool down = false;
	for (int i = 0; i < SDL_NumJoysticks(); i++)
	{
		if (!tv_pad::allow(i)) continue;
		SDL_GameController *pad = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
		if (!pad)
			continue;
		down |= SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_GUIDE) != 0;
		down |= SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_BACK) &&
		        SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_START);
	}
	const Uint8 *keys = tv_pad::private_session() ? nullptr : SDL_GetKeyboardState(nullptr);
	down |= keys && keys[SDL_SCANCODE_ESCAPE];
	const bool pressed = down && !was_down;
	was_down = down;
	return pressed;
}

bool any_pad_button_down()
{
	for (int i = 0; i < SDL_NumJoysticks(); i++)
	{
		if (!tv_pad::allow(i)) continue;
		SDL_GameController *pad = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
		if (!pad)
			continue;
		for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++)
			if (SDL_GameControllerGetButton(pad, SDL_GameControllerButton(b)))
				return true;
		for (int a = SDL_CONTROLLER_AXIS_TRIGGERLEFT; a <= SDL_CONTROLLER_AXIS_TRIGGERRIGHT; a++)
			if (SDL_GameControllerGetAxis(pad, SDL_GameControllerAxis(a)) > 8000)
				return true;
	}
	const Uint8 *keys = tv_pad::private_session() ? nullptr : SDL_GetKeyboardState(nullptr);
	return keys && (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_ESCAPE] ||
	                keys[SDL_SCANCODE_SPACE]);
}

// Mupen64Plus stores keyboard hotkeys as SDL 1.2 key numbers; these come from the
// core's own converter (compiled into this plugin too).
extern "C" uint16_t sdl_keysym2scancode(uint16_t keysym);
extern "C" uint16_t sdl_scancode2keysym(uint16_t scancode);

// The settings registry functions the Settings page uses.
ptr_ConfigListSections ConfigListSections;
ptr_ConfigListParameters ConfigListParameters;
ptr_ConfigGetParameter ConfigGetParameter;
ptr_ConfigSetParameter ConfigSetParameter;
ptr_ConfigGetParameterHelp ConfigGetParameterHelp;
ptr_ConfigSaveFile ConfigSaveFile;

// A setting changed in the Settings page: apply what can be applied mid-game.
void setting_changed(Renderer &r, const std::string &section, const std::string &key)
{
	if (section == "Video-Reality")
	{
		const bool vsync = g_settings.vsync;
		load_settings();
		if (r.wsi && vsync != g_settings.vsync)
			r.wsi->set_present_mode(g_settings.vsync ? Vulkan::PresentMode::SyncToVBlank
			                                         : Vulkan::PresentMode::UnlockedMaybeTear);
		if (r.processor && (key == "NativeTextureLOD" || key == "NativeResolutionTexRect"))
			apply_quirks(*r.processor);
	}
	else if (section == "Audio-Reality")
	{
		m64p_handle audio = nullptr;
		if (ConfigOpenSection("Audio-Reality", &audio) != M64ERR_SUCCESS)
			return;
		if (key == "Volume")
			set_core_state(M64CORE_AUDIO_VOLUME, std::clamp(ConfigGetParamInt(audio, "Volume"), 0, 100));
		else if (key == "Mute")
			set_core_state(M64CORE_AUDIO_MUTE, ConfigGetParamBool(audio, "Mute") ? 1 : 0);
	}
	else if (section.compare(0, 13, "Input-Reality") == 0)
	{
		// The input plugin re-reads its settings when this number changes.
		m64p_handle session = nullptr;
		if (ConfigOpenSection("Reality-Session", &session) == M64ERR_SUCCESS)
		{
			ConfigSetDefaultInt(session, "InputSettingsVersion", 0, "Bumped when controller settings change");
			int v = ConfigGetParamInt(session, "InputSettingsVersion") + 1;
			ConfigSetParameter(session, "InputSettingsVersion", M64TYPE_INT, &v);
		}
	}
	else if (section == "Core" && key == "CurrentStateSlot")
	{
		m64p_handle core = nullptr;
		if (ConfigOpenSection("Core", &core) == M64ERR_SUCCESS)
			set_core_state(M64CORE_SAVESTATE_SLOT, std::clamp(ConfigGetParamInt(core, "CurrentStateSlot"), 0, 9));
	}
}

void connect_settings(Renderer &r)
{
	Reality::ConfigApi api;
	api.list_sections = ConfigListSections;
	api.open_section = ConfigOpenSection;
	api.list_parameters = ConfigListParameters;
	api.get_parameter = ConfigGetParameter;
	api.set_parameter = ConfigSetParameter;
	api.get_help = ConfigGetParameterHelp;
	api.save_file = ConfigSaveFile;
	api.coverage = [](int mapped, int registered) {
		log_message(mapped == registered && registered ? M64MSG_INFO : M64MSG_WARNING,
		            "menu settings mapped: %d/%d", mapped, registered);
	};
	api.key_name = [](int keysym) -> std::string {
		const SDL_Scancode sc = SDL_Scancode(sdl_keysym2scancode(uint16_t(keysym)));
		if (sc == SDL_SCANCODE_UNKNOWN || sc >= SDL_NUM_SCANCODES)
			return "Not set";
		const char *name = SDL_GetScancodeName(sc);
		return name && *name ? name : std::to_string(keysym);
	};
	api.changed = [&r](const std::string &section, const std::string &key) { setting_changed(r, section, key); };
	r.menu->set_config(api);
}

// Runs the game menu until it closes. The emulator waits here: this is called from
// the core's VI callback on the emulation thread, which is also the window's thread.
void run_menu(Renderer &r)
{
	if (!init_menu(r))
		return;
	connect_settings(r);
	log_message(M64MSG_INFO, "game menu opened at VI %u", g_vi_count);

	// The core's own key handling (F5 saves, F7 loads...) is switched off while the
	// menu is up, so Esc can close the menu and keys can be captured as hotkeys.
	SDL_EventFilter core_filter = nullptr;
	void *core_filter_data = nullptr;
	SDL_GetEventFilter(&core_filter, &core_filter_data);
	SDL_SetEventFilter(nullptr, nullptr);
	SDL_FlushEvents(SDL_KEYDOWN, SDL_CONTROLLERBUTTONUP);

	r.menu->open();
	g_menu_open.store(true);
	const bool arcadia = launched_by_arcadia();
	Reality::MenuAction after = Reality::MenuAction::None;
	int stick_x = 0, stick_y = 0;     // last left-stick direction, for one move per push
	bool trigger_down[2] = {};        // for capturing a trigger as a button
	bool text_input = false;
	Uint64 last = SDL_GetPerformanceCounter();
	bool quit = false;
	while (r.menu->is_open())
	{
		// The normal game loop is suspended. A reconnect must be able to
		// operate Resume even when the old virtual pad no longer exists.
		if (refresh_controllers) refresh_controllers();
		// Consume repeated requests here so Resume cannot reopen the menu.
		if (r.tv_pause.consume())
			log_message(M64MSG_INFO, "TV disconnected with game menu already open");
		Reality::MenuInput in;
		auto direction = [&](int dir) {
			switch (dir)
			{
			case 1: in.up = true; break;
			case 2: in.down = true; break;
			case 3: in.left = true; break;
			case 4: in.right = true; break;
			default: break;
			}
		};
		SDL_Event e;
		while (SDL_PollEvent(&e))
		{
			if (tv_pad::private_session() && (e.type == SDL_TEXTINPUT || e.type == SDL_MOUSEWHEEL ||
				e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)) continue;
			switch (e.type)
			{
			case SDL_QUIT: quit = true; break;
			case SDL_TEXTINPUT: in.text += e.text.text; break;
			case SDL_MOUSEWHEEL: in.wheel += float(e.wheel.y); break;
			case SDL_KEYDOWN:
			{
				const SDL_Scancode sc = e.key.keysym.scancode;
				if (!e.key.repeat)
					in.key = int(sdl_scancode2keysym(uint16_t(sc)));
				if (e.key.repeat && sc != SDL_SCANCODE_BACKSPACE)
					break;
				switch (sc)
				{
				case SDL_SCANCODE_UP: in.up = true; break;
				case SDL_SCANCODE_DOWN: in.down = true; break;
				case SDL_SCANCODE_LEFT: in.left = true; break;
				case SDL_SCANCODE_RIGHT: in.right = true; break;
				case SDL_SCANCODE_RETURN:
				case SDL_SCANCODE_KP_ENTER: in.accept = true; break;
				case SDL_SCANCODE_SPACE:
					if (!r.menu->wants_text())
						in.accept = true;
					break;
				case SDL_SCANCODE_ESCAPE: in.menu = in.cancel = true; break;
				case SDL_SCANCODE_BACKSPACE:
					if (r.menu->wants_text())
						in.backspace = true;
					else
						in.cancel = true;
					break;
				case SDL_SCANCODE_PAGEUP: in.page_prev = true; break;
				case SDL_SCANCODE_PAGEDOWN:
				case SDL_SCANCODE_TAB: in.page_next = true; break;
				default: break;
				}
				break;
			}
			case SDL_CONTROLLERBUTTONDOWN:
			{
				if (!tv_pad::event_allowed(e.cbutton.which)) break;
				const auto button = SDL_GameControllerButton(e.cbutton.button);
				if (button != SDL_CONTROLLER_BUTTON_GUIDE)
					if (const char *name = SDL_GameControllerGetStringForButton(button))
						in.pad_control = name;
				switch (button)
				{
				case SDL_CONTROLLER_BUTTON_DPAD_UP: direction(1); break;
				case SDL_CONTROLLER_BUTTON_DPAD_DOWN: direction(2); break;
				case SDL_CONTROLLER_BUTTON_DPAD_LEFT: direction(3); break;
				case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: direction(4); break;
				case SDL_CONTROLLER_BUTTON_A: in.accept = true; break;
				case SDL_CONTROLLER_BUTTON_B: in.cancel = true; break;
				case SDL_CONTROLLER_BUTTON_GUIDE: in.menu = in.cancel = true; break;
				case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: in.page_prev = true; break;
				case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: in.page_next = true; break;
				default: break;
				}
				break;
			}
			case SDL_CONTROLLERDEVICEREMOVED:
				stick_x = stick_y = 0;
				trigger_down[0] = trigger_down[1] = false;
				in.disconnected = true;
				break;
			case SDL_CONTROLLERAXISMOTION:
				if (!tv_pad::event_allowed(e.caxis.which)) break;
				if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX || e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY)
				{
					const int dir = e.caxis.value > 20000 ? 1 : e.caxis.value < -20000 ? -1 : 0;
					int &held = e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX ? stick_x : stick_y;
					if (dir == 0 && std::abs(int(e.caxis.value)) > 12000) break;
					if (!held && dir != 0)
					{
						if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX)
							direction(dir < 0 ? 3 : 4);
						else
							direction(dir < 0 ? 1 : 2);
					}
					held = dir;
				}
				else if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ||
				         e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
				{
					const int t = e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? 0 : 1;
					const bool down = e.caxis.value > 16000;
					if (down && !trigger_down[t])
						in.pad_control = t == 0 ? "lefttrigger" : "righttrigger";
					trigger_down[t] = down;
				}
				break;
			default: break;
			}
		}
		if (quit)
		{
			r.menu->close();
			after = Reality::MenuAction::Quit;
			break;
		}
		follow_window_size(r);
		const unsigned w = r.platform->get_surface_width(), h = r.platform->get_surface_height();
		if (SDL_Window *win = game_window())
		{
			int mx = 0, my = 0, ww = 0, wh = 0;
			const Uint32 buttons = SDL_GetMouseState(&mx, &my);
			SDL_GetWindowSize(win, &ww, &wh);
			if (!tv_pad::private_session() && SDL_GetMouseFocus() == win && ww > 0 && wh > 0)
			{
				in.mouse_valid = true;
				in.mouse_x = float(mx) * float(w) / float(ww);
				in.mouse_y = float(my) * float(h) / float(wh);
				in.mouse_down = (buttons & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
			}
		}

		Reality::MenuState state;
		state.slot = core_state(M64CORE_SAVESTATE_SLOT);
		state.muted = core_state(M64CORE_AUDIO_MUTE) != 0;
		state.fast_forward = r.fast_forward;
		state.fullscreen = core_state(M64CORE_VIDEO_MODE) == M64VIDEO_FULLSCREEN;
		state.launched_by_arcadia = arcadia;
		// Coppermine's interface scale: the display's DPI over 96, at least 1.
		if (SDL_Window *win = game_window())
		{
			float ddpi = 0.0f;
			if (SDL_GetDisplayDPI(SDL_GetWindowDisplayIndex(win), &ddpi, nullptr, nullptr) == 0 && ddpi > 0.0f)
				state.ui_scale = std::max(1.0f, ddpi / 96.0f);
		}

		const Uint64 now = SDL_GetPerformanceCounter();
		const float dt = float(double(now - last) / double(SDL_GetPerformanceFrequency()));
		last = now;
		const auto action = r.menu->update(in, state, w, h, dt);
		switch (action)
		{
		case Reality::MenuAction::NextSlot: set_core_state(M64CORE_SAVESTATE_SLOT, (state.slot + 1) % 10); break;
		case Reality::MenuAction::Sound: set_core_state(M64CORE_AUDIO_MUTE, state.muted ? 0 : 1); break;
		case Reality::MenuAction::FastForward:
			r.fast_forward = !r.fast_forward;
			set_core_state(M64CORE_SPEED_LIMITER, r.fast_forward ? 0 : 1);
			break;
		case Reality::MenuAction::Fullscreen:
			if (tv_pad::private_session()) break;
			set_core_state(M64CORE_VIDEO_MODE, state.fullscreen ? M64VIDEO_WINDOWED : M64VIDEO_FULLSCREEN);
			break;
		case Reality::MenuAction::None: break;
		default:
			// Everything else closes the menu and runs once the game continues.
			r.menu->close();
			after = action;
			break;
		}
		// Typing into a text setting needs SDL's text input on.
		if (r.menu->wants_text() != text_input)
		{
			text_input = r.menu->wants_text();
			if (text_input)
				SDL_StartTextInput();
			else
				SDL_StopTextInput();
		}
		present_menu(r);
		g_activity.fetch_add(1);
		if (!g_settings.vsync || !window_can_present()) // nothing paces the loop then
			SDL_Delay(15);
	}
	if (text_input)
		SDL_StopTextInput();

	// Keep showing the paused game until the button that closed the menu is let go,
	// so it does not reach the game.
	const Uint32 release_start = SDL_GetTicks();
	while (any_pad_button_down() && SDL_GetTicks() - release_start < 1500)
	{
		SDL_PumpEvents();
		r.menu->update({}, {}, r.platform->get_surface_width(), r.platform->get_surface_height(), 1.0f / 60.0f);
		present_menu(r);
		SDL_Delay(10);
	}
	SDL_FlushEvents(SDL_KEYDOWN, SDL_CONTROLLERBUTTONUP);
	SDL_SetEventFilter(core_filter, core_filter_data);
	g_menu_open.store(false);

	switch (after)
	{
	case Reality::MenuAction::SaveState: CoreDoCommand(M64CMD_STATE_SAVE, 0, nullptr); break;
	case Reality::MenuAction::LoadState:
		set_core_state(M64CORE_SAVESTATE_SLOT, r.menu->chosen_slot());
		CoreDoCommand(M64CMD_STATE_LOAD, 0, nullptr);
		break;
	case Reality::MenuAction::Screenshot: CoreDoCommand(M64CMD_TAKE_NEXT_SCREENSHOT, 0, nullptr); break;
	case Reality::MenuAction::Restart: CoreDoCommand(M64CMD_RESET, 0, nullptr); break;
	case Reality::MenuAction::Quit: CoreDoCommand(M64CMD_STOP, 0, nullptr); break;
	default: break;
	}
	log_message(M64MSG_INFO, "game menu closed at VI %u", g_vi_count);
}

// Length of each RDP command in 64-bit words, by command id.
unsigned command_length(unsigned id)
{
	if (id >= 0x08 && id <= 0x0f)
		return 4 + ((id & 4) ? 8 : 0) + ((id & 2) ? 8 : 0) + ((id & 1) ? 2 : 0);
	if (id == 0x24 || id == 0x25)
		return 2;
	return 1;
}

constexpr uint32_t DP_STATUS_XBUS_DMEM_DMA = 0x001;
constexpr uint32_t DP_STATUS_FREEZE = 0x002;
constexpr uint32_t MI_INTR_DP = 0x20;
StartupGate *boot = nullptr;
struct Opening
{
	StartupOutput output;
	arcadia::startup::Host host;
	std::unique_ptr<arcadia::startup::Player> player;
	SDL_EventFilter filter = nullptr;
	void *data = nullptr;
	bool suspended = false;
	Vulkan::BufferHandle readback;

	// Some games enable the VI well before drawing anything. Only probe
	// during the opening, at the actual scanout resolution, so even a
	// small logo stops the CPU. Ignore alpha and the two low dither bits.
	bool visible(const Vulkan::Image &image)
	{
		const unsigned w = image.get_width(), h = image.get_height();
		if (image.get_format() != VK_FORMAT_R8G8B8A8_UNORM) return true;
		auto &device = *output.renderer.active_device;
		const size_t count = size_t(w) * h;
		Vulkan::BufferCreateInfo info = {};
		info.size = count * sizeof(uint32_t);
		info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		info.domain = Vulkan::BufferDomain::CachedHost;
		if (!readback || readback->get_create_info().size < info.size)
			readback = device.create_buffer(info);
		if (!readback) return true;
		auto cmd = device.request_command_buffer();
		cmd->image_barrier(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
		                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
		cmd->copy_image_to_buffer(*readback, image, 0, {}, {w, h, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
		cmd->image_barrier(image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
		                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
		cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
		             VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
		Vulkan::Fence fence;
		device.submit(cmd, &fence);
		fence->wait();
		auto pixels = static_cast<const uint32_t *>(device.map_host_buffer(*readback, Vulkan::MEMORY_ACCESS_READ_BIT));
		if (!pixels) return true;
		const bool found = std::any_of(pixels, pixels + count, [](uint32_t p) { return (p & 0xfcfcfc) != 0; });
		device.unmap_host_buffer(*readback, Vulkan::MEMORY_ACCESS_READ_BIT);
		return found;
	}

	Opening(Renderer &r, std::unique_ptr<arcadia::startup::Player> movie)
	    : output{r, {}}, host{&output, StartupOutput::draw, startup_trace, startup_volume(), launcher_cover},
	      player(std::move(movie)) {}

	// The core installs its hotkeys after RomOpen. Only the player should
	// see skip/quit events until the buttons are released.
	void suspend_hotkeys()
	{
		if (suspended) return;
		SDL_GetEventFilter(&filter, &data);
		SDL_SetEventFilter(nullptr, nullptr);
		suspended = true;
	}

	~Opening()
	{
		if (suspended) SDL_SetEventFilter(filter, data);
	}
};
std::unique_ptr<Opening> opening;
std::atomic<bool> playing_intro{false};

void end_opening()
{
	opening.reset();
	if (boot) *boot = {};
	playing_intro.store(false);
}

bool advance_opening(bool wait, bool running)
{
	using arcadia::startup::Result;
	if (running) opening->suspend_hotkeys();
	Result result = Result::Unavailable;
	try
	{
		auto &o = *opening;
		result = wait ? o.player->play(o.host) : o.player->pump(o.host);
	}
	catch (...) { log_message(M64MSG_WARNING, "Power On presentation failed"); }
	if (result == Result::Playing) return true;
	end_opening();
	if (result == Result::Quit)
	{
		if (startup_cancelled) *startup_cancelled = 1;
		if (running && CoreDoCommand) CoreDoCommand(M64CMD_STOP, 0, nullptr);
		return false;
	}
	if (result == Result::Unavailable) startup_trace("unavailable");
	startup_trace("game-ready");
	trace_first_game_frame = true;
	return true;
}

void before_sound()
{
	startup_trace("sound-ready");
	advance_opening(true, true);
}
} // namespace

extern "C" {

EXPORT void CALL RealitySetStartupGate(StartupGate *gate)
{
	boot = gate;
}

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle core, void *context, void (*debug_callback)(void *, int, const char *))
{
	g_debug_callback = debug_callback;
	g_debug_context = context;
	CoreDoCommand = (ptr_CoreDoCommand)GET_PROC(core, "CoreDoCommand");
	ConfigListSections = (ptr_ConfigListSections)GET_PROC(core, "ConfigListSections");
	ConfigListParameters = (ptr_ConfigListParameters)GET_PROC(core, "ConfigListParameters");
	ConfigGetParameter = (ptr_ConfigGetParameter)GET_PROC(core, "ConfigGetParameter");
	ConfigSetParameter = (ptr_ConfigSetParameter)GET_PROC(core, "ConfigSetParameter");
	ConfigGetParameterHelp = (ptr_ConfigGetParameterHelp)GET_PROC(core, "ConfigGetParameterHelp");
	ConfigSaveFile = (ptr_ConfigSaveFile)GET_PROC(core, "ConfigSaveFile");
	ConfigOpenSection = (ptr_ConfigOpenSection)GET_PROC(core, "ConfigOpenSection");
	ConfigSetDefaultInt = (ptr_ConfigSetDefaultInt)GET_PROC(core, "ConfigSetDefaultInt");
	ConfigSetDefaultBool = (ptr_ConfigSetDefaultBool)GET_PROC(core, "ConfigSetDefaultBool");
	ConfigGetParamInt = (ptr_ConfigGetParamInt)GET_PROC(core, "ConfigGetParamInt");
	ConfigGetParamBool = (ptr_ConfigGetParamBool)GET_PROC(core, "ConfigGetParamBool");
	VidExt_InitWithRenderMode = (ptr_VidExt_InitWithRenderMode)GET_PROC(core, "VidExt_InitWithRenderMode");
	VidExt_Quit = (ptr_VidExt_Quit)GET_PROC(core, "VidExt_Quit");
	VidExt_SetVideoMode = (ptr_VidExt_SetVideoMode)GET_PROC(core, "VidExt_SetVideoMode");
	VidExt_SetCaption = (ptr_VidExt_SetCaption)GET_PROC(core, "VidExt_SetCaption");
	VidExt_ToggleFullScreen = (ptr_VidExt_ToggleFullScreen)GET_PROC(core, "VidExt_ToggleFullScreen");
	VidExt_ResizeWindow = (ptr_VidExt_ResizeWindow)GET_PROC(core, "VidExt_ResizeWindow");
	VidExt_VK_GetSurface = (ptr_VidExt_VK_GetSurface)GET_PROC(core, "VidExt_VK_GetSurface");
	VidExt_VK_GetInstanceExtensions =
	    (ptr_VidExt_VK_GetInstanceExtensions)GET_PROC(core, "VidExt_VK_GetInstanceExtensions");
	if (!ConfigOpenSection || !ConfigGetParamInt || !VidExt_InitWithRenderMode || !VidExt_VK_GetSurface)
	{
		log_message(M64MSG_ERROR, "the core is missing functions Reality's video needs");
		return M64ERR_INCOMPATIBLE;
	}
	return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
	return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type *type, int *version, int *api, const char **name, int *caps)
{
	if (type) *type = M64PLUGIN_GFX;
	if (version) *version = kPluginVersion;
	if (api) *api = kGfxApiVersion;
	if (name) *name = kPluginName;
	if (caps) *caps = 0;
	return M64ERR_SUCCESS;
}

EXPORT int CALL InitiateGFX(GFX_INFO info)
{
	g_gfx = info;
	return 1;
}

EXPORT void CALL RealitySetControllerRefresh(void (CALL *refresh)())
{
	refresh_controllers = refresh;
}

EXPORT void CALL RealitySetStartupFullscreen(int mode)
{
	startup_fullscreen = mode;
}

EXPORT void CALL RealitySetPowerOn(const wchar_t *movie, uintptr_t cover, int *cancelled)
{
	startup_movie = movie;
	launcher_cover = cover;
	startup_cancelled = cancelled;
}

EXPORT int CALL RomOpen(void)
{
	VulkanStartupLog startup_log;
	load_settings();
	std::unique_ptr<arcadia::startup::Player> intro;
	if (!g_settings.headless && !startup_movie.empty())
	{
		try { intro = std::make_unique<arcadia::startup::Player>(startup_movie); }
		catch (...) { log_message(M64MSG_WARNING, "Power On decoder unavailable"); }
		startup_movie.clear();
	}
	g_renderer = std::make_unique<Renderer>();
	auto &r = *g_renderer;
	if (!g_settings.headless && launched_by_arcadia() && !r.tv_pause.listen())
		log_message(M64MSG_WARNING, "TV pause event unavailable");
	const bool ok = g_settings.headless ? init_headless(r) : init_windowed(r);
	if (!ok || !create_processor(r))
	{
		g_renderer.reset();
		return 0;
	}
	trace_first_game_frame = false;
	if (intro)
	{
		opening = std::make_unique<Opening>(r, std::move(intro));
		playing_intro.store(true);
		if (!advance_opening(!boot, false))
		{
			g_renderer.reset();
			VidExt_Quit();
			return 0;
		}
		if (opening && boot)
		{
			*boot = {true, before_sound};
			startup_trace("boot-start");
		}
	}
	g_cmd_words.clear();
	log_message(M64MSG_INFO, "ParaLLEl-RDP ready on %s (%s, %dx internal resolution)",
	            r.active_device->get_gpu_properties().deviceName, r.windowed ? "window" : "headless",
	            g_settings.upscale);
	return 1;
}

EXPORT void CALL RomClosed(void)
{
	end_opening();
	if (g_renderer)
	{
		if (g_renderer->processor)
			g_renderer->processor->idle();
		g_renderer->processor.reset();
		// The menu's font texture and the last picture belong to the Vulkan device.
		g_renderer->menu.reset();
		g_renderer->shown.reset();
		g_renderer->wsi.reset();
		g_renderer->device.reset();
		g_renderer->context.reset();
		const bool windowed = g_renderer->windowed;
		g_renderer.reset();
		if (windowed && VidExt_Quit)
			VidExt_Quit();
	}
}

EXPORT void CALL ProcessRDPList(void)
{
	BusyScope busy("processing graphics commands");
	if (!g_renderer || !g_renderer->processor)
	{
		*g_gfx.DPC_START_REG = *g_gfx.DPC_CURRENT_REG = *g_gfx.DPC_END_REG;
		return;
	}
	auto &processor = *g_renderer->processor;

	const uint32_t current = *g_gfx.DPC_CURRENT_REG & 0x00fffff8u;
	const uint32_t end = *g_gfx.DPC_END_REG & 0x00fffff8u;
	if (end > current)
	{
		const bool from_dmem = (*g_gfx.DPC_STATUS_REG & DP_STATUS_XBUS_DMEM_DMA) != 0;
		const uint32_t words = (end - current) >> 2;
		const uint32_t *src = reinterpret_cast<const uint32_t *>(from_dmem ? g_gfx.DMEM : g_gfx.RDRAM);
		const uint32_t mask = from_dmem ? 0xfffu : 0xffffffu;
		for (uint32_t i = 0; i < words; i++)
			g_cmd_words.push_back(src[((current + i * 4) & mask) >> 2]);
	}

	// DMA can deliver commands while the RDP is frozen. Keep its cursor
	// moving, but leave rendering and SyncFull interrupts queued.
	*g_gfx.DPC_START_REG = *g_gfx.DPC_CURRENT_REG = *g_gfx.DPC_END_REG;
	if (*g_gfx.DPC_STATUS_REG & DP_STATUS_FREEZE)
		return;

	size_t pos = 0;
	while (pos + 2 <= g_cmd_words.size())
	{
		const unsigned id = (g_cmd_words[pos] >> 24) & 63;
		const size_t len = size_t(command_length(id)) * 2;
		if (pos + len > g_cmd_words.size())
			break;
		g_last_command.store(id);
		if (id >= 8)
			processor.enqueue_command(unsigned(len), &g_cmd_words[pos]);
		if (id == 0x29) // SyncFull: the game waits for the frame; make RDRAM coherent first.
		{
			if (g_settings.synchronous_rdp)
			{
				BusyScope wait("waiting for the GPU to finish a frame (SyncFull)");
				processor.wait_for_timeline(processor.signal_timeline());
			}
			*g_gfx.MI_INTR_REG |= MI_INTR_DP;
			g_gfx.CheckInterrupts();
		}
		pos += len;
	}
	g_cmd_words.erase(g_cmd_words.begin(), g_cmd_words.begin() + ptrdiff_t(pos));
}

EXPORT void CALL UpdateScreen(void)
{
	if (!g_renderer || !g_renderer->processor)
		return;
	auto &r = *g_renderer;
	auto &processor = *r.processor;
	set_vi_registers(processor);
	const auto opts = scanout_options();
	if (r.windowed)
	{
		auto image = processor.scanout(opts);
		// Keep the first visible scanout alive while the movie finishes. Staying
		// on this thread also holds the CPU and preserves the opening.
		if (opening)
		{
			const bool ready = image && opening->visible(*image);
			if (ready) startup_trace("frame-ready");
			if (!advance_opening(ready, true)) image.reset();
		}
		if (image && !opening)
		{
			if (trace_first_game_frame)
			{
				startup_trace("game-frame");
				trace_first_game_frame = false;
			}
			r.shown = image;
		}
		if (!opening && !(startup_cancelled && *startup_cancelled))
		{
			if (refresh_controllers) refresh_controllers();
			// Keep a request pending through Power On. Always sample local
			// buttons as well, so a simultaneous press cannot retrigger later.
			const bool pause = r.tv_pause.consume();
			if (pause)
				log_message(M64MSG_INFO, "TV disconnected, opening game menu");
			if (menu_requested() || pause)
				run_menu(r);
			else if (!r.fast_forward || (r.skipped++ % 4) == 0)
				present(r, image);
		}
	}
	const unsigned vi = g_vi_count++;
	g_activity.fetch_add(1);
	const bool want = g_vi_hook ? g_vi_hook(vi) != 0 : false;
	if (!r.windowed && want)
		processor.scanout_sync(r.last_frame, r.last_width, r.last_height, opts);
	processor.begin_frame_context();
	if (g_render_callback)
		g_render_callback(1);
}

// Reality extension: per-VI hook for the front end (automated tests).
// Reality's freeze detector: frames so far (VIs plus game-menu frames) and
// whether the game menu is open.
EXPORT void CALL RealityActivity(unsigned *frames, int *menu_open)
{
	if (frames)
		*frames = g_activity.load();
	if (menu_open)
		*menu_open = (g_menu_open.load() || playing_intro.load()) ? 1 : 0;
}

// Reality's freeze detector: what the graphics plugin is doing, and the RDP and
// interrupt registers it can see. Registers only; safe while the emulator is stuck.
EXPORT void CALL RealityVideoState(char *out, int size)
{
	if (!out || size <= 0)
		return;
	const char *busy = g_busy.load();
	const unsigned last = g_last_command.load();
	if (!g_gfx.MI_INTR_REG)
	{
		std::snprintf(out, size_t(size), "graphics plugin not started");
		return;
	}
	std::snprintf(out, size_t(size),
	              "%s; MI_INTR %02X, DPC_STATUS %08X, DPC_START %06X, DPC_CURRENT %06X, DPC_END %06X, "
	              "last RDP command %02X, %u VIs",
	              busy ? busy : "not inside the graphics plugin", *g_gfx.MI_INTR_REG & 0x3f, *g_gfx.DPC_STATUS_REG,
	              *g_gfx.DPC_START_REG & 0xffffff, *g_gfx.DPC_CURRENT_REG & 0xffffff, *g_gfx.DPC_END_REG & 0xffffff,
	              last == 0xffffffffu ? 0u : last, g_vi_count);
}

EXPORT void CALL RealitySetVIHook(int (*hook)(unsigned vi))
{
	g_vi_hook = hook;
}

EXPORT void CALL ReadScreen2(void *dest, int *width, int *height, int front)
{
	(void)front;
	if (!g_renderer)
	{
		if (width) *width = 0;
		if (height) *height = 0;
		return;
	}
	auto &r = *g_renderer;
	if (r.windowed && dest)
	{
		// Read back the current frame for a screenshot.
		auto opts = scanout_options();
		r.processor->scanout_sync(r.last_frame, r.last_width, r.last_height, opts);
	}
	else if (r.windowed && !dest && r.last_width == 0)
	{
		auto opts = scanout_options();
		r.processor->scanout_sync(r.last_frame, r.last_width, r.last_height, opts);
	}
	if (width) *width = int(r.last_width);
	if (height) *height = int(r.last_height);
	if (!dest)
		return;
	// Core expects RGB24 with the bottom row first.
	auto *out = static_cast<uint8_t *>(dest);
	for (unsigned y = 0; y < r.last_height; y++)
	{
		const RDP::RGBA *row = &r.last_frame[size_t(r.last_height - 1 - y) * r.last_width];
		for (unsigned x = 0; x < r.last_width; x++)
		{
			*out++ = row[x].r;
			*out++ = row[x].g;
			*out++ = row[x].b;
		}
	}
}

EXPORT void CALL ResizeVideoOutput(int width, int height)
{
	if (g_renderer && g_renderer->platform && width > 0 && height > 0)
	{
		g_renderer->platform->set_size(unsigned(width), unsigned(height));
		if (!tv_pad::private_session() && VidExt_ResizeWindow)
			VidExt_ResizeWindow(width, height);
	}
}

EXPORT void CALL ChangeWindow(void)
{
	if (VidExt_ToggleFullScreen && g_renderer && g_renderer->windowed)
		VidExt_ToggleFullScreen();
}

EXPORT void CALL SetRenderingCallback(void (*callback)(int))
{
	g_render_callback = callback;
}

// Unused with a low-level RDP: the game's display lists run on the (LLE) RSP.
EXPORT void CALL ProcessDList(void) {}
EXPORT void CALL ShowCFB(void) {}
EXPORT void CALL ViStatusChanged(void) {}
EXPORT void CALL ViWidthChanged(void) {}
EXPORT void CALL MoveScreen(int, int) {}
EXPORT void CALL FBRead(unsigned int) {}
EXPORT void CALL FBWrite(unsigned int, unsigned int) {}
EXPORT void CALL FBGetFrameBufferInfo(void *) {}

} // extern "C"
