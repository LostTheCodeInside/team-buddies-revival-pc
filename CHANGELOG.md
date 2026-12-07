# Changelog

## Unreleased

### Added
- Online page in the launcher: open rooms, Quick Match, new rooms and room codes, with the mouse and keyboard.
- Online: the host picks the battle (type, map, limit, toys) in the launcher's waiting room; the game opens straight in it.
- Online from the launcher: after a battle the launcher comes back with the room, and the host starts the next battle from there.
- Online from the launcher: every player sees the host's battle while the host picks it, and the launcher says why a session ended.
- One launcher for the USA and the European disc: it starts the game of the disc you pick.
- European disc (SCES-02986): pick the language in the launcher (Settings, Game); the game starts in it, no language screen.
- Online nicknames: type yours on the launcher's Online page; every player of a room sees everyone's name and ping.
- Custom levels: `.tbmap` files in the `maps` folder next to the game are more maps in BATTLE SELECT, each standing
  in for one of the game's maps (its world, rules and players). A level can be many MB: the emulated console has 16 MB
  of RAM, its heap above the 2 MB the console had. Make one with `tools/tbmap_pack.py`; see `docs/CUSTOM_LEVELS.md`.
- Maps page in the launcher: the custom levels in the `maps` folder (name, author, the map each stands in for, battle
  types, size), Add from file (a newer version of the same level replaces the old one), Remove, Open folder.
- Solo against the computer: Online, Solo vs computer opens the same room as online play, alone: pick the battle type,
  the map, the limit, the toys and the computer teams, then Start battle; the game opens straight in the battle and the
  room comes back when it ends. Every custom level on the Maps page has a Play button that opens it there.
- The map picker: the waiting room's map is a picture of the map; clicking it shows every map that fits as a tile,
  the game's maps and the custom levels apart, each drawn from above by the game (`--map-pictures`).
- `--battle-now map=N|id type=0-3 cpus=1-3 limit=0-4 toys=0-24` starts the game straight in a battle against the
  computer.
- Online on custom levels: the host picks a custom level in the waiting room and the players that don't have it get it
  from the host before the start (kept in their `maps` folder); during the session BATTLE SELECT offers that level
  alone, on every machine alike. Players with different `maps` folders now meet in the same rooms (PROTO 22).
- Texture pictures (hardware renderer): PNGs drawn in place of the game's textures at any resolution, from the
  `textures` folder next to the game or from a custom level's `.tbmap`; `TB_TEXTURE_DUMP` writes the textures drawn
  as PNGs named for them. See `docs/CUSTOM_LEVELS.md`.
- Custom levels, format 2: a `.tbmap` can have battles of its own (types, up to 6 players, the rules of any of the
  game's battles or a mission script of its own), unit stats, its 6 crates, one of the game's 8 battle tracks and its
  own loading picture; see `docs/TBMAP_FORMAT.md`.
- The launcher's solo room and `--battle-now` now start Capture, Domination and Bomb Ball battles too (the battle
  type's help screen no longer waits for a button).
- Level editor in the launcher (Editor page): Open downloads the editor the first time (its own release, with a Python
  of its own: nothing to install), has the game copy the disc's levels for it (`--editor-data`, European disc), and
  opens it in the browser; its Export .tbmap puts the level straight into the Maps page. Edit next to a custom level
  on the Maps page opens that level in the editor, and exporting it again replaces it. The editor stops with the
  launcher; a newer editor release shows an Update button.
- A level can place up to 24 humans and mechs (the game had room for 9) and 64 units in all; more are left out instead
  of a black screen.

### Changed
- Online: the disc's levels are part of the disc check, so players with an edited disc image are not put in the same
  game as players with the original (PROTO 22).
- The game opens straight at the main menu: no logos or intro movies.
- A new install opens in 16:9: widescreen on, a 1600 × 900 window (smaller if the screen is), and the internal
  resolution that fills it, so the HUD sits sharp in the screen's corners. Settings you already have stay as they are.
- The battle HUD is smaller (HUD size in the launcher's Display tab, 75% by default), each piece in its corner.
- Modern HUD: health and ammo stacked in the bottom-left corner and the timer at the top, redrawn as crisp pixel art
  with the Volter font (`hud_style = original` brings back the game's own).
- The game's letters are drawn in the Volter pixel font, in menus and briefings too (`font = game` brings back its own).
- Online, in battle: a player list in the bottom-right corner with every player's team colour, nickname, health,
  buddies and ping (it replaces the ping chip), and the radar shows every team's base and units.

## 0.11.0 - 2026-12-08

### Added
- European disc (SCES-02986) support, experimental: build it from source, the downloads stay USA-only. Thanks Mattia!
- The other European disc (SCES-01923, English/French/German), experimental, also built from source.

### Fixed
- Saving no longer stutters the game, and a save finished right before quitting is kept.
- Reverb no longer reads the wrong spot in sound memory with some room sizes.

## 0.10.0 - 2026-12-07

### Added
- Computer teams online.

### Changed
- Update pop-up shows the patch notes for every version since yours.
- Less slowdown: the emulated CPU is twice as fast by default.
- Online: no more tiny skip every 10 seconds.
- Online: smoother on a jittery connection.
- Online: fewer skipped frames with frame_rate monitor.
- Online: the radar only shows your own base.
- Online: the 3+ player HUD looks like the 2-player one.
- Online: no more stuck "--" ping for players on an older version.

### Fixed
- Settings files with a byte order mark keep their first line.
- Saves survive locked files, crashes and power cuts.
- Unplugging a controller no longer swaps the other players' characters.
- Online: a PC that's slow to start a match doesn't drop out anymore.
- Online: the game tells you saves aren't kept once a session ends.
- Online: room codes are quicker to enter with a pad, and Ctrl+V pastes.
- Online: slow connections don't get flooded with memory card requests.
- Online: dropped players are told why, and an expired room says so.
- UPnP port entries run out by themselves if the game crashes.
- Windows: sharp on scaled screens.
- Windows: game folders with non-Latin letters work.
- Windows: V-Sync keeps the monitor's exact pace, no doubled frames.
- Windows: a driver reset while resizing shows a message instead of crashing.
- Windows: online ping is measured to the millisecond.
- Windows: updates survive a power cut.

## 0.9.0 - 2026-12-05

### Added
- Room list online: browse open public rooms and hop in.
- Quick chat online: GG, WAIT, GO, THANKS (L1/R1/L2/R2, or Shift+F1 to F4).
- Series score after each online Death Match.
- Everyone's ping in the top-right corner online.
- New frame_rate_low_latency option for in-between frames.

### Changed
- One laggy player no longer freezes the whole room.
- Everyone online needs 0.9.0, it can't play with 0.8.1 or older.
- Round radar map for 3+ players online.
- HOST GAME is now CREATE ROOM, public or private.
- Battle Hill bases sit further apart with 3+ players online.
- Smaller FPS counter.
- Less input lag on Windows, plays nicer with VRR screens.
- Sound sits closer to the picture.
- Uses less graphics memory.
- No size limit on the AI picture cache anymore.
- Online guide in PLAYING.md is up to date again.

### Fixed
- No more dark dots around see-through sprites with texture filtering on.
- Menu cursor doesn't slide across rows at high frame rates anymore.

## 0.8.1 - 2026-12-03

### Added
- New map: The Great Flood (2 to 6 players). Everyone needs this update to play together.
- The AI texture filter keeps its pictures on disk, so they show at once the next time you play.
- A "Clear cache" button for those pictures in the launcher's Graphics tab.
- The AI texture filter now works in battles too: units, crates and the ground.

### Changed
- Revamped launcher.
- Smooth sound is now on for everyone.

## 0.8.0 - 2026-12-01

### Added
- New "Recommended" button in the launcher's Graphics tab.
- New "AI" texture filter next to xBR.
- Sharper movies.
- No more wobbly 3D models.

### Changed
- Smoother on Mac and Linux with V-Sync on.
- The xBR filter is lighter on your PC.
- Sharper park map titles with HD text.

### Fixed
- Memory no longer keeps growing while the game is minimised on Mac and Linux.
- Menus, loading screens and movies are no longer stretched in widescreen.

## 0.7.0 - 2026-11-30

### Added
- Four Fords has a new layout: ponds around two of the fords, crates that drop on the fords, more pines on
  the hill in the middle, and tunnels in the corners that take you to the opposite corner. Everyone needs
  this update to play together.
- Smooth sound: a new launcher setting that makes the game's sound a little softer. Off at first.

### Changed
- The game starts faster on Windows.
- Smoother edges and less flicker when the game is drawn much sharper than your screen.
- Battles take a little less work from the graphics card.
- Online play connects players straight to each other more often, so fewer battles go through the
  server. You can still play with friends on the older version.
- The game can now open its online port on more kinds of home routers, on Windows, Linux and macOS.
  It closes the port again when you leave.

### Fixed
- Fixed fast loading when you play alone against the computer.

## 0.6.1 - 2026-11-29

### Added
- Battle Hill can now be played online with 3 or 4 players in Death Match. Everyone needs this update to
  play together.
- When the game is slow online, the log file can now show whether the internet or the computer is the cause.

### Fixed
- Four Fords now has its own loading screen instead of showing Quarrelsome Quarry's.

## 0.6.0 - 2026-11-29

### Added
- Analog stick: buddies walk in any direction with a controller's left stick, not only in 8. Switch it off
  in the launcher (Controls) to play as before. Online the host's choice counts for everyone (protocol 11).
- Custom buttons: a Buttons tab in the launcher's Settings puts any key (up to two) and any controller button
  on each PlayStation button, with Reset tab for the defaults; the game's button prompts show the keys chosen.
  Also in teambuddies.ini (key_*, pad_*; fast-forward there too). Input stays on your PC: online needs no update.
- Capture with 5 or 6 players online, with two neutral teams instead of four; players 5 and 6 can get
  awards on the results screen too (protocol 11).
- Battle Hill in Death Match with 5 or 6 players online (before: 2 players only), with four more bases around
  the middle of the map (protocol 11).
- Four Fords, a new Death Match map at the end of Battle Select's list: four islands with two streams crossing
  at a hill, built when the game starts from your disc's own art. 2-4 players offline, 2-6 online (5 and 6
  get two more bases in the north-west and south-east corners) (protocol 11).
- Online party: in Battle Select and Team Select, triangle opens a menu where a player can leave the party,
  and player 1 can disband it for everyone. Everyone else plays on; whoever leaves goes back to the online menu.
- Update pop-up: when the launcher finds a new version as it opens, it asks once and shows what's new in it.
  Update now, Later (asks again next time) or Skip this version (no pop-up until a newer one comes out; the
  side bar still offers it). Esc is Later; keys and controller work too.

### Changed
- Less CPU use while the game waits for the next frame (Windows: a high-resolution timer), with the same
  frame timing.
- Online: the radar map is shown again, without the other players' buddies: the map, the bases and your own
  team. With 3 or more players it sits in the top left corner and turns red while your base is under attack,
  as the 2-player radar does.
- Online Team Select: the HOST / READY / LEFT tags sit a little further right, clear of the player names.

## 0.5.0 - 2026-11-28

### Added
- Online: up to 6 players in one battle, by room code or Quick Match (Capture stays at 4). Players 5 and 6 have
  their own colours, and every map gets two more full bases for them, each with its house and flag.
  With 5 or 6 players every team can have up to 4 buddies, as with four players.
- Online, 5 or 6 players: on Chocks Wahay! the band of high cliffs along the edge of the map is now level
  ground, so the four islands reach the edge. The rims between the islands and the middle stay as they were.
- Online, 5 or 6 players: on the Bomb-Ball and Domination maps (Flog Raw, Slippery Pop Shot, Virtual Brutality,
  A Nile-ation) the bases of players 5 and 6, with their houses and flags, are now in chosen places.
- Online, 5 or 6 players: new versions of six Death Match maps (Quarrelsome Quarry to Temple Tantrum), with
  reshaped ground, repainted ground and water, moved bases, houses and flags, and new crate drop zones.
  Space City and every other mode stay as they were. Online games need both copies updated (protocol 10).
- Faster loading: loading screens now go by in about a second instead of up to 12 seconds.
  It works online too: there the load takes as long as the slowest player's PC needs.
  You can switch it off with `fast_loading = false` in the settings file.

### Changed
- Online: every battle now starts with the teams' bases shuffled.
- Online: in a game made with a room code or Quick Match, two players whose connection to each other breaks now
  both stay in the match: the host passes their moves on. In a game joined by address one of them still leaves.
- Online: when the game waits over a second for a player, the screen now says who it waits for and about how
  many seconds are left before the game goes on without them, instead of showing a still picture.
- Online: every map, battle type, battle toy and option is open to pick, whatever your story progress. Your save is not changed, and offline play still follows your story.
- The launcher now looks for updates at the project's new GitHub address (the project account was renamed).
- Online, 5 or 6 players: Bomb-Ball no longer slows down in its busiest moments; the game now gets more CPU time
  in these battles, whatever the CPU speed setting.
- Online: everyone needs this version to play together. An older version cannot join a newer one.
- Online: when HOST GAME cannot get a room code (for example when the matchmaking server is down), the waiting room now says why.
- Online: TEAM SELECT no longer shows strength stars, since every team always plays at full strength. With 5 or 6
  players the screen shows all six players side by side.
- Building from source: `build.bat`, `build.sh` and `build_mac.sh` use `misses.txt` only when you add `misses`, so
  every platform builds the same game, which online play needs.

### Fixed
- Online: some matches (seen in Bomb-Ball) could stop partway with "the games diverged".
- Online: battles with 4 players no longer run in slow motion.
- Online: if the host leaves in the middle of a battle, you keep your own team and camera until that battle is over.
- Online: with 2 players, small arrows could still show where the other player was, next to the hidden radar map.
- Online: joining a room or a Quick Match could fail right away with "No answer from the host".
- Online: while the game waits for a player whose connection dropped, the log file no longer says the game froze.
- Online: when one player lost the connection to several others, a second player could be dropped from the match too.
  Now only that one player drops out.
- Online, 5 or 6 players: in the second and later battles of a session, players 5 and 6 kept the end-of-battle
  camera (black bars at the top and bottom, most of the on-screen info gone) for the whole battle.
- Linux, Mac: when the game freezes, the details it writes to the log file are no longer partly lost.
- Launcher (Mac): the card shown after an update said a few random characters instead of "Restarting…".
- Launcher: a quick tap on a settings menu could pick an option by itself instead of opening the menu.
- Launcher: the game can no longer be started while an update is being installed, and closing the launcher at that moment no longer leaves files missing. If an update was cut off, the launcher repairs it the next time it starts.
- Launcher: after an update that was cut off (power loss, for example), the launcher and the game still start. Only on Windows with the game on a FAT or exFAT disk there is a very small chance they don't: then unpack the new version over the game folder.
- Launcher (Windows): updates also work when the game's files are marked read-only.
- Launcher (Mac): updating now works when the game is on an exFAT or FAT disk.
- Launcher: after "disc image not found", putting the missing file back is now noticed right away.
- Launcher (Linux, Mac): scrolling with the mouse wheel or trackpad went the wrong way with "natural scrolling" on.
- Launcher (Mac): the Display page now names the right key for fullscreen (Option+Return).
- A wrong disc image given to the game directly is no longer saved as your disc.
- Linux, Mac: the game now remembers fullscreen when you switch it with the window's own button or shortcut.
- Linux, Mac: the game no longer keeps drawing while its window is minimised.
- Linux, Mac: with two or more controllers, unplugging one could mix up the buttons and rumble of the others.
- Mac: busy battles could stay in slow motion, at about 45 frames per second.
- Mac: the online message boxes now come to the front, and names with quotes in them show correctly.
- Online: hosting a second game without restarting could show the router setup result of the first one.
- Online: if a player joined or left just as the host pressed Start, the match could begin with players who could not
  reach each other.
- Online: when only the connection between two players breaks, one of them now leaves the match instead of both.
- Online: a damaged or repeated start message can no longer crash the game.
- Online: a very large input delay could freeze the game. It now stops at 15 frames.
- Online: with 5 or 6 players, a Death Match with GHOSTS on could break the game.
- Online: your GHOSTS pick on BATTLE SELECT was lost after TEAM SELECT.

## 0.4.0 - 2026-11-23

### Added
- Online play for up to 4 players, each on their own PC with the whole screen. Press ONLINE on the main menu:
  QUICK MATCH puts you in a game with other players, and HOST GAME gives you a short room code that your
  friends type into JOIN GAME. No router setup or IP addresses needed.
- A waiting room inside the game shows who has joined, how good their connection is and who is ready. The host
  then picks the battle, every player picks a colour, and the host starts. Every team gets five stars.
- A first Mac version for Apple Silicon Macs (M1 or later), with the same sharp graphics and the same launcher,
  and online play with Windows PCs. Still experimental.
- Linux now has the launcher too: choose your disc, change settings, read the patch notes and press Play. It
  also keeps the game up to date for you.

### Changed
- Online: if a player leaves or loses the connection, the others keep playing and a short message says who
  left. If the host leaves, the game ends for everyone. Everyone needs this version to play together.
- Online: smoother games, with fewer short pauses.
- Online: the radar map is hidden, so nobody can see where the other players are.
- The main menu no longer starts a demo battle when you leave it alone. It waits for you.

### Fixed
- At high frame rates, a buddy turning round quickly no longer breaks up into black spikes, and thin bright
  lines no longer flicker across water.
- Widescreen: the ground and scenery at the left and right edges of the screen no longer go missing.
- Linux: the game window shows the Team Buddies icon instead of a blank one.

## 0.3.0 - 2026-11-02

From this version on, the Windows launcher updates itself. Coming from 0.1.0 or 0.2.0, unzip this one over
your old folder once; your settings and saves stay.

### Added
- FPS counter: press Shift+F10 in game (or turn it on in the launcher under Settings > Display) to see your
  frame rate in the top-left corner.
- The Windows launcher now updates itself. When a new version is out, click "Update now" and it downloads and
  installs it for you; your settings and saves stay as they are. You can turn the check off in Settings > Game.
- Pick your screen resolution for Fullscreen in the launcher (Settings > Display).
- Resolution can now match your screen: pick the first choice under Settings > Graphics > Resolution and the
  game draws the picture just sharp enough to fill your screen (or your window, even when you resize it).
- Volume now goes up to 200% for when the game is too quiet.
- Discord status: your Discord profile shows you're playing Team Buddies and whether you're in the menus or in
  a battle. You can turn it off in Settings > Game.

### Fixed
- The buddies' feet no longer flicker or break apart while walking at higher frame rates.
- The launcher's Wide and Stretch buttons (Settings > Display > Aspect) were mixed up; each now picks what it says.

## 0.2.0 - 2026-10-31

The Linux version is new and **experimental**: it has been tested under WSL (Mesa's llvmpipe) and, as the
same code, on Windows' Vulkan driver, but not yet on Linux hardware; reports with `teambuddies.log` are
welcome. The Windows version plays exactly as 0.1.0.

### Added
- Linux version (x86-64, glibc 2.35+): an SDL3 platform layer (window, fullscreen, sound, keyboard,
  controllers, disc file dialog, crash and hang stacks in the log) in `runtime/sdl/`, built with `build.sh`
  (GCC or Clang). The C++ runtime is linked in and `libSDL3.so.0` is found next to the game.
- Vulkan hardware renderer through SDL GPU: the Direct3D 11 renderer's features (1x–8x, FXAA/MSAA/SSAA,
  xBR, HD text, in-between frames, resolution changes while playing) with the same shaders as SPIR-V. A
  presenter does the aspect, smooth output and vsync (mailbox when vsync is off); without Vulkan the
  software renderer is used and its frames still go through the GPU when one is there. Tested with Mesa's
  llvmpipe on Linux and on an NVIDIA GPU (`build.bat sdl`): the same RAM fingerprints as Direct3D 11, and
  screenshots that differ only in sub-pixel rounding, MSAA edge blending and the HD letters' mip filtering.
- Online play on Linux: `netplay.cpp` runs on POSIX sockets; the router port forward is a small UPnP IGD
  client (SSDP discovery, SOAP `AddPortMapping`, lease fallback for IGD 2, removal at the end, timeouts and
  size limits on every step); F9 asks Host / Join with message boxes and the address with `zenity` or
  `kdialog`, then restarts the game into the session; Esc gives up while connecting.
- Keyboard and Xbox button prompts on Linux, drawn without GDI+: the same shapes and a small bold stroke
  alphabet sized to Arial Black's letters.
- `tools/package_linux.sh <version> <source url>`: `dist/TeamBuddies-<version>-linux-x86_64.tar.gz` from an
  explicit file list, its line added to `dist/SHA256SUMS.txt` (which `package_release.ps1` now also keeps
  instead of overwriting).
- `runtime/shaders/gpu.hlsl` and `present.hlsl` are the one source of both renderers'
  shaders; `tools/build_shaders.py` writes the HLSL includes for Direct3D 11 and the SPIR-V (DXC, HLSL 2018
  rules as FXC uses), with each shader's texture and constant slots read from the SPIR-V and checked.
- `build.bat sdl`: `build\TeamBuddiesSDL.exe`, a Windows test build of the Linux code paths (not shipped).
- Test hooks: `TB_RAM_TRACE=from:to` logs the cycle count and a RAM fingerprint at every vblank in that
  range; `TB_UPNP_LOCATION=<url>` skips the UPnP discovery (a stand-in gateway); `TB_ICON_DUMP=<file.png>`
  saves the button prompt atlas.

### Changed
- The hardware renderer's batching, CPU copy of VRAM, dirty tiles and HD letter atlas moved to `gpu_hw.h`,
  shared by the Direct3D 11 and Vulkan backends; the Win32 parts of the platform code are in `platform.cpp`,
  the rest in `platform_common.cpp`; file operations in `files.h`. The Windows build gives the same RAM
  fingerprints and screenshots as 0.1.0 (default, MSAA, SSAA and FXAA settings checked; FXC compiles the
  moved shaders to identical bytecode).

### Fixed
- Direct3D 11: a batch of more than 131,072 vertices was cut mid-triangle; draws now take whole triangles.

## 0.1.0 - 2026-10-30

First public release. It contains no game data: you need your own USA disc (SLUS-00869). Everything below is
in it; *Changed* and *Fixed* record the development before it.

### Added
- Static recompiler for the main executable and all code overlays (SYS, ENG, GAME, MNU, ROT, MPLR, TUTO).
- Native runtime: HLE kernel (events, interrupt chains, memory card files), GTE, GPU, MDEC, SPU
  (ADPCM, ADSR, reverb), CD-ROM (CUE/BIN, XA-ADPCM, CD-DA), DMA, timers.
- Direct3D 11 renderer with 1x–8x internal resolution, widescreen hack, true color, texture
  filtering; software renderer fallback.
- Win32 window, XAudio2 audio, keyboard input, `teambuddies.ini` settings, hotkeys, screenshots.
- Crash handler: unhandled exceptions write a symbolized stack to `teambuddies.log` and show a message.
- Watchdog: a 3 s stall writes the main thread's stack to the log.
- `log_level` 2: per-second status (speed, audio levels, interrupt state) and a console window.
  Default builds are windowed-only (no console); the log file is capped at 32 MB.
- Ready for a public repository and release: `LICENSE` (GPL-3.0-or-later), `licenses/` (SDL3 zlib, Hyllian's
  xBR-lv2 MIT), `.gitignore` (no build output, recompiled code, disc files or images, local tooling) and
  `.gitattributes`. `tools\package_release.ps1 -Version x.y.z -SourceUrl <repo>` builds the portable
  `dist\TeamBuddies-x.y.z-win.zip` from an explicit file list (launcher, game, `SDL3.dll`, `README.txt` with a
  quick start and the legal notice, `PLAYING.md`, `CHANGELOG.md`, licences) plus `SHA256SUMS.txt`; it refuses
  a build older than its sources. Tested by unzipping it alone and running the game from there. The
  executables name only their `.pdb` file (`/PDBALTPATH`), not the folder they were built in.
  `extra_seeds.txt` holds the two functions found at run time (`build\misses.txt`), so a fresh checkout
  recompiles the same code.
- `frame_rate = 60` (F10, launcher Graphics tab): gameplay, which the game itself runs at 30 fps with one fixed
  logic step per frame, is shown at 60 fps by drawing an in-between frame on every other vblank. Each frame's
  primitives are recorded between buffer flips and matched to the previous frame's: unique ones first (which
  also give the local motion), then equal ones in the order the game built its packets, then the nearest fit;
  untextured faces must keep their shape and shading, and leftovers move with their neighbours so objects stay
  whole. Matched primitives are redrawn halfway, at sub-pixel positions, into a separate target. Presentation
  only: RAM fingerprints are identical with it on or off (safe online). Costs one vblank (16.7 ms) of delay;
  hardware renderer only; 8x at 1080p still runs at 170+ fps unthrottled. Fast-moving small parts (feet) can
  show small slivers on in-between frames.
- Unlocked frame rate: `frame_rate = 120`, `144`, `165`, `240` (any 60–500) or `monitor`; the launcher's
  Frame rate menu lists them with the monitor's refresh rate. After each vblank the emulator waits, and
  in that time as many pictures are shown as the cap allows, each blended for the moment it reaches the
  screen. Without V-Sync presents are spaced in time across vblanks, so rates that don't divide 60 average out;
  with V-Sync the monitor paces them, at most its refresh rate. With V-Sync the picture runs one refresh later
  and the frame before the previous one is kept, so a picture shown just after a vblank still has frames on
  both sides. Measured in real time on a 144 Hz laptop (GTX 1650): `monitor` + V-Sync 143–145 pictures/s,
  1383 of 1440 exactly one refresh apart; 120 + V-Sync 120; 144 and 240 without V-Sync 144 and 240. The game
  keeps its speed (59.8–60 vblanks/s) and RAM fingerprints match the original frame rate exactly.
  Hairline seams in the game's own models (dots at 4x even without it) can show as a faint line on some
  in-between pictures.
- Swap chain has three buffers: with one picture waiting for the next refresh the GPU no longer stalls the
  emulator's own drawing.
- Anti-aliasing (`anti_aliasing`, F1, launcher Graphics tab): FXAA over the picture at the internal
  resolution; MSAA 2x/4x/8x renders the upscaled VRAM multisampled (polygon edges, HUD and text stay sharp);
  SSAA 2x/4x/8x shades every sample, so textures and see-through edges are smoothed too. The multisampled VRAM
  is averaged per 32x32 tile into the copy that textures, readbacks and the screen use; VRAM copies into it
  are drawn, and in-between frames copy and resolve it sample by sample. Texture coordinates are taken at the
  covered samples' centroid, which also removes the specks the original shows along some polygon seams.
  Samples are capped so the VRAM stays within 512 MB (8x resolution: 4) and drop on GPUs that offer fewer.
  RAM fingerprints are identical in every mode. Borderless 1080p, `monitor` + V-Sync on a GTX 1650 laptop:
  4x resolution 141–144 pictures/s without AA, 139–143 with MSAA 4x, 118–123 with SSAA 8x; 8x resolution with
  MSAA 123–128; the game keeps 60 vblanks/s in all of them.
- Texture filtering `xbr` (`texture_filtering = off | bilinear | xbr`, F7 cycles, launcher Graphics tab;
  `true`/`false` from older ini files still read): Hyllian's xBR-lv2 at any magnification redraws textures,
  sprites and letters with smooth, hard edges instead of blocks or blur. Each primitive carries the box of
  texels it uses, so neither filter reads past it (no bleeding from the next letter or picture in a page).
  Texels whose side neighbours all match are returned as they are after 5 reads instead of 21: same picture,
  1.5x faster. GTX 1650 laptop, 1080p, MSAA 4x, 240 fps cap: 190–197 pictures/s at 4x resolution, ~80 at 6x;
  8x is more than that GPU can draw (the game slows down).
- HD text (`hd_text`, on by default; launcher Graphics tab, which now packs seven rows): the game's letters and
  the battle HUD's numbers (countdown, ammo, health) are redrawn from smooth reconstructions at 12x instead of
  upscaled blocks, blur or xBR stairs. Six fonts (menu and briefing text 8, 12 and 16 texels high, the park
  map's outlined labels, the HUD's 18- and 10-texel digits) are recognised per sprite by a hash of their palette
  indices (`runtime/glyph_hashes.inc`, hashes only), wherever they sit in VRAM and in any palette that shades
  between two colours; other letters, such as the park map's red-to-yellow titles, keep the texture filter. The
  GPU reconstructs a letter the first time it is drawn (no CPU cost or stutter): coverage from the palette's
  brightness, Catmull-Rom interpolation, the letter's edge at half coverage and an even dark rim; outlined
  letters and digits get their outline as the smooth letter grown by a disc of the original width (1 or 2
  texels), counters still see-through. Cells go into a 4096x4096 atlas with mip levels (43 MB). The original
  palette and vertex colour still colour it, so fades and tints work. In-between frames draw the same letters;
  RAM fingerprints are identical with it on or off (menus to battle).
- An internal resolution above the window's is averaged down (area filter) instead of sampled, so it works
  as supersampling; previously every 2nd or 3rd pixel was skipped. V-Sync moved to the launcher's Display tab.
- `TeamBuddiesLauncher.exe`: Material 3 launcher (Direct2D/DirectWrite, no new dependencies) with Play,
  Settings (Graphics, Display, Game, Controls tabs, reset per tab) and Patch notes (this file, embedded).
  The Play page shows the disc (checked for SLUS-00869), connected controllers and saves (opens the
  savedata folder), plus the keyboard and in-game keys. Settings are written atomically as they change;
  the launcher hides while the game runs and returns, re-reading the ini, when it exits.
- Display modes: window, borderless, exclusive fullscreen (`display`; the old `fullscreen` key is still read).
- Aspect `wide` (fills the window's shape; the widescreen hack follows it, offline) and `pixels`
  (whole-number scaling); F6 cycles all five.
- `skip_intro`: Start is tapped through the logos, intro movies and title, so the game opens at the main menu.
- `vibration` switch for controller rumble.
- Saves as files: `savedata\SLUS-00869\<save name>.bin` holds each save's raw blocks (card 2 in `card2\`).
  The game sees a memory card assembled from them; changed saves are written back half a second after the
  game stops writing and at exit, the previous version kept in `backup\`. Old `.mcd` cards are split up on
  first start and kept as `.mcd.migrated`; one that cannot be read is used as before.
- App icon (a crate) for the game and the launcher; `tools\make_icon.ps1` draws it.
- More test-only switches for unattended runs: `TB_TURBO=n` fast-forwards to vblank n and then runs in real
  time, `TB_SHOT_VBLANK` captures consecutive presents (in-between frames too), `TB_PACE_LOG` logs present
  timing. Scripted input replaces a plugged-in controller instead of adding to it (stick drift made runs
  differ). `TB_HIDDEN` runs without a window, console, sound or error boxes at low CPU/GPU priority, so tests
  don't disturb someone using the PC; `TB_KEYS="6400=F1"` presses hotkeys at given frames. `TB_RAM_DUMP` writes
  main RAM and raw VRAM at a vblank; `tools/glyph_hashes.py` builds the HD text catalogue from four such dumps.
  `TB_GPU_TRACE` logs call stacks at buffer flips and vblanks; `TB_POKE8` forces a RAM byte (used to measure
  frame pacing: gameplay is a fixed 30 Hz step).
- Online play for two players (experimental, work in progress): delay-based lockstep over UDP, peer to peer (`--host` / `--join`, or the
  F9 dialog that restarts the game connected). Handshake checks protocol, build and disc; the host's
  settings that change emulation and its memory cards are sent to the client (used in memory only);
  input delay from the measured ping; redundant input packets tolerate loss; RAM fingerprint every
  120 frames detects desyncs; UPnP port forward on the host; status popup with Cancel while connecting;
  a dropped peer ends the session and the game continues offline. Tested with two local instances:
  identical RAM and pixel-identical frames through a 2-player split-screen match, also with 20% loss.
- Emulation determinism verified: identical RAM fingerprints across runs at different resolutions.
- Button prompts follow the input device: menus show PlayStation, Xbox (A/B/X/Y, Menu) or keyboard
  (Z/X/A/S, Enter) glyphs for the device used last; `button_icons` in the ini can pin one style.
  The game's icons are recognised by a hash of their texels and redrawn from a high-resolution glyph
  atlas (GDI+ at startup, mip-mapped), so they stay sharp at every internal resolution.
- `teambuddies.ini`: `button_icons`, `online_address`, `online_port`.
- Controllers through SDL3 3.4: DualShock 4, DualSense, Switch Pro and others besides Xbox pads,
  with hot-plugging and rumble. Replaces the XInput-only input.
- Test-only environment variables for unattended runs: `TB_INPUT`, `TB_INPUT2` (scripted pads), `TB_FRAMES`,
  `TB_SHOT_EVERY`, `TB_SHOT_AT`, `TB_SHOT_DIR`, `TB_INI`, `TB_CARD_DIR`, `TB_TURBO`, `TB_WATCH`, `TB_LOG`,
  `TB_NET_LOSS`, `TB_NET_DESYNC`, `TB_VRAM_DUMP`, `TB_GPU_TRACE` (also logs untextured primitives, fills, VRAM
  copies/transfers, display start and mask state).

### Changed
- `README.md` is a short front page (download, features, getting started, legal notice, licence); settings,
  controls and online play moved to `docs/PLAYING.md`, building and tests to `docs/BUILDING.md`, credits to
  `docs/CREDITS.md`.
- `teambuddies.ini` is written to a temp file and swapped in, so it cannot be left half-written.
- Settings code moved to `runtime/settings.cpp`, shared by the game and the launcher; values are clamped on load.
- Saves moved from `memcards\cardN.mcd` to `savedata\SLUS-00869\` (see Added).

### Fixed
- Texture filtering smeared the game's text: its letters and digits are 8x8 sprites, blown up 8x and blended.
  Sprites under 32 texels wide or high are no longer filtered, so text and HUD numbers stay sharp; 3D textures
  and larger 2D art (the main menu's 192x80 pictures) are still smoothed.
- `build.bat` no longer fails after linking when `SDL3.dll` is in use (launcher or game open): it is copied
  only when newer.
- The log no longer calls `OutputDebugString` without a debugger: with another program listening for debug
  output (seen while Valorant ran) every log line could stall the game for seconds.
- Hardware renderer: menus drawn over the previous screen (e.g. OPTIONS over the main menu) and
  missing flat-shaded shapes such as the volume bars. The GPU reset zeroed the draw state, which
  marked every untextured primitive (including the game's full-screen clear) as a button glyph that
  the shader then discarded. Regression from the button-prompt replacement.
- Freeze/garbage after the mission briefing ("GET READY") when entering a level: hand-written
  assembly in the 3D renderer branches into its caller's epilogue and returns two levels at once.
  The recompiler now detects functions that restore `ra` without saving it, flags such non-local
  returns, and every call site unwinds to the matching level (interpreter fallback too).
- Memory card saves not recognised: non-blocking (`0x8000`) card `read`/`write` now return 0 like
  the real kernel; the game looped on the byte count and overwrote the start of the loaded data.
- Audio stopping for good when the output device is unplugged or the default device changes;
  output is reopened automatically (also when no device was present at start).
- Graphics device loss (driver reset) now shows a message instead of a frozen window.
- Hybrid-graphics laptops: the discrete GPU is preferred (DXGI high-performance adapter, Optimus/PowerXpress exports).
- Window minimized: the game no longer runs unthrottled with a frozen message loop.
- Hang after the LOADING screen: CD sector interrupts are now buffered (up to 8 sectors) and CD
  DMA never copies past the data actually waiting in the sector buffer.
- "Insert controller into controller port 1": full DualShock emulation on SIO0 (digital/analog,
  config mode, rumble to XInput).
- CD-ROM interrupts not enabled at boot; CD data FIFO reset by a repeated read request.
- Library code calling the kernel through patched A0/B0/C0 tables.
