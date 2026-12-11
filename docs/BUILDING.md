# Building

Building needs your own disc image of *Team Buddies* (USA, SLUS-00869): the recompiler reads the game's
executables from it. Nothing from the game is in this repository.

Stack: C++17, MSVC (Visual Studio 2022 Build Tools, C++ workload + Windows SDK), Direct3D 11, XAudio2,
Direct2D/DirectWrite (launcher), SDL3 3.4 for controllers (`third_party/SDL3`, zlib licence; `SDL3.dll` is
copied next to the exe).

```
build.bat            :: recompile from "..\Team Buddies.cue" and build everything
build.bat runtime    :: rebuild only the runtime (and the launcher)
build.bat launcher   :: rebuild only the launcher
```

Set `DISC=path\to\game.cue` to use another location for the disc image, `GEN` for the recompiled code's folder
(default `generated\`), `RECOMP_FLAGS` (e.g. `--no-patches`) and `SEEDS` for the hand-written seeds file (default
`extra_seeds.txt`). The result is in `build\`
(`TeamBuddiesLauncher.exe`, `TeamBuddies.exe`, `SDL3.dll`). `build.bat sdl` makes `build\TeamBuddiesSDL.exe`,
a test build of the Linux code paths (SDL3 platform layer, Vulkan renderer) on Windows; it is not shipped.

**Windows programs built on Linux (clang-cl), for testing:** `tools/build_clangcl.sh` builds the same Windows
game and launcher on Linux, with the same sources and switches as `build.bat`, using LLVM's `clang-cl`,
`lld-link` and `llvm-rc` (an official LLVM release) against the MSVC CRT and the Windows SDK as
[xwin](https://github.com/Jake-Shadle/xwin) lays them out (`xwin --accept-license splat --output <dir>`; this
downloads Microsoft's packages, under Microsoft's licence). Releases are still built with MSVC; this build is for
contributors without Windows and as a second compiler's check of the code.

```
tools/build_clangcl.sh            # recompile from "../Team Buddies.cue" and build everything
tools/build_clangcl.sh runtime    # rebuild only the runtime (and the launcher)
tools/build_clangcl.sh launcher   # rebuild only the launcher
```

`LLVM` (the LLVM release folder, default `~/toolchains/LLVM-23.1.3-Linux-X64`), `XWIN` (xwin's output, default
`~/toolchains/xwin`), `OUT` (default `build-clangcl/`), `DISC`, `GEN`, `RECOMP_FLAGS`, `SEEDS`, `GAME`, `JOBS` and
`CXX` (the host compiler for the recompiler) can be set. It adds `-fwrapv` and `-ffp-contract=off` to build.bat's
switches, so the game runs the same as the MSVC build and plays online with it.

**Linux:** GCC or Clang (C++17) and SDL 3.4 (`pkg-config sdl3`, or `SDL3_DIR` = its install prefix, whose
`libSDL3.so.0` is then copied next to the game). The window, sound, controllers and the Vulkan renderer (SDL
GPU) come from SDL3. The launcher (`TeamBuddiesLauncher`) draws with SDL3 too; it opens the system's libcurl
and libcrypto only when it updates.

```
./build.sh            # recompile from "../Team Buddies.cue" and build everything
./build.sh runtime    # rebuild only the runtime (and the launcher)
./build.sh launcher   # rebuild only the launcher
```

`DISC`, `OUT` (default `build-linux/`), `GEN`, `RECOMP_FLAGS`, `SEEDS`, `GAME`, `CXX` and `JOBS` can be set. The game links its C++ runtime in and
finds `libSDL3.so.0` next to itself, so the build folder runs as it is.

**macOS (Apple Silicon):** Xcode command line tools and `brew install sdl3 molten-vk` (or `SDL3_DIR` = SDL3's
install prefix). The programs are built for macOS 26 or newer (`MACOSX_DEPLOYMENT_TARGET`).
The Vulkan renderer runs on Metal through MoltenVK. The launcher is the Linux one (SDL3);
for updates it uses the system's libcurl, CommonCrypto and Security.framework.

```
./build_mac.sh            # recompile from "../Team Buddies.cue" and build everything
./build_mac.sh runtime    # rebuild only the runtime (and the launcher)
./build_mac.sh launcher   # rebuild only the launcher
```

`DISC`, `OUT` (default `build-macos/`), `GEN` (the recompiled code, default `generated/`), `RECOMP_FLAGS`,
`SEEDS` (default `extra_seeds.txt`), `GAME`, `CXX` and `JOBS` can be set. `libSDL3.0.dylib` and `libMoltenVK.dylib`
are copied next to the game and everything is signed ad hoc (not notarized). It builds with `-ffp-contract=off`
so arm64 rounds floats like x86 and online play stays in step with Windows and Linux.

**The European disc (SCES-02986), experimental:** the port's patches and hooks (five and six players, the online
menus, the extra maps) and the runtime's RAM addresses are the USA build's, so a second set exists for the
European build: `recomp/region_pal.inc` (the recompiler picks `region_usa.inc` or `region_pal.inc` by the boot
executable) and `runtime/region_pal.inc` (`runtime/region.h`: `ra(address)` gives the European place of a USA
address when the recompiled code is the European build's, `rec_region.h`). The runtime takes the disc its
recompiled code names (`game_exe()`, `game_code()` in `rec.h`: the saves go to `savedata/SCES-02986/`) and runs
at the PAL rate (the display mode the game sets picks 314 lines of 2168 cycles, 49.75 Hz, or NTSC's 263 of 2152).

```
GAME=TeamBuddiesEU SEEDS=$PWD/extra_seeds_pal.txt GEN=$PWD/generated-pal \
    DISC="path/to/Team Buddies (Europe) (En,Es,It).cue" ./build_mac.sh
```

`GAME` names the game's file: `TeamBuddiesEU` goes next to the USA build's `TeamBuddies` in the same folder (its
objects in `obj-TeamBuddiesEU/` and `gen-TeamBuddiesEU/`), with one launcher and one `teambuddies.ini` for both.
The launcher reads which disc the chosen `.cue` is and starts `TeamBuddies` for the USA disc and `TeamBuddiesEU`
for the European one (it says so when that game is not in the folder). `misses.txt` is shared by the two games:
keep `./build_mac.sh misses` to one of them at a time.

The same with `./build.sh` on Linux. On Windows `set GAME=TeamBuddiesEU`, `set SEEDS=extra_seeds_pal.txt`,
`set GEN=generated-pal` and `set DISC=...` before `build.bat`: `build\TeamBuddiesEU.exe` goes next to the USA
build's `TeamBuddies.exe` (objects in `build\obj-TeamBuddiesEU\` and `build\gen-TeamBuddiesEU\`).

`extra_seeds_pal.txt` holds the code the recompiler misses on that disc, like `extra_seeds.txt` for the USA one.
`RECOMP_FLAGS=--no-patches` recompiles a disc plain, without any patch table (also a build of the game that has
none). Both `region_pal.inc` files are made by `python tools/region_pal.py <USA .cue> generated/ <European .cue>
generated-pal/`: the two builds share their source, so it pairs their functions and carries every address over;
the few it cannot pair are checked by hand (`recomp --dis`) in its OVERRIDES. The extra maps are built from the
European archive too (`cdrom.cpp` knows each disc's layout: the level block starts at entry 213 on the USA disc and
513 on the European one, the same bytes), but keep Quarry's loading picture: the European disc draws its own
pictures at 640 x 512, not the 640 x 480 ones the extra maps' letters are cut from. A European build cannot play
online with a USA one (other code, other RAM), and the matchmaking server keeps them apart by build.

**The other European disc (SCES-01923, En/Fr/De), experimental:** the same code as SCES-02986 at the same addresses,
but one table in `SYS.BIN` is 480 bytes shorter, so its data, the engine and the overlays sit 0x1E0 lower. It has
its own tables, `region_sces01923.inc` in `recomp/` and `runtime/`, made by the same script from that disc
(`tools/region_pal.py` picks the build by the boot executable; `rec_region.h` names the runtime's table), the same
`extra_seeds_pal.txt`, its saves in `savedata/SCES-01923/`, and its level block starts at entry 473:

```
GAME=TeamBuddiesEU2 SEEDS=$PWD/extra_seeds_pal.txt GEN=$PWD/generated-sces01923 \
    DISC="path/to/Team Buddies (Europe) (En,Fr,De).cue" ./build.sh
```

`TeamBuddiesEU2` is the name the launcher starts for this disc, next to the other two. It plays online only with the
same disc. Its language screen still shows: the launcher's language setting is SCES-02986's alone for now.

**Shaders:** `runtime/shaders/*.hlsl` are the one source of both renderers. After editing them run
`python tools/build_shaders.py`: it writes the HLSL includes that Direct3D 11 compiles at start and the
SPIR-V for Vulkan (`runtime/sdl/shaders_spirv.inc`), with DXC (SPIR-V support; `DXC` = its path). The outputs
are committed, so building needs no shader compiler.

## Layout

| Folder | What it is |
|---|---|
| `recomp/` | The recompiler: reads the executables from the disc image and writes C++ to `generated/` |
| `runtime/` | Native replacement of the PS1 hardware and kernel, renderers, input, audio; the Win32 / Direct3D 11 platform |
| `runtime/sdl/` | The SDL3 platform (Linux): window, audio, input, Vulkan presenter and renderer, online dialogs, UPnP |
| `runtime/shaders/` | The renderers' HLSL (`gpu.hlsl`, `present.hlsl`) and what `tools/build_shaders.py` makes of it |
| `launcher/` | `TeamBuddiesLauncher.exe`: settings, disc choice, patch notes and Play (Direct2D) |
| `server/` | `tbmatch`, the matchmaking and relay server for online play (Linux: `g++ -std=c++17 -O2 -static -o tbmatch tbmatch.cpp`) |
| `tools/` | Small helpers (disc file lister/extractor, icon, README pictures, HD text catalogue, release package) |
| `generated/` | Output of the recompiler: the game's code, never committed or published on its own |
| `build/` | Build output |

## How it works

1. `recomp` parses `SYSTEM.CNF` and `OVERLAY.DAT` to find the main executable and its code overlays (SYS,
   ENG, GAME, MNU, ROT, MPLR, TUTO), discovers functions (call targets, function pointers in data, jump
   tables) and emits one C++ function per MIPS function.
2. Overlays that share an address (GAME/MNU/ROT/MPLR) are told apart at run time by checking which one is
   currently in memory.
3. Code the recompiler missed runs in a fallback interpreter and is logged to `misses.txt`. Every build feeds
   the hand-written `extra_seeds.txt` back into the recompiler; `build.bat misses` (`./build.sh misses`,
   `./build_mac.sh misses`) feeds `misses.txt` in as well, so a rebuild turns that code into native code. A
   plain build leaves `misses.txt` out on purpose: online play needs the same game build on every platform, so
   move a real find into `extra_seeds.txt` instead.

## Testing

The game runs unattended with test-only environment variables (listed in `CHANGELOG.md`): `TB_INPUT` plays a
scripted pad (`700=start;712=;...`: pressed at vblank 700, released at 712), `TB_FRAMES` quits after that many
vblanks, `TB_SHOT_AT` / `TB_SHOT_DIR` save screenshots, `TB_HIDDEN` runs without a window or sound, `TB_TURBO`
fast-forwards. With `log_level = 2` the log has a RAM fingerprint per second: emulation must stay deterministic,
so the same input gives the same fingerprints whatever the graphics settings.

## Release package

`tools\package_release.ps1 -Version 0.2.0` takes a fresh `build\` and writes
`dist\TeamBuddies-0.2.0-win.zip` (launcher, game, `SDL3.dll`, `README.txt`, `CHANGELOG.md`, `LICENSE`,
`licenses\`) and `dist\SHA256SUMS.txt`. It copies an explicit list of files, so settings, logs, saves,
debug files and anything from the disc never end up in it. Upload both to a GitHub release.

On Linux, `tools/package_linux.sh 0.2.0 <source url>` does the same from `build-linux/` (or `OUT`):
`dist/TeamBuddies-0.2.0-linux-x86_64.tar.gz` (game, `libSDL3.so.0`, `README.txt`, docs, licences), and its
line in `dist/SHA256SUMS.txt` next to the Windows zip's.

A Linux package with no game in it, to give to anyone with their own disc: `tools/package_linux_kit.sh <label>` packs
the launcher, `libSDL3.so.0` and the source of the commit (`source/`) into `dist/TeamBuddies-<label>-linux-kit.tar.gz`.
Build the launcher first with SDL 3.4 from `SDL3_DIR`, so the library is next to it. When the disc's game is missing,
the launcher runs `source/tools/prepare_game.sh`: it installs what the build needs (Arch: `pkexec pacman`; elsewhere
it shows the command), runs `build.sh game` (the game only, not the launcher) and puts the game next to the launcher,
with a progress bar on the Play page. A `.cue` can be dragged onto the launcher. Such a launcher does not update itself:
a release would bring another build, and online play needs the same commit on every PC.

On macOS, `tools/package_mac.sh 0.2.0 <source url>` packs `build-macos/` the same way into
`dist/TeamBuddies-0.2.0-macos-arm64.tar.gz` (game, both libraries, `README.txt`, docs, licences). It drops the
old `SHA256SUMS.txt.sig`: sign `SHA256SUMS.txt` again on Windows before uploading.

### Signed updates

The Windows launcher installs a newer release by itself (`launcher/update.cpp`) only when the release's
`SHA256SUMS.txt` is signed with the maintainer's key: `SHA256SUMS.txt.sig`, base64 of an ECDSA P-256
signature, checked against the public key compiled into the launcher (`launcher/release_key.inc`). The zip's
SHA-256 must be the signed one, the zip may hold only the release's files and its `CHANGELOG.md` must name the
version of the tag; files are swapped by renaming, with every file put back if a step fails.

- `tools\release_key.ps1` makes the key once (`%USERPROFILE%\.team-buddies\release-signing.key`, or
  `TB_RELEASE_KEY`; readable by that Windows user only) and writes `launcher\release_key.inc`. Keep an offline
  backup of the key file: without it, launchers cannot install later releases by themselves.
- `tools\sign_release.ps1` writes `dist\SHA256SUMS.txt.sig` and checks it against `release_key.inc`.
  `package_release.ps1` runs it at its end; `package_linux.sh` deletes a signature it makes stale, so run
  `sign_release.ps1` after the last package script. Upload the `.sig` with the other assets.
