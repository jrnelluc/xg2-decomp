# vcpkg's own arm64-osx triplet (static libraries), plus macOS 14.0 as the minimum system version so the libraries
# built into the game ask for no newer macOS than the game itself, and the buildtrees path trimmed from __FILE__ (as
# x64-windows-static.cmake does). Used with --overlay-triplets=port/vcpkg-triplets (port/build_macos.sh).
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_OSX_DEPLOYMENT_TARGET "14.0")

if(DEFINED VCPKG_ROOT_DIR)
    set(VCPKG_C_FLAGS "-ffile-prefix-map=${VCPKG_ROOT_DIR}/buildtrees/=")
    set(VCPKG_CXX_FLAGS "-ffile-prefix-map=${VCPKG_ROOT_DIR}/buildtrees/=")
endif()
