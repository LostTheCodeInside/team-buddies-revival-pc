<p align="center"><img src="docs/images/banner.svg" width="100%" alt="Team Buddies: native port for Windows, Linux and Mac"></p>

<p align="center">
  <a href="../../releases/latest"><img src="docs/images/download-windows.svg" height="40" alt="Download for Windows"></a>
  <a href="../../releases/latest"><img src="docs/images/download-linux.svg" height="40" alt="Download for Linux"></a>
  <a href="../../releases/latest"><img src="docs/images/download-macos.svg" height="40" alt="Download for Mac"></a>
</p>

<p align="center">
  <a href="#getting-started">Getting started</a> ·
  <a href="#online-play">Online play</a> ·
  <a href="docs/PLAYING.md">Players' guide</a> ·
  <a href="docs/BUILDING.md">Building</a> ·
  <a href="CHANGELOG.md">Changes</a>
</p>

*Team Buddies* (PlayStation, 2000) as a native 64-bit program for Windows, Linux and macOS (Apple Silicon): the game's
program is statically recompiled to C++, and native code takes the place of the PlayStation hardware (GPU, sound,
CD-ROM, BIOS). No emulator and no BIOS file.

> [!IMPORTANT]
> Bring your own disc: you need a disc image of the **USA release (SLUS-00869)**. Nothing from the game is included.

<p align="center">
  <img src="docs/images/launcher-play.png" width="49%" alt="The launcher: disc, controllers, saves and keys">
  <img src="docs/images/launcher-settings.png" width="49%" alt="The launcher's graphics settings">
</p>

## Features

| Feature | In this port (and on the PlayStation) |
|:---:|---|
| <img src="docs/images/tile-picture.svg" width="36" alt=""><br>**Picture** | 1x–8x or your screen's resolution, widescreen, FXAA, MSAA and SSAA, xBR textures, HD text and HUD numbers<br><sub>PlayStation: 320×240, 4:3</sub> |
| <img src="docs/images/tile-framerate.svg" width="36" alt=""><br>**Frame&nbsp;rate** | 60 fps or more (up to 500, or your monitor's rate) at the game's own speed<br><sub>PlayStation: 30 fps in battle</sub> |
| <img src="docs/images/tile-loading.svg" width="36" alt=""><br>**Loading** | About a second, online too<br><sub>PlayStation: up to 12 seconds</sub> |
| <img src="docs/images/tile-online.svg" width="36" alt=""><br>**Multiplayer** | [Online](#online-play) for 2–6 players with a whole screen each (experimental), or up to 4 on one PC<br><sub>PlayStation: up to 4 on one TV</sub> |
| <img src="docs/images/tile-controllers.svg" width="36" alt=""><br>**Controllers** | Xbox, DualSense, DualShock 4, Switch Pro and more, with rumble and analog movement; full keyboard play; every key and button can be changed; the button prompts follow what you use |
| <img src="docs/images/tile-saves.svg" width="36" alt=""><br>**Saves** | Files, with the previous version of each kept<br><sub>PlayStation: memory card</sub> |
| <img src="docs/images/tile-launcher.svg" width="36" alt=""><br>**Launcher** | Settings, disc check, saves, patch notes; updates itself |
| <img src="docs/images/tile-discord.svg" width="36" alt=""><br>**Discord** | Your status shows where you are: menus, story map, battle |

The hardware renderer uses Direct3D 11 on Windows and Vulkan on Linux and macOS; a software renderer (the one used
without Vulkan drivers) draws the original picture.

## Getting started

1. **Download** the file for your system from [Releases](../../releases/latest) and unpack it into a folder you can
   write to (on Windows not Program Files).
2. **Run the launcher** and choose the `.cue` of your disc.
3. **Press Play.** From then on the launcher offers new versions by itself.

| System | File, launcher and what it needs |
|---|---|
| **Windows** | `TeamBuddies-<version>-win.zip`, run `TeamBuddiesLauncher.exe`<br>Windows 10/11 64-bit and a Direct3D 11 graphics card.<br>"Windows protected your PC"? Choose **More info → Run anyway** (the programs aren't code-signed). |
| **Linux**<br>(experimental) | `TeamBuddies-<version>-linux-x86_64.tar.gz`, run `./TeamBuddiesLauncher`<br>x86-64, glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36 or later), X11 or Wayland; Vulkan drivers for the hardware renderer; the system's libcurl for updates. Not yet tested on Linux hardware. |
| **Mac**<br>(experimental) | `TeamBuddies-<version>-macos-arm64.tar.gz`, run `./TeamBuddiesLauncher`<br>Apple Silicon (M1 or later) and macOS 26 or newer.<br>The build isn't notarized: after unpacking, run `xattr -dr com.apple.quarantine .` once in Terminal in that folder. |

## Online play

2–6 players, each on their own PC with the whole screen. Pick **ONLINE** on the main menu:

| Choose | To |
|---|---|
| **QUICK MATCH** | join a game with other players (up to 6) |
| **ROOM LIST** | pick an open public room to join |
| **CREATE ROOM** | make your own room, public or private, with a 5-letter room code (up to 6 players) |
| **JOIN GAME** | type a friend's room code |

1. **Waiting room:** see who is there, their ping and who is ready.
2. **Battle:** the host picks one. Every map, battle type and toy is open, whatever your story progress
   (with 5 or 6 players: two more bases on every map, and two neutral teams in Capture instead of four).
3. **Teams:** everyone picks a colour, and the host starts.

If a player leaves, the others play on; if the host leaves, the game ends for everyone.

No port forwarding is needed: the project's matchmaking server connects the players and passes their data along where a
direct connection fails. You can also run your own ([server/](server/)) or connect by address.

> [!NOTE]
> Online play is still experimental: expect some connection problems or desyncs. Everyone needs the same disc image and
> the same version of the game. Windows with Mac and Windows with Linux are tested; Linux with Mac is not yet. More in the
> [players' guide](docs/PLAYING.md).

## Custom levels and the level editor

Custom levels are `.tbmap` files in the `maps` folder next to the game: BATTLE SELECT lists them after the game's
maps, and online the host's level goes to the players that lack it before the battle.

A `.tbmap` is a zip holding `manifest.json` (id, name, author, the game's map it stands in for, battle types), the
level (`level.bind`, or its 7 files in `level/`: textures, models, placements, terrain, collision, AI paths) and
optional `textures/` (pictures drawn in place of the game's textures). Nothing in it runs as code; a level can be up
to 8 MB, far more than the disc's.

- The launcher's **Maps** page adds (from a file), removes, plays and edits them.
- The launcher's **Editor** page downloads the [level editor](https://github.com/mattiadelfranco/teambuddies-level-editor)
  with everything it needs and opens it in the browser; Export .tbmap puts the level on the Maps page.
- More: [docs/CUSTOM_LEVELS.md](docs/CUSTOM_LEVELS.md) (using them) and
  [docs/TBMAP_FORMAT.md](docs/TBMAP_FORMAT.md) (the format, for tools).

## Building

C++17: Visual Studio 2022 Build Tools with `build.bat` on Windows, GCC or Clang and SDL 3.4 with `build.sh` on Linux,
Apple clang with SDL 3.4 and MoltenVK with `build_mac.sh` on macOS. All of them recompile the game from your own disc
image, so nothing builds without it. Details, layout and tests: [docs/BUILDING.md](docs/BUILDING.md).

## Legal notice

- This is a fan project. It is not made, endorsed or supported by the game's developer or publishers, or
  anyone who holds rights to the game.
- This repository and its releases contain **no game data**: no disc image, no files from the disc, no
  graphics, sound, music or movies. The game's executable holds the game's program translated to native code
  only; at every start it reads the game's data from your disc image.
- To play you need your own copy of the USA disc. Other regions are not supported.
- The project sells nothing.

## Credits and licence

SDL3 (zlib), Hyllian's xBR-lv2 (MIT) and others: [docs/CREDITS.md](docs/CREDITS.md).

[GPL-3.0-or-later](LICENSE). The original game, its data, names and trademarks belong to their owners and are
not covered by this licence. Code adapted from other projects keeps its own notice (`licenses/`).
