#!/bin/bash
# Configure and build the PC port for Linux (port/CMakeLists.txt; 64-bit, docs/PORT_64BIT.md) into
# $XG2_BUILD_DIR (default port/build-linux). Run from anywhere: bash port/build_linux.sh
#
# Needs clang 19 or newer with lld and LLVM's development files (the 4-byte stored pointers are clang's __ptr32,
# and port/clang/xg2_ptr32.cpp, a plugin for it, is built against its LLVM), cmake 3.26+, ninja, python3, and the
# development packages SDL builds against (Ubuntu / Debian):
#   sudo apt install clang-20 lld-20 llvm-20-dev cmake ninja-build python3 python3-venv git pkg-config \
#     libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev \
#     libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev libgles-dev libfribidi-dev \
#     libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev libusb-1.0-0-dev
# and, once, vcpkg with libultraship's packages ($VCPKG_ROOT, default ~/vcpkg):
#   git clone https://github.com/microsoft/vcpkg ~/vcpkg && ~/vcpkg/bootstrap-vcpkg.sh -disableMetrics
#   ~/vcpkg/vcpkg install zlib bzip2 "sdl3[core,alsa,dbus,liburing,pipewire,pulseaudio,udev,wayland,wayland-libdecor,x11]" \
#     glew libzip nlohmann-json tinyxml2 spdlog --triplet x64-linux --overlay-ports=port/vcpkg-overlay
# (port/vcpkg-overlay: ALSA and FriBidi, both LGPL, are left to the system's own copies, which SDL loads when the
# game runs, so neither is built into the program.)
#
# The release is built on Ubuntu 22.04 (here: the WSL distribution xg2-linux22), so that it runs on every Linux
# from 2022 on: a program runs on systems as new as the one it was built on, or newer. tools/package.py checks
# what the built program asks of a system. Ubuntu 22.04 needs three things from elsewhere:
#   clang 20:  the "jammy" packages of https://apt.llvm.org (llvm-toolchain-jammy-20)
#   cmake:     pip3 install 'cmake>=3.28,<3.29'   (22.04 has 3.22)
#   g++-12:    sudo apt install g++-12            (clang then uses GCC 12's C++ library, the one 22.04 runs with)
# The build itself downloads nothing except libultraship's own small sources on the first configure (ImGui and
# others, as on Windows); a Windows build tree beside it (port/build64) is used for those instead when present.
set -e
PORT="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$PORT")"
BUILD="${XG2_BUILD_DIR:-$PORT/build-linux}"
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"

CC="${CC:-}"
if [ -z "$CC" ]; then
    for v in 22 21 20 19; do
        if command -v "clang-$v" > /dev/null; then CC="clang-$v"; CXX="clang++-$v"; break; fi
    done
fi
if [ -z "$CC" ]; then
    echo "build_linux.sh: clang 19 or newer is needed (clang-19 .. clang-22); see the top of this file" >&2
    exit 1
fi
CXX="${CXX:-${CC/clang/clang++}}"
if [ ! -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" ]; then
    echo "build_linux.sh: no vcpkg at $VCPKG_ROOT (set VCPKG_ROOT); see the top of this file" >&2
    exit 1
fi

cd "$ROOT"
python3 "$PORT/gen_sources.py"
python3 "$PORT/gen_stubs.py"
python3 "$PORT/gen_data.py"
# libultraship's changes for this game (a fresh checkout gets the patch; one already patched is left alone)
if git -C "$PORT/libultraship" apply --ignore-whitespace --check "$PORT/patches/libultraship.patch" > /dev/null 2>&1; then
    git -C "$PORT/libultraship" apply --ignore-whitespace "$PORT/patches/libultraship.patch"
fi

if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    EXTRA=()
    # libultraship's fetched sources from the Windows build tree, if there is one (the same versions, no download)
    for dep in imgui monocypher prism threadpool; do
        src="$PORT/build64/_deps/$dep-src"
        if [ -d "$src" ]; then EXTRA+=("-DFETCHCONTENT_SOURCE_DIR_${dep^^}=$src"); fi
    done
    cmake -S "$PORT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" "${EXTRA[@]}"
fi
# the game's C first: a compile error there shows on its own
cmake --build "$BUILD" --target xg2game
cmake --build "$BUILD"
echo "built $BUILD/xg2"
