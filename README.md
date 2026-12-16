# SkylineDrop

**A decompilation and native port of Extreme-G 2 (N64)**

<!-- badges:start -->
![functions decompiled: 90.5%](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/badges/functions.svg) ![code decompiled: 68.8%](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/badges/code.svg) ![release: v1.0.3](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/badges/port.svg) ![platforms: Windows | Linux | Steam Deck](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/badges/platform.svg)
<!-- badges:end -->

<a href="https://recomplauncher.com/game/xg2-decomp"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
<a href="https://discord.gg/c2M47Qxufb"><img alt="Join us on Discord" src="https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/badges/discord.svg" height="48"></a>
<a href="https://ko-fi.com/nelluc"><img alt="Buy me a coffee on Ko-fi" src="https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/badges/kofi.svg" height="48"></a>

**SkylineDrop is a byte-matching decompilation of the Nintendo 64 game Extreme-G 2, and a native port built from
it for Windows, Linux, Steam Deck and Apple Silicon Macs.** Not an emulator, and not the 1999 PC version: the 1998 Nintendo 64
racer, rebuilt from its own code. You supply your own ROM.

Function by function, the game's machine code has been turned back into C that compiles to the **exact
original bytes**, nearly 1,000 functions so far. That code now runs as a real PC program, and it plays just like
the cartridge: same physics, same AI, same speed. On top of that come 4K, widescreen, uncapped
frame rates and any controller you own. Every original setting stays one click away, so the 1998 game is always
there too.

> [!IMPORTANT]
> **Bring your own ROM.** This repository and its releases contain no game data: no ROM, graphics, sound or
> music, and no Nintendo SDK files. The port reads everything from your own copy of the game when it starts.

> [!NOTE]
> **Version 1.0.3 is out** for **64-bit Windows, native Linux and the Steam Deck**. Download it from the
> Releases page, or install it with RecompLauncher (see Getting started below).

## Features

The whole game, from boot to the results screen: single races, practice, the championship, and split-screen
races and battle arenas for up to four players, with music, sound and saves.

What the N64 had is in brackets after each one.

### Picture

- **Internal resolution:** up to 8K, or your window size. *(N64: 240p)*
- **Widescreen:** 16:9, 21:9, any window shape: a wider view, never stretched, split screen included.
  *(N64: 4:3)*
- **Frame rate:** uncapped, up to 1,000 fps. Bikes, camera, reflections and light trails all move smoothly in
  between, while the race itself keeps the N64's pace, so it plays the same. *(N64: 30 fps at best)*
- **Draw distance:** up to 5x, or no pop-in at all. *(N64: fixed)*
- **Detail:** **Disable LOD** keeps bikes and track objects at full detail at any distance. *(N64: simpler
  models further away, and in split screen even up close)*
- **Picture style:** the original picture, or a darker, deeper one like the game on a CRT: dark and middle
  tones get deeper while the lights stay bright. **N64 on a CRT** was matched by eye against a real N64 on a
  CRT; **Night** and **Midnight** go darker, or set your own.
- **Graphics options:** anti-aliasing, texture filtering, VSync, fullscreen, DirectX 11, OpenGL or Metal.
- **No shader stutter:** every shader the game uses ships in a list and is built once at first start (a second
  or two, with a progress bar), then kept on disk. Nothing compiles mid-race, and after an update only the
  changed ones are rebuilt.

### Camera and HUD

- **Race camera:** the N64's, or the **SkylineDrop** camera: the same smooth follow, but it doesn't hang off to
  the side or trail far behind when zoomed out, and it zooms out further. Three sliders (**Side Pull**,
  **Zoomed-Out Follow**, **Track Look-Ahead**) show its values, and moving one makes your own **Custom**
  camera. *(N64: a camera on a spring behind your bike)*
- **HUD:** **Fit HUD to Screen** moves it out to the screen's edges, or keep it in the 4:3 middle as on the
  N64. **Hide "Wrong Way"** drops the flashing WRONG WAY sign, and **Hide Race HUD** hides the whole HUD.

### Cheats and unlocks

- **Cheats page:** nine of the N64's cheat codes as on/off switches with a description each, most working
  mid-race, plus two of SkylineDrop's own: **Item Refill** (a new item whenever you fire with none) and
  **Pickup Mix** (every pickup gives power weapons, mines, or anything). *(N64: typed in as a rider name)*
- **Unlocks:** open the contest leagues, Duel, the superbikes, the second riders and every track (mirrored
  too) with a switch. *(N64: passwords)*

### Controls and saves

- **Controls:** any gamepad (Xbox, PlayStation, Switch and more) or keyboard, fully remappable. N64
  controllers too (the Switch Online one included), with their buttons shown by their own names. Give any
  device to any player: pick it from a list, or choose Assign and press a button on it, which tells two
  identical pads apart.
- **Rumble:** rumble and saves at the same time, with adjustable strength. *(N64: the Rumble Pak, swapped
  with your saves)*
- **Saves:** an emulated Controller Pak (`.mpk`, as emulators use) with import and export, DexDrive files
  too, and automatic backups.

### Music and sound

- **Music:** the N64 soundtrack, or, if you own the 1999 PC version of Extreme-G 2 (it is sold on Steam), its
  CD soundtrack, played from your own install. The Extreme-G, XG3 and XGRA soundtracks that come with it can
  play too, and **Jukebox** shuffles all four: a different track every race, none repeated until every one has
  had its turn. Each track loops with a short crossfade, as the N64's tunes loop.
- **Music controls:** previous track, next track and pause while you race, on keys or controller buttons of
  your choice, and **Show Track Name** pops up the name of each new track.
- **Volume:** the game's own **Sound Effects**, **Music** and **Speech** volume in the options menu too, saved
  with the game's options.
- **Experimental:** **PC Version Sound Effects** plays the PC version's sound effects, read from your own
  install.

Five of the N64's cheats that only change the look (**Hide Race HUD**, **Overhead Camera**, **Rolling Camera**,
**Blocky Textures** and **Grid Look**) are plain options, so records and progress still save with them on. With a
real cheat on, records aren't saved, as on the N64, unless you choose **Save Progress with Cheats On**.

**True to the cartridge.** The picture is checked against the real console, not emulators, and what differs gets
fixed: fog, transparency, effects and text look the way they did on a TV in 1998, only sharper. Everything that
changes the game from the N64 sits on the Advanced page, and each one is off until you turn it on.

> [!TIP]
> **Options menu: Esc or F1 on the keyboard, or the View (Back) button on a gamepad.**
> Every setting above is in there, and it opens at any time, in the menus or mid-race. It works fully with a
> controller: the left stick moves through it, the right stick scrolls, and LB / RB change page.

## Getting started

**With [RecompLauncher](https://recomplauncher.com/game/xg2-decomp)** (Windows and Linux): install SkylineDrop from its
catalog, point it at your ROM once, and press Play. It keeps the game up to date for you.

**Or by hand,** from the [latest release](https://github.com/jrnelluc/xg2-decomp/releases/latest):

- **Windows:** download the `Windows-x64.zip`, unzip it anywhere and start `xg2.exe`.
- **Linux:** download the `Linux-x64.AppImage`, make it executable (right-click > Properties, or
  `chmod +x`) and start it. A `.tar.xz` of the same files is there too.
- **Steam Deck:** in Desktop Mode, download the AppImage as on Linux, then add it to Steam (Games > Add a
  Non-Steam Game to My Library) and start it from Game Mode, so Steam hands the controls over as a gamepad.

**On an Apple Silicon Mac** with macOS 14 or newer, [build from source](docs/BUILDING.md#macos-apple-silicon)
and open `port/build-macos/SkylineDrop.app`.

The first time, the game asks for your ROM: it lists the ones it finds on your computer (pick one with the
mouse or a controller) and keeps a copy, so you only do this once.

**You'll need** your own copy of the game and support for DirectX 11, OpenGL 3.0 or Metal on macOS.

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
| Windows 10 / 11 (64-bit) | Released (1.0.3) |
| Linux, native | Released (1.0.3): any 64-bit Linux from 2022 on (glibc 2.35) |
| Steam Deck | Released (1.0.3): the native Linux build, tested on a real Deck, or the Windows build through Proton |
| macOS 14 or newer (Apple Silicon) | [Build from source](docs/BUILDING.md#macos-apple-silicon) with Metal |

The Windows and Linux builds play the same game: the same recorded races give the same result on both, value
for value.

It started as a 32-bit Windows build: the N64 uses 4-byte pointers, and so does a 32-bit build, so the game's
own code could run largely unchanged, which got the whole game playable much sooner. The 64-bit builds keep the
N64's 4-byte pointers inside a 64-bit program and play exactly the same.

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

## Good to know

No confirmed bugs are open right now. Three things that come from the graphics driver, Windows or Steam rather
than the game:

- **OpenGL fullscreen:** on some graphics drivers (NVIDIA included), the screens flicker for a moment when the
  game goes fullscreen with the OpenGL renderer, because the driver takes over the display. DirectX 11 (the
  default) doesn't do this. On NVIDIA, setting "Vulkan/OpenGL present method" to "Prefer layered on DXGI
  Swapchain" in the NVIDIA Control Panel also avoids it.
- **Two monitors with different refresh rates:** a window on the faster one can be held to the main monitor's
  rate. Fullscreen gets the full rate.
- **Steam Controller and Steam Deck:** started outside Steam while Steam is running (on the Deck: from Desktop
  Mode), Steam keeps the controls on its desktop layout (mouse and keyboard), so presses can go missing, arrive
  twice or act as clicks. Add the game to Steam (Games > Add a Non-Steam Game to My Library) and start it from
  there, in Game Mode on the Deck: Steam then hands the controls over as a gamepad. Or quit Steam first.

Found something? See [Reporting bugs and feedback](#reporting-bugs-and-feedback).

## Roadmap

- **Smooth race HUD:** the HUD drawn at your full frame rate, like the rest of the picture (it still moves at
  the original 30 fps)
- **HD HUD:** an optional redrawn HUD (digits, labels, bars and the track map) that stays sharp at high
  resolutions, with the original one click away
- **Online multiplayer:** up to 4 players, each on their own PC, joining by room code
- **Replays:** record a race and watch all of it back, AI included
- **Mod support** and **texture packs**
- **Custom maps:** new tracks and arenas that load into the game beside the originals
- **Level editor:** a separate Windows program to build your own maps and edit the originals
- **Smarter AI:** an optional, tougher opponent beside the original
- **Ghost sharing** and **online leaderboards** for time trials
- Other ROM versions (PAL, Japan)

<!-- progress:start -->
## Decompilation progress

| | Functions matched | Code matched (by size) |
| --- | --- | --- |
| **Whole game** | ![90.5%: 950 / 1,050](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/game_functions.svg) | ![68.8%: 570 / 829 KB](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/game_code.svg) |
| Main code | ![91.2%: 300 / 329](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/code_main_functions.svg) | ![74.1%: 117 / 159 KB](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/code_main_code.svg) |
| Overlay 0 | ![91.9%: 147 / 160](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/overlay_0_functions.svg) | ![67.9%: 74 / 110 KB](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/overlay_0_code.svg) |
| Overlay 1 (front end) | ![94.2%: 195 / 207](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/overlay_1_functions.svg) | ![66.8%: 108 / 163 KB](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/overlay_1_code.svg) |
| Overlay 2 (races) | ![87.0%: 308 / 354](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/overlay_2_functions.svg) | ![67.8%: 268 / 396 KB](https://raw.githubusercontent.com/jrnelluc/xg2-decomp/main/docs/progress/overlay_2_code.svg) |

*Matched* means the C compiles, with the game's original compiler, to exactly the bytes in the cartridge. The functions still to match are mostly the largest ones, so the code-size figure trails the function count. Until a function is matched, the port runs a working C draft of it. Libraries (the N64 SDK) are not counted. *Updated 13 December 2026.*
<!-- progress:end -->

## How it works

The decompilation turns the game's machine code back into C, function by function, until the C compiles to
exactly the original bytes with the game's own compiler. The port builds that same C for Windows, Linux and macOS on
[libultraship](https://github.com/Kenix3/libultraship) (graphics, sound, input and the options menu). Game data
never enters the build: at start-up the port reads it from your ROM.

## Why the N64 version?

Extreme-G 2 also came out for Windows in 1999, and that version is still sold today. This project is built on
the N64 game instead:

- **It is the complete game.** Four-player split screen and the battle arenas are part of the N64 game, and
  they are in the port. The PC version has no multiplayer modes at all.
- **It can be proven.** The N64 game's compiler is known, so every function can be checked to compile to the
  cartridge's exact bytes. That check is what lets the port promise the same physics, AI and handling.
- **It is the version people remember**, and it can be compared with a real console at any time.
- **The 1999 PC version shows its age.** As [PCGamingWiki](https://www.pcgamingwiki.com/wiki/Extreme-G_2)
  documents, it is capped at 33 fps, it is made for 640x480 and stretches on widescreen displays without
  unofficial patches, and a timing bug makes it run very slowly once Windows has been up for more than three
  days. It also needs fixes or a graphics wrapper to start and draw correctly on current Windows.

Nothing from the PC version is part of this project: no code and no files, in the repository or in any
download. The one thing the port can borrow is its music, and only from a copy you own: if the PC version is
installed, the port can play its soundtracks straight from that install (see [Features](#features)).

## How it's tested

The aim is a port that plays exactly like the cartridge, so every build is checked against the original game
rather than by eye alone:

- **Matched code is proven, not guessed.** A function only counts as matched when it compiles to the
  cartridge's exact bytes, and the whole rebuilt ROM is checked to be identical to the original after every
  change.
- **Unmatched code is compared instruction by instruction.** Each working C draft the port runs is checked
  against the original machine code by a comparison tool; any difference has to be explained and reviewed
  before it goes in.
- **Replay tests.** Recorded races (single-player and 2- and 4-player split screen), attract-mode demos and
  menu runs are played back on every build, and the game's full internal state (positions, timers, AI,
  everything in memory) is compared with the reference run. If a single value drifts, the test fails and the
  cause is tracked down before a release.
- **Windows and Linux must agree.** The same replays run on both builds and have to give the same game state.
  So do high frame rates: a replay drawn at 240 fps must leave the game exactly as it is at the original 30.
- **Nightly check before every release.** A full rebuild, the identical-ROM check, a long unattended play
  session that loads track after track, and every replay test. Both renderers (DirectX 11 and OpenGL) give
  the same game state.
- **Even the original's quirks are kept.** On the N64 the computer-controlled bikes sometimes steer by memory
  that lies outside their own data, a slip in the original game that is part of how its races play. The port
  reads the same values the console does: on all twelve tracks, those reads are compared byte for byte with the
  memory of the cartridge running in an N64 emulator.
- **Real hardware is the reference.** Visuals and feel are judged against the original cartridge on a real
  N64, not against emulators.
- **No game data ships.** Every release is scanned against the ROM to make sure none of it ends up in the
  download.

None of this means there are no bugs left. It does mean that when the port and the
cartridge disagree, we treat it as a bug in the port.

## Building from source

The game builds from this repository on Windows, Linux and macOS with no ROM and no game files: see
[docs/BUILDING.md](docs/BUILDING.md). The recorded races in `tests/replays/` check that your build plays exactly
like the release.

The byte-matching decompilation build compares the C against a disassembly of the ROM, which is never published.
A setup step that makes it from your own ROM, and a guide to matching functions, are next.

## Reporting bugs and feedback

- **Bugs:** [open a bug report](https://github.com/jrnelluc/xg2-decomp/issues/new/choose). The form asks for
  what happened, where, and the log file from the `logs` folder. A screenshot or short clip helps a lot; a
  comparison with the original cartridge on real hardware is the best reference of all.
- **Questions, ideas and feedback:** [Discussions](https://github.com/jrnelluc/xg2-decomp/discussions), or chat
  with players and the developer on the [SkylineDrop Discord](https://discord.gg/c2M47Qxufb).
- **Helping with the decompilation:** a contributor guide is coming. Until then, say hello in Discussions.

Please don't post, link or ask for ROMs or other game files anywhere in this repository.

## Legal

A fan project, not affiliated with or endorsed by the owners of Extreme-G 2 or by Nintendo. You need your own
legally obtained copy of the game. This repository and its releases contain only our own work: no
copyrighted game data or Nintendo SDK files. Our code is released under the MIT licence (`LICENSE`); the
libraries the port is built with (libultraship, SDL, Dear ImGui, stb and others) are listed with their licences
in `THIRD_PARTY.txt` in each release.

The optional soundtracks belong to their owners and are not included either: the port only plays them from a
copy of the PC version that you own and have installed.
