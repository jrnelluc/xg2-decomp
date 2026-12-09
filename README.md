# Extreme-G 2: decompilation and PC port (beta)

![functions decompiled: 90.3%](docs/badges/functions.svg) ![code decompiled: 68.7%](docs/badges/code.svg) ![PC port: 0.1.0-beta](docs/badges/port.svg) ![platform: Windows](docs/badges/platform.svg)

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**Extreme-G 2 runs natively on PC.** Not an emulator: the 1998 Nintendo 64 racer, rebuilt from its own code.

Function by function, the game's machine code has been turned back into C that compiles to the **exact
original bytes**, nearly 1,000 functions so far. That code now runs as a real PC program, and it plays just like
the cartridge: same physics, same AI, same speed. On top of that come 4K, widescreen, uncapped
frame rates and any controller you own. Every original setting stays one click away, so the 1998 game is always
there too.

> [!IMPORTANT]
> **Bring your own ROM.** This repository and its releases contain no game data: no ROM, graphics, sound or
> music, and no Nintendo SDK files. The port reads everything from your own copy of the game when it starts.

> [!WARNING]
> **This is a public beta (0.1.0, Windows).** The whole game is playable, but expect bugs. Please
> [report anything you run into](#reporting-bugs-and-feedback): that is what the beta is for.

## Features

The whole game, from boot to the results screen: single races, practice, the championship and split-screen
multiplayer, with music, sound and saves. Every option shows its N64 setting marked **(original)**: leave them
all there and you are playing the game as it was.

| | Original (N64) | PC port |
| --- | --- | --- |
| **Resolution** | 240p | Up to 4K, or your window size |
| **Widescreen** | 4:3 | 16:9, 21:9, any window shape: a wider view, never stretched, split screen included, with a "Fit HUD to screen" option (or keep it in the 4:3 middle, as on the N64) |
| **Frame rate** | 30 fps | Uncapped (up to 1,000 fps): bikes, camera, reflections and light trails all move smoothly in between, while the race itself keeps the N64's pace, so it plays the same |
| **Draw distance** | Fixed | Up to 5x, or no pop-in at all |
| **Graphics options** | None | Anti-aliasing, texture filtering, VSync, fullscreen, DirectX 11 or OpenGL |
| **Shader caching** | Not needed (fixed hardware) | Zero shader stutter: every shader the game uses ships in a list and is built once at first start (a second or two, with a progress bar), then kept on disk. Nothing compiles mid-race, and after an update only the changed ones are rebuilt |
| **Controls** | N64 controller | Any gamepad (Xbox, PlayStation, Switch and more) or keyboard, fully remappable, any device as any player |
| **Rumble** | Rumble Pak, swapped with your saves | Rumble and saves at the same time, adjustable strength |
| **Saves** | Controller Pak | Emulated Controller Pak (`.mpk`, as emulators use): import and export, DexDrive files too, automatic backups |
| **Setup** | Plug in the cartridge | Looks for your ROM and lists what it finds, so you just pick it: any dump format, even inside a `.zip` |

**True to the cartridge.** The picture is checked against the real console, not emulators, and what differs gets
fixed: fog, transparency, effects and text look the way they did on a TV in 1998, only sharper.

> [!TIP]
> **Options menu: Esc or F1 on the keyboard, or the View (Back) button on a gamepad.**
> Every setting above is in there, and it opens at any time, in the menus or mid-race. It works fully with a
> controller.

## Getting started

**You need:** Windows 10 or 11 and a graphics card with DirectX 11 or OpenGL 3.0 (almost any from 2010 on),
plus your own copy of the game (below).

1. Download the release zip from the [Releases page](https://github.com/jrnelluc/xg2-decomp/releases) and
   unzip it anywhere.
2. Run `xg2.exe`. The first time, it asks for your ROM: it lists the ones it finds on your PC (pick one with
   the mouse or a controller) and keeps a copy, so you only do this once.

**Or use [RecompLauncher](https://recomplauncher.com):** it installs and updates the game for you, checks
your ROM when you add it, and backs up your saves.

Windows may warn about an unrecognised app, because the build isn't signed: choose "More info", then
"Run anyway".

**Supported ROM:** Extreme-G 2 (USA), game code `NG2E`, in any of the three common formats, loose or in a
`.zip`. Other versions (PAL, Japan) are not supported yet.

<details>
<summary>ROM checksums</summary>

| Format | SHA-256 | MD5 |
| --- | --- | --- |
| Big-endian (`.z64`) | `0B5D9904CF45A92396396308506DA0AE258AFE44A902C96E50D0FF4969C67500` | `44FE06BA3686C02A7988F27600A533DA` |
| Byte-swapped (`.v64`, sometimes named `.n64`) | `7076BCD14BF4278DE8CEBE836C37AB48A3B74B21EC03AF32D54BC55BA9900D53` | `335CE3973AE33C062C92825D8DF083D7` |
| Little-endian (`.n64`) | `38AF0A76628D604B55BE6F017E1622835AF8D62BA8E9F8728ED1D07D1F57FEEC` | `C12BFA0BB0D964F2FAD5119910EC1754` |

</details>

## Platforms

| Platform | Status |
| --- | --- |
| Windows 10 / 11 | The first beta (a 32-bit build; runs on any 64-bit Windows) |
| Linux, Steam Deck | Native release next. Until then the Windows build may run under Proton or Wine (not tested yet). |
| macOS | Planned later |

**Why Windows first?** The N64 uses 4-byte pointers, and so does a 32-bit build, so the game's own code could
run largely unchanged: that got the whole game playable much sooner. A native Linux build needs that groundwork
redone (a 64-bit build, a different compiler, Linux versions of the few Windows-only parts). That is a project
of its own, so the Windows beta ships first instead of waiting for it.

## Playing at the N64's pace

Extreme-G 2 is known for its frame rate on the N64. The game was built for 30 fps, but the console rarely
holds it: races run at roughly 10 to 30 fps, often well below 20, and lower still in busy races and split
screen. The PC holds the full 30 all the time (and draws smoothly far above it).

Most of the game is written to keep the same speed however fast it runs, so a race plays out the same either
way. A few rules aren't: they move a fixed step each time the game updates the picture, so on the N64 they ran
slower than the designers' 30 fps target, and that slower pace is the game everyone knows. Where the difference
changes how a race plays, the port keeps the N64's pace:

- **Energy pools** (the shield and weapon-energy pools you drive through) refill a fixed amount per update. At
  a steady 30 they filled twice as fast as on a real N64, which made it far easier to recover mid-race. The
  port refills them at the N64's race pace instead: an empty bar takes about 4 seconds, as timed on original
  hardware.

If anything else feels faster or slower than on your N64, please
[say so in Discussions](https://github.com/jrnelluc/xg2-decomp/discussions).

## Known issues

- **High frame rates:** the race HUD still moves at the original 30 fps. In 4-player split screen, very high
  refresh rates (240 Hz) are not always reached around the race start. With two monitors at different refresh
  rates, a window on the faster one can be held to the main monitor's rate; fullscreen gets the full rate.
- **Split screen in widescreen:** when a player is hit, the flash covers only the 4:3 middle of their view.
- **OpenGL fullscreen:** on some graphics drivers (NVIDIA included), the screens flicker for a moment when the
  game goes fullscreen with the OpenGL renderer, because the driver takes over the display. DirectX 11 (the
  default) doesn't do this. On NVIDIA, setting "Vulkan/OpenGL present method" to "Prefer layered on DXGI
  Swapchain" in the NVIDIA Control Panel also avoids it.
- **Steam Controller:** with Steam running it appears as a standard gamepad; set up the extra buttons in
  Steam's controller layout for `xg2.exe`.

## Roadmap

- **Next (confirmed): 64-bit Windows and native Linux**, Steam Deck included
- **More launchers:** RecompLauncher works from the beta; Quiver and others to follow
- **Online multiplayer:** up to 4 players, each on their own PC, joining by room code
- **Replays:** record a race and watch all of it back, AI included
- **Mod support** and **texture packs**
- **Custom maps:** new tracks and arenas that load into the game beside the originals
- **Level editor:** a separate Windows program to build your own maps and edit the originals
- **Smarter AI:** an optional, tougher opponent beside the original
- **Ghost sharing** and **online leaderboards** for time trials
- **macOS** and other ROM versions (PAL, Japan)

## Decompilation progress

| | Functions matched | Code matched (by size) |
| --- | --- | --- |
| **Whole game** | ![90.3%: 948 / 1,050](docs/progress/game_functions.svg) | ![68.7%: 569 / 829 KB](docs/progress/game_code.svg) |
| Main code | ![91.2%: 300 / 329](docs/progress/code_main_functions.svg) | ![74.1%: 117 / 159 KB](docs/progress/code_main_code.svg) |
| Overlay 0 | ![91.9%: 147 / 160](docs/progress/overlay_0_functions.svg) | ![67.9%: 74 / 110 KB](docs/progress/overlay_0_code.svg) |
| Overlay 1 (front end) | ![93.2%: 193 / 207](docs/progress/overlay_1_functions.svg) | ![65.9%: 107 / 163 KB](docs/progress/overlay_1_code.svg) |
| Overlay 2 (races) | ![87.0%: 308 / 354](docs/progress/overlay_2_functions.svg) | ![67.8%: 268 / 396 KB](docs/progress/overlay_2_code.svg) |

*Matched* means the C compiles, with the game's original compiler, to exactly the bytes in the cartridge. The functions still to match are mostly the largest ones, so the code-size figure trails the function count. Until a function is matched, the PC port runs a working C draft of it. Libraries (the N64 SDK) are not counted. *Updated 8 December 2026.*

## How it works

The decompilation turns the game's machine code back into C, function by function, until the C compiles to
exactly the original bytes with the game's own compiler. The PC port builds that same C for Windows on
[libultraship](https://github.com/Kenix3/libultraship) (graphics, sound, input and the options menu). Game data
never enters the build: at start-up the port reads it from your ROM.

## How it's tested

The aim is a port that plays exactly like the cartridge, so every build is checked against the original game
rather than by eye alone:

- **Matched code is proven, not guessed.** A function only counts as matched when it compiles to the
  cartridge's exact bytes, and the whole rebuilt ROM is checked to be identical to the original after every
  change.
- **Unmatched code is compared instruction by instruction.** Each working C draft the port runs is checked
  against the original machine code by a comparison tool; any difference has to be explained and reviewed
  before it goes in.
- **Replay tests.** Recorded races, attract-mode demos and menu runs are played back on every build, and the
  game's full internal state (positions, timers, AI, everything in memory) is compared with the reference
  run. If a single value drifts, the test fails and the cause is tracked down before a release.
- **Nightly check before every release.** A full rebuild, the identical-ROM check, a long unattended play
  session that loads track after track, and every replay test. Both renderers (DirectX 11 and OpenGL) give
  the same game state.
- **Real hardware is the reference.** Visuals and feel are judged against the original cartridge on a real
  N64, not against emulators.
- **No game data ships.** Every release is scanned against the ROM to make sure none of it ends up in the
  download.

None of this means there are no bugs left: that's what the beta is for. It does mean that when the port and the
cartridge disagree, we treat it as a bug in the port.

## Building from source

Not yet supported for everyone: the build still needs files that are generated from the ROM on our side and
are never published (the disassembly of the code not matched yet). A setup step that makes them from your own
ROM, and a step-by-step guide, come after the beta. To play, use the release download.

## Reporting bugs and feedback

- **Bugs:** [open a bug report](https://github.com/jrnelluc/xg2-decomp/issues/new/choose). The form asks for
  what happened, where, and the log file from the `logs` folder. A screenshot or short clip helps a lot; a
  comparison with the original cartridge on real hardware is the best reference of all.
- **Questions, ideas and feedback:** [Discussions](https://github.com/jrnelluc/xg2-decomp/discussions).
- **Helping with the decompilation:** a contributor guide is coming after the beta. Until then, say hello in
  Discussions.

Please don't post, link or ask for ROMs or other game files anywhere in this repository.

## Legal

A fan project, not affiliated with or endorsed by the owners of Extreme-G 2 or by Nintendo. You need your own
legally obtained copy of the game. This repository contains only original code and documentation: no
copyrighted game data or Nintendo SDK files. Our code is released under the MIT licence (`LICENSE`); the
libraries the port is built with are listed with their licences in `THIRD_PARTY.txt` in each release.
