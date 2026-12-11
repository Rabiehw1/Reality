# Reality

A Nintendo 64 emulator for Windows, part of the Arcadia family (with Titan, Holly and Coppermine).

Reality emulates the N64's graphics and signal processors at the hardware level, with no
per-game graphics hacks:

- **CPU and system:** [Mupen64Plus](https://github.com/mupen64plus/mupen64plus-core) core
  (dynamic recompiler), GPL-2.0-or-later.
- **Graphics (RDP):** [ParaLLEl-RDP](https://github.com/Themaister/parallel-rdp) by Themaister,
  MIT: the real chip's behaviour, run on the GPU with Vulkan compute. RDP command lists are
  processed synchronously so games that read back rendered images see finished frames.
- **RSP:** the cxd4 low-level interpreter (CC0): every game's own graphics and audio
  microcode runs as written, instead of high-level guesses.
- **Front end, audio and input:** Reality's own code (SDL2), GPL-2.0-or-later.

There is deliberately no choice of graphics plugin: one accurate path, with the settings the
few games that need them come from the ROM database (`data/mupen64plus.ini`) automatically.

No BIOS or firmware files are needed. The 64DD disk drive is not supported (it needs
Nintendo's 64DD firmware).

## Requirements

64-bit Windows 10 or 11 and a GPU with Vulkan 1.1 (any GPU from about 2016 on).

## Running

    reality.exe [--fullscreen] [--upscale 1|2|4|8] [--config-dir DIR] game.z64

Settings, saves, save states and screenshots go to `%APPDATA%\Reality` unless
`--config-dir` is given (Arcadia passes its own folder). The log is `reality.log` there.

Controls (first controller or keyboard):

| N64 | Xbox-style pad | Keyboard |
|---|---|---|
| Stick | Left stick | Arrow keys |
| A / B | A / X (or B) | X / C |
| Z | Left trigger | Z |
| L / R | Left / right bumper (R also on right trigger) | A / S |
| C buttons | Right stick, Y = C-up | I / J / K / L |
| Start | Start | Enter |

Emulator keys: Esc quits, F5 / F7 save / load state, 0-9 pick a state slot, F12 screenshot,
Alt+Enter full screen.

## Building

Reality builds for 64-bit Windows only, with MSVC, CMake 3.20+, NASM, Git for Windows
(its bash generates one header) and vcpkg (`sdl2 zlib libpng`, triplet `x64-windows`):

    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake ^
      "-DBASH=C:/Program Files/Git/bin/bash.exe"
    cmake --build build

See `.github/workflows/reality-release.yml`. Every push to `main` publishes a release tagged
`v0.1.N` with a `manifest.json` for Arcadia.

## Automated testing

    reality --headless --frames 600 --dump out --dump-every 60 --input 300:S:5 game.z64

runs without a window or sound, presses Start at frame 300 and saves every 60th frame as a
PNG. `tools/krom_check.py` runs homebrew test programs that come with reference pictures
and reports how close each frame is.

## Third-party code

`external/` holds unmodified copies of the upstream projects at the commits listed in
`external/UPSTREAM.txt`, each under its own licence.
