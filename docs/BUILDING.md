# Building SkylineDrop from source

This builds the game itself (`xg2.exe` on Windows, `xg2` on Linux and macOS) from the source in this repository. The
build needs **no ROM and no game files**: like the release downloads, the program reads everything from your own
Extreme-G 2 ROM (USA) when it first starts.

The *byte-matching* decompilation build (the one that proves each matched function compiles to the cartridge's
exact bytes) needs a disassembly made from your own ROM. Its setup step is not published yet: see
[What's not here yet](#whats-not-here-yet).

## What the source holds

| Folder | What it is |
| --- | --- |
| `src/` | The matched game functions: C that compiles, with the game's original compiler, to exactly the cartridge's code |
| `port/drafts/` | Working C for each function not matched yet. Each one was reviewed before the game used it |
| `port/src/` | The PC side: start-up, menus, input, audio, saves, the ROM loader, and the glue to libultraship |
| `port/patches/` | Our changes to [libultraship](https://github.com/Kenix3/libultraship), the PC library the port is built on |
| `include/`, `port/include/` | Headers: the game's structs and the N64 types |
| `tools/` | The project's tools: tests, packaging, and the decompilation tools |
| `tests/replays/` | Recorded races and the fingerprints a correct build must reproduce |

## Windows

You need:

- **Visual Studio 2026** (any edition, Community is free) with the **Desktop development with C++** workload.
- **Python 3** (from python.org; the `py` launcher is used).
- **Git**.

Then, from a command prompt in the repository's folder:

```bat
:: libultraship at the version the port is made for (2.0.0.0); the build applies our patch to it
git clone https://github.com/Kenix3/libultraship port\libultraship
git -C port\libultraship checkout c6ecfdb491cc3a0d08aa04eff2f17f0bf5946297

:: vcpkg and libultraship's libraries, once (this takes a while)
git clone https://github.com/microsoft/vcpkg port\vcpkg
port\vcpkg\bootstrap-vcpkg.bat -disableMetrics
port\vcpkg\vcpkg install zlib bzip2 sdl3 glew libzip nlohmann-json tinyxml2 spdlog --triplet x64-windows-static

:: build
port\build.bat
```

The game is `port\build64\Release\xg2.exe`, with its `assets` folder beside it. Start it once and choose your
ROM. `port\build.bat` again rebuilds only what changed.

## Linux

You need clang 19 or newer (with lld and LLVM's development files), cmake 3.26+, ninja, Python 3, git, and the
development packages SDL builds against. On Ubuntu or Debian:

```sh
sudo apt install clang-20 lld-20 llvm-20-dev cmake ninja-build python3 python3-venv git pkg-config \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev \
  libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev libgles-dev libfribidi-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev libusb-1.0-0-dev
```

Then, in the repository's folder:

```sh
git clone https://github.com/Kenix3/libultraship port/libultraship
git -C port/libultraship checkout c6ecfdb491cc3a0d08aa04eff2f17f0bf5946297

git clone https://github.com/microsoft/vcpkg ~/vcpkg
~/vcpkg/bootstrap-vcpkg.sh -disableMetrics
~/vcpkg/vcpkg install zlib bzip2 "sdl3[core,alsa,dbus,liburing,pipewire,pulseaudio,udev,wayland,wayland-libdecor,x11]" \
  glew libzip nlohmann-json tinyxml2 spdlog --triplet x64-linux --overlay-ports=port/vcpkg-overlay

bash port/build_linux.sh
```

The game is `port/build-linux/xg2`. The header of `port/build_linux.sh` has more detail, including how the
release builds are made on Ubuntu 22.04 so they run on older systems.

## macOS (Apple Silicon)

You need macOS 14.0 or newer, Xcode Command Line Tools, Homebrew's LLVM 19 or newer (Apple's Xcode clang does not
support `__ptr32`, and `port/clang/xg2_ptr32.cpp` builds against LLVM's development headers), cmake 3.26+, ninja,
pkg-config, Python 3 and git:

```sh
brew install llvm cmake ninja pkg-config
```

Then, in the repository's folder:

```sh
git clone https://github.com/Kenix3/libultraship port/libultraship
git -C port/libultraship checkout c6ecfdb491cc3a0d08aa04eff2f17f0bf5946297

git clone https://github.com/microsoft/vcpkg ~/vcpkg
~/vcpkg/bootstrap-vcpkg.sh -disableMetrics
~/vcpkg/vcpkg install zlib bzip2 sdl3 glew libzip nlohmann-json tinyxml2 spdlog \
  --triplet arm64-osx --overlay-triplets=port/vcpkg-triplets

bash port/build_macos.sh
```

The game is `port/build-macos/xg2` and `port/build-macos/SkylineDrop.app`. `bash port/build_macos.sh` again rebuilds
only what changed.

The app stores settings, saves, logs and the installed ROM in `~/Library/Application Support/SkylineDrop/`.
To test with a separate profile, set `RECOMPLAUNCHER_DATA` to an empty directory when launching the executable.

Close the app before running the replay checks. From the repository root, pass the path to your own USA ROM.

```sh
python3 tools/replay_test.py --compare --window hidden --rom "/path/to/baserom.us.z64"
```

Repeat with `--smooth 120` and `--smooth 240` to check interpolation against the same reference fingerprints.

## Checking your build

`tools/replay_test.py` plays the recorded races in `tests/replays/` with your build and your ROM, and compares
the game's state, frame by frame, with the fingerprints of the released game. If they are the same, your build
plays exactly like 1.0.0. It needs the ROM at `baserom.us.z64` in the repository's folder, or chosen once in the
game.

```sh
py tools/replay_test.py --compare --window hidden
```

## What's not here yet

- **The byte-matching build.** It compares the decompiled C against a disassembly of the ROM (`asm/`), which is
  never published. A setup step that makes it from your own ROM, and a guide to matching functions, are next.
- **Release packaging** (`tools/package.py`) works from a source checkout, but it checks the packages against the
  ROM and its decompressed contents (`extracted/`), which the setup step above will make.
