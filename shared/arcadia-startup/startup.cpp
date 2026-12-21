// SPDX-License-Identifier: GPL-2.0-or-later
// Power On playback shared by Windows SDL2 hosts. No renderer or game state.
#include "arcadia_startup.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include "ArcadiaRenderer.h"
#include <SDL.h>
#include "../tv_sound.h"
#include "../tv_pad.h"

namespace arcadia::startup {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
namespace {
// The packaged film is 120 frames of 720p30 with stereo 48 kHz audio.
constexpr int width = 1280, height = 720, rate = 48000;
constexpr size_t pcmSize = rate * 4 * 4;
using Bytes = std::vector<unsigned char>;

// Resolve Media Foundation at runtime so a Windows edition without the media
// components can still launch games. The worker owns both modules and COM.
struct Decoder {
	HMODULE mf = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	decltype(&MFStartup) startup = mf ? reinterpret_cast<decltype(startup)>(GetProcAddress(mf, "MFStartup")) : nullptr;
	decltype(&MFShutdown) shutdown = mf ? reinterpret_cast<decltype(shutdown)>(GetProcAddress(mf, "MFShutdown")) : nullptr;
	decltype(&MFCreateMediaType) type = mf ? reinterpret_cast<decltype(type)>(GetProcAddress(mf, "MFCreateMediaType")) : nullptr;
	decltype(&MFCreateSourceReaderFromURL) open = rw ? reinterpret_cast<decltype(open)>(GetProcAddress(rw, "MFCreateSourceReaderFromURL")) : nullptr;
	bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
	bool ready = com && startup && shutdown && type && open && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_FULL));

	~Decoder()
	{
		if (ready) shutdown();
		if (com) CoUninitialize();
		if (rw) FreeLibrary(rw);
		if (mf) FreeLibrary(mf);
	}

	bool reader(const fs::path& file, bool video, IMFSourceReader** result)
	{
		ComPtr<IMFMediaType> format;
		DWORD id = video ? MF_SOURCE_READER_FIRST_VIDEO_STREAM : MF_SOURCE_READER_FIRST_AUDIO_STREAM;
		if (!ready || FAILED(open(file.c_str(), nullptr, result)) ||
			FAILED((*result)->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
			FAILED((*result)->SetStreamSelection(id, TRUE)) || FAILED(type(&format)) ||
			FAILED(format->SetGUID(MF_MT_MAJOR_TYPE, video ? MFMediaType_Video : MFMediaType_Audio)) ||
			FAILED(format->SetGUID(MF_MT_SUBTYPE, video ? MFVideoFormat_NV12 : MFAudioFormat_PCM)) ||
			FAILED((*result)->SetCurrentMediaType(id, nullptr, format.Get())))
			return false;
		return compatible(*result, id);
	}

	static bool compatible(IMFSourceReader* reader, DWORD id)
	{
		ComPtr<IMFMediaType> actual;
		const bool video = id == DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
		GUID subtype{};
		if (FAILED(reader->GetCurrentMediaType(id, &actual)) ||
			FAILED(actual->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
			subtype != (video ? MFVideoFormat_NV12 : MFAudioFormat_PCM))
			return false;
		UINT32 a, b, c;
		if (video) {
			UINT64 dimensions;
			return SUCCEEDED(actual->GetUINT64(MF_MT_FRAME_SIZE, &dimensions)) &&
				dimensions == (UINT64(width) << 32 | height) &&
				(FAILED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE, &a)) || a == width);
		}
		return SUCCEEDED(actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &a)) && a == 2 &&
			SUCCEEDED(actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &b)) && b == rate &&
			SUCCEEDED(actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &c)) && c == 16;
	}
};

bool sample(IMFSourceReader* reader, DWORD id, Bytes& out, bool& end)
{
	ComPtr<IMFSample> data;
	ComPtr<IMFMediaBuffer> buffer;
	DWORD flags = 0;
	if (FAILED(reader->ReadSample(id, 0, nullptr, &flags, nullptr, &data)) ||
		(flags & MF_SOURCE_READERF_ERROR) ||
		((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && !Decoder::compatible(reader, id)))
		return false;
	end = (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
	if (!data) return true;
	BYTE* raw = nullptr;
	DWORD bytes = 0;
	if (FAILED(data->ConvertToContiguousBuffer(&buffer)) ||
		FAILED(buffer->Lock(&raw, nullptr, &bytes))) return false;
	const bool valid = bytes <= width * height * 3 / 2;
	if (valid) out.insert(out.end(), raw, raw + bytes);
	buffer->Unlock();
	return valid;
}

struct Audio {
	tv_pcm::sink tv;
	bool pending() { return device ? SDL_GetQueuedAudioSize(device) != 0 : tv.queued() > 0; }
	SDL_AudioDeviceID device = 0;
	~Audio() { close(); }
	void close() {
		tv.stop();
		if (device) {
			SDL_ClearQueuedAudio(device);
			SDL_CloseAudioDevice(device);
			device = 0;
		}
	}
	bool start(const Bytes &pcm, int volume) {
		if (volume <= 0) return true;
		SDL_AudioSpec spec{};
		spec.freq = rate;
		spec.format = AUDIO_S16LSB;
		spec.channels = 2;
		spec.samples = 512;
		Bytes scaled(pcm.size());
		SDL_MixAudioFormat(scaled.data(), pcm.data(), spec.format, Uint32(pcm.size()),
						   std::min(volume, 100) * SDL_MIX_MAXVOLUME / 100);
		if (tv_pcm::enabled()) return tv.start(rate) && tv.put(scaled.data(), int(scaled.size()));
		device = SDL_OpenAudioDevice(nullptr, 0, &spec, nullptr, 0);
		if (!device) return false;
		if (SDL_QueueAudio(device, scaled.data(), Uint32(scaled.size())) < 0) return false;
		SDL_PauseAudioDevice(device, 0);
		return true;
	}
};

struct Controls {
	using Pad = std::unique_ptr<SDL_GameController, decltype(&SDL_GameControllerClose)>;
	std::vector<Pad> pads;
	bool skip = false, held = false;

	void add(int index) {
		if (!SDL_IsGameController(index) || !tv_pad::allow(index)) return;
		for (auto &pad : pads)
			if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad.get())) ==
				SDL_JoystickGetDeviceInstanceID(index)) return;
		if (auto *p = SDL_GameControllerOpen(index))
			pads.emplace_back(p, SDL_GameControllerClose);
	}
	Controls() {
		for (int i = 0; i < SDL_NumJoysticks(); ++i) add(i);
	}
	bool poll() {
		SDL_Event e;
		while (SDL_PollEvent(&e)) {
			if (e.type == SDL_QUIT || (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE))
				return false;
			if (e.type == SDL_CONTROLLERDEVICEADDED) add(e.cdevice.which);
			if (e.type == SDL_CONTROLLERDEVICEREMOVED)
				pads.erase(std::remove_if(pads.begin(), pads.end(), [](const Pad &p) {
					return !SDL_GameControllerGetAttached(p.get());
				}), pads.end());
			if (e.type == SDL_DROPFILE || e.type == SDL_DROPTEXT) SDL_free(e.drop.file);
		}
		auto keys = SDL_GetKeyboardState(nullptr);
		skip = !tv_pad::private_session() && keys[SDL_SCANCODE_ESCAPE];
		held = !tv_pad::private_session() && (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_SPACE] || keys[SDL_SCANCODE_F2]);
		for (auto &p : pads) {
			skip |= SDL_GameControllerGetButton(p.get(), SDL_CONTROLLER_BUTTON_START) != 0;
			skip |= SDL_GameControllerGetButton(p.get(), SDL_CONTROLLER_BUTTON_A) != 0;
			for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i)
				held |= SDL_GameControllerGetButton(p.get(), SDL_GameControllerButton(i)) != 0;
		}
		held |= skip;
		return true;
	}
};
} // namespace

struct Player::Stream {
	std::mutex mutex;
	std::condition_variable space;
	std::atomic<bool> cancel{false}, failed{false};
	Bytes audio;
	std::deque<Bytes> frames;
	unsigned next = 0;
	std::thread worker;
	Audio audioOut;
	std::unique_ptr<Controls> controls;
	Bytes pixels;
	uint64_t start = 0, neutral = 0;
	bool armed = false;

	std::atomic<unsigned> lengthMs{4000};
	bool decode(const fs::path& file)
	{
		Decoder decoder;
		ComPtr<IMFSourceReader> sound, video;
		if (!decoder.reader(file, false, &sound))
			return false;
		bool end = false;
		while (!end && !cancel && audio.size() < pcmSize)
			if (!sample(sound.Get(), MF_SOURCE_READER_FIRST_AUDIO_STREAM, audio, end))
				return false;
		if (audio.size() < pcmSize) return false;
		audio.resize(pcmSize);
		sound.Reset();
		end = false;
		// Preload the second soundtrack before publishing any frames. Keep
		// one audio clock and the same bounded video queue across the cut.
		const auto opening = file.parent_path() / "openings" / "reality.mp4";
		std::error_code ec;
		ComPtr<IMFSourceReader> second;
		int limit = 120;
		if (fs::is_regular_file(opening, ec) && decoder.reader(opening, false, &sound)) {
			constexpr size_t total = rate * 4 * 9;
			while (!end && !cancel && audio.size() < total)
				if (!sample(sound.Get(), MF_SOURCE_READER_FIRST_AUDIO_STREAM, audio, end))
					break;
			if (audio.size() >= total) {
				limit = 270;
				lengthMs = 9000;
			}
			audio.resize(limit == 270 ? total : pcmSize);
			sound.Reset();
		}
		arcadia_intro::Renderer renderer;
		const bool live = !cancel && renderer.start(file, arcadia_intro::PowerOn,
			limit == 270 ? &arcadia_intro::Reality : nullptr, width, height);
		if (!live && !cancel) {
			if (!decoder.reader(file, true, &video)) return false;
			if (limit == 270 && !decoder.reader(opening, true, &second)) {
				limit = 120;
				lengthMs = 4000;
				audio.resize(pcmSize);
			}
		}
		end = false;
		for (int count = 0; count < limit && !cancel;) {
			Bytes frame;
			if (live) {
				frame.resize(width * height * 4);
				if (!renderer.draw(count, frame.data())) return false;
			} else {
				if (count == 120 && second.Get()) {
					video = std::move(second);
					end = false;
				}
				if (end) return false;
				if (!sample(video.Get(), MF_SOURCE_READER_FIRST_VIDEO_STREAM, frame, end))
					return false;
				if (frame.empty()) continue;
				if (frame.size() != width * height * 3 / 2) return false;
			}
			std::unique_lock<std::mutex> lock(mutex);
			space.wait(lock, [this] { return cancel || frames.size() < 5; });
			if (cancel) return true;
			frames.push_back(std::move(frame));
			++count;
		}
		return true;
	}
};

Player::Player(const fs::path &file) : stream(std::make_unique<Stream>())
{
	stream->worker = std::thread([s = stream.get(), file] {
		try { s->failed = !s->decode(file); }
		catch (...) { s->failed = true; }
	});
}

Player::~Player()
{
	// No worker may outlive the plugin when the host unloads its modules.
	{
		std::lock_guard<std::mutex> lock(stream->mutex);
		stream->cancel = true;
	}
	stream->space.notify_one();
	if (stream->worker.joinable()) stream->worker.join();
}

Result Player::pump(const Host &host)
{
	auto &s = *stream;
	if (!s.controls)
	{
		s.controls = std::make_unique<Controls>();
		s.pixels.resize(width * height * 4);
		if (!host.present(host.context, nullptr, 0, 0)) return Result::Unavailable;
		// Wait for the launcher's cover and the first two decoded frames.
		const auto entered = SDL_GetTicks64();
		auto cover = reinterpret_cast<HWND>(host.launcherCover);
		for (;;)
		{
			if (!s.controls->poll()) return Result::Quit;
			const auto elapsed = SDL_GetTicks64() - entered;
			if (s.failed || elapsed > 3500) return Result::Unavailable;
			if (!cover || !IsWindowVisible(cover) || elapsed >= 1500)
			{
				std::lock_guard<std::mutex> lock(s.mutex);
				if (s.frames.size() >= 2) break;
			}
			SDL_Delay(3);
		}
	}
	auto &controls = *s.controls;
	if (!controls.poll()) return Result::Quit;
	auto now = SDL_GetTicks64();
	if (controls.held) s.neutral = 0;
	else if (!s.neutral) s.neutral = now;
	const bool skip = s.armed && controls.skip && SDL_GetKeyboardFocus();
	if (!controls.skip) s.armed = true;
	const unsigned duration = s.lengthMs.load();
	const auto elapsed = s.start ? now - s.start : 0;
	if (!skip && !s.failed && elapsed < duration)
	{
		Bytes frame;
		{
			std::lock_guard<std::mutex> lock(s.mutex);
			const unsigned wanted = unsigned(elapsed * 30 / 1000);
			while (s.next <= wanted && !s.frames.empty()) {
				frame = std::move(s.frames.front());
				s.frames.pop_front();
				++s.next;
			}
		}
		if (frame.empty()) return Result::Playing;
		s.space.notify_one();
		if (frame.size() == width * height * 4) s.pixels.swap(frame);
		else if (SDL_ConvertPixels(width, height, SDL_PIXELFORMAT_NV12, frame.data(), width,
		                      SDL_PIXELFORMAT_RGBA32, s.pixels.data(), width * 4) < 0) return Result::Unavailable;
		if (!host.present(host.context, s.pixels.data(), width, height)) return Result::Unavailable;
		if (!s.start)
		{
			if (!s.audioOut.start(s.audio, host.volume)) host.trace("audio-unavailable");
			s.start = SDL_GetTicks64();
			host.trace("film-start");
		}
		return Result::Playing;
	}
	if (!skip && !s.failed && elapsed < duration + 250 && s.audioOut.pending()) return Result::Playing;

	auto result = skip ? Result::Skipped : s.failed ? Result::Unavailable : Result::Finished;
	if (result != Result::Unavailable) host.trace(skip ? "skip-pressed" : "film-ended");
	s.audioOut.close();
	host.trace("audio-closed");
	// Leave the last frame in place. A neutral pad already satisfies the
	// release guard, so no black present or fixed delay is needed.
	while (!s.neutral || SDL_GetTicks64() - s.neutral < 50)
	{
		if (!controls.poll()) return Result::Quit;
		if (controls.held) s.neutral = 0;
		else if (!s.neutral) s.neutral = SDL_GetTicks64();
		SDL_Delay(4);
	}
	host.trace("controls-released");
	return result;
}

Result Player::play(const Host &host)
{
	for (;;)
	{
		const auto result = pump(host);
		if (result != Result::Playing) return result;
		SDL_Delay(3);
	}
}
} // namespace arcadia::startup
