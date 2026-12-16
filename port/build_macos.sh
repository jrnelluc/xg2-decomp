#!/bin/bash
# Configure and build the PC port for macOS on Apple Silicon (port/CMakeLists.txt; arm64, Metal) into
# $XG2_BUILD_DIR (default port/build-macos), with SkylineDrop.app beside xg2. Run from anywhere: bash port/build_macos.sh
#
# Needs macOS 14.0 or newer, Xcode Command Line Tools, Homebrew's LLVM 19+ (Apple's Xcode clang has no __ptr32, and
# port/clang/xg2_ptr32.cpp is built against LLVM's headers), cmake 3.26+, ninja, pkg-config and python3:
#   brew install llvm cmake ninja pkg-config
# and, once, vcpkg with libultraship's static packages ($VCPKG_ROOT, default ~/vcpkg, or port/vcpkg):
#   git clone https://github.com/microsoft/vcpkg ~/vcpkg && ~/vcpkg/bootstrap-vcpkg.sh -disableMetrics
#   ~/vcpkg/vcpkg install zlib bzip2 sdl3 glew libzip nlohmann-json tinyxml2 spdlog \
#     --triplet arm64-osx --overlay-triplets=port/vcpkg-triplets
# (port/vcpkg-triplets/arm64-osx.cmake builds every static library for macOS 14.0, so the program links only Apple's
# own system frameworks and runtimes.)
set -e
PORT="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$PORT")"
BUILD="${XG2_BUILD_DIR:-$PORT/build-macos}"
SDKROOT="${SDKROOT:-$(xcrun --show-sdk-path)}"
if [ -z "${VCPKG_ROOT:-}" ]; then
    if [ -f "$HOME/vcpkg/scripts/buildsystems/vcpkg.cmake" ]; then
        export VCPKG_ROOT="$HOME/vcpkg"
    elif [ -f "$PORT/vcpkg/scripts/buildsystems/vcpkg.cmake" ]; then
        export VCPKG_ROOT="$PORT/vcpkg"
    else
        export VCPKG_ROOT="$HOME/vcpkg"
    fi
fi

CC="${CC:-}"
if [ -z "$CC" ]; then
    for cand in /opt/homebrew/opt/llvm/bin/clang /opt/homebrew/opt/llvm@22/bin/clang \
                /opt/homebrew/opt/llvm@21/bin/clang /opt/homebrew/opt/llvm@20/bin/clang \
                /opt/homebrew/opt/llvm@19/bin/clang; do
        if [ -x "$cand" ]; then CC="$cand"; CXX="${cand}++"; break; fi
    done
fi
if [ -z "$CC" ]; then
    echo "build_macos.sh: Homebrew LLVM 19 or newer is needed (brew install llvm); see the top of this file" >&2
    exit 1
fi
CXX="${CXX:-${CC}++}"
if [ ! -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" ]; then
    echo "build_macos.sh: no vcpkg at $VCPKG_ROOT (set VCPKG_ROOT); see the top of this file" >&2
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
    for dep in imgui metalcpp monocypher prism threadpool; do
        for tree in "$PORT/build64" "$PORT/build-linux" "$PORT/build-macos"; do
            src="$tree/_deps/$dep-src"
            if [ "$tree" != "$BUILD" ] && [ -d "$src" ]; then
                dep_upper="$(printf '%s' "$dep" | tr '[:lower:]' '[:upper:]')"
                EXTRA+=("-DFETCHCONTENT_SOURCE_DIR_${dep_upper}=$src")
                break
            fi
        done
    done
    cmake -S "$PORT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DCMAKE_OSX_SYSROOT="$SDKROOT" \
        -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" \
        -DCMAKE_OBJC_COMPILER="$CC" -DCMAKE_OBJCXX_COMPILER="$CXX" \
        ${EXTRA[@]+"${EXTRA[@]}"}
fi
# the game's C first: a compile error there shows on its own
cmake --build "$BUILD" --target xg2game
cmake --build "$BUILD"

# Make <XG2_NAME>.app beside xg2 (version and name from port/src/version.h)
APP_NAME="$(python3 -c 'import re; t=open("port/src/version.h").read(); print(re.search(r"XG2_NAME\s+\"([^\"]+)\"", t).group(1))')"
APP_VER="$(python3 -c 'import re; t=open("port/src/version.h").read(); print(re.search(r"XG2_VERSION\s+\"([^\"]+)\"", t).group(1))')"
APP="$BUILD/$APP_NAME.app"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp -f "$BUILD/xg2" "$APP/Contents/MacOS/xg2"
rm -rf "$APP/Contents/Resources/assets"
cp -R "$BUILD/assets" "$APP/Contents/Resources/assets"

ICON_KEY=""
if [ -f "$PORT/appimage/xg2.png" ] && command -v sips > /dev/null && command -v iconutil > /dev/null; then
    ICONSET="$BUILD/xg2.iconset"
    rm -rf "$ICONSET"
    mkdir -p "$ICONSET"
    for sz in 16 32 128 256 512; do
        sips -z "$sz" "$sz" "$PORT/appimage/xg2.png" --out "$ICONSET/icon_${sz}x${sz}.png" > /dev/null 2>&1
        sz2=$((sz * 2))
        sips -z "$sz2" "$sz2" "$PORT/appimage/xg2.png" --out "$ICONSET/icon_${sz}x${sz}@2x.png" > /dev/null 2>&1
    done
    if iconutil -c icns "$ICONSET" -o "$APP/Contents/Resources/xg2.icns" > /dev/null 2>&1; then
        ICON_KEY=$'    <key>CFBundleIconFile</key>\n    <string>xg2</string>\n'
    fi
    rm -rf "$ICONSET"
fi

cat > "$APP/Contents/Info.plist" << PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>$APP_NAME</string>
    <key>CFBundleExecutable</key>
    <string>xg2</string>
${ICON_KEY}    <key>CFBundleIdentifier</key>
    <string>com.skylinedrop.xg2</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>$APP_NAME</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>$APP_VER</string>
    <key>CFBundleVersion</key>
    <string>$APP_VER</string>
    <key>LSMinimumSystemVersion</key>
    <string>14.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
PLIST

codesign --force --deep --sign - "$APP"
echo "built $BUILD/xg2 and $APP"
