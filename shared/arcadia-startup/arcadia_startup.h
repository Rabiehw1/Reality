// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>

namespace arcadia::startup {
enum class Result { Playing, Finished, Skipped, Unavailable, Quit };

// The host retains its window, swapchain and event thread. The frame pointer
// is borrowed only for this call. Null means clear the output to black.
struct Host {
    void *context;
    bool (*present)(void *, const uint8_t *rgba, unsigned width, unsigned height);
    void (*trace)(const char *);
    int volume; // 0..100
    uintptr_t launcherCover; // optional HWND, observed only during startup
};

class Player {
public:
    // Prepare media in parallel with the host's graphics initialization.
    explicit Player(const std::filesystem::path &movie);
    ~Player();
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;
    // All calls run on the window thread. While the emulator boots, pump
    // once per video tick. At first output, play the remaining frames.
    Result pump(const Host &host);
    Result play(const Host &host);
private:
    struct Stream;
    std::unique_ptr<Stream> stream;
};
}
