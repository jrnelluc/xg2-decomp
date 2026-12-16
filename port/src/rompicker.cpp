// port/src/rompicker.cpp: the first-run screen that asks for the player's ROM (nothing from the game ships with
// the port). It lists the N64 ROM files it finds in the usual places, so a gamepad is enough; Browse opens a
// Windows file dialog for anywhere else. The choice is checked (Xg2CheckRom, plain-words reasons) and kept in
// the settings (Game.ROM), so the screen shows only until a good ROM is chosen.
#include <ship/window/Window.h>
#include <fast/Fast3dWindow.h>
#include <ship/window/gui/Gui.h>
#include <ship/window/gui/GuiWindow.h>
#include <ship/config/ConsoleVariable.h>
#include <imgui.h>
#include <SDL3/SDL_dialog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "version.h"
#include "menu.h"
#include "romdata.h"
#include "ui/portui.h"

namespace {
namespace fs = std::filesystem;

std::string U8(const fs::path& p) {  // a path as UTF-8 in a plain string (C++20's u8string is char8_t)
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

// a ROM file or a .zip, by its name; the search then lists only those that hold our ROM (Xg2IsOurRomFile: 12-14,
// listing every zip named "xg2" or "extreme" showed the game's own download and HUD packs as ROMs).
// The name as UTF-8: path::string() converts to the Windows code page and throws for a name it cannot hold
// (Japanese, emoji...), which closed the game before the picker showed (one such file in Downloads was enough).
bool IsRomName(const fs::path& p) {
    std::string ext = U8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return ext == ".zip" || ext == ".z64" || ext == ".n64" || ext == ".v64";
}

// N64 ROM files in the game's folder and the user's Downloads, Desktop and Documents (and a roms / N64 folder
// in any of them), as UTF-8 paths. Linux: the same folders in the home folder, and EmuDeck's ROM folder
// (~/Emulation/roms/n64, the usual place on a Steam Deck)
std::vector<std::string> FindRoms() {
    std::vector<fs::path> dirs = { fs::current_path() };
#ifdef _WIN32
    const wchar_t* home = _wgetenv(L"USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (home) {
        for (const char* sub : { "Downloads", "Desktop", "Documents" }) dirs.push_back(fs::path(home) / sub);
    }
    std::vector<fs::path> more;
    for (auto& d : dirs)
        for (const char* sub : { "roms", "ROMs", "N64", "n64" }) more.push_back(d / sub);
    dirs.insert(dirs.end(), more.begin(), more.end());
#ifndef _WIN32
    if (home) dirs.push_back(fs::path(home) / "Emulation" / "roms" / "n64");
#endif
#ifdef __APPLE__
    if (home) {
        dirs.push_back(fs::path(home) / "Library" / "Application Support" / XG2_NAME);
        dirs.push_back(fs::path(home) / "Library" / "Application Support" / "OpenEmu" / "Game Library" / "roms" /
                       "Nintendo 64");
    }
#endif
    std::vector<std::string> out;
    std::vector<fs::path> seen;
    for (auto& d : dirs) {
        std::error_code ec;
        if (!fs::is_directory(d, ec)) continue;
        // the same folder by another name (Windows: "roms" and "ROMs" are one folder, which listed its ROMs twice)
        bool again = false;
        for (auto& s : seen) again = again || fs::equivalent(d, s, ec);
        if (again) continue;
        seen.push_back(d);
        for (auto& e : fs::directory_iterator(d, ec)) {
            if (e.is_regular_file(ec) && IsRomName(e.path())) {
                std::string s = U8(e.path());
                if (std::find(out.begin(), out.end(), s) == out.end() && Xg2IsOurRomFile(s)) out.push_back(s);
            }
        }
    }
    return out;
}

class RomPicker : public Ship::GuiWindow {
  public:
    RomPicker(std::shared_ptr<Ship::ConsoleVariable> cvars, std::shared_ptr<Ship::Window> window, std::string why)
        : GuiWindow(cvars, window, "gXg2.RomPickerOpen", true, XG2_NAME ": Choose Your ROM", ImVec2(-1, -1),
                    PortUi::kScreenFlags),
          mWhy(std::move(why)) {
        mFound = FindRoms();
    }
    std::string Picked() {
        std::lock_guard<std::mutex> lock(mMutex);
        return mPicked;
    }
    void Draw() override {
        if (!IsVisible()) return;
        if (!mFocused) {
            ImGui::SetNextWindowFocus();
            mFocused = true;
        }
        PortUi::BeginScreen(44.0f, 27.0f);
        GuiWindow::Draw();
        PortUi::EndScreen();
    }

  protected:
    void UpdateElement() override {
    }
    void DrawElement() override {
        std::string browsed;  // taken out under the lock, tried outside it (Try locks too)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            browsed.swap(mBrowsed);
        }
        if (!browsed.empty()) Try(browsed);
        PortUi::Header(XG2_NAME, "Choose Your ROM");
        if (PortUi::BeginBody()) {
            ImGui::TextWrapped(XG2_NAME " plays from your own copy of Extreme-G 2 (US version). Choose the ROM file "
                               "(.z64, .n64 or .v64, or a .zip with it inside). The game keeps a copy in its own "
                               "folder, so you only do this once and can move the original afterwards.");
            ImGui::Spacing();
            if (!mFound.empty()) {
                ImGui::SeparatorText(mFound.size() == 1 ? "Your Extreme-G 2 ROM, Found on This PC"
                                                        : "Extreme-G 2 ROMs Found on This PC");
                for (auto& path : mFound) {
                    if (ImGui::Selectable(path.c_str())) Try(path);
                    PortUi::Describe("Use this file.");
                }
            } else {
                PortUi::Hint("No Extreme-G 2 ROM found in the game's folder, Downloads, Desktop or Documents.");
            }
            ImGui::Spacing();
            if (ImGui::Button("Browse...")) {
                static const SDL_DialogFileFilter kFilter[] = { { "N64 ROM", "z64;n64;v64;zip" },
                                                                { "All Files", "*" } };
                SDL_ShowOpenFileDialog(OnBrowse, this, nullptr, kFilter, 2, nullptr, false);
            }
            PortUi::Describe("Choose the file yourself, from anywhere on this PC.");
            ImGui::SameLine();
            if (ImGui::Button("Look Again")) mFound = FindRoms();
            PortUi::Describe("Search the usual places again (after copying the ROM into the game's folder, say).");
            ImGui::SameLine();
            if (ImGui::Button("Quit")) GetWindow()->Close();
            if (!mError.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.55f, 0.45f, 1.0f));
                ImGui::TextWrapped("%s", mError.c_str());
                ImGui::PopStyleColor();
            }
        }
        PortUi::EndBody();
        PortUi::Footer("Or put the ROM in the game's folder and choose Look again.", "D-Pad  Move        A  Choose",
                       "Arrow Keys and Enter, or the Mouse");
    }

  private:
    void Try(const std::string& path) {
        std::string why = Xg2CheckRom(path);
        if (why.empty()) {
            std::lock_guard<std::mutex> lock(mMutex);
            mPicked = path;
            mError.clear();
        } else {
            mError = U8(fs::u8path(path).filename()) + ": " + why;
        }
    }
    static void OnBrowse(void* self, const char* const* files, int) {  // SDL's dialog thread
        if (!files || !files[0]) return;
        auto* p = (RomPicker*)self;
        std::lock_guard<std::mutex> lock(p->mMutex);
        p->mBrowsed = files[0];
    }

    std::string mWhy, mError, mPicked, mBrowsed;
    std::vector<std::string> mFound;
    std::mutex mMutex;
    bool mFocused = false;
};

}  // namespace

std::string Xg2PickRom(std::shared_ptr<Ship::ConsoleVariable> cvars, std::shared_ptr<Ship::Window> window,
                       const std::string& why) {
    cvars->SetInteger("gXg2.RomPickerOpen", 1);  // (its visibility setting; closed last time it was used)
    auto picker = std::make_shared<RomPicker>(cvars, window, why);
    window->GetGui()->AddGuiWindow(picker);
    std::string path;
    // an empty frame (only G_ENDDL): RunGuiOnly would draw no GUI windows, a full frame does
    static uint32_t kEmptyList[2] = { 0xDF000000u, 0 };
    auto fast = std::dynamic_pointer_cast<Fast::Fast3dWindow>(window);
    // the gamepad and the keyboard drive this screen (the options menu, which libultraship sets these for,
    // can be opened over it and clears them when it closes: so they are set every frame)
    constexpr ImGuiConfigFlags kNav = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    const ImGuiConfigFlags navBefore = ImGui::GetIO().ConfigFlags & kNav;
    while (window->IsRunning()) {
        ImGui::GetIO().ConfigFlags |= kNav;
        window->HandleEvents();
        if (fast) fast->DrawAndRunGraphicsCommands((Gfx*)kEmptyList, {});
        else window->RunGuiOnly();
        path = picker->Picked();
        if (!path.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    picker->Hide();
    ImGui::GetIO().ConfigFlags = (ImGui::GetIO().ConfigFlags & ~kNav) | navBefore;
    return path;
}
