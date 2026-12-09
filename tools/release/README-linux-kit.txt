Team Buddies - native PC port for Linux ({LABEL}, source {COMMIT})
==================================================================

This package holds no game: the launcher makes it from YOUR disc image the first time, on your PC.

START
  1. Unpack it into a folder you can write to:  tar xzf TeamBuddies-{LABEL}-linux-kit.tar.gz
  2. Run ./TeamBuddiesLauncher in that folder.
  3. Drag your Team Buddies .cue onto the window (or Choose disc). The USA disc (SLUS-00869) and the European
     ones (SCES-02986, SCES-01923) all work.
  4. The launcher installs what the build needs and makes the game: a few minutes, once. On Arch Linux it
     installs the packages itself (gcc, pkgconf, sdl3, vulkan-icd-loader and your graphics card's Vulkan
     driver) and asks for your system password; elsewhere it shows the command to run.
  5. Play, or Online: type the room code you were given and Join.

ONLINE
  Every player needs the same build: the same source ({COMMIT}) and the same region of the disc (USA with
  USA, Europe with Europe). This launcher does not install updates, which would bring another build.

FILES
  TeamBuddiesLauncher   disc, settings, online, and making the game
  libSDL3.so.0          window, sound, controllers (SDL 3)
  source/               the port's source; source/tools/prepare_game.sh makes the game
  TeamBuddies, TeamBuddiesEU   the game made from your disc (after the first start)
  prepare_game.log      what happened while the game was made

LEGAL
  A fan project, not made, endorsed or supported by anyone who holds rights to the game. It contains
  nothing from the game: the game's program is translated from your own disc on your own PC.
