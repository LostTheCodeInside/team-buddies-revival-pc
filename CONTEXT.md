# Team Buddies native port — architecture context

The game's PlayStation program is recompiled to C++ from the user's disc; native code replaces the hardware.
How the build works: `docs/BUILDING.md`.

## Parts and what each owns
- `recomp/` — the recompiler: reads the executables from the disc image, writes C++ to `generated/` (never committed).
  The port's patches to the game's code are its tables (`k_patches`).
- `runtime/` — the PlayStation's hardware and kernel in native code (`cpu`, `mem`, `gpu`, `gte`, `spu`, `cdrom`,
  `sio`, `sched`, `bios`), the renderers, input, saves, settings, online play (`netplay`, `online_*`, `six`).
  `rec.h` is the interface to the recompiled code; `psx.h` the one between runtime modules.
- `runtime/sdl/` — the SDL3 platform of Linux and macOS: window, audio, input, Vulkan renderer, online dialogs.
- `runtime/shaders/` — the renderers' HLSL, the one source of both; the `.inc` files are made from it.
- `launcher/` — `TeamBuddiesLauncher`: settings, disc choice, patch notes, signed updates. `launcher/linux/` is the
  SDL3 version (Linux and macOS).
- `server/` — `tbmatch`, matchmaking and relay for online play; `tbmatch_proto.h` is its protocol.
- `tools/` — scripts: checks, shaders, packaging and signing releases, disc tools.

## Hard boundaries (checked by `tools/check_arch.py`, rules in `tools/arch_policy.json`)
- `server/` includes only `server/`; the runtime shares only `server/tbmatch_proto.h` with it.
- `recomp/` includes only `recomp/`.
- `launcher/` takes from `runtime/` only `settings.*`, `keys.h`, `files.h`, `platform_compat.h`, `sdl/app_icon.*`.
- Windows headers only in the Windows-only files (`runtime/platform.cpp`, `gpu_d3d11.cpp`, `icon_atlas.cpp`,
  `netplay_ui.cpp`, `platform_d3d.h`; `launcher/main_win.cpp`, `ui_d2d.cpp`, `update.cpp`) or behind `_WIN32`.
- Game addresses only through `ra()`: in the policy, active once the European build's region header is merged.

## Where new code goes
- Windows-only code: a file of its own in `runtime/` with its SDL counterpart in `runtime/sdl/`, or `#ifdef _WIN32`
  inside a shared file (`runtime/files.h`, `runtime/netplay.cpp`).
- Code the recompiler missed: a seed line in `extra_seeds.txt` (`extra_seeds_pal.txt` for the European disc).
- A setting: `runtime/settings.h` / `settings.cpp`, which the game and the launcher share.

## Reference files
- Game RAM addresses as named constants: the top of `runtime/six.cpp` and `runtime/online_view.cpp`.
- A platform split: `runtime/platform.cpp` and `runtime/sdl/platform_sdl.cpp`, shared parts in `platform_common.cpp`.
- A build script: `build.sh` (usage header, overridable variables, `set -eu`).
