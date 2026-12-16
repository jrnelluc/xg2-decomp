// port/src/menu.cpp: the options menu, libultraship's overlay "menu" window (Gui::SetMenu). Escape, F1 or the
// gamepad's View/Back button opens and closes it (B closes it too); while it is open the gamepad and keyboard
// drive the menu, not the game. Its look is port/src/ui (PortUi): pages down the side (LB / RB change page), rows
// of settings, and at the bottom what the setting under the cursor does.
//
// Settings are console variables (saved in xg2.cfg.json). There are no presets: every option marks its N64
// choice "(original)" and anything else is an enhancement.

#include <ship/core/Context.h>
#include <ship/controller/controldeck/ControlDeck.h>
#include <ship/window/Window.h>
#include <ship/window/gui/Gui.h>
#include <ship/window/gui/GuiWindow.h>
#include <ship/config/ConsoleVariable.h>
#include <ship/config/Config.h>
#include <ship/controller/controldevice/controller/Controller.h>
#include <ship/controller/controldevice/controller/mapping/factories/AxisDirectionMappingFactory.h>
#include <ship/controller/controldevice/controller/mapping/factories/ButtonMappingFactory.h>
#include <ship/window/gui/IconsFontAwesome4.h>
#include <libultraship/libultra/controller.h>
#include <imgui.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_misc.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "menu.h"
#include "p32.h"
#include "pcmusic.h"
#include "pcsfx.h"
#include "version.h"
#include "ui/portui.h"

// libultraship (our patch, Gui.cpp): called before each ImGui frame takes in its input
extern void (*gShipGuiBeforeNewFrame)();

extern "C" int xg2_start_new_instance(void);  // port/src/crash.cpp
extern "C" int xg2_test_mode(void);           // port/src/testmode.cpp: a replay test is running or recording
extern "C" unsigned char D_80182EA8[];        // the game's state (its mode at 0x16D8; the volumes, below)
extern "C" unsigned char D_800E4448[];        // the vehicle select's four player slots (120 bytes each)
extern "C" unsigned char D_80184640[];        // the copy of it the game's options screen edits and saves
extern "C" unsigned char D_80092B8C[];        // the game's cheats: the ones entered (the Cheats page, below),
extern "C" unsigned char D_80092B88[];        // the ones in force,
extern "C" unsigned char D_80092B80[];        // and its "cheats off" flag (its demo races)
extern "C" int xg2_race_starts(int* mode);    // port/src/testmode.cpp: races loaded so far, and the last one's mode
extern "C" int xg2_race_ends(void);           // and races ended so far
extern "C" void func_8005CF84(int);          // the game's sound-effects volume now
extern "C" void func_8005C8D4(int);          // its music volume now
extern "C" void func_8005CF9C(int);          // its speech volume now
extern "C" const unsigned char xg2_ui_font[];  // Roboto Medium (made by port/CMakeLists.txt)
extern "C" const unsigned int xg2_ui_font_size;

namespace {

// libultraship's own settings (port/libultraship/cmake/cvars.cmake)
constexpr const char* kVsync = "gVsyncEnabled";
constexpr const char* kInternalRes = "gInternalResolution";
constexpr const char* kMsaa = "gMSAAValue";
constexpr const char* kTextureFilter = "gTextureFilter";
constexpr const char* kControlNav = "gControlNav";
#ifndef CVAR_PREFIX_CONTROLLERS
#define CVAR_PREFIX_CONTROLLERS "gControllers"  // the controllers' settings (port/libultraship/cmake/cvars.cmake)
#endif
#define kAdvRes "gAdvancedResolution"  // a prefix: kAdvRes ".Enabled" etc.
// ours
constexpr const char* kFrameRate = "gXg2.FrameRate";  // 30: original, 0: match the display, else that rate
constexpr const char* kStats = "gXg2.ShowStats";
constexpr const char* kHudEdges = "gXg2.HudEdges";
constexpr const char* kHudHidden = "gXg2.HudHidden";  // 1: races without the HUD (xg2_hud_hidden, at the end)
static int sHudHidden = 0;  // kHudHidden as the game's HUD drawing reads it; set every frame (Draw)
constexpr const char* kNoWrongWay = "gXg2.NoWrongWay";  // 1: no WRONG WAY sign (xg2_wrong_way_hidden, at the end)
static int sNoWrongWay = 0;  // kNoWrongWay as the game's drawing reads it; set every frame (Draw)
constexpr const char* kNoLod = "gXg2.NoLod";  // 1: Advanced > Disable LOD (xg2_no_lod, at the end)
static int sNoLod = 0;  // kNoLod as the game's drawing reads it; set every frame (Draw)
// Advanced > Race Camera: 0 Original (the N64's), 1 SkylineDrop (xg2_improved_camera, at the end; it replaced
// "Modern", 12-12), 2 Custom (the player's own slider values). Original by default (user, 12-12: "if I really
// like it ... I'll say we should make it default"). Like Picture Style: the sliders always show the chosen
// style's values, and changing one makes them Custom (user, 12-12)
constexpr const char* kCamera = "gXg2.Camera";
constexpr int kCameraDefault = 0;
constexpr int kCameraCustom = 2;
static int sImprovedCamera = kCameraDefault;  // kCamera != 0 as the game's camera reads it; set every frame (Draw)
// the three sliders, 0..100: Side Pull, Zoomed-Out Follow, Track Look-Ahead; Custom's values in the cvars
static const struct {
    const char* name;
    const char* cvar;
    const char* tip;
} kCamTunes[] = {
    // (each with Custom's note under about 260 characters: the bottom line shows two lines, 4:3 windows too)
    { "Side Pull", "gXg2.CamSidePull",
      "How quickly the camera gets back behind your bike after a slide, sharp turn or wall hit leaves it off to "
      "one side. 0: it drifts back slowly, as the N64's does. High: it snaps right back. Hills and bumps stay as "
      "smooth." },
    { "Zoomed-Out Follow", "gXg2.CamZoomFollow",
      "How closely the camera keeps up when zoomed out. The N64's falls further behind the further out it is, so "
      "at speed your bike looks small. 0: it trails as the N64's does. High: it holds closer. No change at the "
      "closest zoom." },
    { "Track Look-Ahead", "gXg2.CamLookAhead",
      "How much the camera turns toward where the track goes instead of where your bike points, more when zoomed "
      "out. 100: as the N64's, which can sit off to the side before a bend. 0: always straight along your bike." },
};
// what each Race Camera choice is (the bottom line: the chosen one's, or the one under the cursor in the list)
static const char* const kCamTips[3] = {
    "The N64's own camera: it hangs on a spring behind your bike, so it swings out in slides and turns, and "
    "trails further behind when zoomed out.",
    "Keeps the N64 camera's smooth follow, but doesn't hang off to the side or trail far behind when zoomed out, "
    "and the D-pad zooms out further.",
    "The " XG2_NAME " camera with your own values for the sliders below (the D-pad zooms out further too).",
};
// each style's values: Original (what the N64's camera is, in slider terms), SkylineDrop (as tuned, 12-12)
static const int kCamPresets[2][3] = { { 0, 0, 100 }, { 50, 50, 100 } };
static int sCamTune[3] = { 50, 50, 100 };  // as the game's camera reads them; set every frame (Draw)
// Four more of the N64's look cheats as Graphics options (user, 12-11/12: "cheats that aren't really cheats";
// the rule: what can't help win a race or set a record is an option). Each is the cheat's bit, which the
// game's reads of the cheats in force see through xg2_look_bits (at the end of this file); no cheat word is
// touched, so records and wins are as ever. (Low resolution, FLICK, was a fifth for one build: the user
// tried it, 12-12: "bad and unnecessary for our port, doesn't work well"; whoever wants a coarse picture
// lowers the resolution. It is offered nowhere now, as an option or as a cheat.)
struct LookOption {
    const char* name;
    const char* cvar;
    int bit;
    const char* what;
};
static const LookOption kLookOptions[] = {
    { "Overhead Camera", "gXg2.OverheadCamera", 0x8,
      "The camera sits high above the bike. An N64 cheat, now a feature!" },
    { "Rolling Camera", "gXg2.RollingCamera", 0x10,
      "The view keeps rolling around as you race. An N64 cheat, now a feature!" },
    { "Blocky Textures", "gXg2.BlockyTextures", 0x1,
      "Unsmoothed, blocky textures and half the draw distance. An N64 cheat, now a feature!" },
    { "Grid Look", "gXg2.GridLook", 0x2,
      "Every track surface is drawn with one grid texture, from the next race. An N64 cheat, now a feature!" },
};
static int sLookBits = 0;  // the chosen ones' bits; set every frame (Draw)
// Graphics > Picture style: a deeper, darker picture (the last step of the shaders: interpreter.cpp
// g_xg2_picture_*). Style: 0 original, 1..3 the presets below, 4 custom (the two sliders).
// Depth 0..100 -> the curve's power 1.00..2.00; black 0..100 -> shades under 0..0.15 go to black.
// "N64 on a CRT" (15, 25) is the user's match by eye, 2026-12-11, against their own N64 on a CRT with the
// set's brightness at its middle position, at two spots of the first track (a tunnel and outside); the usual
// figure for a CRT's response against a PC screen's (2.4 / 2.2 = 1.09, depth 10) with no black cut matched
// only while the set's brightness was turned up. The two darker ones are steps on from it, chosen by eye:
// each is at least as dark as the one before on both counts
constexpr const char* kPictureStyle = "gXg2.PictureStyle";
constexpr const char* kPictureDepth = "gXg2.PictureDepth";
constexpr const char* kPictureBlack = "gXg2.PictureBlack";
constexpr const char* kCheatNotice = "gXg2.CheatNotice";  // 1 (default): the message after a race with cheats on
constexpr const char* kCheatProgress = "gXg2.CheatProgress";  // 1: records and wins count with cheats on (0: N64)
// kCheatProgress as the game's code reads it (xg2_cheats_entered, at the end of this file); set every frame
static int sCheatProgress = 0;
// SkylineDrop's own cheats (the user's design, 12-12: docs/PLAN.md, "Our own cheats"). Not saved, as the N64's
// aren't: a new start has them off. The game reads them through xg2_refill_count / xg2_refill_weapon
// (src/overlay_2/80100A04.c, the fire button with an empty weapon slot) and xg2_pickup_mix
// (src/overlay_2/800EB0E8.c, a pickup set up as a race loads), at the end of this file
static int sRefillMode = 0;       // Weapon refill: 0 off, 1 regular weapons, 2 everything, 3 power only, 4 one weapon
static int sRefillItem = 0;       // "One weapon": its index in kSdItems
static int sPickupMix = 0;        // Pickup mix: 0 off, 1 Overkill, 2 Tripwire, 3 Chaos
static int sPickupMixLoaded = 0;  // the mix the race in progress was loaded with (Pickup mix counts from a load)
// The 20 pickup items: names from the GameFAQs guide (Dessyreqt), the weapon number the game gives for each (the
// largest amount where there are several: mortar 0-3, multiple missile 4-6, homing missile 7-11, rear-fire
// 12-13; 16 is the Wally warp's second portal). group: 0 regular weapons, 1 utility, 2 power. Seen in play or
// certain from the code: multiple 6, homing 11, rear-fire 13, Wally warp 15, proximity mine 17 (six dropped on
// the track), invulnerability 21, invisibility 28. The rest are read from the code and still to be seen ("?"
// on the page until then)
struct SdItem {
    const char* name;
    int16_t id;
    int group;
};
static const SdItem kSdItems[] = {
    // (weapon numbers: 80111590's switch; each checked in play by the user with One weapon, 12-12)
    { "Homing Missile", 11, 0 },  { "Multiple Missile", 6, 0 },  { "Rear-Fire Rocket", 13, 0 },
    { "Mortar", 3, 0 },           { "Ion Sidecannon", 19, 0 },   { "Rear Maxibolt", 25, 0 },
    { "Proximity Mine", 18, 0 },  { "Laser Mine", 24, 0 },       { "Magnetic Mine", 29, 0 },
    { "Invulnerability", 21, 1 }, { "Invisibility", 28, 1 },     { "Power Shield", 14, 1 },
    { "Smoke Exhaust", 22, 1 },   { "Flame Exhaust", 20, 1 },    { "Phosphor Flare", 27, 1 },
    { "Static Pulse", 17, 1 },    { "Head Lamp", 26, 1 },        { "Leader Missile", 23, 2 },
    { "Rail Gun", 30, 2 },        { "Wally Warp", 15, 2 },
};
constexpr int kSdItemCount = (int)(sizeof kSdItems / sizeof kSdItems[0]);
static_assert(kSdItemCount == 20, "the 20 pickup items");
// Tripwire's three: the mines
static bool SdMine(int i) {
    return i == 6 || i == 7 || i == 8;
}
// the weapon numbers a Weapon refill choice gives from (ids: room for 20); their count
static int SdRefillSet(int mode, int item, int16_t* ids) {
    int n = 0;
    for (int i = 0; i < kSdItemCount; i++) {
        const SdItem& s = kSdItems[i];
        if ((mode == 1 && s.group == 0) || mode == 2 || (mode == 3 && s.group == 2) || (mode == 4 && i == item)) {
            ids[n++] = s.id;
        }
    }
    return n;
}
// the same for a Pickup mix choice
static int SdMixSet(int mix, int16_t* ids) {
    int n = 0;
    for (int i = 0; i < kSdItemCount; i++) {
        if ((mix == 1 && kSdItems[i].group == 2) || (mix == 2 && SdMine(i)) || mix == 3) ids[n++] = kSdItems[i].id;
    }
    return n;
}
constexpr int kPictureCustom = 4;
constexpr int kPicturePresets[kPictureCustom][2] = { { 0, 0 }, { 15, 25 }, { 30, 30 }, { 50, 40 } };

constexpr const char* kMenuSeen = "gXg2.MenuSeen";  // 1 once the menu has been opened (no start-up hint after)
constexpr int32_t kMenuInputBlock = 0x58473201;          // ours, for ControlDeck::BlockGameInput

class Xg2Menu : public Ship::GuiWindow {
  public:
    Xg2Menu(std::shared_ptr<Ship::ConsoleVariable> cvars, std::shared_ptr<Ship::Window> window,
            std::shared_ptr<Ship::ControlDeck> deck)
        : GuiWindow(cvars, window, "gXg2.MenuOpen", false, XG2_NAME " Options", ImVec2(-1, -1),
                    PortUi::kScreenFlags),
          mCvars(std::move(cvars)), mWindow(std::move(window)), mDeck(std::move(deck)) {
    }

  public:
    // ImGui's SetNextWindow* apply to whichever window begins next, so they go right before our own Begin
    // (in Draw), never in UpdateElement: a hidden window would hand them to the next one, e.g. the game view
    // Race Camera's style (0..2, *cam) and its three slider values: a style's own, or Custom's from the cvars
    // (SkylineDrop's until the player has set any)
    void CamValues(int vals[3], int* cam) {
        *cam = (std::clamp)(mCvars->GetInteger(kCamera, kCameraDefault), 0, kCameraCustom);
        for (int i = 0; i < 3; i++) {
            vals[i] = *cam == kCameraCustom ? (std::clamp)(mCvars->GetInteger(kCamTunes[i].cvar, kCamPresets[1][i]), 0, 100)
                                            : kCamPresets[*cam][i];
        }
    }

    void Draw() override {
        sHudHidden = mCvars->GetInteger(kHudHidden, 0) != 0;
        sNoWrongWay = mCvars->GetInteger(kNoWrongWay, 0) != 0;
        CamValues(sCamTune, &sImprovedCamera);
        sImprovedCamera = sImprovedCamera != 0;
        sNoLod = mCvars->GetInteger(kNoLod, 0) != 0;
        int look = 0;
        for (const LookOption& o : kLookOptions) {
            if (mCvars->GetInteger(o.cvar, 0) != 0) look |= o.bit;
        }
        sLookBits = look;
        CheatWatch();
        MusicControls();
        MouseCursor();
        if (!IsVisible() && mListen != kNotListening) {
            // Esc or View while the Buttons page waits for a key: libultraship closed the menu (Gui::DrawMenu,
            // just before this); it cancels the wait instead, and the menu stays open
            ToggleVisibility();
            mWindow->GetMouseStateManager()->UpdateMouseCapture();
            if (mListen != kSettling) StopListening(false);
        }
        if (!IsVisible() && mPickPlayer >= 0) {  // the same while Assign waits (View: that controller is the one)
            ToggleVisibility();
            mWindow->GetMouseStateManager()->UpdateMouseCapture();
            TakeInput();
            CancelPick();
        }
        if (!IsVisible()) {
            if (mWasVisible) Closed();
            mWasVisible = false;
            return;
        }
        if (!mWasVisible) {
            ImGui::SetNextWindowFocus();  // the gamepad and keyboard cursor goes to it
            mWasVisible = true;
            Opened();
        }
        PortUi::BeginScreen(0.0f, 0.0f);  // the whole window (easier to read on a TV)
        GuiWindow::Draw();
        PortUi::EndScreen();
    }

  protected:
    void UpdateElement() override {
    }

    void DrawElement() override {
        static const char* const kPages[] = { "Graphics", "Audio", "Controls", "Saves", "Cheats", "Advanced" };
        constexpr int kPageCount = 6;
        constexpr int kControlsPage = 2;
        UpdateListening();
        UpdatePick();
        mSlotHot = false;
        PortUi::Header("Options", XG2_NAME "   \xC2\xB7   Version " XG2_VERSION);
        if (PortUi::BeginSidebar(10.0f)) {
            for (int i = 0; i < kPageCount; i++) {
                if (PortUi::SidebarItem(kPages[i], mPage == i)) mPage = i;
                // Cheats: how many are on, in a pill at the item's right, on every page (user, 12-11: a reminder
                // that they are on; a count rather than orange text, which here means "the page you are on")
                if (const int n = i == 4 ? CheatCount() : 0; n > 0) {
                    char text[16];
                    std::snprintf(text, sizeof text, "%d on", n);
                    ImGui::PushFont(PortUi::Font(15));
                    const ImVec2 size = ImGui::CalcTextSize(text);
                    const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
                    const float h = size.y + Em(0.2f), w = size.x + Em(0.9f);
                    const ImVec2 p(hi.x - Em(0.6f) - w, (lo.y + hi.y - h) * 0.5f);
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(ImGuiCol_CheckMark), h * 0.5f);
                    dl->AddText(ImVec2(p.x + (w - size.x) * 0.5f, p.y + (h - size.y) * 0.5f),
                                ImGui::GetColorU32(ImVec4(0.06f, 0.07f, 0.09f, 1.0f)), text);
                    ImGui::PopFont();
                }
            }
            PortUi::SidebarBottom(2);
            if (PortUi::SidebarItem("Resume", false, false)) Close();
            Tip("Back to the game (B, Esc, F1 or View also close the menu).");
            // quits at once: no "are you sure?" (the user's choice)
            if (PortUi::SidebarItem("Quit Game", false, false)) mWindow->Close();
        }
        PortUi::EndSidebar();
        if (mListen == kNotListening && mPickPlayer < 0) PortUi::PageKeys(&mPage, kPageCount);
        if (mPage != kControlsPage && (mListen == kWaitRelease || mListen == kListening)) StopListening(false);
        if (mPage != (mPickPlayer >= kPickMusic ? 1 : kControlsPage)) CancelPick();  // (1: Audio, the music controls)
        if (PortUi::BeginBody(mPage)) {
            switch (mPage) {
                case 0: DrawGraphics(); break;
                case 1: DrawAudio(); break;
                case kControlsPage: DrawControls(); break;
                case 3: DrawSaves(); break;
                case 4: DrawCheats(); break;
                default: DrawAdvanced(); break;
            }
        }
        PortUi::EndBody();
        // (on a keybind slot: how to change and empty it)
        PortUi::Footer("Choices marked (Original) are how the game is on the N64; anything else is an enhancement.",
                       mSlotHot ? "A  Change        X  Clear        LB / RB  Page        B  Back"
                                : "LB / RB  Page        A  Choose        B  Back",
                       mSlotHot ? "Enter or Click  Change        Delete or Right-Click  Clear        Esc / F1  Close"
                                : "Arrow Keys and Enter, or the Mouse        Esc / F1  Close");
        if (mListen == kNotListening && mPickPlayer < 0 && PortUi::BackPressed()) Close();
    }

  private:
    // the menu is open: the keyboard drives it too (arrows, Enter), and the game gets no input until it closes
    void Opened() {
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        if (mDeck) mDeck->BlockGameInput(kMenuInputBlock);
        if (!mCvars->GetInteger(kMenuSeen, 0)) {
            mCvars->SetInteger(kMenuSeen, 1);
            Save();
        }
    }
    void Closed() {
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
        if (mDeck) mDeck->UnblockGameInput(kMenuInputBlock);
    }
    // closed from the menu itself (B, Resume): as libultraship does for its own keys (Gui::DrawMenu)
    void Close() {
        if (!IsVisible()) return;
        if (mListen != kNotListening) {  // (Resume clicked while the Buttons page waited for a key)
            if (mListen != kSettling) StopListening(false);
            FinishListening();
        }
        ToggleVisibility();
        mWindow->GetGui()->BlockGamepadNavigation();  // the gamepad drives the game again
        mWindow->GetMouseStateManager()->UpdateMouseCapture();
    }

    void Save() {
        mWindow->GetGui()->SaveConsoleVariablesNextFrame();
    }

    // The mouse pointer (user, 12-11: it stayed in the middle of the screen when they went from the mouse to a
    // controller). Shown while the mouse is in use; hidden 2 s (real time) after it last moved, and at once when a
    // controller is used. libultraship's own timer is turned off: it counted frames against the target frame rate
    // (3 s x the target fps: far longer when uncapped), and on the SDL window (OpenGL, Linux) ImGui shows the
    // pointer again every frame, so it could not hide it there; ImGui is told not to touch it while it is hidden.
    void MouseCursor() {
        const double now = ImGui::GetTime();
        ImGuiIO& io = ImGui::GetIO();
        if (!mCursorInit) {
            mCursorInit = true;
            mWindow->GetMouseStateManager()->SetForceCursorVisibility(true);  // (its timer does nothing then)
            mCursorMoveAt = now;
        }
        const bool mouse = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f || io.MouseWheel != 0.0f ||
                           io.MouseWheelH != 0.0f || ImGui::IsAnyMouseDown();
        bool back = false;
        if (mouse) {
            mCursorMoveAt = now;
            mCursorPad = false;
        } else if (Xg2GamepadHeld(&back)) {
            mCursorPad = true;
        }
        const bool show = !mCursorPad && now - mCursorMoveAt < 2.0;
        // opening or closing the menu shows the pointer (libultraship's mouse capture): set it again then
        const bool menu = IsVisible();
        if (show != mCursorShown || menu != mCursorMenu) {
            mWindow->SetCursorVisibility(show);
            if (show) {
                io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
            } else {
                io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
            }
            mCursorShown = show;
            mCursorMenu = menu;
        }
    }

    // Layout (PortUi): a two-column table per page, the setting's name on the left and its control on the
    // right, all lined up; a short grey hint can go under a control (wrapped, so nothing runs off the panel).
    // Sizes are in ems (the text's height), so the menu is the same size on the screen at any resolution.
    static constexpr float kCtrlEm = 14.0f;  // a control's width
    static float Em(float n) {
        return PortUi::W(n);
    }
    static bool BeginRows(const char* id) {
        return PortUi::BeginRows(id, 11.0f);
    }
    static void Row(const char* label) {  // starts a row: the name, then the control's cell
        PortUi::Row(label, kCtrlEm);
    }
    static void Tip(const char* text) {  // what the control just drawn does (shown at the bottom)
        PortUi::Describe(text);
    }
    static void Hint(const char* text) {  // small grey text, wrapped to the space it has
        PortUi::Hint(text);
    }
    static void Section(const char* title) {  // a heading row across both columns
        PortUi::Section(title);
    }

    void DrawGraphics() {
        if (BeginRows("##graphics")) {
            Section("Display");
            Row("Window Mode");
            int fullscreen = mWindow->IsFullscreen() ? 1 : 0;
            static const char* kModes[] = { "Windowed", "Fullscreen" };
            if (ImGui::Combo("##windowmode", &fullscreen, kModes, 2)) {
                mWindow->SetFullscreen(fullscreen != 0);
            }
            Tip("F11 or Alt+Enter also switches.");
            // (the renderer here since 12-12, from the page's bottom: user, "a weird spot")
            DrawRenderer();
            Row("VSync");
            bool vsync = mCvars->GetInteger(kVsync, 1) != 0;
            if (ImGui::Checkbox("##vsync", &vsync)) {
                mCvars->SetInteger(kVsync, vsync);
                Save();
            }
            DrawFrameRate();
            Section("Picture");
            DrawAspect();
            DrawResolution();
            Row("Anti-Aliasing (MSAA)");
            static const int kMsaaValues[] = { 1, 2, 4, 8 };
            static const char* kMsaaNames[] = { "Off (Original)", "2x", "4x", "8x" };
            int msaa = mCvars->GetInteger(kMsaa, 1), idx = 0;
            for (int i = 0; i < 4; i++) {
                if (kMsaaValues[i] == msaa) idx = i;
            }
            if (ImGui::Combo("##msaa", &idx, kMsaaNames, 4)) {
                mCvars->SetInteger(kMsaa, kMsaaValues[idx]);
                Save();
            }
            Row("Texture Filtering");
            static const char* kFilters[] = { "Three-Point (Original)", "Bilinear", "Nearest" };
            int filter = mCvars->GetInteger(kTextureFilter, 0);
            if (ImGui::Combo("##filter", &filter, kFilters, 3)) {
                mCvars->SetInteger(kTextureFilter, filter);
                Save();
            }
            DrawPictureStyle();
            ImGui::EndTable();
        }
        DrawRendererPopup();
    }
    // Graphics holds the PC's display settings only; what changes the game from the N64 (draw distance, detail,
    // the HUD options, the cheat looks) is on Advanced (user, 12-12, after comparing Ship of Harkinian's and
    // SpaghettiKart's menus: both keep those in an Enhancements menu apart from Graphics)
    void DrawDistance() {
        Row("Draw Distance");
        static const char* kDist[] = { "Normal (Original)", "1.5x", "2x", "3x", "4x", "5x", "Max" };
        int dist = mCvars->GetInteger("gXg2.DrawDistance", 0);
        dist = dist < 0 ? 0 : dist > 6 ? 6 : dist;
        if (ImGui::Combo("##distance", &dist, kDist, 7)) {
            mCvars->SetInteger("gXg2.DrawDistance", dist);
            Save();
        }
        Tip("The fog moves back with it.");
    }
    // Detail by distance off (user, 12-12): the N64 draws bikes and one kind of track object with simpler models
    // further away, and in split screen never with the full one. Only which model is drawn changes
    // (src/funcs/8006C128.c, src/overlay_2/800FF198.c ask xg2_no_lod, at the end)
    void DrawNoLod() {
        Row("Disable LOD");
        bool on = mCvars->GetInteger(kNoLod, 0) != 0;
        if (ImGui::Checkbox("##nolod", &on)) {
            mCvars->SetInteger(kNoLod, on);
            Save();
        }
        Tip("Full detail at any distance: bikes and track objects always use their best model. The N64 swaps in "
            "simpler ones further away, and in split screen even up close.");
    }
    // one of the N64 cheat looks that are options (kLookOptions)
    void LookRow(int i) {
        const LookOption& o = kLookOptions[i];
        Row(o.name);
        bool on = mCvars->GetInteger(o.cvar, 0) != 0;
        ImGui::PushID(o.cvar);
        if (ImGui::Checkbox("##look", &on)) {
            mCvars->SetInteger(o.cvar, on);
            Save();
        }
        ImGui::PopID();
        Tip(o.what);
    }

    // Graphics > Picture style (the user's design, 2026-12-11): a dropdown like the other choices (12-14: the
    // left/right box was hard to change on a controller), and under it the two values, always shown: a preset's
    // own, or with "Custom" the player's. Moving a slider while a preset is on makes those values the player's
    // and switches to "Custom". Seen at once behind the menu; saved when a style is chosen or a slider is let go
    void DrawPictureStyle() {
        Row("Picture Style");
        static const char* kStyles[] = { "Original", "N64 on a CRT", "Night", "Midnight", "Custom" };
        int style = (std::clamp)(mCvars->GetInteger(kPictureStyle, 0), 0, kPictureCustom);
        if (ImGui::BeginCombo("##picturestyle", kStyles[style])) {
            for (int i = 0; i <= kPictureCustom; i++) {
                if (ImGui::Selectable(kStyles[i], i == style) && i != style) {
                    style = i;
                    mCvars->SetInteger(kPictureStyle, style);
                    Save();
                }
                if (i == style) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        Tip("Darker surroundings, as on a CRT: dark and middle tones get deeper, white and the lights stay bright.");
        static const struct {
            const char* name;
            const char* cvar;
            const char* id;
            const char* tip;
        } kSliders[] = {
            { "Depth", kPictureDepth, "##picdepth", "How much deeper the dark and middle tones get." },
            { "Black Level", kPictureBlack, "##picblack", "How much of the darkest shading sinks to black." },
        };
        int vals[2];
        for (int i = 0; i < 2; i++) {
            vals[i] = style == kPictureCustom
                          ? (std::clamp)(mCvars->GetInteger(kSliders[i].cvar, kPicturePresets[1][i]), 0, 100)
                          : kPicturePresets[style][i];
        }
        for (int i = 0; i < 2; i++) {
            Row(kSliders[i].name);
            int v = vals[i];
            ImGui::SetNextItemWidth(Em(kCtrlEm));
            if (ImGui::SliderInt(kSliders[i].id, &v, 0, 100, "%d")) {
                vals[i] = (std::clamp)(v, 0, 100);
                mCvars->SetInteger(kPictureDepth, vals[0]);
                mCvars->SetInteger(kPictureBlack, vals[1]);
                if (style != kPictureCustom) {  // a preset's values were changed: they are the player's now
                    style = kPictureCustom;
                    mCvars->SetInteger(kPictureStyle, style);
                }
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) Save();
            Tip(style == kPictureCustom ? kSliders[i].tip : "Changing it switches the style to Custom.");
        }
    }

    // the game always runs at its original pace; above 30, frames in between are drawn smoothly
    // the choices: the original 30, the common display rates up to this display's (and the one chosen, if
    // it was picked on a faster display), match the display, or any number
    void DrawFrameRate() {
        const int fr = mCvars->GetInteger(kFrameRate, 30);
        const int hz = (int)mWindow->GetCurrentRefreshRate();
        static const int kRates[] = { 60, 120, 144, 165, 240, 360, 480, 540 };
        constexpr int kMatch = 0, kCustom = -1;
        std::vector<int> values = { 30 };
        for (int r : kRates) {
            if (r <= hz + 2 || r == fr) values.push_back(r);
        }
        values.push_back(kMatch);
        values.push_back(kCustom);
        std::vector<std::string> names;
        int mode = (int)values.size() - 1;  // custom, unless it is one of the others
        for (size_t i = 0; i < values.size(); i++) {
            const int v = values[i];
            names.push_back(v == 30       ? "30 (Original)"
                            : v == kMatch ? "Match Display (" + std::to_string(hz) + ")"
                            : v == kCustom ? "Custom"
                                           : std::to_string(v));
            if (v == fr && v != kCustom && !mCustom) mode = (int)i;
        }
        Row("Frame Rate");
        if (ImGui::BeginCombo("##framerate", names[mode].c_str())) {
            for (size_t i = 0; i < values.size(); i++) {
                if (ImGui::Selectable(names[i].c_str(), (int)i == mode)) {
                    mode = (int)i;
                    mCustom = values[i] == kCustom;
                    if (!mCustom) {
                        mCvars->SetInteger(kFrameRate, values[i]);
                    } else if (fr < 31) {
                        mCvars->SetInteger(kFrameRate, hz > 30 ? hz : 60);
                    }
                    Save();
                }
                if ((int)i == mode) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        if (values[mode] == kCustom) {
            Row("Frames per Second");
            int v = fr < 31 ? 60 : fr;
            if (ImGui::InputInt("##fps", &v, 1, 10)) {
                mCvars->SetInteger(kFrameRate, (std::max)(31, (std::min)(1000, v)));
                Save();
            }
        }
    }

    // DirectX 11 or OpenGL: libultraship picks it from the config at start-up (Window.Backend.Id), so a change
    // applies after a restart
    void DrawRenderer() {
        auto config = GetContext() ? GetContext()->GetChildren().GetFirst<Ship::Config>() : nullptr;
        auto avail = mWindow->GetAvailableWindowBackends();
        if (!config || !avail || avail->size() < 2) return;
        auto name = [](int32_t id) { return id == 1 ? "DirectX 11 (Default)" : id == 2 ? "OpenGL" : "Other"; };
        const int32_t running = mWindow->GetWindowBackend();
        int32_t chosen = config->GetInt("Window.Backend.Id", running);
        if (!mWindow->IsAvailableWindowBackend(chosen)) chosen = running;
        Row("Renderer");
        if (ImGui::BeginCombo("##renderer", name(chosen))) {
            for (int32_t id : *avail) {
                if (ImGui::Selectable(name(id), id == chosen) && id != chosen) {
                    config->SetInt("Window.Backend.Id", id);
                    config->SetString("Window.Backend.Name", id == 1 ? "DirectX 11" : "OpenGL");
                    config->Save();
                    if (id != running) mAskRenderer = true;
                }
                if (id == chosen) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        if (chosen != running) {
            ImGui::TextWrapped("%s is used after a restart.", name(chosen));
            if (ImGui::Button("Restart Now##renderer")) Restart();
        } else {
            Tip("Try OpenGL if DirectX 11 gives you trouble.");
        }
    }
    void DrawRendererPopup() {
        if (mAskRenderer) {
            ImGui::OpenPopup("Restart for the Renderer?");
            mAskRenderer = false;
        }
        if (ImGui::BeginPopupModal("Restart for the Renderer?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("The renderer changes when the game restarts.");
            ImGui::Spacing();
            if (ImGui::Button("Restart Now", ImVec2(Em(6), 0))) {
                ImGui::CloseCurrentPopup();
                Restart();
            }
            ImGui::SameLine();
            if (ImGui::Button("Later", ImVec2(Em(6), 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

    // Picture size and shape go through libultraship: its resolution multiplier (the picture as a share of the
    // window) and its "advanced resolution" (a fixed number of lines, the width following the aspect, and/or a
    // fixed aspect, centred in the window with bars at the sides or top and bottom). The 3D keeps its proportions
    // and a wider picture shows more to the sides; the HUD and 2D stay in the 4:3 middle unless "Race HUD at the
    // edges" is on.
    //   Internal resolution: Match window (multiplier 1), a preset or custom number of lines, or a scale of the window.
    //   Aspect: fill the window, a preset, or a custom W:H.
    static constexpr int kResLines[] = { 240, 480, 720, 1080, 1440, 2160 };
    static constexpr int kResPresets = 6;
    static constexpr float kRatio[][2] = { { 4, 3 }, { 16, 9 }, { 16, 10 }, { 21, 9 }, { 32, 9 } };
    static constexpr int kRatios = 5;
    // the renderer's limits (Fast3dGui::ApplyResolutionChanges)
    static constexpr int kMinW = 320, kMinH = 240, kMaxW = 8096, kMaxH = 4320;

    int CurrentLines() {  // 0: not a fixed number of lines
        if (!mCvars->GetInteger(kAdvRes ".Enabled", 0) || !mCvars->GetInteger(kAdvRes ".VerticalResolutionToggle", 0))
            return 0;
        return mCvars->GetInteger(kAdvRes ".VerticalPixelCount", 480);
    }
    bool AspectFixed() {
        return mCvars->GetInteger(kAdvRes ".Enabled", 0) && mCvars->GetFloat(kAdvRes ".AspectRatioX", 0) > 0.0f &&
               mCvars->GetFloat(kAdvRes ".AspectRatioY", 0) > 0.0f;
    }
    float Scale() {
        return mCvars->GetFloat(kInternalRes, 1.0f);
    }
    // write the three choices: lines (0 = none), aspect (x, y; 0 = fill the window), scale (1 = the window's size)
    void ApplyView(int lines, float ax, float ay, float scale) {
        if (lines != 0) scale = 1.0f;  // a fixed number of lines does not use the scale
        mCvars->SetFloat(kInternalRes, scale);
        mWindow->SetResolutionMultiplier(scale);
        const bool aspect = ax > 0.0f && ay > 0.0f;
        mCvars->SetInteger(kAdvRes ".Enabled", (lines != 0 || aspect) ? 1 : 0);
        mCvars->SetInteger(kAdvRes ".VerticalResolutionToggle", lines != 0 ? 1 : 0);
        if (lines != 0) mCvars->SetInteger(kAdvRes ".VerticalPixelCount", lines);
        mCvars->SetFloat(kAdvRes ".AspectRatioX", aspect ? ax : 0.0f);
        mCvars->SetFloat(kAdvRes ".AspectRatioY", aspect ? ay : 0.0f);
        mCvars->SetInteger(kAdvRes ".PixelPerfectMode", 0);
        mCvars->SetInteger(kAdvRes ".IgnoreAspectCorrection", 0);
        Save();
    }
    void AspectNow(float* ax, float* ay) {
        *ax = AspectFixed() ? mCvars->GetFloat(kAdvRes ".AspectRatioX", 0) : 0.0f;
        *ay = AspectFixed() ? mCvars->GetFloat(kAdvRes ".AspectRatioY", 0) : 0.0f;
    }

    void DrawAspect() {
        float ax, ay;
        AspectNow(&ax, &ay);
        // the choices: Fill window, the presets, Custom
        int idx = 0;
        if (ax > 0.0f) {
            idx = kRatios + 1;  // custom unless it is a preset
            for (int i = 0; i < kRatios; i++) {
                if (std::fabs(ax / ay - kRatio[i][0] / kRatio[i][1]) < 0.001f) idx = i + 1;
            }
        }
        if (mCustomAspect) idx = kRatios + 1;
        static const char* kNames[] = { "Fill Window", "4:3 (Original)", "16:9", "16:10", "21:9", "32:9", "Custom" };
        Row("Aspect Ratio");
        if (ImGui::BeginCombo("##aspect", kNames[idx])) {
            for (int i = 0; i <= kRatios + 1; i++) {
                if (ImGui::Selectable(kNames[i], i == idx)) {
                    mCustomAspect = i == kRatios + 1;
                    if (i == 0) {
                        ApplyView(CurrentLines(), 0, 0, Scale());
                    } else if (i <= kRatios) {
                        ApplyView(CurrentLines(), kRatio[i - 1][0], kRatio[i - 1][1], Scale());
                    } else if (ax <= 0.0f) {  // custom: start from the window's own shape
                        ApplyView(CurrentLines(), (float)WinW(), (float)WinH(), Scale());
                    }
                }
                if (i == idx) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        Tip("Fill window uses the whole screen or window, whatever its shape (ultrawide too). A fixed shape adds "
            "bars where the window is a different shape.");
        if (idx == kRatios + 1) {
            AspectNow(&ax, &ay);
            Row("  Width : Height");
            float v[2] = { ax, ay };
            ImGui::SetNextItemWidth(Em(kCtrlEm));
            if (ImGui::InputFloat2("##aspectxy", v, "%.3g", ImGuiInputTextFlags_EnterReturnsTrue) ||
                ImGui::IsItemDeactivatedAfterEdit()) {
                v[0] = (std::max)(0.1f, (std::min)(100.0f, v[0]));
                v[1] = (std::max)(0.1f, (std::min)(100.0f, v[1]));
                ApplyView(CurrentLines(), v[0], v[1], Scale());
            }
            Tip("Any shape, e.g. 16 : 9, 1.85 : 1 or 3440 : 1440.");
        }
    }
    void DrawResolution() {
        const int lines = CurrentLines();
        const float scale = Scale();
        // the choices: Match window, the presets, Custom height, Scale of window
        const int kCustomH = kResPresets + 1, kScale = kResPresets + 2;
        int idx = 0;
        if (lines != 0) {
            idx = kCustomH;
            for (int i = 0; i < kResPresets; i++) {
                if (kResLines[i] == lines) idx = i + 1;
            }
            if (mCustomLines) idx = kCustomH;
        } else if (std::fabs(scale - 1.0f) > 0.001f || mScaleChosen) {
            idx = kScale;
        }
        // each choice named by the picture it gives (width x height; the width follows the aspect ratio, or the
        // window's shape), so the list changes with them
        std::vector<std::string> names;
        names.push_back("Match Window (" + SizeText(0, 1.0f) + ")");
        for (int i = 0; i < kResPresets; i++) {
            names.push_back(SizeText(kResLines[i], 1.0f) + (kResLines[i] == 240 ? " (Original)" : ""));
        }
        names.push_back("Custom Height");
        names.push_back("Scale of Window");
        const std::string shown =
            idx == kCustomH ? "Custom (" + SizeText(lines, 1.0f) + ")"
            : idx == kScale ? "Scale of Window (" + SizeText(0, scale) + ")"
                            : names[idx];
        Row("Internal Resolution");
        if (ImGui::BeginCombo("##resolution", shown.c_str())) {
            for (int i = 0; i <= kScale; i++) {
                if (ImGui::Selectable(names[i].c_str(), i == idx)) {
                    float ax, ay;
                    AspectNow(&ax, &ay);
                    mCustomLines = i == kCustomH;
                    mScaleChosen = i == kScale;
                    if (i == 0) {
                        ApplyView(0, ax, ay, 1.0f);
                    } else if (i <= kResPresets) {
                        ApplyView(kResLines[i - 1], ax, ay, 1.0f);
                    } else if (i == kCustomH) {
                        ApplyView(lines != 0 ? lines : (std::min)(kMaxH, (std::max)(kMinH, WinH())), ax, ay, 1.0f);
                    } else {
                        ApplyView(0, ax, ay, std::fabs(scale - 1.0f) > 0.001f ? scale : 1.5f);
                    }
                }
                if (i == idx) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        Tip("How many pixels the game draws. Higher than your screen is extra sharp (supersampling); lower is "
            "faster and blockier. The width follows the aspect ratio (or the window's shape).");
        if (idx == kCustomH) {
            Row("  Height (Lines)");
            int v = lines;
            if (ImGui::InputInt("##lines", &v, 10, 100, ImGuiInputTextFlags_EnterReturnsTrue) ||
                ImGui::IsItemDeactivatedAfterEdit()) {
                float ax, ay;
                AspectNow(&ax, &ay);
                ApplyView((std::max)(kMinH, (std::min)(kMaxH, v)), ax, ay, 1.0f);
            }
            Tip("240 to 4320.");
        } else if (idx == kScale) {
            Row("  Scale");
            int pct = (int)std::lround(scale * 100.0f);
            if (ImGui::SliderInt("##scale", &pct, 25, 400, "%d%% of the window")) {
                float ax, ay;
                AspectNow(&ax, &ay);
                ApplyView(0, ax, ay, pct / 100.0f);
            }
            Tip("100% is the window's own size; 200% draws twice as many pixels each way (supersampling).");
        }
    }

    // the picture the game draws, as libultraship works it out (Fast3dGui::UpdateElement / ApplyResolutionChanges):
    // a fixed number of lines (0: none) with the width from the aspect ratio or the window's shape, or the window
    // times the scale, fitted to the aspect ratio if one is set. As "W x H".
    std::string SizeText(int lines, float scale) {
        const int ww = WinW(), wh = WinH();
        float ax, ay;
        AspectNow(&ax, &ay);
        double w = ww * (double)scale, h = wh * (double)scale;
        if (lines != 0) {
            h = lines;
            w = ax > 0.0f ? lines * (double)ax / ay : lines * (double)ww / wh;
        } else if (ax > 0.0f) {
            if ((double)wh / ww < (double)ay / ax) {
                w = h * ax / ay;
            } else {
                h = w * ay / ax;
            }
        }
        const int iw = (std::max)(kMinW, (std::min)(kMaxW, (int)w));
        const int ih = (std::max)(kMinH, (std::min)(kMaxH, (int)h));
        return std::to_string(iw) + " x " + std::to_string(ih);
    }

    int WinW() {
        return (std::max)(1, (int)mWindow->GetWidth());
    }
    int WinH() {
        return (std::max)(1, (int)mWindow->GetHeight());
    }
    // The flashing WRONG WAY sign off (user, 12-12). Only its drawing: the game still works out that the bike
    // faces the wrong way, as ever (src/overlay_2/80109A88.c asks xg2_wrong_way_hidden). Not a cheat.
    void DrawWrongWay() {
        Row("Hide \"Wrong Way\"");
        bool hidden = mCvars->GetInteger(kNoWrongWay, 0) != 0;
        if (ImGui::Checkbox("##nowrongway", &hidden)) {
            mCvars->SetInteger(kNoWrongWay, hidden);
            Save();
        }
        Tip("No WRONG WAY sign when your bike faces back down the track.");
    }
    void DrawHudEdges() {
        Row("Fit HUD to Screen");
        bool edges = mCvars->GetInteger(kHudEdges, 0) != 0;
        if (ImGui::Checkbox("##hudedges", &edges)) {
            mCvars->SetInteger(kHudEdges, edges);
            Save();
        }
        Tip("Original: in the 4:3 middle. Wider pictures show more to the sides; menus and 2D screens stay "
             "in the 4:3 middle.");
    }

    // Races without the HUD (user, 12-11: "a cool thing that shouldn't be counted as a cheat"). The N64 has it
    // as the cheat NOPANEL, and so keeps no records with it. This is the port's own switch, apart from the
    // cheats: the game's HUD drawing asks xg2_hud_hidden (src/funcs/8006D1EC.c), no cheat word is touched,
    // records and wins are as ever. (NOPANEL typed in the game is still the N64's cheat, L+R toggle and all.)
    void DrawHudHidden() {
        Row("Hide Race HUD");
        bool hidden = mCvars->GetInteger(kHudHidden, 0) != 0;
        if (ImGui::Checkbox("##hudhidden", &hidden)) {
            mCvars->SetInteger(kHudHidden, hidden);
            Save();
        }
        Tip("Races without the HUD. An N64 cheat, now a feature!");
    }

    // Audio: the music. The N64's own, or the 1999 PC version's soundtrack played from the player's own copy of
    // that version (port/src/pcmusic.cpp): found in Steam's libraries, or in the folder chosen here.
    static void OnMusicFolder(void*, const char* const* files, int) {  // SDL's dialog thread
        if (files && files[0]) {
            std::lock_guard<std::mutex> lock(sMusicFolderMutex);
            sMusicFolder = files[0];
        }
    }
    static inline std::mutex sMusicFolderMutex;
    static inline std::string sMusicFolder;
    int MusicMode() {  // the choice, if this computer has its tracks (else N64)
        const int mode = mCvars->GetInteger("gXg2.Music", 0);
        return mode >= 1 && mode <= 5 && Xg2PcMusicCount(mode) > 0 ? mode : 0;
    }
    void ApplyMusic() {
        // (the PC tracks' own slider, gXg2.PcMusicVolume, is gone: the game's music volume alone sets them, 12-11)
        Xg2PcMusicSet(MusicMode(), 100);
    }
    // Audio > Music controls (user's design, 12-10): Previous track, Next track and Pause, each on a keyboard key
    // and / or a button of player 1's controller (12-11: only player 1's, so split screen's others can't change
    // it), for use in the game with the menu closed (the menu itself has no buttons for them). They work with
    // every music choice, N64 too (port/src/pcmusic.cpp says how). The keyboard has defaults ([ ] and P: side by
    // side, and nothing of the race's or the menu's); the controller RB and the right stick's click (12-11, below;
    // the Audio page warns when one is also a race action). Kept by name (<cvar>Key: ImGui's
    // name of the key; <cvar>Button: SDL's name of the button; "none": emptied), so they survive a newer ImGui
    // or SDL numbering them differently; a setting that is not there is the default.
    enum { kMusicPrevious, kMusicNext, kMusicPause, kMusicKeys };
    struct MusicKey {
        const char* name;
        const char* cvar;
        ImGuiKey key;  // the default
        int button;    // the default controller button (SDL's number, -1: none)
        const char* what;
    };
    // controller defaults (user, 12-11): RB and the right stick's click are the only buttons a race leaves free
    // that are easy to reach (LB is the rear-view window, X and Y sit beside Fire and Brake, the D-pad is the
    // camera); Previous is keyboard-only to start with
    static const MusicKey* MusicKeys() {
        static const MusicKey k[kMusicKeys] = {
            { "Previous Track", "gXg2.MusicPrevious", ImGuiKey_LeftBracket, -1,
              "Back to the track you heard before this one. With none before it, this track starts again." },
            { "Next Track", "gXg2.MusicNext", ImGuiKey_RightBracket, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
              "On to another track of the chosen music. With N64 and PC, the next race starts with its world's own "
              "track again." },
            { "Pause Music", "gXg2.MusicPause", ImGuiKey_P, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
              "Stops the music; press again and it carries on. The next race starts its music by itself. N64 music "
              "cannot stand still: it goes on unheard." },
        };
        return k;
    }
    static constexpr int kPickMusic = 100;  // mPickPlayer, + which one, while the menu waits for its key (0-3 are
                                            // Assign's players)
    static ImGuiKey KeyNamed(const std::string& name) {
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_GamepadStart; k++) {
            if (name == ImGui::GetKeyName((ImGuiKey)k)) return (ImGuiKey)k;
        }
        return ImGuiKey_None;
    }
    static std::string KeyLabel(ImGuiKey key) {  // as the menu shows it: the sign keys by their sign
        switch (key) {
            case ImGuiKey_LeftBracket: return "[";
            case ImGuiKey_RightBracket: return "]";
            case ImGuiKey_Backslash: return "\\";
            case ImGuiKey_Apostrophe: return "'";
            case ImGuiKey_Comma: return ",";
            case ImGuiKey_Period: return ".";
            case ImGuiKey_Slash: return "/";
            case ImGuiKey_Semicolon: return ";";
            case ImGuiKey_Minus: return "-";
            case ImGuiKey_Equal: return "=";
            case ImGuiKey_GraveAccent: return "`";
            default: return ImGui::GetKeyName(key);
        }
    }
    void LoadMusicKeys() {
        if (mMusicLoaded) return;
        mMusicLoaded = true;
        for (int i = 0; i < kMusicKeys; i++) {
            const std::string cvar = MusicKeys()[i].cvar;
            mMusicKey[i] = KeyNamed(mCvars->GetString((cvar + "Key").c_str(), ImGui::GetKeyName(MusicKeys()[i].key)));
            const int def = MusicKeys()[i].button;
            const std::string defName = def < 0 ? "none" : Xg2GamepadButtonKey(def);
            mMusicButton[i] = Xg2GamepadButtonFromKey(mCvars->GetString((cvar + "Button").c_str(), defName.c_str()));
        }
    }
    void StoreMusicKeys() {
        for (int i = 0; i < kMusicKeys; i++) {
            const std::string cvar = MusicKeys()[i].cvar;
            mCvars->SetString((cvar + "Key").c_str(),
                              mMusicKey[i] == ImGuiKey_None ? "none" : ImGui::GetKeyName(mMusicKey[i]));
            mCvars->SetString((cvar + "Button").c_str(),
                              mMusicButton[i] < 0 ? "none" : Xg2GamepadButtonKey(mMusicButton[i]).c_str());
        }
        Save();
    }
    // a key or a button (the other as it is) for one of them; another that had it lets it go
    void SetMusicKey(int which, ImGuiKey key, int button) {
        for (int i = 0; i < kMusicKeys; i++) {
            if (i != which && key != ImGuiKey_None && mMusicKey[i] == key) mMusicKey[i] = ImGuiKey_None;
            if (i != which && button >= 0 && mMusicButton[i] == button) mMusicButton[i] = -1;
        }
        mMusicKey[which] = key;
        mMusicButton[which] = button;
        StoreMusicKeys();
    }
    void DefaultMusicKeys() {
        for (int i = 0; i < kMusicKeys; i++) {
            mMusicKey[i] = MusicKeys()[i].key;
            mMusicButton[i] = MusicKeys()[i].button;
        }
        StoreMusicKeys();
    }
    std::string MusicKeyText(int which) {
        std::string s = mMusicKey[which] == ImGuiKey_None ? "" : KeyLabel(mMusicKey[which]);
        if (mMusicButton[which] >= 0) s += (s.empty() ? "" : "   or   ") + Xg2GamepadButtonLabel(mMusicButton[which]);
        return s.empty() ? "Not Set" : s;
    }
    void MusicControls() {  // every frame, the menu open or not
        LoadMusicKeys();
        const double now = ImGui::GetTime();
        for (int i = 0; i < kMusicKeys; i++) {
            const bool down = Xg2GamepadButtonHeld(mMusicButton[i]);
            const bool pressed = (mMusicKey[i] != ImGuiKey_None && ImGui::IsKeyPressed(mMusicKey[i], false)) ||
                                 (down && !mMusicDown[i]);
            mMusicDown[i] = down;
            // (not in the menu, where the key or button drives the menu; not in the replay tests)
            if (!pressed || IsVisible() || xg2_test_mode()) continue;
            if (i == kMusicPause) {
                const int paused = Xg2PcMusicPause();
                if (paused < 0) continue;  // (there is no music)
                const std::string track = Xg2PcMusicNow();  // ("": the menus' or arenas' N64 music, which has no name)
                mMusicToast = paused ? std::string("Music Paused")
                              : track.empty() ? std::string("Music On") : "Now Playing:   " + track;
            } else {
                if (!(i == kMusicNext ? Xg2PcMusicNext() : Xg2PcMusicPrevious())) continue;
                mMusicToast = "Now Playing:   " + Xg2PcMusicNow();
            }
            mMusicToastFrom = now;
            mMusicToastFor = 3.5;
        }
        // a race's music has started with a track: its name too (user, 12-10), a little longer
        if (const int starts = Xg2PcMusicStarts(); starts != mMusicStarts) {
            mMusicStarts = starts;
            const std::string track = xg2_test_mode() ? "" : Xg2PcMusicNow();
            // not in the game's own demo races, the ones it runs when left alone (user, 12-11): the game's mode
            // there is 14 (func_800DE4B0 keeps the mode it was called with in D_80182EA8 + 0x16D8)
            int mode = 0;
            std::memcpy(&mode, D_80182EA8 + 0x16D8, 4);
            if (mode == 14) {
                if (!track.empty()) std::fprintf(stderr, "[xg2] music: %s not named on screen (a demo race)\n", track.c_str());
            } else if (!track.empty()) {
                mMusicToast = "Now Playing:   " + track;
                mMusicToastFrom = now;
                mMusicToastFor = 5.0;
            }
        }
        // what it did, or what plays, at the bottom of the screen for a few seconds (in, hold, out)
        const double t = now - mMusicToastFrom;
        // (not under the cheats' message, which has the same place: CheatWatch)
        if (mMusicToastFrom >= 0.0 && t < mMusicToastFor && !IsVisible() && !CheatToastUp(now) &&
            mCvars->GetInteger("gXg2.MusicPopup", 1) != 0) {  // (Options > Audio > Show track name)
            PortUi::Toast("##nowplaying", mMusicToast.c_str(),
                          t < 0.2 ? (float)(t / 0.2) : t < mMusicToastFor - 0.8 ? 1.0f : (float)((mMusicToastFor - t) / 0.8));
        }
    }
    // a row of the Music controls section: the key and / or button it has; choosing it waits for a new one
    void DrawMusicKey(int which) {
        const MusicKey& m = MusicKeys()[which];
        Row(m.name);
        const bool waiting = mPickPlayer == kPickMusic + which && mPick != kSettling;
        std::string text = MusicKeyText(which);
        if (waiting) {
            const double left = kAssignSeconds - (ImGui::GetTime() - mPickSince);
            text = "Press a key or button...  " + std::to_string((int)std::ceil((std::max)(0.0, left)));
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        }
        ImGui::PushID(which);
        if (ImGui::Button((text + "###musickey").c_str(), ImVec2(Em(kCtrlEm), 0))) StartPick(kPickMusic + which);
        ImGui::PopID();
        if (waiting) ImGui::PopStyleColor(2);
        // (the footer says how to change and clear it, as for a keybind)
        if (ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)) mSlotHot = true;
        Tip(m.what);
        const bool clear = (ImGui::IsItemFocused() && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) ||
                                                       ImGui::IsKeyPressed(ImGuiKey_Delete, false) ||
                                                       ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) ||
                           ImGui::IsItemClicked(ImGuiMouseButton_Right);
        if (clear && mPickPlayer < 0 && mListen == kNotListening) SetMusicKey(which, ImGuiKey_None, -1);
        if (const std::string clash = MusicButtonClash(mMusicButton[which]); !clash.empty()) {
            Row("");
            Hint(("Player 1's " + Xg2GamepadButtonLabel(mMusicButton[which]) + " is also " + clash +
                  " in a race: pressing it does both.").c_str());
        }
    }
    // the race action(s) player 1's controller has on that button too ("" for none). libultraship's mapping ids
    // for a controller button end in "-SDLB<SDL's number>" (SDLButtonToButtonMapping, SDLButtonToAxisDirection..)
    std::string MusicButtonClash(int button) {
        if (button < 0 || !mDeck) return "";
        auto c = mDeck->GetControllerByPort((uint8_t)Xg2PortOfPlayer(0));
        if (!c) return "";
        const std::string tail = "-SDLB" + std::to_string(button);
        std::string out;
        const Action* acts = ActionsFor(0);
        for (int i = 0; i < kActionCount; i++) {
            for (auto& [id, m] : MappingsOf(c, acts[i])) {
                if (id.size() < tail.size() || id.compare(id.size() - tail.size(), tail.size(), tail) != 0) continue;
                out += std::string(out.empty() ? "\"" : ", \"") + acts[i].name + "\"";
                break;
            }
        }
        return out;
    }
    // One of the game's three volume settings (user, 12-11: in place of a PC-only music slider). The game keeps
    // them in its state at 0xAFC (sound effects), 0xB00 (music) and 0xB04 (speech), 0 to 0x10000, 0xC000 to
    // start with (func_80066C44); its options screen edits the copy at D_80184640 and saves that on the Controller
    // Pak (func_800DD418). Both are set, and the game's own setter is called so it is heard at once; once the
    // slider is let go they are written into the save too (Xg2PakSaveVolumes), not left for the game's next save.
    bool mVolumeChanged = false;
    void VolumeSlider(const char* name, int offset, void (*apply)(int)) {
        Row(name);
        int v = 0;
        std::memcpy(&v, D_80182EA8 + offset, 4);
        int pct = (int)std::lround(v * 100.0 / 0x10000);
        ImGui::SetNextItemWidth(Em(kCtrlEm));
        ImGui::PushID(offset);
        if (ImGui::SliderInt("##vol", &pct, 0, 100, "%d%%")) {
            v = (std::clamp)(pct, 0, 100) * 0x10000 / 100;
            std::memcpy(D_80182EA8 + offset, &v, 4);
            std::memcpy(D_80184640 + offset, &v, 4);
            apply(v);
            ApplyMusic();  // (the PC tracks follow the game's music volume)
            mVolumeChanged = true;
        }
        ImGui::PopID();
    }
    void SaveVolumesWhenLetGo() {
        if (!mVolumeChanged || ImGui::IsAnyItemActive()) return;
        mVolumeChanged = false;
        int v[3];
        for (int i = 0; i < 3; i++) std::memcpy(&v[i], D_80182EA8 + 0xAFC + 4 * i, 4);
        Xg2PakSaveVolumes(v[0], v[1], v[2]);
    }
    void DrawAudio() {
        {
            std::lock_guard<std::mutex> lock(sMusicFolderMutex);
            if (!sMusicFolder.empty()) {
                mCvars->SetString("gXg2.PcVersionDir", sMusicFolder.c_str());
                Xg2PcMusicFind(sMusicFolder);
                sMusicFolder.clear();
                ApplyMusic();
                Save();
            }
        }
        const int tracks = Xg2PcMusicTracks();
        if (BeginRows("##music")) {
            Section("Volume");
            VolumeSlider("Sound Effects", 0xAFC, func_8005CF84);
            VolumeSlider("Music", 0xB00, func_8005C8D4);
            VolumeSlider("Speech", 0xB04, func_8005CF9C);
            SaveVolumesWhenLetGo();
            Row("");
            Hint("The game's own volume settings, the same as in its options screen. They are saved on the "
                 "Controller Pak with the game's other options as soon as you change them (with no save yet, the "
                 "game's first save keeps them).");
            Section("Music");
            Row("Music");
            // a button each, the chosen one in the accent colour; all but N64 only when their tracks were found
            static const struct { const char* name; const char* what; } kChoices[] = {
                { "N64", "The N64 game's own music." },
                { "PC", "The 1999 PC version's remixed, CD-quality soundtrack: each world has its own track." },
                { "XG1", "Replaces track music with songs from Extreme-G." },
                { "XG3", "Replaces track music with songs from XGIII: Extreme-G Racing." },
                { "XGRA", "Replaces track music with songs from XGRA: Extreme-G Racing Association." },
                { "Jukebox", "A random song from the entire library each race." },
            };
            // under the buttons, for the chosen one (user's wording, 12-10); XG1 on: the same sentence as its tip
            static const char* const kRest = " The arenas, menus and results keep the N64 music.";
            const int music = MusicMode();
            int pick = -1;
            const float third = (kCtrlEm - 1.0f) / 3.0f;
            for (int i = 0; i < 6; i++) {
                if (i == 3) Row("");
                if (i % 3) ImGui::SameLine(0, Em(0.5f));
                const bool can = i == 0 || Xg2PcMusicCount(i) > 0;
                ImGui::BeginDisabled(!can);
                if (PortUi::Choice(kChoices[i].name, music == i, third)) pick = i;
                ImGui::EndDisabled();
                Tip(can ? kChoices[i].what
                        : "Needs the PC version of Extreme-G 2 (sold on Steam): its music is played from your own copy.");
            }
            if (pick >= 0) {
                mCvars->SetInteger("gXg2.Music", pick);
                ApplyMusic();
                Save();
            }
            Row("");
            const std::string chosen = music >= 2 && music <= 5 ? std::string(kChoices[music].what) + kRest : "";
            Hint(tracks == 0 ? "Everything but N64 needs the PC version of Extreme-G 2 (on Steam). It was not found on this "
                               "computer."
                 : music == 0 ? "PC, XG1, XG3, XGRA and Jukebox play music from your own copy of the PC version."
                 : music == 1 ? "The PC version's remixed, CD-quality music tracks, from your own copy of it. The arenas "
                                "and menus keep the N64 music."
                              : chosen.c_str());
            {
                Row("Now Playing");  // (a track, or with N64 chosen in a race its world's tune; else just "N64 Music")
                std::string now = Xg2PcMusicNow();
                if (now.empty()) now = "N64 Music";
                if (Xg2PcMusicPaused()) now += "   (Paused)";
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(now.c_str());
            }
            if (music != 0 && !Xg2PcMusicFullRate()) {
                Row("");
                Hint("Restart the game to hear it at full quality.");
            }
            Row("PC Version");
            if (ImGui::Button("Browse...")) SDL_ShowOpenFolderDialog(OnMusicFolder, this, nullptr, nullptr, false);
            Tip("The folder the PC version is installed in. Steam's libraries are searched by themselves.");
            ImGui::SameLine();
            if (ImGui::Button("Search Again")) {
                Xg2PcMusicFind(mCvars->GetString("gXg2.PcVersionDir", ""));
                ApplyMusic();
            }
            Row("");
            if (tracks) {
                Hint(("Found: PC " + std::to_string(Xg2PcMusicCount(1)) + ", XG1 " + std::to_string(Xg2PcMusicCount(2)) +
                      ", XG3 " + std::to_string(Xg2PcMusicCount(3)) + ", XGRA " + std::to_string(Xg2PcMusicCount(4)) +
                      " tracks in " +
                      std::filesystem::path(Xg2PcMusicDir()).parent_path().parent_path().parent_path().parent_path()
                          .make_preferred().string())
                         .c_str());
            } else {
                Hint("Not found.");
            }
            {  // (with every choice, N64 too: there Next asks the game for another world's tune)
                Section("Music Controls");
                DrawMusicKey(kMusicPrevious);
                DrawMusicKey(kMusicNext);
                DrawMusicKey(kMusicPause);
                Row("Show Track Name");  // (user, 12-10: a box to hide the pop-up; on to start with)
                bool names = mCvars->GetInteger("gXg2.MusicPopup", 1) != 0;
                if (ImGui::Checkbox("##musicpopup", &names)) {
                    mCvars->SetInteger("gXg2.MusicPopup", names);
                    Save();
                }
                Tip("The \"Now playing\" line at the bottom of the screen when a race's music starts and when you "
                    "change or pause it. Off: nothing is shown.");
                Row("");
                if (ImGui::Button("Default Keys")) DefaultMusicKeys();
                Tip("Back to [ for Previous, ] or RB for Next, and P or the right stick's click for Pause.");
                Row("");
                Hint("For use while you race, with this menu closed. Choose a row and press the keyboard key or "
                     "controller button you want for it. In split screen only player 1's controller (and the "
                     "keyboard) changes the music.");
            }
            {  // (user, 12-11: the PC version's sound effects as an experimental option; port/src/pcsfx.cpp)
                Section("Experimental");
                Row("PC Version Sound Effects");
                const bool can = Xg2PcSfxAvailable();
                bool pcSfx = can && mCvars->GetInteger("gXg2.PcSfx", 0) != 0;
                ImGui::BeginDisabled(!can);
                if (ImGui::Checkbox("##pcsfx", &pcSfx)) {
                    mCvars->SetInteger("gXg2.PcSfx", pcSfx);
                    Save();
                    Xg2PcSfxSet(pcSfx);
                }
                ImGui::EndDisabled();
                Tip(can ? "Off (Original): the N64 sound effects. On: the PC version's recordings of the same sounds, "
                          "read from your copy of it, where it has them. The difference is small."
                        : "Needs the PC version of Extreme-G 2 (Steam): its sound files were not found.");
            }
            ImGui::EndTable();
        }
    }

    // Controls: who plays with which keyboard or controller, the keybinds, and the controller's own settings.
    void DrawControls() {
        const auto pads = Xg2Pads();
        const int kp = Xg2KeyboardPlayer();
        if (BeginRows("##players")) {
            Section("Players");
            for (int p = 0; p < 4; p++) DrawPlayer(p, pads, kp);
            ImGui::EndTable();
        }
        if (pads.empty()) Hint("No controllers connected.");
        DrawKeybinds();
        if (BeginRows("##controller")) {
            Section("Controller");
            Row("Rumble Strength");
            int rumble = mCvars->GetInteger("gXg2.Rumble", 100);
            ImGui::SetNextItemWidth(Em(kCtrlEm - 4));
            if (ImGui::SliderInt("##rumble", &rumble, 0, 100, rumble == 0 ? "Off" : "%d%%")) {
                mCvars->SetInteger("gXg2.Rumble", rumble);
                Save();
            }
            ImGui::SameLine();
            if (ImGui::Button("Test")) Xg2RumbleTest();
            Row("Controller Drives This Menu");
            bool nav = mCvars->GetInteger(kControlNav, 1) != 0;
            if (ImGui::Checkbox("##nav", &nav)) {
                mCvars->SetInteger(kControlNav, nav);
                Save();
            }
            Tip("The View/Back button opens and closes it.");
            ImGui::EndTable();
        }
    }

    // Players: a row each with its input, picked from a list of what is connected, or with Assign and then any key
    // or button on the one to use (the usual way to tell two of the same kind apart); Unassign (or "Unassigned" in
    // the list) lets it go. Only player 1 gets a controller by itself. The keyboard is player 1's,
    // with player 1's controller, unless player 2, 3 or 4 takes it. Two controllers with the same name are
    // numbered in the order they were connected. Picking an input another player has swaps the two players'
    // inputs. (input.cpp: how the choices are kept and applied.)
    static constexpr double kAssignSeconds = 5.0;
    static std::string InputCvar(int p, const char* what) {
        return "gXg2.Player" + std::to_string(p + 1) + what;
    }
    void ChooseInput(int p, int pad) {  // (pad -1: the keyboard)
        Xg2ChooseInput(p, pad);
        Save();
    }
    void Unassign(int p) {
        Xg2Unassign(p);
        Save();
    }
    void DrawPlayer(int p, const std::vector<Xg2Pad>& pads, int kp) {
        const Xg2Pad* now = nullptr;  // its controller now
        for (const auto& pad : pads)
            if (pad.player == p) now = &pad;
        // player 1's list has no keyboard: the keyboard plays as player 1 until another player is given it
        std::string preview = "Unassigned";
        if (now) {
            preview = now->label;
        } else if (kp == p && p != 0) {
            preview = "Keyboard";
        } else {  // a controller chosen for this player that isn't connected
            const std::string key = mCvars->GetString(InputCvar(p, "Pad").c_str(), "");
            const std::string name = mCvars->GetString(InputCvar(p, "PadName").c_str(), "");
            const bool here = std::any_of(pads.begin(), pads.end(), [&](const Xg2Pad& d) { return d.key == key; });
            if (key.find('/') != std::string::npos && !here)
                preview = (name.empty() ? std::string("Controller") : name) + " (Not Connected)";
            else if (p == 0 && kp == 0)
                preview = "Keyboard";  // player 1 with no controller plays on the keyboard
        }
        Row(("Player " + std::to_string(p + 1)).c_str());
        const bool assigning = mPickPlayer >= 0 && mPick != kSettling;
        ImGui::BeginDisabled(assigning);
        // the list: wide enough for each name and, at its right, the player who has it now
        const ImGuiStyle& style = ImGui::GetStyle();
        float names = ImGui::CalcTextSize("Keyboard").x;
        for (const auto& pad : pads) names = (std::max)(names, ImGui::CalcTextSize(pad.label.c_str()).x);
        const float listW = names + Em(1.5f) + ImGui::CalcTextSize("Player 4").x + Em(0.4f) +
                            (style.WindowPadding.x + style.FramePadding.x) * 2;
        const float comboW = (std::min)(Em(kCtrlEm), ImGui::GetContentRegionAvail().x);
        ImGui::SetNextWindowSizeConstraints(ImVec2((std::max)(listW, comboW), 0), ImVec2(FLT_MAX, FLT_MAX));
        // something to let go of: a controller (here or remembered), or, for players 2-4, the keyboard
        const bool has = now || (p != 0 && kp == p) ||
                         std::string(mCvars->GetString(InputCvar(p, "Pad").c_str(), "")).find('/') != std::string::npos;
        if (ImGui::BeginCombo(("##input" + std::to_string(p)).c_str(), preview.c_str())) {
            // (player 1 with no controller is on the keyboard, so its entry says that)
            if (ImGui::Selectable(p == 0 ? "Keyboard Only" : "Unassigned", !has)) {
                if (has) Unassign(p);
            }
            if (p != 0) {
                if (ImGui::Selectable("Keyboard", kp == p)) ChooseInput(p, -1);
                OtherPlayer(kp, p);
            }
            for (const auto& pad : pads) {
                ImGui::PushID(pad.id);
                if (ImGui::Selectable(pad.label.c_str(), now == &pad)) ChooseInput(p, pad.id);
                ImGui::PopID();
                OtherPlayer(pad.player, p);
            }
            ImGui::EndCombo();
        }
        Tip(p == 0 ? "Player 1's controller. The keyboard also plays as player 1 unless another player is given it."
                   : "What this player plays with. Choosing one another player has swaps the two.");
        ImGui::SameLine();
        if (ImGui::Button(("Assign##" + std::to_string(p)).c_str(), ImVec2(Em(5), 0))) StartPick(p);
        Tip("Then press any key or button on the keyboard or controller this player will use.");
        ImGui::SameLine();
        ImGui::BeginDisabled(!has);
        if (ImGui::Button(("Unassign##" + std::to_string(p)).c_str(), ImVec2(Em(6), 0))) Unassign(p);
        ImGui::EndDisabled();
        Tip(p == 0 ? "Player 1 lets go of its controller and plays on the keyboard."
                   : "This player lets go of what it plays with.");
        ImGui::EndDisabled();
        if (assigning && mPickPlayer == p) {
            const double left = kAssignSeconds - (ImGui::GetTime() - mPickSince);
            const std::string text = "Press any button on preferred input  " +
                                     std::to_string((int)std::ceil((std::max)(0.0, left)));
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", text.c_str());
        }
    }
    // in the list, after an input another player has: that player's number, dim at the right
    static void OtherPlayer(int player, int self) {
        if (player < 0 || player == self) return;
        const std::string text = "Player " + std::to_string(player + 1);
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        ImGui::GetWindowDrawList()->AddText(ImVec2(b.x - size.x - Em(0.4f), (a.y + b.y - size.y) * 0.5f),
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), text.c_str());
    }

    // Assign: as the keybinds' wait (below), for any key or any gamepad's button
    static ImGuiKey KeyboardKey(bool pressed) {  // a keyboard key down (pressed: newly), or ImGuiKey_None
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_GamepadStart; k++)
            if (pressed ? ImGui::IsKeyPressed((ImGuiKey)k, false) : ImGui::IsKeyDown((ImGuiKey)k)) return (ImGuiKey)k;
        return ImGuiKey_None;
    }
    void StartPick(int p) {
        if (mListen != kNotListening || mPickPlayer >= 0) return;
        ImGuiIO& io = ImGui::GetIO();
        mPickNav = io.ConfigFlags & kNavFlags;
        io.ConfigFlags &= ~kNavFlags;
        mPickPlayer = p;
        mPick = kWaitRelease;
        mPickSince = ImGui::GetTime();
    }
    void CancelPick() {  // (settles: the menu's keys come back once everything is let go)
        if (mPickPlayer < 0 || mPick == kSettling) return;
        mPick = kSettling;
        mPickSettle = ImGui::GetTime();
    }
    // while listening: the input whose key or button was just pressed goes to the player (Esc cancels)
    void TakeInput() {
        if (mPick != kListening) return;
        if (mPickPlayer >= kPickMusic) {  // Audio > Music controls: the key, or the controller's button, itself
            const int which = mPickPlayer - kPickMusic;
            if (const int b = Xg2GamepadButtonDown(); b >= 0) {
                if (!Xg2GamepadButtonIsMenu(b)) SetMusicKey(which, mMusicKey[which], b);
                CancelPick();
            } else if (const ImGuiKey key = KeyboardKey(true); key != ImGuiKey_None) {
                // (not the keys that open the menu or switch full screen)
                if (key != ImGuiKey_Escape && key != ImGuiKey_F1 && key != ImGuiKey_F11) {
                    SetMusicKey(which, key, mMusicButton[which]);
                }
                CancelPick();
            }
            return;
        }
        if (const int id = Xg2PadPressed(); id >= 0) {
            ChooseInput(mPickPlayer, id);
            Xg2PadBuzz(id);  // (the controller says it's the one)
            CancelPick();
        } else if (const ImGuiKey key = KeyboardKey(true); key != ImGuiKey_None) {
            if (key != ImGuiKey_Escape) ChooseInput(mPickPlayer, -1);
            CancelPick();
        }
    }
    void UpdatePick() {
        if (mPickPlayer < 0) return;
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags &= ~kNavFlags;
        bool back = false;
        const bool held = Xg2GamepadHeld(&back) || KeyboardKey(false) != ImGuiKey_None;
        if (mPick != kSettling) {
            PortUi::Announce(mPickPlayer >= kPickMusic
                                 ? "Press the keyboard key or controller button (not a stick or trigger) to use for "
                                   "this. Esc cancels."
                                 : "Press any key or button on the input this player will use. Esc cancels.");
        }
        switch (mPick) {
            case kWaitRelease:  // (the press that chose Assign)
                if (!held && ImGui::GetTime() - mPickSince > 0.15) mPick = kListening;
                else if (ImGui::GetTime() - mPickSince > kAssignSeconds) CancelPick();
                break;
            case kListening:
                if (ImGui::GetTime() - mPickSince > kAssignSeconds) CancelPick();
                else TakeInput();
                break;
            default:  // settling: until it is all let go (so the press doesn't also act on the menu)
                if (!held || ImGui::GetTime() - mPickSettle > 2.0) {
                    io.ConfigFlags = (io.ConfigFlags & ~kNavFlags) | mPickNav;
                    mPickPlayer = -1;
                    mPick = kNotListening;
                }
                break;
        }
    }

    // Keybinds: a player, then every game action, named for what it does in Extreme-G 2 with its N64 button
    // beside it, and the key (for the player who has the keyboard) and the controller button for it. Choosing one
    // waits for the new one; X, Delete or a right-click empties it. A key or button that another action had leaves
    // that action. The bindings are libultraship's mappings on the player's port (Xg2PortOfPlayer: the keyboard's
    // go with it, input.cpp); the N64 stick is libultraship's left stick.
    struct Action {
        const char* name;
        const char* n64;   // the N64 button ("" when the name already says it)
        uint16_t mask;     // the N64 button, or 0 for a direction of the stick:
        int dir;           // Ship::Direction (-1 for a button)
        const char* what;  // for the footer
        const char* group; // a heading before it ("" for none)
    };
    static constexpr int kActionCount = 18;
    // The game's own button layout: each driver profile keeps one (R on the vehicle select, func_800BD958), 11
    // N64 buttons at profile + 0x28, in this order (func_80066A60 fills in the standard one; the screen's names
    // are the game's text 36-48). Which slot each row of kActions below is, or -1 for one the layout can't move
    static constexpr int kSlotOf[kActionCount] = { 0, 4, -1, -1, 1, 5, 6, 7, 8, 10, 9, 2, 3, -1, -1, -1, -1, -1 };
    static constexpr uint16_t kLayoutButtons = 0x8000 | 0x4000 | 0x2000 | 0x20 | 0x10 | 0xF00 | 0xF;  // all but Start
    // a player's layout, or false when there is none to read (no profile chosen yet, or not a layout: then the
    // standard one stands). The vehicle select's slot points at the profile being chosen and edited (0 when none,
    // 800BA608); otherwise the profile the player raced with last, which the race copies it from (D_80182EA8 +
    // 0x16F8, 80052F5C)
    // (name: the profile's name, at profile + 0x15.) The game's profiles are an array of 0x5C bytes at
    // D_80182EA8 + 0xB88: 8 players' (the ones the vehicle select's R screen edits), then the computer racers'
    // (Blight, Kaos, ...), standard layouts the computer never uses. Before a player picks a profile the game
    // points them at a racer's; that counts as none here (so the menu doesn't say "Blight")
    static bool GameLayout(int player, uint16_t out[11], std::string* name = nullptr) {
        if (player < 0 || player > 3) return false;
        uint32_t prof = 0;
        std::memcpy(&prof, D_800E4448 + player * 120, 4);
        if (!prof) std::memcpy(&prof, D_80182EA8 + 0x16F8 + player * 4, 4);
        if (prof < 0x10000) return false;
        const uintptr_t profAddr = (uintptr_t)xg2_p32_decode(prof);
        const uintptr_t first = (uintptr_t)(D_80182EA8 + 0xB88);
        if (profAddr < first || profAddr >= first + 8 * 0x5C || (profAddr - first) % 0x5C) {
            return false;
        }
        if (name) {
            name->clear();
            const char* s = (const char*)profAddr + 0x15;
            for (int i = 0; i < 11 && s[i] >= 0x20 && s[i] < 0x7F; i++) *name += s[i];
        }
        uint16_t seen = 0;
        for (int i = 0; i < 11; i++) {
            int32_t v;
            std::memcpy(&v, (const unsigned char*)profAddr + 0x28 + i * 4, 4);
            // one N64 button each, all different
            if (v <= 0 || (v & (v - 1)) || (v & ~kLayoutButtons) || (seen & v)) return false;
            seen |= (uint16_t)v;
            out[i] = (uint16_t)v;
        }
        return true;
    }
    static const char* N64ButtonName(uint16_t mask) {
        static const std::pair<uint16_t, const char*> kNames[] = {
            { 0x8000, "A" }, { 0x4000, "B" }, { 0x2000, "Z" }, { 0x20, "L" }, { 0x10, "R" },
            { 0x800, "D-Pad Up" }, { 0x400, "D-Pad Down" }, { 0x200, "D-Pad Left" }, { 0x100, "D-Pad Right" },
            { 8, "C Up" }, { 4, "C Down" }, { 2, "C Left" }, { 1, "C Right" },
        };
        for (auto& [m, n] : kNames) {
            if (m == mask) return n;
        }
        return "";
    }
    // the rows as player `player`'s layout has them: each action on the N64 button that does it for that player
    // now, and the two N64 buttons no action has (D-pad left and right in the standard layout) in the last rows
    const Action* ActionsFor(int player) {
        const Action* base = Actions();
        uint16_t lay[11];
        if (!GameLayout(player, lay)) return base;
        Action* out = mActions[player & 3];
        uint16_t used = 0;
        for (int i = 0; i < kActionCount; i++) {
            out[i] = base[i];
            if (kSlotOf[i] >= 0) {
                out[i].mask = lay[kSlotOf[i]];
                out[i].n64 = N64ButtonName(out[i].mask);
                used |= out[i].mask;
            }
        }
        int spare = kActionCount - 2;
        for (uint16_t m = 0x8000; m && spare < kActionCount; m >>= 1) {
            if ((kLayoutButtons & m) && !(used & m)) {
                out[spare].name = N64ButtonName(m);
                out[spare].mask = m;
                out[spare].what = m == 0x200   ? base[kActionCount - 2].what
                                  : m == 0x100 ? base[kActionCount - 1].what
                                               : "No race action in this player's button layout (R on the "
                                                 "bike select changes it).";
                spare++;
            }
        }
        return out;
    }
    Action mActions[4][kActionCount];
    // what each button does in a race: the game's standard layout (as the N64 manual and players' guides give it)
    static const Action* Actions() {
        static const Action kActions[kActionCount] = {
            { "Accelerate", "Z", BTN_Z, -1, "Hold to speed up.", "Driving" },
            { "Brake", "B", BTN_B, -1, "Slows the bike down.", "" },
            { "Steer Left", "Stick Left", 0, Ship::LEFT,
              "Steers left. A controller's stick steers gradually; a key or button steers fully.", "" },
            { "Steer Right", "Stick Right", 0, Ship::RIGHT,
              "Steers right. A controller's stick steers gradually; a key or button steers fully.", "" },
            { "Quick Turn", "R", BTN_R, -1, "Turns more sharply, for tight corners.", "" },
            { "Nitro", "C Down", BTN_CDOWN, -1, "Uses one of your nitro boosts.", "" },
            { "Fire Maxi-Bolt", "A", BTN_A, -1,
              "Fires your built-in laser. Hold to charge a stronger shot, then let go.", "Weapons" },
            { "Use Pick-Up", "C Right", BTN_CRIGHT, -1, "Fires or uses the weapon you picked up.", "" },
            { "Drop Pick-Up", "C Left", BTN_CLEFT, -1, "Throws away your pick-up, to make room for another.", "" },
            { "Reverse View", "C Up", BTN_CUP, -1, "Looks behind you.", "Camera" },
            { "Rear-View Window", "L", BTN_L, -1, "A small window showing what is behind you.", "" },
            { "Camera Closer", "D-Pad Up", BTN_DUP, -1, "Zooms the race camera in.", "" },
            { "Camera Farther", "D-Pad Down", BTN_DDOWN, -1, "Zooms the race camera out.", "" },
            { "Pause", "Start", BTN_START, -1, "Pauses the race.", "Other" },
            { "Stick Up", "", 0, Ship::UP, "The N64 stick pushed up (in menus: up).", "" },
            { "Stick Down", "", 0, Ship::DOWN, "The N64 stick pulled down (in menus: down).", "" },
            { "D-Pad Left", "", BTN_DLEFT, -1, "The N64 D-pad's left.", "" },
            { "D-Pad Right", "", BTN_DRIGHT, -1, "The N64 D-pad's right.", "" },
        };
        return kActions;
    }
    using Mappings = std::vector<std::pair<std::string, std::shared_ptr<Ship::ControllerInputMapping>>>;
    static Mappings MappingsOf(const std::shared_ptr<Ship::Controller>& c, const Action& a) {
        Mappings out;
        if (a.dir < 0) {
            for (auto& [id, m] : c->GetButton(a.mask)->GetAllButtonMappings()) out.emplace_back(id, m);
        } else {
            for (auto& [id, m] : c->GetLeftStick()->GetAllAxisDirectionMappingByDirection((Ship::Direction)a.dir))
                out.emplace_back(id, m);
        }
        std::sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        return out;
    }
    static void Unbind(const std::shared_ptr<Ship::Controller>& c, const Action& a, const std::string& id) {
        if (a.dir < 0) c->GetButton(a.mask)->ClearButtonMapping(id);
        else c->GetLeftStick()->ClearAxisDirectionMapping((Ship::Direction)a.dir, id);
    }
    static bool IsPad(const std::shared_ptr<Ship::ControllerInputMapping>& m) {
        return m->GetPhysicalDeviceType() == Ship::PhysicalDeviceType::SDLGamepad;
    }
    // libultraship's input names, with its icon-font arrows (not in the menus' font) as words
    static std::string Pretty(std::string s) {
        static const std::pair<const char*, const char*> kWords[] = {
            { ICON_FA_ARROW_UP, "Up" },  { ICON_FA_ARROW_DOWN, "Down" }, { ICON_FA_ARROW_LEFT, "Left" },
            { ICON_FA_ARROW_RIGHT, "Right" }, { ICON_FA_BARS, "Menu" }, { ICON_FA_PLUS, "+" }, { ICON_FA_MINUS, "-" },
        };
        for (auto& [icon, word] : kWords) {
            for (size_t at; (at = s.find(icon)) != std::string::npos;) s.replace(at, std::strlen(icon), word);
        }
        return s;
    }
    // an N64 controller's buttons by their own names: libultraship names them as an Xbox pad's, and an N64
    // controller's mapping puts each N64 button where the default bindings look for it (see input.cpp)
    static std::string N64Name(std::string s) {
        static const std::pair<const char*, const char*> kNames[] = {
            { "LT", "Z" }, { "RT", "R" }, { "LB", "L" }, { "RB", "ZR" }, { "Menu", "Start" }, { "View", "Home" },
        };
        for (auto& [xbox, n64] : kNames) {
            if (s == xbox) return n64;
        }
        static const std::pair<const char*, const char*> kStarts[] = {
            { "Right Stick ", "C " }, { "Left Stick ", "Stick " }, { "D-Pad ", "D-pad " },
        };
        for (auto& [xbox, n64] : kStarts) {
            if (s.rfind(xbox, 0) == 0) return n64 + s.substr(std::strlen(xbox));
        }
        return s;
    }
    // an action's bindings on one device: their ids, and their names to show (normally one; an older setting
    // may hold more, shown together and replaced together)
    struct Slot {
        std::vector<std::string> ids;
        std::string text;
    };
    static Slot SlotOf(const std::shared_ptr<Ship::Controller>& c, const Action& a, bool pad, bool n64) {
        Slot s;
        for (auto& [id, m] : MappingsOf(c, a)) {
            if (IsPad(m) != pad) continue;
            s.ids.push_back(id);
            const std::string name = Pretty(m->GetPhysicalInputName());
            s.text += (s.text.empty() ? "" : ",  ") + (n64 ? N64Name(name) : name);
        }
        return s;
    }
    void MarkConfigured(int port) {  // as libultraship's own editor does: no defaults are added over it at start
        char key[64];
        std::snprintf(key, sizeof key, CVAR_PREFIX_CONTROLLERS ".Port%d.HasConfig", port + 1);
        mCvars->SetInteger(key, 1);
        mCvars->Save();
    }

    // whose keybinds: a player, then a column for the keyboard (only the player who has it) and one for the controller
    void DrawKeybinds() {
        if (BeginRows("##keybindshead")) {
            Section("Keybinds");
            ImGui::EndTable();
        }
        static const char* kPlayers[] = { "Player 1", "Player 2", "Player 3", "Player 4" };
        ImGui::SetNextItemWidth(Em(8));
        int p = mBindPlayer;
        if (ImGui::Combo("##bindplayer", &p, kPlayers, 4)) {
            if (mListen == kWaitRelease || mListen == kListening) StopListening(false);
            mBindPlayer = p;
        }
        Tip("Whose keybinds these are.");
        const int port = Xg2PortOfPlayer(mBindPlayer);
        auto c = mDeck ? mDeck->GetControllerByPort((uint8_t)port) : nullptr;
        if (!c) return;
        const int kp = Xg2KeyboardPlayer();
        const bool keyboard = kp == mBindPlayer;  // this player has the keyboard
        const bool n64 = Xg2PortHasN64Pad(port);  // (its buttons by their N64 names)
        const std::string keyboardHead = keyboard ? "Keyboard" : "Keyboard: Player " + std::to_string(kp + 1) + "'s";
        // four columns: the action, the N64 button it is on, and the key and the button that do it here (no wider
        // than this on a wide screen, or the keys would be far from the names)
        const ImVec2 tableSize((std::min)(ImGui::GetContentRegionAvail().x, Em(54.0f)), 0.0f);
        if (ImGui::BeginTable("##keybinds", 4, ImGuiTableFlags_None, tableSize)) {
            ImGui::TableSetupColumn("##action", ImGuiTableColumnFlags_WidthFixed, Em(9.5f));
            ImGui::TableSetupColumn("##n64", ImGuiTableColumnFlags_WidthFixed, Em(6.0f));
            ImGui::TableSetupColumn("##key", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("##button", ImGuiTableColumnFlags_WidthStretch);
            ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
            const Action* acts = ActionsFor(mBindPlayer);  // as this player's game layout has them
            for (int i = 0; i < kActionCount; i++) {
                const Action& a = acts[i];
                if (*a.group) {  // a small grey heading; the first also names the other columns
                    ImGui::TableNextRow();
                    if (i > 0) {
                        ImGui::TableSetColumnIndex(0);
                        ImGui::Dummy(ImVec2(0, Em(0.3f)));
                    }
                    ImGui::PushFont(PortUi::Font(16));
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextDisabled("%s", a.group);
                    if (i == 0) {
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextDisabled("N64 Button");
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextDisabled("%s", keyboardHead.c_str());
                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextDisabled(n64 ? "N64 Controller" : "Controller");
                    }
                    ImGui::PopFont();
                }
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(a.name);
                ImGui::TableSetColumnIndex(1);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", a.n64);
                ImGui::TableSetColumnIndex(2);
                if (keyboard) {
                    DrawSlot(c, port, i, SlotOf(c, a, false, false), false);
                } else {  // another player's keyboard: an empty, greyed slot
                    ImGui::BeginDisabled();
                    ImGui::PushID(i);
                    ImGui::Button("###nokey", ImVec2(-FLT_MIN, 0));
                    ImGui::PopID();
                    ImGui::EndDisabled();
                }
                ImGui::TableSetColumnIndex(3);
                DrawSlot(c, port, i, SlotOf(c, a, true, n64), true);
            }
            ImGui::PopStyleVar();
            ImGui::EndTable();
        }
        if (BeginRows("##keybindsfoot")) {
            uint16_t lay[11];
            std::string who;
            Row("");
            Hint(GameLayout(mBindPlayer, lay, &who)
                     ? ("Showing the button layout of driver profile \"" + who +
                        "\", set with R on the bike select.").c_str()
                     : "Showing the game's standard button layout. A custom driver profile may make adjustments to "
                       "it when loaded.");
            Row("Stick Dead Zone");
            int dz = c->GetLeftStick()->GetDeadzonePercentage();
            if (ImGui::SliderInt("##deadzone", &dz, 0, 50, "%d%%")) c->GetLeftStick()->SetDeadzone((uint8_t)dz);
            Tip("How far the stick moves before the game sees it. Raise it if the bike steers by itself.");
            Row("Stick Sensitivity");
            int sens = c->GetLeftStick()->GetSensitivityPercentage();
            if (ImGui::SliderInt("##sensitivity", &sens, 100, 200, "%d%%")) {
                c->GetLeftStick()->SetSensitivity((uint8_t)sens);
            }
            Tip("Raise it if the stick can't steer fully: an original N64 stick often doesn't reach as far as a "
                "new one. 100% is normal.");
            Row("");
            if (keyboard) {
                if (ImGui::Button("Reset Keyboard Keybinds")) mAskReset = 1;
                Tip("Puts the keyboard's keybinds back as they first were.");
                ImGui::SameLine();
            }
            if (ImGui::Button("Reset Controller Keybinds")) mAskReset = 2;
            Tip("Puts this player's controller keybinds back as they first were.");
            ImGui::EndTable();
        }
        if (mAskReset && !ImGui::IsPopupOpen("Reset Keybinds?")) ImGui::OpenPopup("Reset Keybinds?");
        if (ImGui::BeginPopupModal("Reset Keybinds?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            const bool pad = mAskReset == 2;
            ImGui::Text("Put the %s keybinds back as they first were?", pad ? "controller" : "keyboard");
            if (ImGui::Button("Reset", ImVec2(Em(5), 0))) {
                if (pad) {
                    c->ClearAllMappingsForDeviceType(Ship::PhysicalDeviceType::SDLGamepad);
                    c->AddDefaultMappings(Ship::PhysicalDeviceType::SDLGamepad);
                } else {
                    c->ClearAllMappingsForDeviceType(Ship::PhysicalDeviceType::Keyboard);
                    c->ClearAllMappingsForDeviceType(Ship::PhysicalDeviceType::Mouse);
                    c->AddDefaultMappings(Ship::PhysicalDeviceType::Keyboard);
                }
                MarkConfigured(port);
                mAskReset = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(Em(5), 0))) {
                mAskReset = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
    void DrawSlot(const std::shared_ptr<Ship::Controller>& c, int port, int action, const Slot& s, bool pad) {
        const bool waiting = (mListen == kWaitRelease || mListen == kListening) && mListenPort == port &&
                             mListenAction == action && mListenPad == pad;
        std::string text = s.text;
        if (waiting) {
            const double left = kListenSeconds - (mListen == kListening ? ImGui::GetTime() - mListenSince : 0.0);
            text = std::string(pad ? "Press a button..." : "Press a key...") + "  " +
                   std::to_string((int)std::ceil((std::max)(0.0, left)));
        }
        ImGui::PushID(action * 2 + (pad ? 1 : 0));
        if (waiting) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        }
        if (ImGui::Button((text + "###slot").c_str(), ImVec2(-FLT_MIN, 0))) {
            StartListening(port, action, pad, s.ids);
        }
        if (waiting) ImGui::PopStyleColor(2);
        const bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
        Tip(ActionsFor(mBindPlayer)[action].what);
        if (hot) mSlotHot = true;
        if (waiting) {
            PortUi::Announce(pad ? "Press the controller button to use (or push a stick or trigger). View "
                                   "or Home cancels."
                                 : "Press the key to use. Esc cancels.");
        }
        // empty it: X, Delete or Backspace on the slot under the cursor, or a right-click
        const bool clear = (ImGui::IsItemFocused() && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) ||
                                                       ImGui::IsKeyPressed(ImGuiKey_Delete, false) ||
                                                       ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) ||
                           ImGui::IsItemClicked(ImGuiMouseButton_Right);
        if (clear && !waiting && mListen == kNotListening && !s.ids.empty()) {
            for (auto& id : s.ids) Unbind(c, ActionsFor(mBindPlayer)[action], id);
            MarkConfigured(port);
        }
        ImGui::PopID();
    }

    // waiting for a key or button: StartListening, then each frame UpdateListening; the menu's own cursor keys
    // are off meanwhile, and until everything pressed is let go again (so the press doesn't also act on the menu)
    enum Listen { kNotListening, kWaitRelease, kListening, kSettling };
    static constexpr double kListenSeconds = 6.0;
    static constexpr ImGuiConfigFlags kNavFlags = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    void StartListening(int port, int action, bool pad, const std::vector<std::string>& old) {
        if (mPickPlayer >= 0) return;  // (Assign is waiting)
        if (mListen == kWaitRelease || mListen == kListening) StopListening(false);
        ImGuiIO& io = ImGui::GetIO();
        if (mListen == kNotListening) mListenNav = io.ConfigFlags & kNavFlags;
        io.ConfigFlags &= ~kNavFlags;
        mListen = kWaitRelease;
        mListenPort = port;
        mListenAction = action;
        mListenPad = pad;
        mListenOld = old;
        mListenSince = ImGui::GetTime();
    }
    void StopListening(bool got) {
        if (!got && !mListenPad && mDeck) {  // libultraship's capture of the next key, left on, would eat its key
            const Action& a = ActionsFor(mBindPlayer)[mListenAction];
            if (auto c = mDeck->GetControllerByPort((uint8_t)mListenPort)) {
                if (a.dir < 0) c->GetButton(a.mask)->CancelMappingFromRawPress();
                else c->GetLeftStick()->CancelMappingFromRawPress();
            }
        }
        mListen = kSettling;
        mListenSince = ImGui::GetTime();
    }
    void FinishListening() {
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags = (io.ConfigFlags & ~kNavFlags) | mListenNav;
        mListen = kNotListening;
    }
    void UpdateListening() {
        if (mListen == kNotListening) return;
        ImGui::GetIO().ConfigFlags &= ~kNavFlags;  // (libultraship turns the gamepad's back on when the menu reopens)
        bool back = false;
        const bool pad = Xg2GamepadHeld(&back);
        const bool keys = ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter) ||
                          ImGui::IsKeyDown(ImGuiKey_Space) || ImGui::IsKeyDown(ImGuiKey_Escape);
        const double t = ImGui::GetTime() - mListenSince;
        switch (mListen) {
            case kWaitRelease:
                if (!pad && !keys && t > 0.15) {
                    mListen = kListening;
                    mListenSince = ImGui::GetTime();
                } else if (t > kListenSeconds) {
                    StopListening(false);
                }
                break;
            case kListening:
                if (back || t > kListenSeconds) StopListening(false);
                else if (Capture(pad)) StopListening(true);
                break;
            default:  // settling
                if ((!pad && !keys) || t > 2.0) FinishListening();
                break;
        }
    }
    bool Capture(bool padHeld) {
        auto c = mDeck ? mDeck->GetControllerByPort((uint8_t)mListenPort) : nullptr;
        if (!c) return false;
        const Action& a = ActionsFor(mBindPlayer)[mListenAction];
        const auto dir = (Ship::Direction)a.dir;
        const auto port = (uint8_t)mListenPort;
        std::string made;
        if (mListenPad) {
            if (a.dir < 0) {
                auto m = Ship::ButtonMappingFactory::CreateButtonMappingFromSDLInput(port, a.mask, mCvars, mDeck);
                if (!m) return false;
                c->GetButton(a.mask)->AddButtonMapping(m);
                m->SaveToConfig();
                c->GetButton(a.mask)->SaveButtonMappingIdsToConfig();
                made = m->GetButtonMappingId();
            } else {
                auto m = Ship::AxisDirectionMappingFactory::CreateAxisDirectionMappingFromSDLInput(
                    port, Ship::LEFT_STICK, dir, mCvars, mDeck);
                if (!m) return false;
                c->GetLeftStick()->AddAxisDirectionMapping(dir, m);
                m->SaveToConfig();
                c->GetLeftStick()->SaveAxisDirectionMappingIdsToConfig();
                made = m->GetAxisDirectionMappingId();
            }
        } else {
            if (padHeld) return false;  // a controller's input is for the Controller keybinds
            const Mappings before = MappingsOf(c, a);
            const bool ok = a.dir < 0 ? c->GetButton(a.mask)->AddOrEditButtonMappingFromRawPress(a.mask, "")
                                      : c->GetLeftStick()->AddOrEditAxisDirectionMappingFromRawPress(dir, "");
            if (!ok) return false;
            for (auto& [id, m] : MappingsOf(c, a)) {  // the new one (the same key again is a new object too)
                if (std::find(before.begin(), before.end(), std::make_pair(id, m)) == before.end()) made = id;
            }
        }
        Rebind(c, made);
        MarkConfigured(mListenPort);
        return true;
    }
    // the new binding takes its slot's place, and leaves any other action that had the same key or button
    void Rebind(const std::shared_ptr<Ship::Controller>& c, const std::string& made) {
        std::shared_ptr<Ship::ControllerInputMapping> m;
        const Action* acts = ActionsFor(mBindPlayer);
        for (auto& [id, x] : MappingsOf(c, acts[mListenAction])) {
            if (id == made) m = x;
        }
        if (!m) return;
        for (auto& id : mListenOld) {
            if (id != made) Unbind(c, acts[mListenAction], id);
        }
        const bool pad = IsPad(m);
        const std::string name = m->GetPhysicalInputName();
        for (int i = 0; i < kActionCount; i++) {
            if (i == mListenAction) continue;
            for (auto& [id, x] : MappingsOf(c, acts[i])) {
                if (IsPad(x) == pad && x->GetPhysicalInputName() == name) Unbind(c, acts[i], id);
            }
        }
    }

    // Saves: the emulated Controller Pak (port/src/ultra.cpp), a standard .mpk file as emulators use. Everything
    // works with a gamepad: export writes to a fixed folder, import lists the files found in another; the
    // Browse button (a Windows file dialog) is extra, for the mouse.
    static std::string Stamp() {
        std::time_t t = std::time(nullptr);
        char buf[32];
        std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", std::localtime(&t));
        return buf;
    }
    static std::vector<std::string> PakFilesIn(const char* dir) {  // newest first
        std::vector<std::string> out;
        std::error_code ec;
        for (auto& e : std::filesystem::directory_iterator(dir, ec)) {
            try {
                auto ext = e.path().extension().string();
                for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
                if (e.is_regular_file() && (ext == ".mpk" || ext == ".n64" || ext == ".pak" || ext == ".mpk1"))
                    out.push_back(e.path().filename().string());
            } catch (const std::system_error&) {  // Windows: a name the code page cannot hold: left out
            }
        }
        std::sort(out.rbegin(), out.rend());
        return out;
    }
    static void OpenFolder(const char* dir) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string url = "file:///" + std::filesystem::absolute(dir, ec).generic_string();
        SDL_OpenURL(url.c_str());
    }
    static void OnBrowse(void* self, const char* const* files, int) {  // SDL's dialog thread
        if (files && files[0]) {
            std::lock_guard<std::mutex> lock(sBrowseMutex);
            sBrowsed = files[0];
        }
    }
    static inline std::mutex sBrowseMutex;
    static inline std::string sBrowsed;

    void DrawSaves() {
        int freePages = 0;
        auto files = Xg2PakList(&freePages);
        ImGui::TextWrapped("Your saves are on a Controller Pak, kept in the file %s. It is the same kind of "
                           "file emulators use, so saves can move between this game, emulators and real paks.",
                           Xg2PakPath());
        ImGui::SeparatorText("On the Pak");
        if (files.empty()) ImGui::TextDisabled("Nothing saved yet");
        for (auto& f : files) {
            ImGui::PushID(f.slot);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(f.name.c_str());
            ImGui::SameLine(Em(13));
            ImGui::Text("%d pages", f.pages);
            ImGui::SameLine(Em(19));
            if (ImGui::Button("Delete", ImVec2(Em(4), 0))) {
                mDeleteSlot = f.slot;
                mDeleteName = f.name;
            }
            ImGui::PopID();
        }
        ImGui::TextDisabled("Free: %d of 123 pages", freePages);
        // opened here, outside PushID, so it has the same ID as BeginPopupModal below
        if (mDeleteSlot >= 0 && !ImGui::IsPopupOpen("Delete Save?")) ImGui::OpenPopup("Delete Save?");
        if (ImGui::BeginPopupModal("Delete Save?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Delete %s from the pak?", mDeleteName.c_str());
            ImGui::TextDisabled("A backup of the pak is made first (saves\\backups).");
            if (ImGui::Button("Delete", ImVec2(Em(5), 0))) {
                if (Xg2PakDelete(mDeleteSlot)) {
                    mMessage = "Deleted " + mDeleteName + ".";
                    mRestart = true;  // the game still has the save in memory and would write it back
                    mAskRestart = true;
                } else {
                    mMessage = "Could not delete " + mDeleteName + ".";
                }
                mDeleteSlot = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(Em(5), 0))) {
                mDeleteSlot = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        ImGui::SeparatorText("Copy Your Saves Out");
        if (ImGui::Button("Export a Copy")) {
            std::error_code ec;
            std::filesystem::create_directories("saves/export", ec);
            std::string path = "saves/export/xg2-" + Stamp() + ".mpk", err;
            mMessage = Xg2PakExport(path, &err) ? "Saved a copy as " + path : "Export failed: " + err;
        }
        ImGui::SameLine();
        if (ImGui::Button("Open the Saves Folder")) OpenFolder("saves");

        ImGui::SeparatorText("Bring Saves In");
        ImGui::TextWrapped("Put a Controller Pak file (.mpk, from an emulator or a pak reader) in the "
                           "saves\\import folder, then pick it here. It replaces what is on the pak.");
        auto imports = PakFilesIn("saves/import");
        if (imports.empty()) ImGui::TextDisabled("No files in saves\\import");
        for (auto& name : imports) {
            ImGui::PushID(name.c_str());
            if (ImGui::Button("Use")) AskImport("saves/import/" + name);
            ImGui::SameLine();
            ImGui::TextUnformatted(name.c_str());
            ImGui::PopID();
        }
        if (ImGui::Button("Open the Import Folder")) OpenFolder("saves/import");
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            static const SDL_DialogFileFilter kFilter[] = { { "Controller Pak", "mpk;n64;pak" }, { "All Files", "*" } };
            SDL_ShowOpenFileDialog(OnBrowse, this, nullptr, kFilter, 2, nullptr, false);
        }
        {
            std::lock_guard<std::mutex> lock(sBrowseMutex);
            if (!sBrowsed.empty()) {
                AskImport(sBrowsed);
                sBrowsed.clear();
            }
        }
        if (ImGui::TreeNode("Backups (One Made Each Time the Game Starts)")) {
            for (auto& name : PakFilesIn("saves/backups")) {
                ImGui::PushID(name.c_str());
                if (ImGui::Button("Restore")) AskImport("saves/backups/" + name);
                ImGui::SameLine();
                ImGui::TextUnformatted(name.c_str());
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
        if (!mImportPath.empty() && !ImGui::IsPopupOpen("Replace Saves?")) ImGui::OpenPopup("Replace Saves?");
        if (ImGui::BeginPopupModal("Replace Saves?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Replace what is on your pak with %s?",
                        std::filesystem::u8path(mImportPath).filename().string().c_str());
            ImGui::TextDisabled("Your current pak is backed up first (saves\\backups).");
            if (ImGui::Button("Replace", ImVec2(Em(5), 0))) {
                std::string err;
                if (Xg2PakImport(mImportPath, &err)) {
                    mRestart = true;
                    mAskRestart = true;
                    mMessage.clear();
                } else {
                    mMessage = "Could not use that file: " + err;
                }
                mImportPath.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(Em(5), 0))) {
                mImportPath.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        // the game reads the pak only when it starts, and until then it could save its old data over the new
        if (mAskRestart) {
            ImGui::OpenPopup("Restart Now?");
            mAskRestart = false;
        }
        if (ImGui::BeginPopupModal("Restart Now?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::Text("Saves changed. The game needs a restart to use them.");
            ImGui::TextDisabled("Until then it could save the old data back.");
            ImGui::Spacing();
            if (ImGui::Button("Restart Now", ImVec2(Em(6), 0))) {
                ImGui::CloseCurrentPopup();
                Restart();
            }
            ImGui::SameLine();
            if (ImGui::Button("Later", ImVec2(Em(6), 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (mRestart) {
            ImGui::Spacing();
            ImGui::TextWrapped("Restart the game to use the changed saves.");
            if (ImGui::Button("Restart Now")) Restart();
        }
        if (!mMessage.empty()) {
            ImGui::Spacing();
            ImGui::TextWrapped("%s", mMessage.c_str());
        }
    }
    void AskImport(const std::string& path) {
        mImportPath = path;
    }
    void Restart() {
        // the new instance reads the settings file at once: write the window state (fullscreen) first
        mWindow->SaveWindowToConfig();
        if (auto config = GetContext() ? GetContext()->GetChildren().GetFirst<Ship::Config>() : nullptr) config->Save();
        if (!xg2_start_new_instance()) {
            mMessage = "Could not restart by itself: quit and start the game again.";
            return;
        }
        mWindow->Close();
    }

    // Cheats (user, 2026-12-11; a trial). Two kinds, kept apart on the page and in here (user, 12-11):
    //   - the game's own: its 15 cheat codes, as switches (kN64Play, kN64Look in DrawCheats)
    //   - our own: none yet. They get a list and a heading of their own (DrawCheats says where), and their
    //     switches live in the port, never in the game's two words below.
    //
    // The game's own. On the N64 they are words typed as the rider's name in Extreme Contest (func_800C0B34
    // compares the name with the 15 words of its table, D_800E1CA8, and flips bit i of D_80092B8C for word i;
    // typing it again flips it back). A switch here flips the same bit, so the page shows a code typed in the game
    // too. The game has two words: D_80092B8C, the cheats entered, and D_80092B88, the cheats in force, which is
    // what it reads as it runs. It copies the first to the second when it sets a race up (func_8005FCB8), or
    // sets 0 there when D_80092B80 is set: its own demo races. With any cheat entered it saves no lap or track
    // record (func_800CCBE8, func_800CCF40). Like the N64's, they are not kept when the game is closed.
    //
    // Instant where they can be (user, 12-11: "cooler and smoother and more modern"): while this page is shown,
    // the cheats the game reads as it runs are copied into the word in force too (not in a demo race), so they
    // work in the middle of a race. Which those are is from every read of the two words in the game's code:
    //   instant    pixie, spiral, nitroid (the drawing and the handling, every frame), xxx (the handling),
    //              xcharge (at each hit and shot), mistake (when a weapon runs out), nopanel (the HUD, every
    //              frame), ra50 (read from the word entered, at Quit)
    //   next race  2064 (the models), neutron (the textures), juggle (the track) and flick (the frame buffer)
    //              are used while a race loads; misplace as the pickups are made; spyeye when the camera is set
    //              up, and after that only when the player stops looking back
    //   not yet    linear: it swaps the N64's graphics microcode for its line-drawing one, which the port has
    //              none of (the user tried it, 12-11: nothing happens). Shown, but it can't be switched
    // The word beside a switch is read from the game's two words, not kept here: "Active" is on and in force,
    // "Next Race" is on and not in force yet, "Off Next Race" is off but still in force.
    enum CheatWhen { kCheatInstant, kCheatNextRace, kCheatNotYet };
    struct Cheat {
        int bit;           // the game's own: its place in the game's table of words
        const char* name;  // what it does, as the row's name
        const char* code;  // the word typed on the N64 ("" for a cheat of our own)
        const char* what;
        CheatWhen when;
    };
    static int GameWord(const unsigned char* p) {
        int v;
        std::memcpy(&v, p, 4);
        return v;
    }
    static void SetGameWord(unsigned char* p, int v) {
        std::memcpy(p, &v, 4);
    }
    // an on/off switch: a pill with a knob, at the left when off and at the right (accent colour) when on.
    // (A button underneath, so the mouse, the keyboard and the gamepad work it as they do any button)
    static bool Switch(const char* id, bool* on) {
        const float h = ImGui::GetFrameHeight(), w = h * 1.9f;
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, h * 0.5f);
        const bool pressed = ImGui::Button(id, ImVec2(w, h));
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
        if (pressed) *on = !*on;
        const ImVec2 lo = ImGui::GetItemRectMin();
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(lo, ImVec2(lo.x + w, lo.y + h),
                          ImGui::GetColorU32(*on ? ImGuiCol_CheckMark : hot ? ImGuiCol_FrameBgActive : ImGuiCol_FrameBg),
                          h * 0.5f);
        const float r = h * 0.5f - h * 0.14f;
        dl->AddCircleFilled(ImVec2(*on ? lo.x + w - h * 0.5f : lo.x + h * 0.5f, lo.y + h * 0.5f), r,
                            ImGui::GetColorU32(ImGuiCol_Text, *on || hot ? 1.0f : 0.75f));
        return pressed;
    }
    // how many of the game's cheats are on (entered)
    static int CheatCount() {
        int n = 0;
        for (int v = GameWord(D_80092B8C) & 0x7FFF; v != 0; v >>= 1) n += v & 1;
        return n + (sRefillMode != 0) + (sPickupMix != 0);  // and SkylineDrop's own
    }
    // Every frame, the menu open or not. Two things for the cheats (user, 12-11):
    //   - whether a race of the player's is on (mRaceOwn), not one of the game's demos: only then can a cheat be
    //     waiting for the next race. From its load (xg2_race_starts, which the race's set-up calls; mode 14 is a
    //     demo) until the game says it is over (xg2_race_ends, from where it fades a race out). (First tried
    //     with the game's D_80181E48, read as "the menus are up": it is the loading transition's state, the
    //     end was never seen and the message never came; the user, 12-11.)
    //   - the message when such a race ends with a cheat on, at the bottom of the screen like the music's: the
    //     game then saves no record and counts no contest or Duel win (D_80092B8C != 0 in func_800CCBE8,
    //     func_800CCF40 and func_800CD200). After every such race, quit ones too. Not with "Save progress
    //     with cheats on", when it would not be true; "Cheats Enabled Notification" turns it off.
    // And it keeps sCheatProgress, which the game's three checks read, as the setting is.
    static constexpr double kCheatToastFor = 5.0;
    bool CheatToastUp(double now) const {
        return mCheatToastFrom >= 0.0 && now - mCheatToastFrom < kCheatToastFor;
    }
    void CheatWatch() {
        const double now = ImGui::GetTime();
        int mode = 0;
        if (const int starts = xg2_race_starts(&mode); starts != mRaceStarts) {
            mRaceStarts = starts;
            mRaceOwn = mode != 14 && GameWord(D_80092B80) == 0;
        }
        const bool progress = mCvars->GetInteger(kCheatProgress, 0) != 0;
        sCheatProgress = progress;
        // Random weapons (MISTAKE) and Weapon refill both answer fire with an empty slot: only one can be on
        // (user, 12-12). The one switched on last wins: Random weapons switched on here, or typed as a name in
        // the game, turns Weapon refill off (and Weapon refill chosen turns Random weapons off, RefillRow)
        const bool mistake = (GameWord(D_80092B8C) & 0x80) != 0;
        if (mistake && !mMistakeWas) sRefillMode = 0;
        mMistakeWas = mistake;
        if (const int ends = xg2_race_ends(); ends != mRaceEnds) {
            mRaceEnds = ends;
            if (mRaceOwn && CheatCount() > 0 && !progress && !xg2_test_mode() &&
                mCvars->GetInteger(kCheatNotice, 1) != 0) {
                mCheatToastFrom = now;
            }
            mRaceOwn = false;
        }
        if (CheatToastUp(now) && !IsVisible()) {
            const double t = now - mCheatToastFrom;
            PortUi::Toast("##cheatson", "Cheats on   \xC2\xB7   no records, no contest unlocks",
                          t < 0.2 ? (float)(t / 0.2) : t < kCheatToastFor - 0.8 ? 1.0f : (float)((kCheatToastFor - t) / 0.8));
        }
    }
    // The left of a cheat's or an unlock's row: its name with the code word beside it (if it has one), and under
    // them what it does. It ends in the right-hand cell, level with the middle of those lines, for the control.
    // Returns the row's box on the screen, for RowLight.
    struct RowBox {
        ImVec2 min, max;
    };
    static RowBox RowText(const char* name, const char* code, const char* what, bool usable) {
        const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        const ImVec2 pad = ImGui::GetStyle().CellPadding;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        RowBox box;
        box.min = ImVec2(ImGui::GetCursorScreenPos().x - pad.x, ImGui::GetCursorScreenPos().y - pad.y);
        const float top = ImGui::GetCursorPosY();
        if (usable) {
            ImGui::TextUnformatted(name);
        } else {
            ImGui::TextColored(dim, "%s", name);
        }
        if (*code) {
            ImGui::SameLine(0.0f, Em(0.7f));
            ImGui::TextColored(ImVec4(dim.x, dim.y, dim.z, dim.w * 0.7f), "%s", code);
        }
        ImGui::PushFont(PortUi::Font(17));
        Hint(what);
        ImGui::PopFont();
        const float lines = ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y - top;
        const float h = ImGui::GetFrameHeight();
        ImGui::TableSetColumnIndex(1);
        box.max = ImVec2(ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x + pad.x,
                         ImGui::GetCursorScreenPos().y + (std::max)(lines, h) + pad.y);
        ImGui::SetCursorPosY(top + (std::max)(0.0f, (lines - h) * 0.5f));
        return box;
    }
    // Lights the whole row (user, 12-11: the switch at the right is far from its name at the left, more so on a
    // wide screen) while its control has the gamepad's or the keyboard's cursor, or the mouse is anywhere on the
    // row: the tint of the chosen page in the page list, a little fainter for the mouse. Call it right after the
    // row's control (or with control = false if it has none). True while the mouse is on the row.
    static bool RowLight(const RowBox& box, bool control) {
        const bool cursor = control && ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        // (not while a gamepad is in use: the pointer is hidden then, but it is still somewhere)
        const bool mouse = !PortUi::UsingGamepad() && ImGui::IsWindowHovered() &&
                           ImGui::IsMouseHoveringRect(box.min, box.max, false);
        if (cursor || mouse) {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_Header, cursor ? 1.0f : 0.6f));
        }
        return mouse;
    }
    // A cheat's row. Right: its state in a word, then the switch at the edge; a click anywhere on the row works
    // the switch too. True when the switch was used.
    // The word (user, 12-11: "all these should just say active immediately unless it actually takes a new race to
    // load into because you're in a race, not a replay/demo"): a cheat that is on is "Active", wherever the
    // player is. Only a cheat the game sets up while a race loads, changed during a race of the player's own
    // (ownRace), waits: "Next Race" when switched on, "Off Next Race" when switched off, until it is so.
    static bool CheatRow(const Cheat& c, bool* on, bool inForce, bool ownRace) {
        const bool usable = c.when != kCheatNotYet;
        const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        const RowBox box = RowText(c.name, c.code, usable ? c.what : "Not working in " XG2_NAME " yet.", usable);
        const float w = ImGui::GetFrameHeight() * 1.9f;
        const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - w;  // the switch's left edge
        const bool waits = c.when == kCheatNextRace && ownRace && *on != inForce;
        const char* tag = !usable ? "" : waits ? (*on ? "Next Race" : "Off Next Race") : *on ? "Active" : "";
        if (*tag) {
            ImGui::SetCursorPosX(x - Em(0.7f) - ImGui::CalcTextSize(tag).x);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(*on && !waits ? ImGui::GetStyleColorVec4(ImGuiCol_CheckMark) : dim, "%s", tag);
            ImGui::SameLine();
        }
        ImGui::SetCursorPosX(x);
        ImGui::PushID(c.name);
        ImGui::BeginDisabled(!usable);
        bool used = Switch("##cheat", on);
        ImGui::EndDisabled();
        ImGui::PopID();
        const char* tip =
            c.when == kCheatInstant    ? "Works straight away, in the middle of a race too."
            : c.when == kCheatNextRace ? "Counts from the next race: the game sets this one up while a race loads."
                                       : "It needs the N64's own line drawing, which " XG2_NAME " does not have yet.";
        Tip(tip);
        const bool onSwitch = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        if (RowLight(box, usable) && !onSwitch) {
            PortUi::Announce(tip);
            if (usable && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                *on = !*on;
                used = true;
            }
        }
        return used;
    }
    // Unlocks (user, 12-11: in a section of their own, marked as changing the player's progress and save). These
    // are what the N64's passwords do. A password is not a word like the cheats' but the player's progress packed
    // into 12 characters (func_800DF4C0 writes one, func_800DF880 reads one): per track which of its six
    // versions (three layouts, and the three mirrored) are open, five levels, and 13 flags. Reading one only ever
    // adds to D_80182EA8 (the game saves it with everything else at its next save, func_800CC3FC), and an
    // unlock here does the same, to the same fields, so no password is needed and none can be mistyped (four of
    // the twelve passwords on the cheat sites are refused by the game as printed). What the fields open, from
    // the code that reads them:
    //   level 0, 1, 2 (D_80182EA8 + 0xB24..): the first, second and third league of Extreme Contest was won
    //              (func_800CD200). Each opens the next entry of the contest menu (func_800C99F4: the second
    //              league, the third, then Duel) and a superbike, bikes 10, 11 and 12 (func_800BA608). The bikes'
    //              names here are from the passwords' names (Venom's sets level 0, Wasp's 0 and 1, Spectre's 0
    //              to 2), not from the game's text
    //   level 4:   Duel was won: the contest menu gets its sixth entry, the mirrored contest (game mode 9)
    //   level 3:   the mirrored contest was won. Written and saved, but nothing was found that reads it: not here
    //   13 flags (+ 0xB38..): the second rider of bike n, won with that bike in the mirrored contest at the top
    //              difficulty (func_800CD200); bike select offers riders 13 and up by them (func_800BA608)
    //   tracks (+ 4 + 0xD8 x track + 4 x version): the track list and the layout list show what is open
    //              (func_800CB62C, func_800CBF60); a contest opens what it races (func_800DEE78)
    // The battle arenas are not here: their list has six fixed entries and no lock (func_800CBB68), and the
    // "more arenas" password of the cheat sites is the password of a new game (it sets nothing).
    // One-way, as the passwords are: taking progress away could take away what the player earned. So a button,
    // not a switch, and it asks for a second press.
    enum UnlockKind { kUnlockLevel, kUnlockTracks, kUnlockRiders };
    struct Unlock {
        const char* name;
        const char* what;
        UnlockKind kind;
        int arg;  // kUnlockLevel: which level; kUnlockTracks: how many of a track's six versions
    };
    static constexpr int kProgressTracks = 4, kProgressTrackSize = 0xD8, kProgressLevels = 0xB24,
                         kProgressRiders = 0xB38;
    static int Progress(int offset) {
        return GameWord(D_80182EA8 + offset);
    }
    // all of it there already (true), or with `set` put there
    static bool UnlockDone(const Unlock& u, bool set) {
        bool done = true;
        const auto field = [&](int offset) {
            if (Progress(offset) != 0) return;
            done = false;
            if (set) SetGameWord(D_80182EA8 + offset, 1);
        };
        switch (u.kind) {
            case kUnlockLevel: field(kProgressLevels + 4 * u.arg); break;
            case kUnlockRiders:
                for (int i = 0; i < 13; i++) field(kProgressRiders + 4 * i);
                break;
            case kUnlockTracks:
                for (int t = 0; t < 12; t++) {
                    for (int v = 0; v < u.arg; v++) field(kProgressTracks + kProgressTrackSize * t + 4 * v);
                }
                break;
        }
        return done;
    }
    // A setting's row on the Cheats page: a switch for an on/off setting. Not usable: greyed and shown off, as
    // it does nothing then, its own value kept for when it is usable again (user, 12-12: the notification
    // showed "on" while Save progress made it do nothing). Returns the setting's own value.
    bool SettingRow(const char* name, const char* what, const char* cvar, int byDefault, bool usable) {
        const RowBox box = RowText(name, "", what, usable);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x -
                             ImGui::GetFrameHeight() * 1.9f);
        bool on = mCvars->GetInteger(cvar, byDefault) != 0;
        if (!usable) {
            bool shown = false;
            ImGui::PushID(cvar);
            ImGui::BeginDisabled(true);
            Switch("##setting", &shown);
            ImGui::EndDisabled();
            ImGui::PopID();
            RowLight(box, false);
            return on;
        }
        ImGui::PushID(cvar);
        ImGui::BeginDisabled(!usable);
        bool used = Switch("##setting", &on);
        ImGui::EndDisabled();
        ImGui::PopID();
        const bool onSwitch = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        if (RowLight(box, usable) && !onSwitch && usable && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            on = !on;
            used = true;
        }
        if (used) {
            mCvars->SetInteger(cvar, on);
            Save();
        }
        return on;
    }
    // The right of a SkylineDrop cheat's row: its dropdown at the row's top, and under it the state in a word
    // ("Active", "Next Race" ...), lit like the N64 cheats' word. names: the choices; heads: a heading before
    // choice i, or null; tips: what choice i does, or null. True when a choice was made.
    static bool ChoiceCell(const RowBox& box, const char* id, const char* const* names, const char* const* heads,
                           const char* const* tips, int count, int* value, const char* tag, bool lit) {
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, box.min.y + ImGui::GetStyle().CellPadding.y));
        ImGui::SetNextItemWidth(-FLT_MIN);
        bool used = false;
        const bool open = ImGui::BeginCombo(id, names[*value]);
        if (open) {
            // headings in the accent orange, a line beside them and a gap above, the choices under them indented,
            // so a heading doesn't read as one more choice that can't be picked (user, 12-12)
            const float indent = ImGui::GetFontSize() * 0.75f;
            for (int i = 0; i < count; i++) {
                if (heads && heads[i]) {
                    if (i > 0) {
                        ImGui::Unindent(indent);
                        ImGui::Spacing();
                    }
                    const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
                    ImGui::PushStyleColor(ImGuiCol_Text, accent);
                    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(accent.x, accent.y, accent.z, 0.55f));
                    ImGui::SeparatorText(heads[i]);
                    ImGui::PopStyleColor(2);
                    ImGui::Indent(indent);
                }
                ImGui::PushID(i);
                if (ImGui::Selectable(names[i], i == *value)) {
                    *value = i;
                    used = true;
                }
                ImGui::PopID();
                if (tips && tips[i]) Tip(tips[i]);
                if (i == *value) ImGui::SetItemDefaultFocus();
            }
            if (heads && heads[0]) ImGui::Unindent(indent);
            ImGui::EndCombo();
        }
        RowLight(box, !open);
        if (*tag) {
            const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(tag).x);
            ImGui::TextColored(lit ? ImGui::GetStyleColorVec4(ImGuiCol_CheckMark) : dim, "%s", tag);
        }
        return used;
    }
    // Item refill (named Weapon refill until the user's rename, 12-12: it gives utility items too), and under it
    // the item for "One Item". Works at once (the game asks it at the press)
    void RefillRows(bool writes) {
        static const char* const kModes[] = { "Off", "Regular Weapons", "Every Item", "Power Weapons", "One Item" };
        static const char* const kTips[] = {
            "Pickups work as normal.",
            "A random one of the nine regular weapons.",
            "A random one of all 20 pickup items, utility items too.",
            "A Leader Missile, Rail Gun or Wally Warp.",
            "Always the item you choose below. For trying out one item.",
        };
        const RowBox box = RowText("Item Refill", "",
                                   "Press fire with no item for a new one from the set you choose (human players "
                                   "only). Turns off the N64's Random Weapons cheat.",
                                   true);
        int mode = sRefillMode;
        if (ChoiceCell(box, "##refill", kModes, nullptr, kTips, 5, &mode, mode != 0 ? "Active" : "", true) &&
            writes) {
            sRefillMode = mode;
            if (mode != 0) {  // Random weapons off (one or the other: CheatWatch)
                SetGameWord(D_80092B8C, GameWord(D_80092B8C) & ~0x80);
                SetGameWord(D_80092B88, GameWord(D_80092B88) & ~0x80);
            }
        }
        if (sRefillMode != 4) return;
        static const char* names[kSdItemCount];
        static const char* heads[kSdItemCount];
        static const char* const kGroups[] = { "Regular Weapons", "Utility", "Power" };
        for (int i = 0; i < kSdItemCount; i++) {
            names[i] = kSdItems[i].name;
            heads[i] = i == 0 || kSdItems[i].group != kSdItems[i - 1].group ? kGroups[kSdItems[i].group] : nullptr;
        }
        const RowBox item = RowText("      Item", "", "Any of the 20 pickup items.", true);
        int chosen = sRefillItem;
        if (ChoiceCell(item, "##refillitem", names, heads, nullptr, kSdItemCount, &chosen, "", false) && writes) {
            sRefillItem = chosen;
        }
    }
    // Pickup mix: what every pickup on the track gives. The game sets a pickup up as a race loads, so a change
    // counts from the next race (the same words as the N64 cheats that wait for one)
    void MixRow(bool writes) {
        static const char* const kMixes[] = { "Off", "Overkill", "Tripwire", "Chaos" };
        static const char* const kTips[] = {
            "Pickups give what the track normally gives.",
            "Every pickup gives a Leader Missile, Rail Gun or Wally Warp.",
            "Every pickup gives Proximity, Laser or Magnetic Mines.",
            "Every pickup gives any of the 20 items.",
        };
        const RowBox box = RowText("Pickup Mix", "",
                                   "Changes what every pickup on the track gives, for every bike, computer ones too. "
                                   "From the next race.",
                                   true);
        const bool waits = mRaceOwn && sPickupMix != sPickupMixLoaded;
        const char* tag = waits ? (sPickupMix != 0 ? "Next Race" : "Off Next Race") : sPickupMix != 0 ? "Active" : "";
        int mix = sPickupMix;
        if (ChoiceCell(box, "##mix", kMixes, nullptr, kTips, 4, &mix, tag, !waits) && writes) sPickupMix = mix;
    }
    // An unlock's row. Right: "Unlocked", or the button, which wants a second press within a few seconds
    void UnlockRow(int index, const Unlock& u, bool writes) {
        const RowBox box = RowText(u.name, "", u.what, true);
        if (UnlockDone(u, false)) {
            const char* text = "Unlocked";
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x -
                                 ImGui::CalcTextSize(text).x);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", text);
            RowLight(box, false);
            return;
        }
        const double now = ImGui::GetTime();
        if (mUnlockArmed == index && now - mUnlockArmedAt > 4.0) mUnlockArmed = -1;
        const bool armed = mUnlockArmed == index;
        ImGui::PushID(index);
        if (ImGui::Button(armed ? "Press Again###unlock" : "Unlock###unlock", ImVec2(-FLT_MIN, 0)) && writes) {
            if (armed) {
                UnlockDone(u, true);
                mUnlockArmed = -1;
            } else {
                mUnlockArmed = index;
                mUnlockArmedAt = now;
            }
        }
        ImGui::PopID();
        Tip("Adds this to your progress, as the N64's password for it does, and your save keeps it from the next "
            "time the game saves. It can't be taken back here.");
        RowLight(box, true);  // (lit only: a click beside the button does not unlock)
    }
    void DrawCheats() {
        static const Unlock kUnlocks[] = {  // (the two track unlocks first: the user, 12-11)
            { "All Tracks", "Every track, with its three layouts.", kUnlockTracks, 3 },
            { "All Mirrored Tracks", "Every track, with its three layouts and their mirrored versions.",
              kUnlockTracks, 6 },
            { "Second Contest League and Venom", "As if you had won the first league of Extreme Contest.",
              kUnlockLevel, 0 },
            { "Third Contest League and Wasp", "As if you had won the second league.", kUnlockLevel, 1 },
            { "Duel and Spectre", "As if you had won the third league.", kUnlockLevel, 2 },
            { "Mirrored Contest", "As if you had won Duel.", kUnlockLevel, 4 },
            { "Second Riders", "The other rider of each of the 13 bikes, as if you had won the mirrored contest at the "
                               "top difficulty with every one of them.", kUnlockRiders, 0 },
        };
        static const Cheat kN64Play[] = {
            { 5, "Unlimited Nitros", "NITROID", "Using a nitro doesn't use one up.", kCheatInstant },
            { 8, "Unlimited Shield", "XCHARGE",
              "Hits don't wear the shield down, and the main weapon's energy doesn't run out.", kCheatInstant },
            // (the game's rule, src/overlay_2/80100A04.c: a fresh press of fire with the weapon slot empty; nothing
            // happens by itself when a weapon runs out. User, 12-12: say exactly that). It picks from D_8014D7FC:
            // weapons 5 and 6 (multiple missiles, 4 or 6 at once) and 9 and 11 (homing missiles, 3 or 5). Not
            // "any weapon" (user, 12-12: name the two)
            { 7, "Random Weapons", "MISTAKE",
              "Press fire with no weapon for a random missile pickup: homing missiles or multiple missiles, in a "
              "random amount (human players only). Turns off the Item Refill cheat.",
              kCheatInstant },
            { 6, "Same Pickups", "MISPLACE", "Every weapon pickup gives from one fixed set of weapons.",
              kCheatNextRace },
            { 11, "Turbo", "XXX", "Double engine thrust.", kCheatInstant },
            { 9, "Random Track", "JUGGLE", "Each race is on a random track.", kCheatNextRace },
            { 13, "Quit to Results", "RA50",
              "Quit in the pause menu ends the race where you are and goes to the results.", kCheatInstant },
            { 10, "Ships", "2064",
              "Ships in place of the bikes, with their own handling, sound and camera. Not in the arenas.",
              kCheatNextRace },
            { 2, "Wireframe", "LINEAR", "The world drawn as lines.", kCheatNotYet },
            // (no rows for NOPANEL, SPYEYE, SPIRAL, PIXIE and NEUTRON: they are Advanced options, and no
            // cheats there. None for FLICK, low resolution, either: not offered, see kLookOptions)
        };
        struct List {
            const char* title;
            const Cheat* cheats;
            int count;
        };
        static const List kN64[] = {
            { "Original N64 Cheats", kN64Play, (int)(sizeof kN64Play / sizeof kN64Play[0]) },
        };
        int live = 0, usable = 0;  // the bits that are instant, and those that can be switched at all
        for (const List& l : kN64) {
            for (int i = 0; i < l.count; i++) {
                if (l.cheats[i].when == kCheatInstant) live |= 1 << l.cheats[i].bit;
                if (l.cheats[i].when != kCheatNotYet) usable |= 1 << l.cheats[i].bit;
            }
        }
        // The five that are Advanced options now, and FLICK, have no row. Typed as a name in the game they
        // are still the N64's cheats: counted beside "Cheats", cleared by Turn all off (so none can be left
        // on with no switch), and the instant ones (NOPANEL, SPIRAL, PIXIE) in force at once like the others
        live |= 1 << 14 | 1 << 4 | 1 << 0;
        usable |= 1 << 14 | 1 << 4 | 1 << 0 | 1 << 3 | 1 << 1 | 1 << 12;
        const bool writes = !xg2_test_mode();  // (a replay test never opens the page; and it must not change the game)
        int entered = GameWord(D_80092B8C), inForce = GameWord(D_80092B88);
        // the instant ones are in force as soon as they are entered, unless the game has cheats off (a demo race)
        if (writes && GameWord(D_80092B80) == 0 && ((inForce ^ entered) & live) != 0) {
            inForce = (inForce & ~live) | (entered & live);
            SetGameWord(D_80092B88, inForce);
        }
        // the top: one line (the user's wording, 12-11), and Turn all off at its right (it was a section of its
        // own at the end of the list)
        {
            const float button = Em(9.0f), x = ImGui::GetCursorPosX(), y = ImGui::GetCursorPosY();
            const float width = ImGui::GetContentRegionAvail().x;
            ImGui::AlignTextToFramePadding();
            ImGui::PushTextWrapPos(x + width - button - Em(1.5f));
            // the same line whatever is chosen below (user, 12-12: it changed with Save progress); what cheats do
            // to records is in Save progress's own description
            Hint("Some may require a new race start to become active.");
            ImGui::PopTextWrapPos();
            const float below = ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(x + width - button, y));
            if (ImGui::Button("Turn All Off", ImVec2(button, 0)) && writes) {
                entered &= ~usable;  // (not one typed in the game that the page can't switch: wireframe)
                SetGameWord(D_80092B8C, entered);
                sRefillMode = 0;  // and SkylineDrop's own
                sPickupMix = 0;
            }
            Tip("Switches every cheat off. One that says Off next race stays until the race you are in ends.");
            ImGui::SetCursorPosY((std::max)(below, ImGui::GetCursorPosY()));
        }
        ImGui::Spacing();
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ImGui::GetStyle().CellPadding.x, Em(0.45f)));
        ImGui::PushStyleColor(ImGuiCol_TableBorderLight, ImGui::GetStyleColorVec4(ImGuiCol_Separator));
        ImGui::PushStyleColor(ImGuiCol_TableBorderStrong, ImGui::GetStyleColorVec4(ImGuiCol_Separator));
        if (ImGui::BeginTable("##cheats", 2, ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("##cheat", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("##switch", ImGuiTableColumnFlags_WidthFixed, Em(11.0f));
            // two settings first (user, 12-11: at the top, not between the cheats and the unlocks). Kept with
            // the other settings, unlike the cheats. The first lets a player cheat and keep what they win
            // (off, as on the N64, unless chosen); with it on there is nothing for the message to say
            Section("Settings");
            const bool progress = SettingRow(
                "Save Progress with Cheats On",
                // (the game's rule, 800CD200: races in a league count as usual; a cheat on when the league ends
                // swaps its unlock for the game's "try again without cheats" ending. User, 12-12)
                "Off, as on the N64: while any cheat is on, records aren't saved and winning a contest league "
                "doesn't unlock the next league or bike. On: they're saved and unlocked as usual, and can't be "
                "told apart from real ones afterwards.",
                kCheatProgress, 0, true);
            SettingRow("Cheats Enabled Notification", "Reminds you that cheats are on after a race.",
                       kCheatNotice, 1, !progress);
            for (const List& l : kN64) {
                Section(l.title);
                for (int i = 0; i < l.count; i++) {
                    const Cheat& c = l.cheats[i];
                    bool on = (entered >> c.bit & 1) != 0;
                    if (CheatRow(c, &on, (inForce >> c.bit & 1) != 0, mRaceOwn) && writes) {
                        entered = on ? entered | 1 << c.bit : entered & ~(1 << c.bit);
                        SetGameWord(D_80092B8C, entered);
                    }
                }
            }
            // where the N64 rows that left went: right under the N64 cheats, so it isn't read as being about
            // SkylineDrop's (user, 12-12)
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            Hint("Hide Race HUD, Overhead Camera, Rolling Camera, Blocky Textures and Grid Look are options on the "
                 "Advanced page now, and don't count as cheats.");
            // SkylineDrop's own cheats (user's design, 12-12): a dropdown each, as each has several choices. They
            // count beside "Cheats", Turn all off clears them, and they keep records and contest unlocks from
            // being saved as the game's do (xg2_cheats_entered)
            Section(XG2_NAME " Cheats");
            RefillRows(writes);
            MixRow(writes);
            // apart from the cheats, and said to be different (user, 12-11): these stay
            Section("Unlocks   \xC2\xB7   These Change Your Saved Progress");
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushFont(PortUi::Font(17));
            Hint("What the N64's passwords do, without the passwords. Unlocks are added to your saved progress and "
                 "stay. They don't affect records.");
            ImGui::PopFont();
            for (int i = 0; i < (int)(sizeof kUnlocks / sizeof kUnlocks[0]); i++) UnlockRow(i, kUnlocks[i], writes);
            ImGui::EndTable();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
    }

    void DrawAdvanced() {
        Xg2Stats s = xg2_stats();
        char buf[64];
        if (BeginRows("##advanced")) {
            Section("Camera");
            Row("Race Camera");
            // (named after the project, not "Improved": user, 12-12, "it's just our version")
            static const char* const kCams[] = { "Original (N64)", XG2_NAME, "Custom" };
            int vals[3];
            int cam;
            CamValues(vals, &cam);
            if (ImGui::BeginCombo("##camera", kCams[cam])) {
                for (int i = 0; i < 3; i++) {
                    if (ImGui::Selectable(kCams[i], i == cam) && i != cam) {
                        mCvars->SetInteger(kCamera, i);
                        Save();
                    }
                    Tip(kCamTips[i]);  // (the one under the cursor)
                    if (i == cam) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
                CamValues(vals, &cam);
            }
            Tip(kCamTips[cam]);  // the chosen one's, not always SkylineDrop's (user, 12-12)
            for (int i = 0; i < 3; i++) {  // the chosen style's values; changing one makes them Custom
                const auto& t = kCamTunes[i];
                Row((std::string("  ") + t.name).c_str());
                int v = vals[i];
                ImGui::SetNextItemWidth(Em(kCtrlEm));
                ImGui::PushID(t.cvar);
                if (ImGui::SliderInt("##camtune", &v, 0, 100, "%d")) {
                    vals[i] = (std::clamp)(v, 0, 100);
                    for (int k = 0; k < 3; k++) mCvars->SetInteger(kCamTunes[k].cvar, vals[k]);
                    if (cam != kCameraCustom) {  // a style's values were changed: they are the player's now
                        cam = kCameraCustom;
                        mCvars->SetInteger(kCamera, cam);
                    }
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) Save();
                ImGui::PopID();
                // (kept for good: the bottom line is drawn after this, from the pointer Tip keeps)
                static std::string withNote[3];
                if (withNote[i].empty()) withNote[i] = std::string(t.tip) + " Changing it makes the camera Custom.";
                Tip(cam == kCameraCustom ? t.tip : withNote[i].c_str());
            }
            LookRow(0);  // Overhead camera
            LookRow(1);  // Rolling camera
            Section("Detail");
            DrawDistance();
            DrawNoLod();
            Section("HUD");
            DrawHudEdges();
            DrawWrongWay();
            DrawHudHidden();
            Section("Just for Fun");
            LookRow(2);  // Blocky textures
            LookRow(3);  // Grid look
            Section("Performance");
            Row("Show Speed Check");
            bool stats = mCvars->GetInteger(kStats, 0) != 0;
            if (ImGui::Checkbox("##stats", &stats)) {
                // the readout window reads its cvar only at start-up: tell it directly (it also saves the cvar)
                if (auto w = mWindow->GetGui()->GetGuiWindow("Speed check")) {
                    stats ? w->Show() : w->Hide();
                } else {
                    mCvars->SetInteger(kStats, stats);
                }
                Save();
            }
            Tip("A small readout in the top-left corner while you play.");
            Row("Frames Shown");
            std::snprintf(buf, sizeof buf, "%.1f / s", s.framesPerSecond);
            ImGui::TextUnformatted(buf);
            Row("Frames Dropped");
            std::snprintf(buf, sizeof buf, "%.1f / s", s.droppedPerSecond);
            ImGui::TextUnformatted(buf);
            Tip("Above 0: the PC is too slow for these settings (try a lower internal resolution).");
            Row("Race Ticks");
            std::snprintf(buf, sizeof buf, "%.1f / s", s.raceTicksPerSecond);
            ImGui::TextUnformatted(buf);
            Tip("Should stay 60 in a race at any frame rate.");
            Row("Ticks per Frame");
            std::snprintf(buf, sizeof buf, "%.2f", s.ticksPerFrame);
            ImGui::TextUnformatted(buf);
            ImGui::EndTable();
        }
    }

    std::shared_ptr<Ship::ConsoleVariable> mCvars;
    std::shared_ptr<Ship::Window> mWindow;
    std::shared_ptr<Ship::ControlDeck> mDeck;
    bool mWasVisible = false;
    // the mouse pointer (MouseCursor)
    bool mCursorInit = false, mCursorShown = true, mCursorMenu = false, mCursorPad = false;
    double mCursorMoveAt = 0.0;
    int mPage = 0;  // the page shown (kept while the menu is closed)
    int mUnlockArmed = -1;  // Cheats > Unlocks: the unlock whose button was pressed once (-1: none),
    double mUnlockArmedAt = 0.0;  // and when
    // CheatWatch: races loaded when last looked; a race of the player's own is on; races ended when last
    // looked; when the message after one came up (-1: not)
    int mRaceStarts = 0;
    bool mRaceOwn = false;
    int mRaceEnds = 0;
    bool mMistakeWas = false;  // Random weapons was on last frame (CheatWatch: switched on, Weapon refill goes off)
    double mCheatToastFrom = -1.0;
    bool mCustom = false;  // "Custom" chosen for the frame rate (its number may equal one of the listed rates)
    bool mCustomAspect = false, mCustomLines = false, mScaleChosen = false;  // the same for the picture choices
    int mDeleteSlot = -1;
    std::string mDeleteName, mImportPath, mMessage;
    bool mRestart = false, mAskRestart = false, mAskRenderer = false;
    // Controls: keybinds
    int mBindPlayer = 0;
    int mAskReset = 0;  // asking to reset the keybinds: 1 the keyboard's, 2 the controller's
    bool mSlotHot = false;  // a keybind slot is under the cursor (the footer says how to clear it)
    Listen mListen = kNotListening;
    int mPickPlayer = -1;  // "Press a button" for this player (-1: not waiting)
    Listen mPick = kNotListening;
    double mPickSince = 0, mPickSettle = 0;
    ImGuiConfigFlags mPickNav = 0;
    int mListenPort = 0, mListenAction = 0;
    bool mListenPad = false;  // waiting for a controller's input (else a key)
    std::vector<std::string> mListenOld;  // what the action had on that device (replaced by the new one)
    double mListenSince = 0.0;
    ImGuiConfigFlags mListenNav = 0;  // the menu's cursor keys before (put back after)
    // Audio: the music controls
    bool mMusicLoaded = false;
    ImGuiKey mMusicKey[kMusicKeys] = { ImGuiKey_None, ImGuiKey_None, ImGuiKey_None };
    int mMusicButton[kMusicKeys] = { -1, -1, -1 };  // SDL's number of the controller button, or -1
    bool mMusicDown[kMusicKeys] = {};               // that button was down at the last look
    std::string mMusicToast;                        // "Now playing: ..." after one of them, in the game
    double mMusicToastFrom = -1.0, mMusicToastFor = 3.5;
    int mMusicStarts = 0;                           // Xg2PcMusicStarts at the last look
};

// a small always-on-top readout of the same numbers (Advanced > Show speed check)
class Xg2StatsWindow : public Ship::GuiWindow {
  public:
    Xg2StatsWindow(std::shared_ptr<Ship::ConsoleVariable> cvars, std::shared_ptr<Ship::Window> window)
        : GuiWindow(cvars, window, kStats, false, "Speed check", ImVec2(-1, -1),
                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking) {
    }

    void Draw() override {
        if (!IsVisible()) return;
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        PortUi::PushStyle();
        ImGui::PushFont(PortUi::Font(15));
        const float m = PortUi::W(0.4f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m * 1.5f, m));
        ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + m, vp->Pos.y + m), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.6f);
        GuiWindow::Draw();
        ImGui::PopStyleVar();
        ImGui::PopFont();
        PortUi::PopStyle();
    }

  protected:
    void UpdateElement() override {
    }
    void DrawElement() override {
        Xg2Stats s = xg2_stats();
        ImGui::Text("%.0f fps  |  %.0f dropped  |  %.0f ticks/s  |  %.2f ticks/frame", s.framesPerSecond,
                    s.droppedPerSecond, s.raceTicksPerSecond, s.ticksPerFrame);
    }
};

// When the game starts: a short note saying how to open the menu, at the bottom of the screen for a few seconds,
// until the player has opened the menu once (gXg2.MenuSeen)
std::atomic<double> sHintFrom{ -1.0 };  // when it was asked for (s, steady clock); -1: not showing
double Seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
class Xg2StartHint : public Ship::GuiWindow {
  public:
    Xg2StartHint(std::shared_ptr<Ship::ConsoleVariable> cvars, std::shared_ptr<Ship::Window> window)
        : GuiWindow(cvars, window, "", true, "Start hint", ImVec2(-1, -1), ImGuiWindowFlags_None),
          mWindow(std::move(window)) {
    }
    void Draw() override {
        const double from = sHintFrom.load();
        if (from < 0.0) return;
        const double t = Seconds() - from;
        if (t >= 7.0 || mWindow->GetGui()->GetMenuOrMenubarVisible()) {  // done, or the menu is open
            sHintFrom = -1.0;
            return;
        }
        const float alpha = t < 0.4 ? (float)(t / 0.4) : t < 6.0 ? 1.0f : (float)(7.0 - t);  // in, hold, out
        PortUi::Toast("##starthint", "Options:  Esc or F1,  or a gamepad's View button", alpha);
    }

  protected:
    void UpdateElement() override {
    }
    void DrawElement() override {
    }

  private:
    std::shared_ptr<Ship::Window> mWindow;
};

std::shared_ptr<Ship::ConsoleVariable> sCvars;

}  // namespace

void Xg2ShowStartHint() {
    if (sCvars && !sCvars->GetInteger(kMenuSeen, 0)) sHintFrom = Seconds();
}

void Xg2InstallMenu(std::shared_ptr<Ship::Context> ctx, std::shared_ptr<Ship::ConsoleVariable> cvars,
                    std::shared_ptr<Ship::Window> window, std::shared_ptr<Ship::ControlDeck> deck) {
    sCvars = cvars;
    Xg2InputUse(window, cvars);  // (port/src/input.cpp: the keyboard's keybinds move with the keyboard)
    // the menus' look (port/src/ui): before the first frame, when ImGui builds its font atlas
    PortUi::Theme theme;  // PortUi's own colours: dark panels, an orange accent
    PortUi::Init(theme, xg2_ui_font, (int)xg2_ui_font_size);
    gShipGuiBeforeNewFrame = PortUi::BeforeNewFrame;  // (the left stick moves the menus' cursor too)
    // the gamepad drives the menu by default (full controller support); the player can turn it off
    if (cvars->GetInteger(kControlNav, -1) == -1) {
        cvars->SetInteger(kControlNav, 1);
    }
    // the picture's scale of the window (Graphics > Internal resolution > Scale of window); libultraship reads it at
    // start-up, this keeps it in step with the setting
    window->SetResolutionMultiplier(cvars->GetFloat(kInternalRes, 1.0f));
    // the menus' open state is a saved setting: quitting with one open would open it again at the next start
    cvars->SetInteger("gXg2.MenuOpen", 0);
    auto gui = window->GetGui();
    gui->AddGuiWindow(std::make_shared<Xg2StatsWindow>(cvars, window));
    gui->AddGuiWindow(std::make_shared<Xg2StartHint>(cvars, window));
    auto menu = std::make_shared<Xg2Menu>(cvars, window, deck);
    menu->SetContext(ctx);
    gui->SetMenu(menu);
}

int Xg2FrameRate(int displayHz) {
    int v = sCvars ? sCvars->GetInteger(kFrameRate, 30) : 30;
    static const char* sEnv = std::getenv("XG2_FPS");  // developer aid: XG2_FPS=0 (display) or a rate
    if (sEnv) v = std::atoi(sEnv);
    if (v == 0) v = displayHz > 30 ? displayHz : 60;  // match the display
    return (std::max)(30, (std::min)(1000, v));
}

bool Xg2HudEdges() {
    return sCvars && sCvars->GetInteger(kHudEdges, 0) != 0;
}

void Xg2PictureApply(bool testMode) {
    extern float g_xg2_picture_depth, g_xg2_picture_black;  // libultraship's interpreter.cpp
    int depth = 0, black = 0;
    if (!testMode && sCvars) {  // test runs draw the original picture, whatever the player's setting
        const int style = (std::clamp)(sCvars->GetInteger(kPictureStyle, 0), 0, kPictureCustom);
        // (Custom never touched: the "N64 on a CRT" values, as the menu shows)
        depth = style == kPictureCustom ? sCvars->GetInteger(kPictureDepth, kPicturePresets[1][0]) : kPicturePresets[style][0];
        black = style == kPictureCustom ? sCvars->GetInteger(kPictureBlack, kPicturePresets[1][1]) : kPicturePresets[style][1];
    }
    // developer aid: XG2_PICTURE=depth,black (slider units), also in test runs (to save frames of a setting)
    static const char* sEnv = std::getenv("XG2_PICTURE");
    if (sEnv) std::sscanf(sEnv, "%d,%d", &depth, &black);
    g_xg2_picture_depth = 1.0f + (std::clamp)(depth, 0, 100) / 100.0f;
    g_xg2_picture_black = (std::clamp)(black, 0, 100) * 0.0015f;
}

// What the game's three "was a cheat entered?" checks read on PC (func_800CCBE8 and func_800CCF40: no lap or
// track record saved; func_800CD200: no contest or Duel win counted): the game's own word, D_80092B8C, or 0
// when the player chose Cheats > Save progress with cheats on (user, 12-11: "allow people to cheat if they
// want"; off unless chosen, as on the N64). Never in a replay test.
extern "C" int xg2_cheats_entered(void) {
    int v;
    std::memcpy(&v, D_80092B8C, 4);
    // SkylineDrop's own cheats count too (a bit the game's words never use; the three checks only ask "any?")
    if (sRefillMode != 0 || sPickupMixLoaded != 0) v |= 0x40000000;
    return sCheatProgress && !xg2_test_mode() ? 0 : v;
}

// SkylineDrop's cheats as the game's code asks for them (the rows: Cheats page, RefillRows and MixRow). Off in a
// replay test and in the game's own demo races (where it has its cheats off too).
static bool SdCheatsOff() {
    int demo;
    std::memcpy(&demo, D_80092B80, 4);
    return xg2_test_mode() || demo != 0;
}
// Weapon refill (src/overlay_2/80100A04.c, a fresh press of fire with the weapon slot empty, a human player):
// how many weapons the choice gives from (0: off), and weapon number i of them
extern "C" int xg2_refill_count(void) {
    int16_t ids[kSdItemCount];
    return SdCheatsOff() ? 0 : SdRefillSet(sRefillMode, sRefillItem, ids);
}
// A race loads the models of only the weapons its pickups hand out (80097040: 800EAFE8 per pickup list), and a
// weapon given without them crashes in its draw (user, 12-12: Mortar was on the track, Ion sidecannon was not).
// - Not into the game's memory: it has no room for more. Once the track is built, a 4-bike demo race had 86 KB
//   left on track 2 and 104 KB on track 5 (12-12, all 12 tracks measured), where the 20 items' models take up to
//   about 150 KB; a demo on track 2 with all 20 loaded crashed building the track. So the cheats' models go to
//   memory of the port's own: the game's loader (800EAFE8 -> 800ABD7C / 800ABE68) takes its memory from the
//   first pool (8004D4A8: D_80090D00, D_80090D04), which is pointed at this one for the call and put back after.
//   Below 4 GB, as the game's 32-bit pointers need (a static of the program's, as the game's own memory is).
// - Only while the race loads: the files the models are copied from (the resource banks, 800ABA58) sit at the
//   top of memory (D_803DA400), which is the screen's frame buffer once the race runs (8005566C). Loaded
//   mid-race, a model's entry read pixels: Mortar switched on mid-race crashed in its draw (80112FE8) on a
//   pointer of garbage (user, 12-12). So every race load (not a replay test or the game's demo) loads all 20,
//   cheats on or not, and Weapon refill switched on mid-race finds them there. The game's own memory and what
//   it does are the same either way; this memory is emptied with each race's new banks (xg2_cheat_pool_reset).
// - Pickup mix: the mix's items as each pickup is set up, before the game's own loop for the pickup's list
//   finds them loaded and so takes nothing from the game's memory.
extern "C" int func_800EAFE8(int n);
extern "C" int D_80090D00, D_80090D04;  // the game's first memory pool (8004D4A8)
alignas(16) static uint8_t sCheatPool[512 * 1024];
static uint32_t sCheatPoolUsed = 0;
extern "C" void xg2_cheat_pool_reset(void) { sCheatPoolUsed = 0; }
static void SdLoad(int id) {
    const int keepAt = D_80090D00, keepRoom = D_80090D04;
    const uint32_t base = xg2_p32_encode(sCheatPool);
    D_80090D00 = (int)(base + sCheatPoolUsed);
    D_80090D04 = (int)(sizeof sCheatPool - sCheatPoolUsed);
    func_800EAFE8(id);
    sCheatPoolUsed = (uint32_t)D_80090D00 - base;
    D_80090D00 = keepAt;
    D_80090D04 = keepRoom;
}
extern "C" void xg2_refill_load(void) {
    if (SdCheatsOff()) return;
    for (int i = 0; i < kSdItemCount; i++) SdLoad(kSdItems[i].id);
}
extern "C" int xg2_refill_weapon(int i) {
    int16_t ids[kSdItemCount];
    const int n = SdRefillSet(sRefillMode, sRefillItem, ids);
    if (n <= 0) return 60;
    return ids[((i % n) + n) % n];  // (its models came with the race: xg2_refill_load)
}
// Pickup mix (src/overlay_2/800EB0E8.c, each pickup as a race loads): the list of weapons the pickup gives, one
// after another each time it comes back, -1 ending a list that starts again and -2 one that is used up (the
// game's own lists, D_8014D138, are the same). With a mix on: the mix's items, from a random one of them; a
// pickup that is used up once taken (-2) stays so, with one random item. start: the pickup's place in its list
// (the game steps on before it shows one, so the one before). The game's random numbers (deterministic)
extern "C" int func_80058940(int16_t n);
static int16_t sMixLoop[4][kSdItemCount + 1];
static int16_t sMixOnce[256][2];  // (more than any track has pickups; used round)
static int sMixOnceNext = 0;
extern "C" int16_t* xg2_pickup_mix(int16_t* list, uint8_t* start) {
    const int mix = SdCheatsOff() ? 0 : sPickupMix;
    sPickupMixLoaded = mix;
    if (mix == 0) return list;
    int16_t ids[kSdItemCount];
    const int n = SdMixSet(mix, ids);
    for (int i = 0; i < n; i++) SdLoad(ids[i]);
    int k = 0;
    while (list[k] >= 0) k++;
    if (list[k] == -2) {
        int16_t* once = sMixOnce[sMixOnceNext++ & 255];
        once[0] = ids[func_80058940((int16_t)n)];
        once[1] = -2;
        return once;
    }
    int16_t* loop = sMixLoop[mix];
    for (int i = 0; i < n; i++) loop[i] = ids[i];
    loop[n] = -1;
    *start = (uint8_t)(func_80058940((int16_t)n) - 1);
    return loop;
}

// What the game's HUD drawing adds to the cheats in force when it asks "no HUD?" (src/funcs/8006D1EC.c, PC
// only): the No HUD cheat's bit with Graphics > Hide race HUD chosen. Only that drawing sees it; the cheat
// words stay as they are. Never in a replay test.
extern "C" int xg2_hud_hidden(void) {
    return sHudHidden && !xg2_test_mode() ? 0x4000 : 0;
}
// Graphics > Hide "Wrong way" (DrawWrongWay), as the game's drawing of the sign asks (src/overlay_2/80109A88.c).
// Never in a replay test.
extern "C" int xg2_wrong_way_hidden(void) {
    return sNoWrongWay && !xg2_test_mode();
}

// Advanced > Disable LOD: the full model at any distance (never in a replay test)
extern "C" int xg2_no_lod(void) {
    return sNoLod && !xg2_test_mode();
}
// Advanced > Race Camera: Improved (user's design, 12-12; it replaced "Modern", a camera locked behind the bike,
// which the user found too rigid: every bump and slope came straight through). The N64's chase camera
// (port/drafts/80097F10.c) hangs on a spring: a speed of its own, pulled toward a spot behind the bike and
// pushed along by the bike's movement, so a slide or a wall leaves it off to the side for a while, the more the
// farther out it is zoomed. Improved keeps that spring (its smoothing, up and down too) and each tick pulls back
// the part of its lag that is sideways to the bike, and trims the lag behind the farther out it is; the D-pad
// zooms out past the N64's farthest (an extra range kept here, 800F2958: the game's own zoom stays 0..1). Only
// what is seen changes; never in a replay test (their fingerprints hash the camera too).
extern "C" int xg2_improved_camera(void) {
    return sImprovedCamera && !xg2_test_mode();
}
// the sliders as the camera uses them: Side Pull and Zoomed-Out Follow 1 at 50 (as tuned), 0 at 0 (the N64's),
// 2 at 100; Track Look-Ahead 1 at 100 (the N64's), 0 at 0
extern "C" float xg2_cam_tune(int which) {
    if (which < 0 || which > 2) return 1.0f;
    return which == 2 ? sCamTune[2] / 100.0f : sCamTune[which] / 50.0f;
}
static float sCamExtra[4];  // the extra zoom, per player, 0..1
extern "C" float xg2_cam_extra(int player) {
    return xg2_improved_camera() && player >= 0 && player < 4 ? sCamExtra[player] : 0.0f;
}
// 800F2958, a player zooming: dir 1 out with the game's zoom at its farthest (grows the extra range), -1 in (1:
// taken from the extra range first, so the game's zoom doesn't move)
extern "C" int xg2_cam_zoom(int player, int dir) {
    if (!xg2_improved_camera() || player < 0 || player >= 4) return 0;
    float& x = sCamExtra[player];
    if (dir > 0) {
        x = (std::min)(1.0f, x + 0.015f);  // (the game's own step)
        return 1;
    }
    if (x <= 0.0f) return 0;
    x = (std::max)(0.0f, x - 0.015f);
    return 1;
}

// What the game's other reads of the cheats in force add on PC (the files that define D_80092B88 through
// this): the bits of the look cheats chosen as Graphics options (kLookOptions). Never in a replay test.
extern "C" int xg2_look_bits(void) {
    return xg2_test_mode() ? 0 : sLookBits;
}
