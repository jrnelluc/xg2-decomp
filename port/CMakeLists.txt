# Extreme-G 2 PC port (docs/PLAN.md Phase 4). Configure from the repo root with port/build.bat (Windows),
# port/build_linux.sh (Linux) or port/build_macos.sh (macOS).
cmake_minimum_required(VERSION 3.26)
# libultraship's dependencies come from vcpkg (static triplets) through vcpkg's own toolchain file, libultraship's
# documented manual route. Its automatic mode (USE_AUTO_VCPKG) would `git pull` vcpkg at every configure, changing
# the build under us: off, the build never touches the network. A new checkout installs the packages once
# (port/build.bat's, port/build_linux.sh's and port/build_macos.sh's headers say how). vcpkg: $VCPKG_ROOT, else port/vcpkg
set(USE_AUTO_VCPKG OFF CACHE BOOL "" FORCE)
if(CMAKE_HOST_WIN32)
    set(VCPKG_TARGET_TRIPLET x64-windows-static CACHE STRING "")
elseif(CMAKE_HOST_APPLE)
    set(VCPKG_TARGET_TRIPLET arm64-osx CACHE STRING "")
    if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "")
    endif()
    if(CMAKE_C_COMPILER AND NOT CMAKE_OBJC_COMPILER)
        set(CMAKE_OBJC_COMPILER "${CMAKE_C_COMPILER}" CACHE FILEPATH "" FORCE)
    endif()
    if(CMAKE_CXX_COMPILER AND NOT CMAKE_OBJCXX_COMPILER)
        set(CMAKE_OBJCXX_COMPILER "${CMAKE_CXX_COMPILER}" CACHE FILEPATH "" FORCE)
    endif()
else()
    set(VCPKG_TARGET_TRIPLET x64-linux CACHE STRING "")
endif()
if(DEFINED ENV{VCPKG_ROOT})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "")
else()
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "")
endif()
project(xg2pc C CXX)

# 64-bit only (docs/PORT_64BIT.md): the game keeps the N64's 4-byte pointers in memory (P32), so its structs,
# messages and display-list words keep their N64 layout. (The 32-bit build was retired on 2026-12-09.)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "the PC port is 64-bit only: configure with -A x64 (port/build.bat)")
endif()
if(MSVC)
    # libultraship's vcpkg triplet is x64-windows-static: use the static C runtime everywhere
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # debug info in Release too, so crashes print function names (port/src/crash.cpp)
    add_compile_options("$<$<CONFIG:Release>:/Zi>")
    add_link_options("$<$<CONFIG:Release>:/DEBUG>" "$<$<CONFIG:Release>:/OPT:REF>" "$<$<CONFIG:Release>:/OPT:ICF>")
endif()
# source file names written into the program (__FILE__: libultraship's log lines, asserts) start at the project
# folder, not at the folder it was built in, which held the builder's user name (issue #4)
get_filename_component(XG2_ROOT_DIR "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
if(MSVC)
    file(TO_NATIVE_PATH "${XG2_ROOT_DIR}" XG2_ROOT_NATIVE)
    add_compile_options("/d1trimfile:${XG2_ROOT_NATIVE}")
else()
    add_compile_options("-ffile-prefix-map=${XG2_ROOT_DIR}/=")
endif()
if(NOT MSVC AND NOT WIN32)
    # Linux and macOS: clang 19 or newer. The 4-byte stored pointers are Microsoft's __ptr32, which GCC doesn't have
    # and clang has with -fms-extensions (docs/PORT_64BIT.md); PC_FN needs __typeof_unqual__ in C17 (clang 19,
    # Homebrew's llvm on macOS: Apple's Xcode clang leaves __ptr32 off)
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR CMAKE_C_COMPILER_VERSION VERSION_LESS 19)
        message(FATAL_ERROR "this build needs clang 19 or newer (port/build_linux.sh, port/build_macos.sh): found "
                "${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
    endif()
    # debug info in Release too, so crashes can be traced (xg2.map names the rest)
    add_compile_options("$<$<CONFIG:Release>:-g>")
    # clang's code generator can't do everything its optimiser makes of 4-byte pointers (copies, constant tables,
    # vectors of them): port/clang/xg2_ptr32.cpp, a plugin for the compiler, rewrites those into what it can.
    # Built against the LLVM of the compiler in use (its llvm-config; Ubuntu: llvm-NN-dev)
    get_filename_component(XG2_LLVM_BIN "${CMAKE_C_COMPILER}" REALPATH)
    get_filename_component(XG2_LLVM_BIN "${XG2_LLVM_BIN}" DIRECTORY)
    find_program(XG2_LLVM_CONFIG llvm-config HINTS "${XG2_LLVM_BIN}" NO_DEFAULT_PATH)
    if(NOT XG2_LLVM_CONFIG)
        message(FATAL_ERROR "no llvm-config beside ${CMAKE_C_COMPILER}: install LLVM's development files "
                "(Ubuntu: llvm-${CMAKE_C_COMPILER_VERSION_MAJOR}-dev)")
    endif()
    execute_process(COMMAND "${XG2_LLVM_CONFIG}" --includedir OUTPUT_VARIABLE XG2_LLVM_INCLUDE
                    OUTPUT_STRIP_TRAILING_WHITESPACE)
    add_library(xg2ptr32 MODULE clang/xg2_ptr32.cpp)
    target_include_directories(xg2ptr32 SYSTEM PRIVATE "${XG2_LLVM_INCLUDE}")
    target_compile_options(xg2ptr32 PRIVATE -fno-rtti -fno-exceptions)
    target_compile_definitions(xg2ptr32 PRIVATE __STDC_CONSTANT_MACROS __STDC_FORMAT_MACROS __STDC_LIMIT_MACROS)
    # at a fixed path: the objects that use it depend on the file (OBJECT_DEPENDS takes no generator expressions)
    if(APPLE)
        # libultraship's interpreter runs the CPU flare-depth test (Xg2DepthAt, port/src/flarez.cpp), whose answers
        # enter game memory: match x86/MSVC float rounding (no AArch64 fmadd fusion) and two's-complement wrap
        add_compile_options(-fwrapv -ffp-contract=off)
        target_link_options(xg2ptr32 PRIVATE -undefined dynamic_lookup)
        set(XG2_CLANG_PLUGIN_FILE "${CMAKE_BINARY_DIR}/clang/xg2ptr32.dylib")
        set_target_properties(xg2ptr32 PROPERTIES PREFIX "" SUFFIX ".dylib" OUTPUT_NAME xg2ptr32
                              LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/clang")
    else()
        set(XG2_CLANG_PLUGIN_FILE "${CMAKE_BINARY_DIR}/clang/xg2ptr32.so")
        set_target_properties(xg2ptr32 PROPERTIES PREFIX "" SUFFIX ".so" OUTPUT_NAME xg2ptr32
                              LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/clang")
        # libultraship links ${OPENGL_opengl_LIBRARY}, which CMake finds as libOpenGL.so.0: a library Ubuntu and Debian
        # keep in a package of its own (libopengl0) that many desktops don't have, so the game would not start there.
        # libGL.so.1 has the same functions and comes with every graphics driver: link that one
        find_library(XG2_LIBGL NAMES GL REQUIRED)
        set(OPENGL_opengl_LIBRARY "${XG2_LIBGL}" CACHE FILEPATH "" FORCE)
    endif()
    set(XG2_CLANG_PLUGIN "-fpass-plugin=${XG2_CLANG_PLUGIN_FILE}")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(XG2_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# libultraship (pinned 2.0.0.0, port/libultraship): PC replacements for libultra + Fast3D renderer
set(GBI_UCODE F3DEX_GBI_2 CACHE STRING "" FORCE)
add_subdirectory(libultraship)

# The menus' font (port/src/ui): Roboto Medium (Apache 2.0, listed in the release's THIRD_PARTY.txt), the copy in
# Dear ImGui's source, built into the exe as an array (gen: <build>/ui_font.c, made again when the font changes)
include(FetchContent)
FetchContent_GetProperties(ImGui)
if(APPLE)
    # ImGui's SDL3 backend guards its Cocoa handle lookup with this private SDL build flag.
    # Without it Metal treats the numeric SDL window ID of a detached popup as an NSWindow*.
    set_property(SOURCE "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp" TARGET_DIRECTORY ImGui
                 APPEND PROPERTY COMPILE_DEFINITIONS SDL_VIDEO_DRIVER_COCOA=1)
endif()
set(XG2_UI_FONT "${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf")
set(XG2_UI_FONT_C "${CMAKE_CURRENT_BINARY_DIR}/ui_font.c")
if(NOT EXISTS "${XG2_UI_FONT}")
    message(FATAL_ERROR "the menus' font is missing: ${XG2_UI_FONT}")
endif()
if(NOT EXISTS "${XG2_UI_FONT_C}" OR "${XG2_UI_FONT}" IS_NEWER_THAN "${XG2_UI_FONT_C}")
    file(READ "${XG2_UI_FONT}" xg2_font_hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," xg2_font_bytes "${xg2_font_hex}")
    string(REPEAT "0x[0-9a-f][0-9a-f]," 24 xg2_font_line)  # 24 bytes a line (CMake's regex has no {n})
    string(REGEX REPLACE "(${xg2_font_line})" "\\1\n" xg2_font_bytes "${xg2_font_bytes}")
    file(WRITE "${XG2_UI_FONT_C}" "/* made by port/CMakeLists.txt from ${XG2_UI_FONT} */\n"
        "const unsigned char xg2_ui_font[] = {\n${xg2_font_bytes}};\n"
        "const unsigned int xg2_ui_font_size = sizeof(xg2_ui_font);\n")
endif()

# The decompiled game C: compiled on its own (it declares its own N64 types), linked into the executable.
# XG2_GAME_LIB=<path to xg2game.lib>: link a game library compiled elsewhere instead, by another compiler (a check
# build: the game C from clang-cl, -T ClangCL, with the rest from MSVC; tools/replay_test.py --cross compares)
set(XG2_GAME_LIB "" CACHE FILEPATH "a game library built elsewhere (check builds)")
if(XG2_GAME_LIB)
    add_library(xg2game STATIC IMPORTED)
    set_target_properties(xg2game PROPERTIES IMPORTED_LOCATION "${XG2_GAME_LIB}")
else()
    include("${CMAKE_CURRENT_SOURCE_DIR}/gen/sources.cmake")
    add_library(xg2game STATIC ${XG2_MATCHED_SOURCES} ${XG2_DRAFT_SOURCES})
    set_target_properties(xg2game PROPERTIES LINKER_LANGUAGE C)
    if(MSVC)
        target_compile_options(xg2game PRIVATE
            /TC /std:c17 /w /bigobj
            /J  # plain char is unsigned, as with the N64's GCC (MIPS)
            "/FI${CMAKE_CURRENT_SOURCE_DIR}/include/pc_compat.h"
            "/FI${XG2_ROOT}/include/common.h")
    else()
        # Linux (clang): the same, in clang's own spelling (-include for /FI, -funsigned-char for /J; SHELL: keeps
        # CMake from merging the two -include)
        target_compile_options(xg2game PRIVATE
            -x c -std=gnu17 -fms-extensions -funsigned-char
            "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/include/pc_compat.h"
            "SHELL:-include ${XG2_ROOT}/include/common.h" "${XG2_CLANG_PLUGIN}")
        # every object needs the plugin built first, and is rebuilt when it changes (target-level dependencies
        # only order the link)
        set_source_files_properties(${XG2_MATCHED_SOURCES} ${XG2_DRAFT_SOURCES} PROPERTIES
            OBJECT_DEPENDS "${XG2_CLANG_PLUGIN_FILE}")
    endif()
    target_compile_definitions(xg2game PRIVATE TARGET_PC=1 AVOID_UB=1)
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
        # clang (clang-cl): no diagnostics, as /w (clang makes some of the matched C's old-style calls errors),
        # and no fused multiply-add: the N64 rounds every float operation, so every build must.
        # The game was written for IDO, which assumed nothing the C standard leaves undefined; clang's optimiser
        # does, and removes code on the strength of it. So: signed overflow wraps (-fwrapv, as the MIPS adds
        # do), any type may read any memory (-fno-strict-aliasing: the game reuses memory freely), and every
        # local variable starts at 0 (a value read before anything sets it is otherwise "impossible", and
        # clang deleted the title screen's effects code over one: 8009DF20). tools/uninit.py lists such reads
        # so each gets the N64's value (PC_DEFINED); this is the net under what it can't see (struct fields).
        # XG2_AUTOINIT=pattern instead (a check build): locals start as 0xAA.. bytes, so a replay compared with
        # a normal build (tools/replay_test.py --cross) differs wherever memory nothing wrote reaches the game
        set(XG2_AUTOINIT "zero" CACHE STRING "clang's fill for locals: zero, or pattern for a check build")
        if(MSVC)  # (clang-cl)
            target_compile_options(xg2game PRIVATE "/clang:-Wno-everything" "/clang:-ffp-contract=off"
                "/clang:-fwrapv" "/clang:-fno-strict-aliasing" "/clang:-ftrivial-auto-var-init=${XG2_AUTOINIT}")
        else()
            target_compile_options(xg2game PRIVATE -Wno-everything -ffp-contract=off
                -fwrapv -fno-strict-aliasing "-ftrivial-auto-var-init=${XG2_AUTOINIT}")
        endif()
    endif()
    target_include_directories(xg2game PRIVATE "${XG2_ROOT}/include")
endif()

# gen_data.py: storage for the N64 globals (laid out like the N64 image; MASM, and GNU syntax for Linux) and the
# recipe that fills it from the player's ROM at start-up (src/romdata.cpp); no game data is built in.
# gen_stubs.py: library stubs. The Windows-only parts (crash report, launcher, profiler) are posix.cpp on Linux
set(XG2_SOURCES src/main.cpp src/lowmem.cpp src/romdata.cpp src/ultra.cpp src/assets.cpp src/gfxconv.cpp src/gamecode.c
    src/input.cpp src/menu.cpp src/ui/portui.cpp "${XG2_UI_FONT_C}" src/rompicker.cpp src/interp.cpp src/shaderprep.cpp
    src/testmode.cpp src/flarez.cpp src/audio_alsyn.c src/audio_alfilters.c src/audio_alseq.c src/audio_rsp.c
    src/audio_glue.c src/pcmusic.cpp src/pcsfx.cpp third_party/stb/stb_vorbis.c gen/data_recipe.c gen/stubs_lib.c)
# stb_vorbis (public domain / MIT): the OGG decoder for the PC version's soundtrack (src/pcmusic.cpp)
if(MSVC)
    set_source_files_properties(third_party/stb/stb_vorbis.c PROPERTIES COMPILE_OPTIONS "/w")
else()
    set_source_files_properties(third_party/stb/stb_vorbis.c PROPERTIES COMPILE_OPTIONS "-w")
endif()
if(WIN32)
    enable_language(ASM_MASM)
    list(APPEND XG2_SOURCES src/crash.cpp src/profiler.cpp src/launcher.cpp gen/data64.asm src/stack64.asm)
else()
    enable_language(ASM)
    list(APPEND XG2_SOURCES src/posix.cpp gen/data64.S src/stack64.S)
endif()
add_executable(xg2 ${XG2_SOURCES})
target_link_libraries(xg2 PRIVATE libultraship)
if(WIN32)
    target_link_libraries(xg2 PRIVATE xg2game)
    # pull in every game object (nothing calls into the game yet), so the linker reports everything still missing
    target_link_options(xg2 PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:xg2game>")
    # load the program above 2 GB, like N64 RAM (0x80000000+): the game treats "negative" values as pointers
    # (e.g. func_800D72A0: (s32)p < 0 means a string pointer, else a text number). 0x90000000 stays clear of
    # the N64 address range itself, so N64 addresses and PC addresses can never be confused.
    # a .map file beside the exe: which function holds a code address (diagnostics)
    target_link_options(xg2 PRIVATE "/MAP")
    # the game keeps 4-byte pointers (P32), so everything it can point at sits below 4 GB: the program at 0x90000000
    # (the game takes "negative" values for pointers, as on the N64), the port's memory that the game points into in
    # a low arena (port/src/lowmem.cpp; no high-entropy address randomisation: the heap and thread stacks start low)
    target_link_options(xg2 PRIVATE "/BASE:0x90000000" "/DYNAMICBASE:NO" "/HIGHENTROPYVA:NO")
    # a windowed app: no console window beside the game (its output goes to logs/xg2.log, port/src/crash.cpp);
    # main() stays the entry point
    target_link_options(xg2 PRIVATE "/SUBSYSTEM:WINDOWS" "/ENTRY:mainCRTStartup")
    # the exe names its PDB by file name only (xg2.pdb, found beside it), not by the build folder's full path,
    # which held the builder's Windows user name (issue #4). (Not the usual %_PDB%: the Visual Studio generator
    # passes its % signs on doubled, and the exe then named "%%%xg2.pdb%%%", which no debugger finds.)
    target_link_options(xg2 PRIVATE "/PDBALTPATH:xg2.pdb")
elseif(APPLE)
    target_link_libraries(xg2 PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,xg2game>" ${CMAKE_DL_LIBS})
    target_compile_options(xg2 PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-fms-extensions -fwrapv -fno-strict-aliasing
        -ffp-contract=off -Wno-microsoft -Wno-ignored-attributes ${XG2_CLANG_PLUGIN}>)
    set_source_files_properties(${XG2_SOURCES} PROPERTIES OBJECT_DEPENDS "${XG2_CLANG_PLUGIN_FILE}")
    target_link_options(xg2 PRIVATE
        "-Wl,-alias_list,${CMAKE_CURRENT_SOURCE_DIR}/gen/data_alias.macho"
        "-Wl,-segprot,__XG2ARENA,---,rw"
        "-Wl,-map,$<TARGET_FILE_DIR:xg2>/xg2.map")
    find_program(XG2_DSYMUTIL dsymutil)
    if(XG2_DSYMUTIL)
        add_custom_command(TARGET xg2 POST_BUILD
            COMMAND "${XG2_DSYMUTIL}" "$<TARGET_FILE:xg2>" -o "$<TARGET_FILE:xg2>.dSYM"
            COMMAND ${CMAKE_STRIP} -S "$<TARGET_FILE:xg2>"
            VERBATIM)
    endif()
else()
    target_link_libraries(xg2 PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,xg2game>" ${CMAKE_DL_LIBS})
    # the port's own code shares the game's structures (P32: __ptr32, -fms-extensions). It was written for MSVC,
    # which assumes nothing from what C leaves undefined and doesn't fuse float operations: so neither does clang
    # here (as for the game's C above)
    target_compile_options(xg2 PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-fms-extensions -fwrapv -fno-strict-aliasing
        -ffp-contract=off -Wno-microsoft -Wno-ignored-attributes ${XG2_CLANG_PLUGIN}>)
    set_source_files_properties(${XG2_SOURCES} PROPERTIES OBJECT_DEPENDS "${XG2_CLANG_PLUGIN_FILE}")
    # The program at 0x90000000, as on Windows (above 2 GB, below 4 GB): linked at a fixed address (not
    # position-independent), with lld. Everything is compiled position-independent (clang's default) and reaches
    # what it uses relative to itself; -pie only picks the matching start-up files (Scrt1.o, crtbeginS.o: the
    # plain ones address their data with sign-extended 32-bit numbers, which can't reach above 2 GB), and --no-pie
    # then makes the fixed-address program. The game's functions are exported, so a crash report names them
    # (posix.cpp); xg2.map names everything else. data_alias.ld: game names for function addresses (gen_data.py)
    target_link_options(xg2 PRIVATE -fuse-ld=lld -pie -Wl,--no-pie -Wl,--image-base=0x90000000
        "-Wl,--export-dynamic-symbol=func_*" "-Wl,-Map=$<TARGET_FILE_DIR:xg2>/xg2.map" -Wl,-z,noexecstack
        "${CMAKE_CURRENT_SOURCE_DIR}/gen/data_alias.ld")
    # The debug information goes to a file of its own, xg2.debug (gdb and addr2line find it through the link left
    # in the program; names stay in the program for nm and crash reports). So the program the tests run is, byte
    # for byte, the one the release holds (tools/package.py), at a quarter of the size
    add_custom_command(TARGET xg2 POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} --only-keep-debug "$<TARGET_FILE:xg2>" "$<TARGET_FILE:xg2>.debug"
        COMMAND ${CMAKE_STRIP} --strip-debug "$<TARGET_FILE:xg2>"
        COMMAND ${CMAKE_OBJCOPY} "--add-gnu-debuglink=$<TARGET_FILE:xg2>.debug" "$<TARGET_FILE:xg2>"
        VERBATIM)
endif()

# libultraship's renderer loads its shaders through the resource system ("shaders/directx/..."): ship them
# in the assets folder (next to the exe, and on Windows in port/run where we test)
add_custom_command(TARGET xg2 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/libultraship/src/fast/shaders"
            "$<TARGET_FILE_DIR:xg2>/assets/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/assets/xg2_shaders.txt"
            "$<TARGET_FILE_DIR:xg2>/assets/xg2_shaders.txt")
if(WIN32)
    add_custom_command(TARGET xg2 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/libultraship/src/fast/shaders"
                "${CMAKE_CURRENT_SOURCE_DIR}/run/assets/shaders"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/assets/xg2_shaders.txt"
                "${CMAKE_CURRENT_SOURCE_DIR}/run/assets/xg2_shaders.txt")
endif()
