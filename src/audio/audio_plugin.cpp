// Reality audio: plays the N64's audio interface (AI) output through SDL2.
// The game's own audio microcode runs on the low-level RSP and writes finished
// samples to RDRAM; this plugin only moves them to the speakers.
//
// Copyright (C) 2026 Reality contributors. GPL-2.0-or-later.

#include <SDL.h>
#include "../../shared/tv_sound.h"
#include "../startup_gate.h"

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <vector>

#define M64P_PLUGIN_PROTOTYPES 1
#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_plugin.h"
#include "m64p_types.h"

#include <windows.h>
#define GET_PROC(h, n) reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(h), n))

namespace
{
void (*g_debug)(void *, int, const char *) = nullptr;
void *g_debug_ctx = nullptr;
AUDIO_INFO g_ai = {};
ptr_ConfigOpenSection ConfigOpenSection;
ptr_ConfigSetDefaultInt ConfigSetDefaultInt;
ptr_ConfigSetDefaultBool ConfigSetDefaultBool;
ptr_ConfigGetParamInt ConfigGetParamInt;
ptr_ConfigGetParamBool ConfigGetParamBool;

tv_pcm::sink tv_sound;
SDL_AudioDeviceID g_device = 0;
int g_frequency = 33600;
int g_system_type = SYSTEM_NTSC;
int g_volume = 80;      // percent
bool g_muted = false;
bool g_silent = false;  // no audio device (tests)
int g_speed = 100;
char g_volume_string[32];

void log_message(int level, const char *fmt, ...)
{
	char buffer[512];
	va_list args;
	va_start(args, fmt);
	std::vsnprintf(buffer, sizeof(buffer), fmt, args);
	va_end(args);
	if (g_debug)
		g_debug(g_debug_ctx, level, buffer);
}

void close_device()
{
	tv_sound.stop();
	if (g_device)
	{
		SDL_CloseAudioDevice(g_device);
		g_device = 0;
	}
}

bool pending_open = false;

void open_device()
{
	pending_open = false;
	close_device();
	if (g_silent)
		return;
	if (tv_pcm::enabled()) {
		if (!tv_sound.start(g_frequency * g_speed / 100)) log_message(M64MSG_ERROR, "Private TV audio unavailable");
		return;
	}
	if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
	{
		log_message(M64MSG_ERROR, "audio: %s", SDL_GetError());
		return;
	}
	SDL_AudioSpec want = {};
	want.freq = g_frequency * g_speed / 100;
	want.format = AUDIO_S16SYS;
	want.channels = 2;
	want.samples = 1024;
	SDL_AudioSpec have = {};
	// SDL converts the N64's odd sample rates (e.g. 32006 Hz) to the device's rate.
	g_device = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
	if (!g_device)
	{
		log_message(M64MSG_ERROR, "audio: could not open the output device: %s", SDL_GetError());
		return;
	}
	SDL_PauseAudioDevice(g_device, 0);
	log_message(M64MSG_VERBOSE, "audio: %d Hz", want.freq);
}

unsigned vi_clock()
{
	switch (g_system_type)
	{
	case SYSTEM_PAL: return 49656530;
	case SYSTEM_MPAL: return 48628316;
	default: return 48681812;
	}
}
} // namespace

static StartupGate *boot = nullptr;

extern "C" {

EXPORT void CALL RealitySetStartupGate(StartupGate *gate)
{
	boot = gate;
}

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle core, void *ctx, void (*debug)(void *, int, const char *))
{
	g_debug = debug;
	g_debug_ctx = ctx;
	ConfigOpenSection = (ptr_ConfigOpenSection)GET_PROC(core, "ConfigOpenSection");
	ConfigSetDefaultInt = (ptr_ConfigSetDefaultInt)GET_PROC(core, "ConfigSetDefaultInt");
	ConfigSetDefaultBool = (ptr_ConfigSetDefaultBool)GET_PROC(core, "ConfigSetDefaultBool");
	ConfigGetParamInt = (ptr_ConfigGetParamInt)GET_PROC(core, "ConfigGetParamInt");
	ConfigGetParamBool = (ptr_ConfigGetParamBool)GET_PROC(core, "ConfigGetParamBool");
	m64p_handle section = nullptr;
	if (ConfigOpenSection && ConfigOpenSection("Audio-Reality", &section) == M64ERR_SUCCESS)
	{
		ConfigSetDefaultInt(section, "Volume", 80, "Volume, 0-100");
		ConfigSetDefaultBool(section, "Mute", false, "Start with the sound muted");
		ConfigSetDefaultBool(section, "Silent", false, "Do not open an audio device (automated tests)");
	}
	return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
	close_device();
	return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type *type, int *version, int *api, const char **name, int *caps)
{
	if (type) *type = M64PLUGIN_AUDIO;
	if (version) *version = 0x000100;
	if (api) *api = 0x020000;
	if (name) *name = "Reality Audio";
	if (caps) *caps = 0;
	return M64ERR_SUCCESS;
}

EXPORT int CALL InitiateAudio(AUDIO_INFO info)
{
	g_ai = info;
	return 1;
}

EXPORT int CALL RomOpen(void)
{
	m64p_handle section = nullptr;
	if (ConfigOpenSection && ConfigOpenSection("Audio-Reality", &section) == M64ERR_SUCCESS)
	{
		g_volume = std::clamp(ConfigGetParamInt(section, "Volume"), 0, 100);
		g_silent = ConfigGetParamBool(section, "Silent");
		g_muted = ConfigGetParamBool(section, "Mute");
	}
	pending_open = boot && boot->active;
	if (!pending_open) open_device();
	return 1;
}

EXPORT void CALL RomClosed(void)
{
	close_device();
}

EXPORT void CALL AiDacrateChanged(int system_type)
{
	g_system_type = system_type;
	const unsigned dacrate = *g_ai.AI_DACRATE_REG;
	const int freq = int(vi_clock() / (dacrate + 1));
	if (freq > 0 && freq != g_frequency)
	{
		g_frequency = freq;
		if (!boot || !boot->active) open_device();
	}
}

EXPORT void CALL AiLenChanged(void)
{
	const uint32_t length = *g_ai.AI_LEN_REG & 0x3fff8;
	const uint32_t address = *g_ai.AI_DRAM_ADDR_REG & 0xfffff8;
	if (!length || g_silent || address > 0x800000 - length) return;
	// A title may play a sound before producing a picture. Finish the
	// intro before submitting the very first audible buffer, without
	// accumulating silent boot samples behind the movie.
	if (boot && boot->active)
	{
		if (g_muted || g_volume == 0) return;
		const auto *bytes = g_ai.RDRAM + address;
		if (std::all_of(bytes, bytes + length, [](uint8_t b) { return b == 0; })) return;
		boot->beforeSound();
		if (boot->active) return;
	}
	if (pending_open) open_device();
	if (!g_device && !tv_pcm::enabled()) return;

	// RDRAM holds 32-bit words in host order; each word is one stereo frame with the
	// left sample in its upper half.
	static std::vector<int16_t> samples;
	samples.resize(length / 2);
	const uint32_t *words = reinterpret_cast<const uint32_t *>(g_ai.RDRAM + address);
	const int scale = g_muted ? 0 : g_volume;
	for (uint32_t i = 0; i < length / 4; i++)
	{
		const uint32_t w = words[i];
		samples[i * 2 + 0] = int16_t(int(int16_t(w >> 16)) * scale / 100);
		samples[i * 2 + 1] = int16_t(int(int16_t(w & 0xffff)) * scale / 100);
	}

	// Keep latency bounded: if more than ~200 ms is waiting, drop this buffer.
	if (tv_pcm::enabled()) {
		if (tv_sound.queued() < 48000 * 4 / 5) tv_sound.put(samples.data(), int(length));
		return;
	}
	const Uint32 queued = SDL_GetQueuedAudioSize(g_device);
	const Uint32 limit = Uint32(g_frequency) * 4 / 5;
	if (queued < limit)
		SDL_QueueAudio(g_device, samples.data(), Uint32(samples.size() * sizeof(int16_t)));
}

EXPORT void CALL ProcessAList(void) {}

EXPORT void CALL SetSpeedFactor(int percent)
{
	g_speed = std::clamp(percent, 10, 300);
	if (!boot || !boot->active) open_device();
}

EXPORT void CALL VolumeUp(void) { g_volume = std::min(100, g_volume + 10); }
EXPORT void CALL VolumeDown(void) { g_volume = std::max(0, g_volume - 10); }
EXPORT int CALL VolumeGetLevel(void) { return g_muted ? 0 : g_volume; }
EXPORT void CALL VolumeSetLevel(int level) { g_volume = std::clamp(level, 0, 100); }
EXPORT void CALL VolumeMute(void) { g_muted = !g_muted; }
EXPORT const char *CALL VolumeGetString(void)
{
	std::snprintf(g_volume_string, sizeof(g_volume_string), g_muted ? "Mute" : "%d%%", g_volume);
	return g_volume_string;
}

} // extern "C"
