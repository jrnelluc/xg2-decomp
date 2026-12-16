# Changelog

What changed in each release of SkylineDrop, the decompilation and native port of Extreme-G 2 (N64), newest
first. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow
[Semantic Versioning](https://semver.org/).

<!--
How this file is kept (not shown on GitHub):
- Every change a player can notice gets its line in the same commit that makes it, under "Unreleased", in
  Added (new things), Changed (things that work differently) or Fixed (bugs).
- release-1.0 collects 1.0.x bug fixes; master collects the next bigger version. A fix made on release-1.0
  and copied to master is listed on both.
- Left out: test and build tools, matched functions that change nothing in play, internal clean-up.
  A match that fixes something a player can see or hear does get a "Fixed" line.
- At release: rename "Unreleased" to "[VERSION] - YYYY-MM-DD" and start a new empty "Unreleased" above it.
  That section is the release notes.
-->

## [Unreleased]

### Added
- Native macOS support for Apple Silicon (arm64, Metal; macOS 14.0 and newer).

### Fixed
- Changing volume with an existing save no longer crashes on Apple Silicon.
- Dropdowns extending past the edge of a macOS window now open safely.
- Minimizing on macOS stops rendering while gameplay and audio continue.
- Returning to Bike Select under heavy load no longer tries to open a menu twice.
- F1 now toggles Options when the game uses an overlay without a menu bar.

## [1.0.3] - 2026-12-15

### Changed
- Graphics > Picture Style is a drop-down list like the other choices, easier to change with a controller.
- In the options menu, Up on the first page in the list goes round to Quit Game, and Down on Quit Game back to
  the first page. The list lights up only the item the cursor is on (Resume and Quit Game in orange too).

### Fixed
- Fixed the Laser Mine in one-player races: the camera that follows the mine started from the wrong place on
  the track, so it showed a blue box instead of the mine, or the game froze while it searched for it (seen in
  Arcade and Practice, on Anville).
- The first-start ROM screen lists only files that really are the Extreme-G 2 ROM (or a .zip with it inside).
  It used to list any .zip with "xg2" or "Extreme" in its name, including SkylineDrop's own download, and
  showed a ROM twice when it was in a "roms" folder.
- Volume changes in the options menu are saved at once. They used to wait for the game's next save, and were
  lost if the game was closed first.

## [1.0.2] - 2026-12-14

### Fixed
- Fixed a crash when pressing R on the bike select (Enter Name and the button layout).
- The Keybinds menu now matches the button layout you set with R on the bike select, and rebinding an action there
  changes the right button. A line under the list names the driver profile the layout comes from.

## [1.0.1] - 2026-12-13

### Changed
- The Linux AppImage's icon is the red SkylineDrop icon, as on the store pages.

### Fixed
- Windows: the game no longer closes at start-up (a black window, then nothing) when your Downloads, Desktop or
  Documents folder holds a file whose name has characters like Japanese text or emoji. It happened while the game
  looked for your ROM; the save, PC music and PC sound file lists had the same problem.
- Removed unneeded build information from the program and its crash logs.

## [1.0.0] - 2026-12-12

First release. SkylineDrop is a native port of Extreme-G 2 (N64, USA), built from the decompiled game code, for 64-bit
Windows 10/11 and Linux (Steam Deck included, native or through Proton). You supply your own ROM: the game asks
for it at the first start and keeps a copy. No game data comes with the download.

The whole game plays: single races, practice, the championship, and split-screen races and battle arenas for
up to four players, with music, sound and saves.

### Added

- Internal resolution up to 8K, or your window size.
- Widescreen in any window shape, split screen included, with a "Fit HUD to Screen" option or the N64's 4:3 HUD.
- Advanced page: everything that changes the game from the N64, in sections (Camera, Detail, HUD, Just for
  Fun). Graphics keeps the PC's display settings.
- Option to hide the flashing WRONG WAY sign.
- Disable LOD: bikes and track objects at full detail at any distance (the N64 draws simpler models further
  away, and in split screen even up close).
- Menu names, buttons and choices in Title Case (Quit Game, Overhead Camera, Unlimited Nitros).
- SkylineDrop race camera: keeps the N64 camera's smooth follow, but doesn't hang off to the side or trail far
  behind when zoomed out, and zooms out further. The N64's camera is one switch away. Three sliders (Side Pull,
  Zoomed-Out Follow, Track Look-Ahead) show each camera's values, and changing them makes your own "Custom" camera.
- Uncapped frame rate (up to 1,000 fps) with smooth in-between frames, while races keep the N64's pace.
- Draw distance up to 5x, or no pop-in at all.
- Picture style: a darker, deeper picture, like the game on a CRT. Dark and middle tones get deeper while white
  and the lights stay bright. Step through "N64 on a CRT" (matched by eye against a real N64 on a CRT), "Night"
  and "Midnight"; each style's two values, depth and black level, are shown under it, and changing them makes
  your own "Custom" style. "Original", the default, leaves the picture exactly as it was.
- Graphics options: anti-aliasing, texture filtering, VSync, fullscreen, DirectX 11 or OpenGL.
- Every shader is prepared once at the first start, so nothing compiles mid-race.
- Any gamepad or keyboard, fully remappable, N64 controllers included. Any device can be given to any player.
- Rumble and saves at the same time, with adjustable rumble strength.
- Emulated Controller Pak saves (`.mpk`) with import and export (DexDrive files too) and automatic backups.
- Music: the N64 soundtrack, or, with the 1999 PC version installed (Steam), its CD soundtrack, the Extreme-G,
  XG3 and XGRA soundtracks, or Jukebox (all of them shuffled, none repeated until each has played).
- Music controls while racing: previous track, next track and pause, on keys or buttons of your choice (RB and
  the right stick's click to start with; player 1's controller in split screen), with an optional pop-up
  showing the track's name.
- Sound effects, music and speech volume in the options menu: the game's own settings, saved with its options.
- The mouse pointer hides 2 seconds after the mouse last moved, or as soon as a controller is used.
- Freezes are written to the log, and the next start notes it when the last run ended unexpectedly.
- Experimental: the PC version's sound effects, read from your own install.
- Options menu at any time: Esc or F1, or the View (Back) button on a gamepad. On a gamepad the left stick moves
  through it like the D-pad, the right stick scrolls the page, and LB / RB change page.
- Cheats page in the options menu: nine of the game's own cheat codes (the ones typed as a rider name on the
  N64) as on/off switches, each with a short description. Most work straight away, in the middle of a race too; the
  ones the game sets up while a race loads say "Next Race" when switched on mid-race. While any is on, records
  are not saved and winning a contest league doesn't unlock the next league or bike: the page list shows how
  many are on, and a short message says so when a race ends (it can be turned off). "Save Progress with Cheats
  On" lifts that: off unless you choose it, as on the N64.
- Two cheats of SkylineDrop's own, under the N64 ones: Item Refill (press fire with no item for a new one from
  a set you choose: the regular weapons, every item, the power weapons, or one item of your choice) and
  Pickup Mix (every pickup on the track gives power weapons, mines, or anything: Overkill, Tripwire, Chaos).
- Five of the N64's cheat codes are ordinary Advanced options: Hide Race HUD, Overhead Camera, Rolling Camera, Blocky
  Textures and Grid Look. They don't count as cheats, so records and progress are saved as usual with them on.
- Unlocks, in their own section of the Cheats page: what the N64's passwords do, without typing one (the contest
  leagues, Duel, the superbikes, the second riders, every track and its mirrored versions). Unlike a cheat, an
  unlock is added to your saved progress and stays.

### Known issues

- OpenGL fullscreen: some graphics drivers flicker the screens for a moment when the game goes fullscreen.
  DirectX 11 (the default) doesn't.
- Two monitors with different refresh rates: a window on the faster one can be held to the main monitor's rate.
  Fullscreen gets the full rate.
- Steam Controller and Steam Deck: started outside Steam while Steam is running (on the Deck: from Desktop
  Mode), the controls stay on Steam's desktop layout (mouse and keyboard), so presses can arrive twice or as
  clicks. Add the game to Steam as a non-Steam game and start it from there, or quit Steam first.

[Unreleased]: https://github.com/jrnelluc/xg2-decomp/compare/v1.0.3...HEAD
[1.0.3]: https://github.com/jrnelluc/xg2-decomp/releases/tag/v1.0.3
[1.0.2]: https://github.com/jrnelluc/xg2-decomp/releases/tag/v1.0.2
[1.0.1]: https://github.com/jrnelluc/xg2-decomp/releases/tag/v1.0.1
[1.0.0]: https://github.com/jrnelluc/xg2-decomp/releases/tag/v1.0.0
