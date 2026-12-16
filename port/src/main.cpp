// port/src/main.cpp: PC entry point. Skeleton stage (docs/PLAN.md Phase 4): bring up libultraship's
// components and window and run GUI-only frames until the window is closed. The game itself is linked in
// (port/CMakeLists.txt) but not started yet: it needs its data (port/gen/stubs_data.c is zeroed placeholder
// storage) and the libultra glue (port/gen/stubs_lib.c stubs) first.
//
// The component graph is assembled by hand (libultraship docs/migration/EPOCH-2.md, style B), mirroring
// Context::CreateDefaultInstance but without requiring a game-data archive, which does not exist yet.
#include <ship/core/Context.h>
#include <ship/window/Window.h>
#include <ship/window/FileDrop.h>
#include <ship/log/Logger.h>
#include <ship/config/Config.h>
#include <ship/config/ConsoleVariable.h>
#include <ship/thread/ThreadPool.h>
#include <ship/resource/ResourceManager.h>
#include <ship/debug/Console.h>
#include <ship/audio/Audio.h>
#include <ship/events/Events.h>
#include <fast/Fast3dWindow.h>
#include <libultraship/controller/controldeck/ControlDeck.h>
#include <libultraship/bridge/consolevariablebridge.h>
#include <libultraship/bridge/controllerbridge.h>
#include <libultraship/bridge/gfxbridge.h>
#include <libultraship/controller/controldevice/controller/mapping/ControllerDefaultMappings.h>
#include <libultraship/libultra/controller.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_hints.h>

#include "version.h"
#include "romdata.h"
#include "menu.h"
#include "pcmusic.h"
#include "pcsfx.h"
#include "interp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <thread>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <SDL3/SDL_video.h>
#include <imgui.h>
#endif

extern "C" void xg2_unimplemented(const char* name, unsigned int addr) {
    std::fprintf(stderr, "[xg2] unimplemented N64 library call: %s (0x%08X)\n", name, addr);
}

std::string Xg2CommandLineRom();   // port/src/launcher.cpp: --rom PATH
std::string Xg2LauncherDataDir();  // ... RECOMPLAUNCHER_DATA
extern "C" void xg2_install_crash_handler(void);
extern "C" void xg2_open_log(const char* logDir);
extern "C" void xg2_log_system_info(void);

#ifdef __APPLE__
namespace {
// The enclosing .app bundle root when running from `<Name>.app/Contents/MacOS/...`, or empty for the plain binary.
std::filesystem::path MacBundleRoot() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buf(size + 1, '\0');
    if (size == 0 || _NSGetExecutablePath(buf.data(), &size) != 0) return {};
    std::error_code ec;
    auto exe = std::filesystem::canonical(std::filesystem::u8path(buf.data()), ec);
    if (ec) exe = std::filesystem::u8path(buf.data());
    std::filesystem::path prev;
    for (auto p = exe.parent_path(); !p.empty() && p != p.parent_path(); prev = p, p = p.parent_path()) {
        if (prev.filename() == "Contents" && p.extension() == ".app") return p;
    }
    return {};
}
}  // namespace
#endif

// the freeze report (port/src/ultra.cpp): this thread's passes round the window loop, and this thread
extern "C" volatile unsigned xg2_main_beats = 0;
extern "C" void* xg2_main_thread = nullptr;
extern "C" void xg2_note_main_thread(void);  // port/src/crash.cpp (sets xg2_main_thread; Linux: nothing)

// "The last run ended unexpectedly" (12-11: a run on the user's other PC stopped with no crash report in its
// log). A run that closes normally ends its log with this line; a log that ends without it and without a crash
// report means the game was stopped from outside (closed as "not responding", ended by Windows or the graphics
// driver) or froze. Said at the top of the new log, with the old log's last lines, so a bug report shows it.
static const char* const kClosedNormally = "[xg2] closed normally";
static void Xg2CheckLastRun(const std::string& prevLog) {
    FILE* f = std::fopen(prevLog.c_str(), "rb");
    if (!f) return;
    std::string text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) {
        text.append(buf, n);
        if (text.size() > (1u << 20)) text.erase(0, text.size() - (1u << 19));  // (the end is what matters)
    }
    std::fclose(f);
    // a test run or a tool writes its own output: only a game's log (it starts with the version line) is judged
    // (builds from before the port had its name wrote "Extreme-G 2 PC port" there: their logs still count)
    if (text.find("[xg2] " XG2_NAME " ") == std::string::npos &&
        text.find("[xg2] Extreme-G 2 PC port") == std::string::npos) return;
    if (text.find(kClosedNormally) != std::string::npos || text.find("[xg2] CRASH") != std::string::npos) return;
    size_t from = text.size();
    for (int lines = 0; lines < 6 && from > 0; lines++) {
        from = text.rfind('\n', from - 2);
        if (from == std::string::npos) {
            from = 0;
            break;
        }
    }
    std::fprintf(stderr,
                 "[xg2] NOTE: the last run ended unexpectedly: no crash report and not closed normally (it froze, "
                 "or was ended from outside). Its log is xg2-previous.log; it ended with:\n%s\n",
                 text.substr(from).c_str());
}
extern "C" void xg2_start_game(void);
extern "C" int xg2_test_mode(void);
extern "C" void xg2_test_prestart(void);
extern "C" void* xg2_take_gfx(unsigned int timeoutMs);
extern "C" void xg2_gfx_done(void);
extern "C" void xg2_flare_depth_update(int drawn);  // port/src/flarez.cpp
extern "C" void xg2_flare_spots_note(void);
extern "C" unsigned int xg2_gfx_stamp(void);       // port/src/ultra.cpp: the frame's retrace count
extern "C" long long xg2_retrace_time_ns(unsigned n);  // ... and when that retrace was due (steady_clock ns)
extern "C" int xg2_is_native16(const void* p);
namespace Fast {
extern bool (*gXg2IsNative16)(const void* addr);  // our libultraship patch: palettes in PC byte order
extern bool gXg2WidePerspective;                  // our patch: 3D projections are widened by the game side
#ifdef _WIN32
extern bool gXg2NeverDropFrames;                  // our patch: the DXGI presenter never drops a frame (SDL's never does)
extern double gXg2LastQueueWaitMs, gXg2LastPresentMs;  // our patch (XG2_INTERP_LOG): the last frame's waits
#endif
extern int gXg2VtxSnap;                          // our patch: 1 keep copies of vertices/matrices, 2 draw from them
extern int gXg2Slot;                             // our patch: which of the two recordings
extern const void* (*gXg2VtxReplace)(const void* addr, size_t n);  // our patch: blended game-written vertices
extern const void* (*gXg2MemReplace)(const void* addr, size_t n);  // ... and G_MOVEMEM data (reflections)
extern void (*gXg2AfterRun)();                     // our patch: the display list has been run, frame not shown yet
}
void Xg2ProfilerStart();  // port/src/profiler.cpp
void Xg2PrepareShaders(std::shared_ptr<Ship::ConsoleVariable> cvars, std::shared_ptr<Ship::Window> window);  // shaderprep.cpp
static bool sGfxDoneSent;
static float sLastT;  // the last drawn frame's blend position (-1: a new game frame), for XG2_INTERP_LOG
// the game's scheduler starts a frame once this many retraces have passed since the last one (build/m2/8005566C.c)
extern "C" int xg2_frame_retraces = 2;
// Graphics > HUD at the screen edges (port/src/ultra.cpp xg2_hud_edge)
extern "C" int xg2_hud_edges_on = 0;

// the menu's speed check (port/src/menu.cpp): frames drawn and race ticks (D_80091E74, one per game tick)
extern "C" int D_80091E74;
static Xg2Stats gStats;
Xg2Stats xg2_stats() {
    return gStats;
}

// the game's finished audio buffers (osAiSetNextBuffer, port/src/ultra.cpp): 16-bit stereo at 22050 Hz
// With the PC version's soundtrack chosen at start-up (pcmusic.cpp) the device runs at the tracks' 44100 Hz and the
// game's sound is doubled up to it; otherwise nothing here differs from before.
static std::shared_ptr<Ship::Audio> gAudio;
static int gAudioRate = 22050;
bool Xg2PcMusicFullRate() {
    return gAudioRate == 44100;
}
extern "C" int xg2_audio_buffered(void) {  // (in the game's own 22050 Hz frames)
    auto p = gAudio ? gAudio->GetAudioPlayer() : nullptr;
    return p && p->IsInitialized() ? p->Buffered() / (gAudioRate / 22050) : 0;
}
extern "C" void xg2_audio_play(const void* buf, unsigned int len) {
    auto p = gAudio ? gAudio->GetAudioPlayer() : nullptr;
    // developer aid: XG2_AUDIO_STATS=1 prints, every 300 buffers, the bytes played, peak level and queue
    static const bool sStats = std::getenv("XG2_AUDIO_STATS") != nullptr;
    if (sStats && buf) {
        static unsigned n = 0, bytes = 0, peak = 0;
        static int qmin = 1 << 30, qmax = 0;
        int q = xg2_audio_buffered();
        qmin = q < qmin ? q : qmin;
        qmax = q > qmax ? q : qmax;
        const int16_t* s = (const int16_t*)buf;
        for (unsigned i = 0; i < len / 2; i++) {
            unsigned a = (unsigned)(s[i] < 0 ? -(int)s[i] : s[i]);
            if (a > peak) peak = a;
        }
        bytes += len;
        if (++n % 300 == 0) {
            std::fprintf(stderr, "[xg2] audio: %u buffers, %u bytes, peak %u, queued %d (min %d, max %d)\n", n, bytes,
                         peak, q, qmin, qmax);
            peak = 0;
            qmin = 1 << 30;
            qmax = 0;
        }
    }
    if (p && p->IsInitialized() && buf && len) {
        // a copy (the buffer is the game's memory), with the PC track added when one plays
        static std::vector<int16_t> out;
        static int16_t lastL = 0, lastR = 0;
        const int16_t* in = (const int16_t*)buf;
        const int frames = (int)(len / 4);
        if (gAudioRate == 44100) {  // twice the rate: each frame, and before it the middle between it and the last
            out.resize((size_t)frames * 4);
            for (int i = 0; i < frames; i++) {
                const int16_t l = in[i * 2], r = in[i * 2 + 1];
                out[i * 4] = (int16_t)((lastL + l) / 2);
                out[i * 4 + 1] = (int16_t)((lastR + r) / 2);
                out[i * 4 + 2] = lastL = l;
                out[i * 4 + 3] = lastR = r;
            }
            xg2_pcm_mix(out.data(), frames * 2, 44100);
            p->Play((const uint8_t*)out.data(), len * 2);
        } else {
            out.assign(in, in + frames * 2);
            xg2_pcm_mix(out.data(), frames, 22050);
            p->Play((const uint8_t*)out.data(), len);
        }
    }
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
#ifdef __APPLE__
    if (std::getenv("XG2_WINDOW_HIDDEN")) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    std::error_code launchCwdEc;
    const auto launchCwd = std::filesystem::current_path(launchCwdEc);
    bool bundleMovedCwd = false;
#endif
    // the game's host threads first (port/src/ultra.cpp StartHost): the game keeps stack addresses in 4-byte slots,
    // so its stacks must be below 4 GB (docs/PORT_64BIT.md), and for replay tests (port/src/testmode.cpp) at the
    // same addresses on every run
    xg2_test_prestart();
    xg2_install_crash_handler();
#ifdef _WIN32
    // Xbox controllers through SDL's RawInput driver (set before SDL starts): each has its own device path, so
    // two identical ones keep their players across restarts (Controls > Players; XInput only numbers them by
    // connection order). Triggers, guide button and rumble still come from XInput (SDL's default correlation).
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "1");
#endif
    using namespace Ship;
    // Settings, saves and logs live in the current folder (libultraship's app directory is "."). Started from
    // a shortcut or another program, that can be anywhere: use the exe's folder, unless the current one
    // already holds our settings (a development run folder). Started by RecompLauncher: its data folder
    // (port/src/launcher.cpp), so everything the game writes goes there. Started from a macOS .app bundle:
    // ~/Library/Application Support/SkylineDrop (as AppRun uses ~/.local/share/xg2 for the Linux AppImage).
    if (const std::string data = Xg2LauncherDataDir(); !data.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(data), ec);
        std::filesystem::current_path(std::filesystem::u8path(data), ec);
#ifdef __APPLE__
    } else if (const auto bundle = MacBundleRoot(); !bundle.empty()) {
        if (!std::getenv("XG2_REPLAY") && !std::getenv("XG2_RECORD")) {
            char* pref = SDL_GetPrefPath(nullptr, XG2_NAME);
            std::error_code ec;
            const auto dir = pref ? std::filesystem::u8path(pref) : std::filesystem::path();
            if (pref) SDL_free(pref);
            if (dir.empty() || (std::filesystem::create_directories(dir, ec), ec) ||
                (std::filesystem::current_path(dir, ec), ec)) {
                std::fprintf(stderr, "[xg2] cannot open data folder for %s\n", bundle.string().c_str());
                return 1;
            }
            bundleMovedCwd = true;
        }
#endif
    } else if (!std::filesystem::exists("xg2.cfg.json")) {
        if (const char* base = SDL_GetBasePath()) {  // the exe's folder, UTF-8 (SDL owns the string)
            std::error_code ec;
            std::filesystem::current_path(std::filesystem::u8path(base), ec);
        }
    }
    xg2_open_log(Context::GetPathRelativeToAppDirectory("logs").c_str());
    xg2_log_system_info();
    const int testMode = xg2_test_mode();  // replay tests (port/src/testmode.cpp): 1 replay, 2 recording
    if (!testMode) Xg2CheckLastRun(Context::GetPathRelativeToAppDirectory("logs/xg2-previous.log"));
    xg2_note_main_thread();  // this thread, for the freeze report's call stack (port/src/ultra.cpp)
    // (libultraship uses the second name for the window's title only; files and folders are named in this file)
    auto ctx = Context::CreateInstance(XG2_NAME, XG2_NAME);
    ctx->SetContext(ctx);  // the root is its own Context, so children find each other (as CreateDefaultInstance does)
    ctx->Init();           // components check that the Context is initialised before using it
    auto& kids = ctx->GetChildren();

    auto logger = std::make_shared<Logger>(XG2_NAME, Context::GetPathRelativeToAppDirectory("logs/libultraship.txt"));  // logs/xg2.log is ours (crash.cpp)
    kids.Add(logger);
    logger->Init();

    // Config first and initialised: the window reads it during its own Init()
    auto config = std::make_shared<Config>(Context::GetPathRelativeToAppDirectory("xg2.cfg.json"));
    kids.Add(config);
    config->Init();
    auto cvars = std::make_shared<ConsoleVariable>(config);
    kids.Add(cvars);
    // fullscreen is borderless (a window covering the screen) with both renderers: DirectX 11 does it that way,
    // OpenGL (SDL) would switch the display mode (exclusive), which flickers the screens. Can be set to 0 in
    // xg2.cfg.json for exclusive.
    if (cvars->GetInteger("gSdlWindowedFullscreen", -1) < 0) cvars->SetInteger("gSdlWindowedFullscreen", 1);
    auto threads = std::make_shared<ThreadPool>((std::max)(1, (int)std::thread::hardware_concurrency() - 2));
    kids.Add(threads);
    auto resources = std::make_shared<ResourceManager>(threads);
    kids.Add(resources);
    // window and control deck need each other: the deck takes the window at construction (keyboard/mouse
    // mappings use it), the window finds the deck among the context's children when it first needs it
    auto window = std::make_shared<Fast::Fast3dWindow>(config, cvars, nullptr);
    GfxSetFast3dWindow(window);  // the depth reads for the lens flares (port/src/flarez.cpp) go through it
    // keyboard defaults for driving: steer on WASD, gas (N64 Z) on Space, brake (B) on Shift, fire (A) on Ctrl,
    // Start on Enter; the rest as libultraship's defaults. Gamepad defaults are libultraship's (Z = left trigger).
    using Ship::KbScancode;
    auto mappings = std::make_shared<LUS::ControllerDefaultMappings>(
        std::unordered_map<CONTROLLERBUTTONS_T, std::unordered_set<KbScancode>>{
            { BTN_A, { KbScancode::LUS_KB_CONTROL } },
            { BTN_B, { KbScancode::LUS_KB_SHIFT } },
            { BTN_L, { KbScancode::LUS_KB_E } },
            { BTN_R, { KbScancode::LUS_KB_R } },
            { BTN_Z, { KbScancode::LUS_KB_SPACE } },
            { BTN_START, { KbScancode::LUS_KB_ENTER } },
            { BTN_CUP, { KbScancode::LUS_KB_ARROWKEY_UP } },
            { BTN_CDOWN, { KbScancode::LUS_KB_ARROWKEY_DOWN } },
            { BTN_CLEFT, { KbScancode::LUS_KB_ARROWKEY_LEFT } },
            { BTN_CRIGHT, { KbScancode::LUS_KB_ARROWKEY_RIGHT } },
            { BTN_DUP, { KbScancode::LUS_KB_T } },
            { BTN_DDOWN, { KbScancode::LUS_KB_G } },
            { BTN_DLEFT, { KbScancode::LUS_KB_F } },
            { BTN_DRIGHT, { KbScancode::LUS_KB_H } },
        },
        std::unordered_map<Ship::StickIndex, std::vector<std::pair<Ship::Direction, KbScancode>>>{},
        std::unordered_map<CONTROLLERBUTTONS_T, std::unordered_set<SDL_GamepadButton>>{},
        std::unordered_map<Ship::StickIndex, std::vector<std::pair<Ship::Direction, SDL_GamepadButton>>>{},
        std::unordered_map<CONTROLLERBUTTONS_T, std::vector<std::pair<SDL_GamepadAxis, int32_t>>>{},
        std::unordered_map<Ship::StickIndex,
                           std::vector<std::pair<Ship::Direction, std::pair<SDL_GamepadAxis, int32_t>>>>{});
    auto controlDeck = std::make_shared<LUS::ControlDeck>(
        std::vector<CONTROLLERBUTTONS_T>{}, mappings,
        std::unordered_map<CONTROLLERBUTTONS_T, std::string>{
            { BTN_A, "A" }, { BTN_B, "B" }, { BTN_L, "L" }, { BTN_R, "R" }, { BTN_Z, "Z" }, { BTN_START, "Start" },
            { BTN_CLEFT, "CLeft" }, { BTN_CRIGHT, "CRight" }, { BTN_CUP, "CUp" }, { BTN_CDOWN, "CDown" },
            { BTN_DLEFT, "DLeft" }, { BTN_DRIGHT, "DRight" }, { BTN_DUP, "DUp" }, { BTN_DDOWN, "DDown" } },
        window, cvars);
    kids.Add(controlDeck);
    // the graph is built by hand, so libultraship's bridge (UltraBridge, which would do this) never runs:
    // register the deck for ControllerGetControlDeck (port/src/input.cpp reads the pads through it)
    ControllerSetControlDeck(controlDeck);
    CVarSetConsoleVariable(cvars);  // the same for CVarGetInteger & co. (input.cpp reads the Players settings)
    auto console = std::make_shared<Console>();
    kids.Add(console);
    kids.Add(window);
    // the PC version's soundtrack (Options > Audio): look for it, and when it is chosen run the device at its rate
    Xg2PcMusicFind(cvars->GetString("gXg2.PcVersionDir", ""));
    int pcMusic = cvars->GetInteger("gXg2.Music", 0);  // 1 PC, 2-4 the series' other games, 5 all of them
    if (Xg2PcMusicCount(pcMusic) == 0) pcMusic = 0;
    // (100: the PC tracks' own slider is gone, 12-11; an old gXg2.PcMusicVolume in the settings is not read any
    // more: the user's was 0, and the tracks started silent until the menu applied its own 100)
    Xg2PcMusicSet(pcMusic, 100);
    if (pcMusic) gAudioRate = 44100;
    Xg2PcSfxSet(cvars->GetInteger("gXg2.PcSfx", 0) != 0 || std::getenv("XG2_PCSFX") != nullptr);  // (developer aid: on)
  // (Options > Audio > Experimental; applied when the bank loads)
    AudioSettings audioSettings;
    audioSettings.SampleRate = gAudioRate;  // 22050: the game's output rate (osAiSetFrequency)
    auto audio = std::make_shared<Audio>(audioSettings, config);
    kids.Add(audio);
    gAudio = audio;
    kids.Add(std::make_shared<Events>());
    auto fileDrop = std::make_shared<FileDrop>(window);
    kids.Add(fileDrop);

    try {
        // asset folder next to the exe (empty for now; converted game assets go here later)
        auto assets = Context::GetPathRelativeToAppDirectory("assets");
        std::filesystem::create_directories(assets);
        nlohmann::json rmArgs;
        // also the assets beside the exe (the renderer's shaders are copied there by the build), in case the game
        // runs from another folder
        std::vector<std::string> archives{ assets };
        if (const char* base = SDL_GetBasePath()) {
            std::error_code ec;
            auto exeAssets = std::filesystem::u8path(base) / "assets";
            if (!std::filesystem::equivalent(exeAssets, assets, ec)) archives.push_back(exeAssets.string());
        }
        rmArgs["archivePaths"] = archives;
        resources->Init(rmArgs);
        console->Init();
        window->Init();
        std::fprintf(stderr, "[xg2] renderer: %s\n", window->GetWindowBackendName().c_str());  // for bug reports
        fileDrop->Init();
        audio->Init();
        Xg2InstallMenu(ctx, cvars, window, controlDeck);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[xg2] startup failed: %s\n", e.what());
        return 1;
    }

    // the game's data comes from the player's own ROM (nothing from the game is in the build): the one in the
    // settings or the game's folder, else the player picks it (port/src/rompicker.cpp), once
    const std::string appDir = Context::GetAppDirectoryPath();
    std::string romError = Xg2LoadRomData(appDir, config->GetString("Game.ROM", ""));
    if (!romError.empty()) {
        // a ROM given on the command line (RecompLauncher passes the player's, already checked) is used without
        // asking; if it can't be used, the picker below opens and says why
        std::string given = Xg2CommandLineRom();
#ifdef __APPLE__
        if (bundleMovedCwd && !given.empty() && !launchCwdEc) {
            const auto p = std::filesystem::u8path(given);
            if (p.is_relative()) {
                const auto u8 = (launchCwd / p).lexically_normal().u8string();
                given.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
            }
        }
#endif
        if (!given.empty()) {
            std::fprintf(stderr, "[xg2] %s\n", romError.c_str());
            romError = Xg2InstallRom(given);
            if (romError.empty()) {
                config->SetString("Game.ROM", "rom/xg2.z64");
                config->Save();
                romError = Xg2LoadRomData(appDir, "rom/xg2.z64");
            }
            if (romError.empty()) std::fprintf(stderr, "[xg2] ROM from the command line: %s\n", given.c_str());
        }
    }
    if (!romError.empty()) {
        std::fprintf(stderr, "[xg2] %s\n", romError.c_str());
        std::string picked = Xg2PickRom(cvars, window, romError);
        if (picked.empty()) {  // the window was closed
            std::fprintf(stderr, "%s\n", kClosedNormally);
            std::fflush(nullptr);
            std::quick_exit(0);
        }
        // keep our own copy (rom/xg2.z64; from inside a .zip too), so the original can be moved or deleted
        romError = Xg2InstallRom(picked);
        if (romError.empty()) {
            config->SetString("Game.ROM", "rom/xg2.z64");
            config->Save();
            romError = Xg2LoadRomData(appDir, "rom/xg2.z64");
        }
        if (!romError.empty()) {
            std::fprintf(stderr, "[xg2] %s\n", romError.c_str());
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, XG2_NAME, romError.c_str(), nullptr);
            std::fprintf(stderr, "%s (the ROM error above)\n", kClosedNormally);
            std::fflush(nullptr);
            std::quick_exit(1);
        }
        std::fprintf(stderr, "[xg2] ROM chosen: %s\n", picked.c_str());
    }

    // the renderer's shaders, all compiled before the game starts (only the first time: a progress screen)
    Xg2PrepareShaders(cvars, window);
    // one empty frame (only G_ENDDL) before the game starts: the renderer takes the picture's shape from it
    // (StartFrame sets gXg2ScreenAspect), which the game's start-up guPerspective (8005F6B8's D_80181E70, the
    // credits' and messages' projection, kept for the whole session) reads. Without it the shape was only known
    // there if the shaders had just been compiled (the progress screen draws frames), else it raced the render
    // loop's first frame: 4:3 or the window's shape by chance.
    {
        static uint32_t kEmptyList[2] = { 0xDF000000u, 0 };
        window->HandleEvents();
        window->DrawAndRunGraphicsCommands((Gfx*)kEmptyList, {});
    }
    // replay tests: the program's symbols, for fingerprints that stay the same across rebuilds (crash.cpp)

    // the game runs on its own threads (port/src/ultra.cpp); this thread keeps the window alive
    Fast::gXg2IsNative16 = [](const void* p) { return xg2_is_native16(p) != 0; };
    Fast::gXg2WidePerspective = true;  // widescreen through the game's own projection (port/src/ultra.cpp)
#ifdef _WIN32
    Fast::gXg2NeverDropFrames = true;
#endif
    Fast::gXg2VtxReplace = &Xg2InterpVtx;  // in-between frames: blended game-written vertices (port/src/interp.cpp)
    Fast::gXg2MemReplace = &Xg2InterpMem;  // ... and reflection directions
    Xg2ProfilerStart();                    // XG2_PROFILE=1: where this (the render) thread spends its time
    xg2_start_game();
    if (!testMode) Xg2ShowStartHint();  // how to open the menu, for a few seconds (until it has been opened once)
    // The game logic keeps the N64's pace: a new frame every 2 retraces (30 a second in races, slower in some
    // menus). Graphics > Frame rate above 30 draws extra frames in between (port/src/interp.cpp): each one
    // shows a recorded game frame with every 3D object's matrix blended between that game frame and the one
    // before. So any rate works (60, 144, 360, the display's own).
    //
    // Smooth motion needs every drawn frame to be an even step further on. The drawn frames are shown at the
    // display's even pace, but game frames arrive a few ms early or late: blending "since the newest frame came"
    // made the motion jump a double step when one came early and stand still when one came late (about 4 times
    // a second, very visible while turning). So the drawn frames follow their own steady clock, running a little
    // behind the game frames' (estimated, steady) times, and draw from either of the last two recorded game
    // frames: the next one is always there before the clock needs it.
    int idle = 0;
    int targetFps = 60;
    double avgMs = 1000.0 / 30;
    auto lastFrame = std::chrono::steady_clock::now();
    auto lastDone = lastFrame;       // when the last drawn frame was reported "done" to the game
    int earlyFrames = 0;             // frames in a row that were there soon after it (original rate, see below)
    auto statStart = lastFrame;
    // race ticks for the speed check: summed frame by frame, leaving out the game setting its race clock (it jumps
    // to 420 as a race starts, 800541C0), which read as a 300+ ticks/s spike (user, 12-11)
    int statFrames = 0, statDropped = 0, statTicks = 0, statLastClock = D_80091E74;
    std::unordered_map<Mtx*, MtxF> repl;
    std::unordered_map<void*, Xg2Mtx> blend;
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const long long t0Ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t0.time_since_epoch()).count();
    auto msNow = [&] { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); };
    // smooth mode: the two recordings (slot = game frame number & 1)
    long long frameNo = 0;               // game frames recorded
    double slotTime[2] = { 0, 0 };       // each recorded game frame's game time (ms)
    double slotDur[2] = { 33, 33 };      // ... and how long after the frame before it
    long long slotFrame[2] = { -1, -1 }; // ... and its number (-1: empty)
    double ideal = 0;                    // the newest game frame's steady time
    double clock = 0;                    // the drawn frames' clock (ms), one even step per drawn frame
    double avgDrawMs = 1000.0 / 60;      // average time between drawn frames (the display's pace)
    double lastDraw = 0;
    double lastDrawTook = 0;             // how long the last drawn frame took (XG2_INTERP_LOG)
    void* slotDl[2] = { nullptr, nullptr };  // each recording's display list (not read again)
    // developer aid: XG2_INTERP_LOG=1 writes every drawn frame to frame_log.txt: time (ms) and the game time shown
    // (in game frames: recording number + blend position); and "# rec <start ms> <ms>": each recording's start and
    // how long it took
    static FILE* sFrameLog = [&] {
        FILE* f = std::getenv("XG2_INTERP_LOG") ? std::fopen("frame_log.txt", "w") : nullptr;
        if (f) std::fprintf(f, "# t0 %.3f\n", t0Ns / 1e6);  // the steady clock at 0 ms (profile.txt's clock)
        return f;
    }();
    while (window->IsRunning()) {
        xg2_main_beats++;  // (the freeze report, port/src/ultra.cpp)
        window->HandleEvents();
        // 30: the original, no blending (test mode: always, and the HUD in its original place). Developer check:
        // XG2_TEST_SMOOTH=<rate> runs a test with smooth pacing at that rate instead; the game must come out the same
        // (tools/replay_test.py --smooth)
        static const int sTestSmooth = [testMode] {
            const int r = testMode && std::getenv("XG2_TEST_SMOOTH") ? std::atoi(std::getenv("XG2_TEST_SMOOTH")) : 0;
            if (r > 30) std::fprintf(stderr, "[xg2] test with smooth frame pacing at %d\n", r);
            return r;
        }();
        const int rate = testMode ? (sTestSmooth > 30 ? sTestSmooth : 30) : Xg2FrameRate(window->GetCurrentRefreshRate());
        bool minimized = false;
#ifdef __APPLE__
        // SDL3 stores a window ID in the main viewport. A popup can own keyboard focus instead.
        if (!testMode) {
            const auto id = (SDL_WindowID)(uintptr_t)ImGui::GetMainViewport()->PlatformHandle;
            if (auto* wnd = SDL_GetWindowFromID(id)) minimized = (SDL_GetWindowFlags(wnd) & SDL_WINDOW_MINIMIZED) != 0;
        }
#endif
        // While minimized, consume game frames through the record-only path. This preserves the game's
        // pace, audio and flare depth without submitting Metal frames or spinning between retraces.
        const bool smooth = rate > 30 || minimized;
        xg2_frame_retraces = 2;
        xg2_hud_edges_on = !testMode && Xg2HudEdges() ? 1 : 0;
        Xg2PictureApply(testMode);
        // the presenter's target must match the rate frames really come at: it drops any frame that arrives later
        // than the target allows. Original: the game's own rate (60/n); smooth: the chosen rate. At the display's
        // own rate, pace a little faster (3%) than it: with V-Sync (the game's or forced in the graphics driver)
        // the refresh then sets the pace, and our timer can never be the one that runs past a refresh.
        // The measured rate alone can stick too low: after a few slow frames (loading) the target drops, the
        // presenter then holds every frame to that target, the game waits for its "done", and frames keep
        // arriving at the low rate (30 stuck at 20 or 15). The sign of it: the game's next frame is there almost
        // at once after "done" (it was only waiting for us); a game really running that slow takes most of the
        // frame's time to bring the next one. After 10 such frames in a row (not the one or two after a load),
        // go one step faster; if the game can't keep that up, the measured rate brings it back down. (Seen in
        // the log on the way out of 20: 30, a moment of 60, then 30. At the first 30 the presenter was still the
        // one holding the frames; one step more lets the game's own pace show, and the target settles on it.)
        int retraces = (std::max)(1, (std::min)(4, (int)std::lround(avgMs / (1000.0 / 60))));
        if (retraces > 1 && earlyFrames >= 10) {
            retraces--;
            avgMs = retraces * (1000.0 / 60);
            earlyFrames = 0;
        }
        int want = smooth ? rate : 60 / retraces;
        const int hz = (int)window->GetCurrentRefreshRate();
        if (smooth && hz > 30 && std::abs(rate - hz) <= 1) {
            want = hz + (std::max)(2, hz * 3 / 100);
        }
        if (testMode == 1) want = 1000;  // a replay: as fast as frames can be drawn
        if (want != targetFps) {
            targetFps = want;
            window->SetTargetFps(targetFps);
            std::fprintf(stderr, "[xg2] frame pacing: %d fps (display %d Hz)\n", want, hz);
        }
        auto now = Clock::now();
        bool shown = false, drew = false;
        if (!smooth) {
            slotFrame[0] = slotFrame[1] = -1;
            if (void* dl = xg2_take_gfx(16)) {  // the game submitted a frame: draw it, then "done"
                double ms = std::chrono::duration<double, std::milli>(now - lastFrame).count();
                lastFrame = now;
                const double gap = std::chrono::duration<double, std::milli>(Clock::now() - lastDone).count();
                if (ms < 200) avgMs += (ms - avgMs) * 0.1;  // ignore loading pauses
                const int n = (std::max)(1, (std::min)(4, (int)std::lround(avgMs / (1000.0 / 60))));
                earlyFrames = ms < 200 && gap < (n - 1) * (1000.0 / 60) - 4 ? earlyFrames + 1 : 0;
                Xg2InterpNewFrame(0);  // keeps the pairing history current
                Fast::gXg2VtxSnap = 0;
                Fast::gXg2AfterRun = nullptr;
                shown = window->DrawAndRunGraphicsCommands((Gfx*)dl, {});
                xg2_flare_depth_update(1);  // before "done": the game reads it for this frame's flares
                xg2_gfx_done();
                lastDone = Clock::now();
                sLastT = -1.0f;
                drew = true;
            } else if (++idle >= 4) {  // no frame for a while (loading): keep the window responsive
                window->RunGuiOnly();
                idle = 0;
            }
        } else {
            const bool have = slotFrame[0] >= 0 || slotFrame[1] >= 0;
            if (void* dl = xg2_take_gfx(have && !minimized ? 0 : 16)) {
                // a new game frame: record it (not shown) into the older slot and pair its matrices
                double at = msNow();
                double ms = std::chrono::duration<double, std::milli>(now - lastFrame).count();
                lastFrame = now;
                if (ms < 200) avgMs += (ms - avgMs) * 0.1;  // ignore loading pauses
                const bool fresh = !have || ms > avgMs * 3;  // first frame, or after a pause (loading)
                // its game time, exactly: the game starts a frame on a retrace, and the retrace timer keeps a
                // fixed schedule (port/src/ultra.cpp), so frames are an exact number of retraces apart
                const double gameMs = (xg2_retrace_time_ns(xg2_gfx_stamp()) - t0Ns) / 1e6;
                const double prevMs = ideal;
                ideal = gameMs;
                if (fresh) {
                    slotFrame[0] = slotFrame[1] = -1;
                    clock = at;
                }
                double dur = ideal - prevMs;  // this frame's step from the last (blended over this long)
                if (fresh || dur < 5 || dur > 200) dur = avgMs;
                const int s = (int)(frameNo & 1);
                Fast::gXg2Slot = s;
                Fast::gXg2VtxSnap = 1;
                Xg2InterpNewFrame(s);
                // "done" as soon as the display list has been read (like the N64's RDP): the game builds its next
                // frame in the other half of its double buffers while the recordings are shown. The recording also
                // works out the game frame's own depth (on the CPU), so the lens flares' test gets the same as
                // without smooth pacing, whatever the display's timing (port/src/flarez.cpp)
                sGfxDoneSent = false;
                Fast::gXg2AfterRun = +[] {
                    if (!sGfxDoneSent) {
                        sGfxDoneSent = true;
                        xg2_flare_depth_update(0);
                        xg2_gfx_done();
                    }
                };
                const double recStart = msNow();
                xg2_flare_spots_note();  // the recording keeps depth only where the flares will ask for it
                window->Xg2RunOnly((Gfx*)dl);
                if (sFrameLog) std::fprintf(sFrameLog, "# rec %.3f %.3f\n", recStart, msNow() - recStart);
                Fast::gXg2AfterRun = nullptr;
                if (!sGfxDoneSent) {
                    sGfxDoneSent = true;
                    xg2_flare_depth_update(0);
                    xg2_gfx_done();
                }
                slotTime[s] = ideal;
                slotDur[s] = dur;
                slotFrame[s] = frameNo;
                slotDl[s] = dl;
                frameNo++;
            }
            if (minimized) continue;
            const double sinceMs = std::chrono::duration<double, std::milli>(Clock::now() - lastFrame).count();
            if ((slotFrame[0] >= 0 || slotFrame[1] >= 0) && sinceMs < avgMs * 3) {
                // the drawn frames' clock: one even step per drawn frame, kept near real time
                double real = msNow();
                clock += avgDrawMs;
                clock += (real - clock) * 0.05;
                if (std::abs(real - clock) > 50) clock = real;
                // show the game as of a little behind (0.4 of a game frame, enough for the game to build its next
                // frame and for us to record it): the next frame is there before the clock needs it
                const double r = clock - avgMs * 0.4;
                // the newest recording whose time has come, else the older one from its start
                int s = -1;
                for (int i = 0; i < 2; i++) {
                    if (slotFrame[i] >= 0 && slotTime[i] <= r && (s < 0 || slotFrame[i] > slotFrame[s])) s = i;
                }
                float t;
                if (s < 0) {
                    for (int i = 0; i < 2; i++) {
                        if (slotFrame[i] >= 0 && (s < 0 || slotFrame[i] < slotFrame[s])) s = i;
                    }
                    t = 0.0f;
                } else {
                    t = (float)((r - slotTime[s]) / slotDur[s]);
                    if (t > 1.0f) t = 1.0f;
                }
                Xg2InterpBlend(s, t, blend);
                repl.clear();
                for (auto& [m, x] : blend) std::memcpy(&repl[(Mtx*)m], x.m, sizeof x.m);
                Fast::gXg2Slot = s;
                Fast::gXg2VtxSnap = 2;
                const double d0 = msNow();
                shown = window->DrawAndRunGraphicsCommands((Gfx*)slotDl[s], repl);
                lastDrawTook = msNow() - d0;
                sLastT = (float)slotFrame[s] + t;
                drew = true;
            } else {
                slotFrame[0] = slotFrame[1] = -1;
                if (++idle >= 4) {  // no frame for a while (loading): keep the window responsive
                    window->RunGuiOnly();
                    idle = 0;
                }
            }
        }
        if (drew) {
            double end = msNow();
            double dms = end - lastDraw;
            lastDraw = end;
            if (dms > 0.5 && dms < 50) avgDrawMs += (dms - avgDrawMs) * 0.02;
            // (then: how long drawing it took, of that waiting for room in the frame queue, and in Present)
#ifdef _WIN32
            if (sFrameLog) {
                std::fprintf(sFrameLog, "%10.3f %.3f %.3f %.3f %.3f\n", end, sLastT, lastDrawTook,
                             Fast::gXg2LastQueueWaitMs, Fast::gXg2LastPresentMs);
            }
#else
            if (sFrameLog) std::fprintf(sFrameLog, "%10.3f %.3f %.3f\n", end, sLastT, lastDrawTook);
#endif
            idle = 0;
            statFrames++;
            statDropped += shown ? 0 : 1;
            {
                const int step = D_80091E74 - statLastClock;  // (at most a few ticks a frame, even at 20 fps)
                statLastClock = D_80091E74;
                if (step > 0 && step <= 30) statTicks += step;
            }
            double sec = std::chrono::duration<double>(now - statStart).count();
            if (sec >= 1.0) {
                int ticks = statTicks;
                gStats.framesPerSecond = (float)((statFrames - statDropped) / sec);
                gStats.droppedPerSecond = (float)(statDropped / sec);
                gStats.raceTicksPerSecond = (ticks > 0 && ticks < 1000) ? (float)(ticks / sec) : 0.0f;
                gStats.ticksPerFrame = statFrames ? (float)(ticks / (double)statFrames) : 0.0f;
                if (gStats.raceTicksPerSecond == 0.0f) gStats.ticksPerFrame = 0.0f;
                statStart = now;
                statFrames = 0;
                statDropped = 0;
                statTicks = 0;
            }
        }
    }
    // the window is closed: leave now. The game's threads are still running, and tearing down globals here (the
    // audio object, which logs through a logger already gone) crashed on the way out; a launcher would report
    // that as a crash. Settings are saved as they change; the window's own state (fullscreen, size, position) is
    // saved by libultraship only in that teardown, so it is written here.
    window->SaveWindowToConfig();
    config->Save();
    std::fprintf(stderr, "%s\n", kClosedNormally);  // (the next start looks for it: Xg2CheckLastRun)
    std::fflush(nullptr);
    std::quick_exit(0);
}
