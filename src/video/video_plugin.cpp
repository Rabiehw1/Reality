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
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include <algorithm>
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
#include "m64p_plugin.h"
#include "m64p_types.h"
#include "m64p_vidext.h"

#include "context.hpp"
#include "device.hpp"
#include "logging.hpp"
#include "rdp_device.hpp"
#include "wsi.hpp"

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
	bool vi_filters = true;   // the console's own video filters (anti-aliasing, dither filter)
	bool crop_overscan = false;
	bool vsync = true;
} g_settings;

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
	g_settings.headless = ConfigGetParamBool(g_config, "Headless");
	g_settings.fullscreen = ConfigGetParamBool(g_config, "Fullscreen");
	g_settings.window_width = std::max(320, ConfigGetParamInt(g_config, "WindowWidth"));
	g_settings.window_height = std::max(240, ConfigGetParamInt(g_config, "WindowHeight"));
	int up = ConfigGetParamInt(g_config, "Upscale");
	g_settings.upscale = up >= 8 ? 8 : up >= 4 ? 4 : up >= 2 ? 2 : 1;
	g_settings.vi_filters = ConfigGetParamBool(g_config, "VIFilters");
	g_settings.crop_overscan = ConfigGetParamBool(g_config, "CropOverscan");
	g_settings.vsync = ConfigGetParamBool(g_config, "VSync");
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
	void poll_input() override {}
	void poll_input_async(Granite::InputTrackerHandler *) override {}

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

struct Renderer
{
	std::unique_ptr<CoreWSIPlatform> platform;
	std::unique_ptr<Vulkan::WSI> wsi;            // windowed
	std::unique_ptr<Vulkan::Context> context;    // headless
	std::unique_ptr<Vulkan::Device> device;      // headless
	std::unique_ptr<RDP::CommandProcessor> processor;
	Vulkan::Device *active_device = nullptr;
	bool windowed = false;

	// Last scanned-out frame, for screenshots and test dumps (RGBA8).
	std::vector<RDP::RGBA> last_frame;
	unsigned last_width = 0;
	unsigned last_height = 0;
};
std::unique_ptr<Renderer> g_renderer;

// RDP command list state. Commands can straddle two ProcessRDPList calls.
std::vector<uint32_t> g_cmd_words;
void (*g_render_callback)(int) = nullptr;
// Front-end hook, called once per vertical interrupt (VI). It returns non-zero when it
// wants this frame's picture (headless runs only read back the frames they keep).
int (*g_vi_hook)(unsigned vi) = nullptr;
unsigned g_vi_count = 0;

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
	if (g_settings.upscale > 1)
		flags |= RDP::COMMAND_PROCESSOR_FLAG_SUPER_SAMPLED_DITHER_BIT;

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
	const m64p_video_mode mode = g_settings.fullscreen ? M64VIDEO_FULLSCREEN : M64VIDEO_WINDOWED;
	if (VidExt_SetVideoMode(g_settings.window_width, g_settings.window_height, 0, mode, M64VIDEOFLAG_SUPPORT_RESIZING) !=
	    M64ERR_SUCCESS)
	{
		log_message(M64MSG_ERROR, "could not open the video window");
		return false;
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
	opts.persist_frame_on_invalid_input = true;
	opts.vi.aa = g_settings.vi_filters;
	opts.vi.scale = true;
	opts.vi.dither_filter = g_settings.vi_filters;
	opts.vi.divot_filter = g_settings.vi_filters;
	opts.vi.gamma_dither = g_settings.vi_filters;
	opts.crop_overscan_pixels = g_settings.crop_overscan ? 8 : 0;
	return opts;
}

// Draw the scanned-out image into the window, letterboxed to 4:3.
void present(Renderer &r, const Vulkan::ImageHandle &image)
{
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
		// Fit 4:3 inside the window.
		unsigned w = bw, h = bw * 3 / 4;
		if (h > bh)
		{
			h = bh;
			w = bh * 4 / 3;
		}
		const int x = int(bw - w) / 2;
		const int y = int(bh - h) / 2;
		cmd->barrier(VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT,
		             VK_ACCESS_2_TRANSFER_WRITE_BIT);
		cmd->image_barrier(*image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_BLIT_BIT,
		                   VK_ACCESS_2_TRANSFER_READ_BIT);
		cmd->blit_image(backbuffer, *image, {x, y, 0}, {int(w), int(h), 1}, {0, 0, 0}, {int(iw), int(ih), 1}, 0, 0);
	}
	cmd->image_barrier(backbuffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
	                   VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
	                   VK_PIPELINE_STAGE_2_NONE, 0);
	cmd->swapchain_touch_in_stages(VK_PIPELINE_STAGE_2_BLIT_BIT);
	device.submit(cmd);
	wsi.end_frame();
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
} // namespace

extern "C" {

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle core, void *context, void (*debug_callback)(void *, int, const char *))
{
	g_debug_callback = debug_callback;
	g_debug_context = context;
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

EXPORT int CALL RomOpen(void)
{
	VulkanStartupLog startup_log;
	load_settings();
	g_renderer = std::make_unique<Renderer>();
	auto &r = *g_renderer;
	const bool ok = g_settings.headless ? init_headless(r) : init_windowed(r);
	if (!ok || !create_processor(r))
	{
		g_renderer.reset();
		return 0;
	}
	g_cmd_words.clear();
	log_message(M64MSG_INFO, "ParaLLEl-RDP ready on %s (%s, %dx internal resolution)",
	            r.active_device->get_gpu_properties().deviceName, r.windowed ? "window" : "headless",
	            g_settings.upscale);
	return 1;
}

EXPORT void CALL RomClosed(void)
{
	if (g_renderer)
	{
		if (g_renderer->processor)
			g_renderer->processor->idle();
		g_renderer->processor.reset();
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
		if (id >= 8)
			processor.enqueue_command(unsigned(len), &g_cmd_words[pos]);
		if (id == 0x29) // SyncFull: the game waits for the frame; make RDRAM coherent first.
		{
			processor.wait_for_timeline(processor.signal_timeline());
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
		present(r, image);
	}
	const unsigned vi = g_vi_count++;
	const bool want = g_vi_hook ? g_vi_hook(vi) != 0 : false;
	if (!r.windowed && want)
		processor.scanout_sync(r.last_frame, r.last_width, r.last_height, opts);
	processor.begin_frame_context();
	if (g_render_callback)
		g_render_callback(1);
}

// Reality extension: per-VI hook for the front end (automated tests).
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
		if (VidExt_ResizeWindow)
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
