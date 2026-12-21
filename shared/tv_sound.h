// SPDX-License-Identifier: MIT
#pragma once
#include <SDL.h>
#include "tv_pcm.h"
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>

namespace tv_pcm {
inline bool enabled() { return GetEnvironmentVariableW(L"ARCADIA_PRIVATE_TV", nullptr, 0) != 0; }

// An independent 48 kHz sink. No physical playback device or default-device change.
class sink {
    channel pipe;
    std::mutex lock;
    SDL_AudioStream *stream = nullptr;
    std::thread worker;
    std::atomic<bool> active{false};
public:
    ~sink() { stop(); }
    void stop() {
        active = false;
        if (worker.joinable()) worker.join();
        if (stream) SDL_FreeAudioStream(stream);
        stream = nullptr;
    }
    bool start(int rate) {
        stop();
        if (!pipe.view && !pipe.open(GetCurrentProcessId(), true)) return false;
        stream = SDL_NewAudioStream(AUDIO_S16SYS, 2, rate, AUDIO_S16SYS, 2, 48000);
        if (!stream) return false;
        active = true;
        worker = std::thread([this] {
            using namespace std::chrono;
            auto next = steady_clock::now();
            while (active) {
                DWORD block[480];
                {
                    std::lock_guard<std::mutex> guard(lock);
                    int n = SDL_AudioStreamGet(stream, block, sizeof(block));
                    if (n > 0) pipe.send(block, unsigned(n) / 4);
                }
                next += milliseconds(10);
                if (steady_clock::now() - next > milliseconds(40)) next = steady_clock::now();
                std::this_thread::sleep_until(next);
            }
        });
        return true;
    }
    int queued() {
        std::lock_guard<std::mutex> guard(lock);
        return stream ? SDL_AudioStreamAvailable(stream) : 0;
    }
    bool put(const void *pcm, int bytes) {
        std::lock_guard<std::mutex> guard(lock);
        return stream && SDL_AudioStreamPut(stream, pcm, bytes) == 0;
    }
};
}
