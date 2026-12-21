# Arcadia startup player

This Windows C++17 library uses SDL2 and Media Foundation. It has no dependency on
Mupen64Plus or Vulkan. Add the directory with CMake's `add_subdirectory` after
defining `SDL2::SDL2`, then link the host to `Arcadia::Startup`.

## Host contract

1. Construct a player for a local copy of Power On before graphics initialization.
   The worker renders 1280×720 RGBA at 30 fps and decodes the original stereo
   48 kHz soundtrack. The NV12 movie path remains available as a fallback. It buffers at most five queued video frames.
2. Call `pump` from the SDL event thread after creating the game window and renderer.
   Supply a frame presenter, logger, volume from 0 to 100, and an optional launcher
   cover handle. The presenter receives borrowed RGBA bytes or null for a black
   frame. Preserve the source aspect ratio.
3. While the result is `Playing`, boot the game with input neutral and game
   audio held. Pump at each video interrupt. On the first valid picture or
   audible buffer, call `play` synchronously to finish the opening before
   presenting the picture or queuing the sound. This holds the CPU so the
   game cannot run through its own opening. A slower boot or early skip
   may finish playback before the first picture. With older plugins that
   cannot gate output, call `play` before starting the CPU.
4. On `Quit`, close the session. For `Unavailable`, continue booting. Destroy
   the player before unloading the plugin or shutting down SDL.

## Version 1 handoff

The package advertises support with `data/arcadia-startup-v1`. Arcadia checks
the selected installation each launch. For every game launch on a supported
installation, it passes `--arcadia-startup-v1 <movie-path> <cover-hwnd>`. The handle is
a decimal integer, or 0 without a cover. The host only observes visibility and
bounds the wait. Arcadia keeps the screen covered until the child window is
stable. Older installations use the launcher player. Launchers that pass only
`-config_path` do not request a second opening.

## Windows check

With a local ROM, run `tools/test-power-on.ps1 -Reality <path-to-exe> -Game <path-to-ROM>`.
For Mario Kart 64, add `-ExpectPictureDuringIntro` to require boot overlap.
This checks playback order and window identity, old launcher behavior, damaged
media, and headless operation. Check controller release, speaker loopback and
desktop ownership separately during interactive review.
