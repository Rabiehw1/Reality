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

Reality is normally started from [Arcadia](https://github.com/Rabiehw1/Arcadia), which installs
and updates it, lists your games and edits its settings. It can also run on its own:

    reality.exe [--fullscreen|--windowed] [--upscale 1|2|4|8] [-config_path DIR] [-logs_path DIR] game.z64

Games: `.z64`, `.n64` and `.v64` files.

- `-config_path` (or `--config-dir`) is where settings, saves (`saves\`), save states
  (`states\`) and screenshots go. Default: `%APPDATA%\Reality`.
- `-logs_path` is where `reality.log` (the previous run kept as `reality.prev.log`) and
  `last-session.json` go; Arcadia shows the last session from it.

### Power On

Reality plays the four-second opening inside the same Vulkan window used by the game.
The game boots behind the animation and waits at its first picture or sound.
A fresh press of Start or Escape skips it. Release the buttons before playing. A standalone
launch uses `data/branding/power-on.mp4`. Pass `--no-power-on` to bypass the opening.
Headless runs and ordinary scripted tests skip it automatically.

For launches with `-config_path`, the launcher owns the decision. Arcadia can disable
the movie or explicitly hand playback to Reality. Older launchers play their own intro.
The [shared startup library](shared/arcadia-startup/README.md) documents the protocol.

### Settings

Everything is kept in `reality.cfg` in the config folder, so a change made in Arcadia
lasts; `--fullscreen`, `--windowed` and `--upscale` only change one run.

| Section | Settings |
|---|---|
| `Video-Reality` | `Fullscreen`, `VSync`, `Upscale` (1, 2, 4, 8), `VIFilters` (the console's own video filters, all together), `CropOverscan`, `WindowWidth`, `WindowHeight`; ParaLLEl-RDP's options: `VIAntiAliasing`, `VIDitherFilter`, `VIDivotFilter`, `VIGammaDither`, `VIScale`, `VISerrate`, `DownscaleSteps` (0-3), `UpscaleDeinterlacing`, `PersistFrameOnInvalidInput`, `NativeTextureLOD`, `NativeResolutionTexRect`, `SuperSampledReadback`, `SuperSampledDither`, `SynchronousRDP` |
| `Audio-Reality` | `Volume` (0-100), `Mute` |
| `Input-Reality` | `Port1`-`Port4`: `auto`, `controller-pak`, `rumble-pak`, `no-pak` or `disconnected`; `Deadzone` |
| `Input-Reality-Port1`-`4` | `A`, `B`, `Z`, `Start`, `L`, `R`, `DUp`/`DDown`/`DLeft`/`DRight`, `CUp`/`CDown`/`CLeft`/`CRight`: an SDL controller button (`a`, `b`, `x`, `y`, `start`, `leftshoulder`, `rightshoulder`, `dpup`, ...), `lefttrigger`, `righttrigger` or `none` |

`auto` prefers a Controller Pak when the game database indicates it is the save medium. If the cartridge provides its own storage and rumble is supported, it selects a Rumble Pak. Each connected controller takes the next free port.

### Controls

| N64 | Xbox-style pad (default) | Keyboard (port 1) |
|---|---|---|
| Stick | Left stick | Arrow keys |
| A / B | A / X | X / C |
| Z | Left trigger | Z |
| L / R | Left / right bumper | A / S |
| C buttons | Right stick (and Y = C-up) | I / J / K / L |
| Start | Start | Enter |

### Game menu

The controller's **Guide** (Xbox) button, **Back + Start**, or **Escape** opens the Arcadia game
menu over the paused game. It is the same menu as Coppermine's, with the same tiles, order,
fonts (Roboto Condensed and Font Awesome, shipped in `data/fonts`), sizes and colours:
Resume game; Save state, Load state; Controllers, Settings; Change disc (greyed out: the N64
has no discs), Screenshot; Restart game, Manage saves; and Return to library (Quit Reality
when started on its own). Move with the D-pad, left stick, arrow keys or mouse; A or Enter
chooses. B, Guide or Esc closes it. Guide and Escape cancel hotkey capture and stay
reserved for the menu even if an older profile assigns Escape to Stop.

**Load state** lists the ten save-state slots with their dates; A loads one. **Manage
saves** lists this game's cartridge save (EEPROM, SRAM or FlashRAM), Controller Pak and save
states; A, then A again, deletes one.

**Settings** shows every setting in the emulator, straight from Mupen64Plus's settings
registry, grouped as Video, Audio, Controllers, Port 1-4 buttons, Emulation (the core),
Hotkeys, RSP and This game (what Reality worked out at launch, read-only). LB / RB (or
Page Up / Page Down) change group; left / right change a value; A toggles, picks the next
choice, or waits for a controller button, trigger or key to bind; numbers and text can be
typed. Each setting shows its description and whether it applies now (video filters, vsync,
volume, buttons, deadzone, state slot...) or from the next game. Changes are saved to
`reality.cfg`, which Arcadia edits too. **Controllers** opens Settings at the
controller group.

| Hotkey | Pad | Keyboard |
|---|---|---|
| Game menu | Guide, or Back + Start | Escape |
| Quit to Arcadia | From the game menu | From the game menu |
| Save / load state | Back + LB / Back + RB | F5 / F7 |
| State slot | | 0-9 |
| Screenshot | | F12 |
| Full screen | | Alt+Enter |

## Building

Reality builds for 64-bit Windows only, with MSVC, CMake 3.20+, NASM, Git for Windows
(its bash generates one header) and vcpkg (`sdl2[vulkan] zlib libpng`, triplet `x64-windows`):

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
