# Players' guide

## Starting

Run `TeamBuddiesLauncher.exe` (Linux and macOS: `./TeamBuddiesLauncher`) to change settings, choose the disc image
and play; it hides while the game runs. `TeamBuddies.exe` (`./TeamBuddies`) also runs on its own: it finds
the `.cue` next to it (or in parent folders) or asks for it, then remembers the path in `teambuddies.ini`. Only the USA disc (SLUS-00869) is supported.

The Linux and macOS versions are experimental. On Linux without Vulkan drivers the game falls back to the software
renderer. On macOS run `xattr -dr com.apple.quarantine .` once in Terminal in the game's folder after unpacking
(the build isn't notarized).

Everything the game writes stays in its folder: `teambuddies.ini`, `teambuddies.log`, `savedata\`,
`screenshots\`, `aicache\`. The launcher offers new versions; you can also unpack one over the old one by hand.
Settings and saves are kept.

Battle Select's Death Match list ends with Four Fords and The Great Flood, two maps the game builds when it starts
from the disc's own art (2-4 players offline, up to 6 online). If they can't be built, the list has the game's own
maps only.

## Saves

One file per save in `savedata\SLUS-00869\` (card 2: `savedata\SLUS-00869\card2\`), named after the save's
PlayStation file name and holding its raw 8 KB blocks. The game sees an ordinary memory card built from those
files; the previous version of a save it overwrites or deletes goes to `backup\`. Old `memcards\cardN.mcd`
images are split into files on the first start and kept as `cardN.mcd.migrated`.

## Settings (`teambuddies.ini`)

The launcher's Settings page writes these; the file can also be edited by hand.

| Key | Values |
|---|---|
| `renderer` | `hardware` (upscaled: Direct3D 11 on Windows, Vulkan on Linux and macOS) or `software` (original 1x) |
| `resolution_scale` | 1–8 (internal resolution multiplier; above the window's size it is averaged down, like supersampling), or `screen` (default): the smallest that fills the picture on your screen (in a window, the window's, as it resizes) |
| `anti_aliasing` | `off`, `fxaa`, `msaa2x`/`4x`/`8x` (polygon edges), `ssaa2x`/`4x`/`8x` (edges and textures) (hardware renderer, F1) |
| `display` | `window`, `borderless`, `fullscreen` (exclusive) |
| `window_width`, `window_height` | window size for `display = window` (default 1600 × 900; a window larger than the screen opens smaller, in the same shape) |
| `fullscreen_resolution` | `desktop` or `WIDTHxHEIGHT` (e.g. `1920x1080`): the screen's mode for `display = fullscreen`, at the desktop's refresh rate when the monitor has it at that size; a size the monitor lacks keeps the desktop's |
| `vsync` | `true` / `false` (always on under macOS) |
| `show_fps` | `true` / `false`: an FPS counter in the top-left corner (Shift+F10), one small line like `VULKAN 144FPS 6.94MS RAM 718MB`: what draws the picture (`DX11`, `VULKAN` or `SOFTWARE`), the frames shown per second (in-between frames included), the time one frame takes and the game's memory; `GPU` (its time for a frame) and `VRAM` where the system reports them |
| `show_ping` | `true` / `false`: online, the other players' ping in the top-right corner (see Online play) |
| `frame_rate` | `original` (gameplay runs at 30), a rate such as `60`, `120`, `144`, `240` (up to 500), or `monitor` (its refresh rate): in-between frames are drawn, the game keeps its speed; with `vsync` at most the monitor's rate (hardware renderer, F10) |
| `frame_rate_low_latency` | `true`: with in-between frames, the picture one refresh less behind (default `false`) |
| `aspect` | `4:3`, `16:9` (default), `wide` (the window's shape), `stretch`, `pixels` (whole-number scaling) |
| `widescreen_hack` | widens the 3D view (to 16:9, or to the window's shape with `aspect = wide`); use it with `aspect = 16:9` or `wide`: with `stretch` in a 4:3 window the 3D looks squeezed (default `true`; the HUD stays in the screen's corners, see `widescreen_2d`) |
| `widescreen_2d` | with `widescreen_hack`: screens without 3D stay 4:3, the HUD keeps its width (default `true`) |
| `hud_style` | `original` (default): the game's own HUD; `modern`: health above ammo in the bottom-left corner and the timer at the top, redrawn as crisp pixel art (digits in the Pixel Operator font) at a whole number of screen pixels (hardware renderer, with `widescreen_2d`) |
| `hud_scale` | the battle HUD's size in percent, 50–100 (default `100`, the original): health, ammo, the map and the timer get smaller towards their own corner or edge (hardware renderer, with `widescreen_2d`) |
| `hud_asked` | `false` (default): the launcher shows the modern HUD once when it opens and asks whether to turn it on (`hud_style = modern`, `hud_scale = 75`); it then writes `true` |
| `pgxp` | steadier 3D: corners between pixels, textures in perspective (default `true`; hardware renderer) |
| `texture_filtering` | `off` (original texels), `bilinear` (small sprites such as text stay sharp), `xbr` (pixel art redrawn with smooth edges; heavy above 4x resolution), `ai` (`xbr`, and menus, pictures and sprites redrawn by a small neural network on the CPU; `xbr` until each one is ready) (F7) |
| `xbr_cache_mb` | MB of video memory keeping what `xbr`/`ai` redrew (default `64`; `0` = off, `ai` works as `xbr`) |
| `ai_disk_cache_mb` | MB of disk for the pictures `texture_filtering = ai` has redrawn, kept in `aicache\` so they show at once next time (default `-1` = no limit, it only stops when the disk has under 1 GB free; a number = at most that many MB; `0` = off). Deleting the folder is safe; the launcher's Graphics tab shows its size and empties it (Clear) |
| `ai_disk_cache_clear` | `true`: the game empties `aicache\` once when it starts, then sets this back to `false` |
| `font` | `game` (default): the game's own letters; `pixel`: the game's letters (menus, briefings, the HUD) drawn in the Pixel Operator Bold pixel font (CC0, `licenses/PixelOperator.txt`), in the game's colours (with `hd_text`, hardware renderer; the launcher's Graphics tab: Text) |
| `hd_text` | the game's letters and HUD numbers redrawn from smooth high-resolution reconstructions (default `true`; hardware renderer) |
| `fmv_filter` | `sharp`: movies deblocked and scaled with sharp edges (default), or `off` (hardware renderer) |
| `true_color` | render without the PS1's 15-bit dithering |
| `smooth_output` | bilinear filtering of the final image |
| `cpu_cycles_per_instruction` | 1.0 = default (less slowdown), 2.0 = original speed, lower = faster CPU |
| `multitap` | emulate a multitap on port 1 (4 players) |
| `volume` | 0–200 (percent): 100 is the original loudness; above it is louder, with the loudest peaks rounded off instead of crackling |
| `vibration` | controller rumble |
| `analog_stick` | `true` / `false`: the controller works as a DualShock in analog mode, so the left stick walks in any direction (default `true`); `false`: 8 directions, the stick works like the d-pad. Online the host's setting counts for every player |
| `skip_intro` | `true` / `false`: the game opens at the main menu, the logos and intro movies are neither shown nor heard (default `true`; the European disc still asks for the language) |
| `language` | the European disc's language: `english`, `italian` or `spanish` (the game starts in it, its language screen is not shown; default `english`), or `ask` (the screen asks at every start). Online every player's game runs in English and shows its text in this language (`font = pixel`) |
| `fast_loading` | `true` / `false`: loading screens run as fast as the PC allows, online too (default `true`) |
| `check_updates` | `true` / `false`: the launcher asks GitHub for a newer release when it opens; "Update now" installs a signed one and keeps settings and saves |
| `discord_presence` | `true` / `false`: Discord shows that you're playing and where (menus, story map, battle, a movie); needs the Discord app running on the same PC |
| `button_icons` | `auto` (prompts follow the device used last), `playstation`, `xbox`, `keyboard` |
| `key_<button>`, `pad_<button>` | what presses each PlayStation button (`up`, `down`, `left`, `right`, `cross`, `circle`, `square`, `triangle`, `l1`, `r1`, `l2`, `r2`, `start`, `select`, `l3`, `r3`) and `fast_forward`: `key_` takes up to two keys, comma-separated (`Z`, `Space`, `Escape`, `Page Down`, `Num 5`, `Left Shift`, ...; the mouse: `Mouse Left`, `Mouse Right`, `Mouse Middle`, `Mouse 4`, `Mouse 5`, `Wheel`, `Wheel Up`, `Wheel Down`; `none` = no key), `pad_` one controller button (`south`, `east`, `west`, `north`, `back`, `start`, `left_shoulder`, `right_trigger`, `dpad_up`, ...; `none`). A value the game doesn't know keeps the default. The launcher's Buttons tab (Settings) sets all but `fast_forward` |
| `online_address`, `online_port` | last host joined and UDP port (ONLINE menu, F9 dialog) |
| `nickname` | the name the other online players see (up to 15 characters; empty = Player N) |
| `online_radar` | a room you host: `bases` (default: the map, every team's base and your own buddies, not the other players'), `all` (everything the game draws on it) or `off` (no radar for anyone) |
| `online_stats` | a room you host: `true` shows every player's health and buddies in the player list, `false` (default) only each player's own |
| `match_server` | matchmaking server (`host[:port]`, default port 7847) for Quick Match and room codes; default: the project's public server; empty = direct play only |
| `log_level` | 0 = errors only, 1 = warnings (default), 2 = live status log + console window |

## Controls

Keyboard and mouse (player 1), by default (*Modern* keys):

| In a battle | PlayStation | Keys | Mouse |
|---|---|---|---|
| Move | D-pad | W A S D, arrows | |
| Fire, pick up, drop or throw a crate | □ | F | left button |
| Lock on a target (twice: centre a tank's turret) | R1 | Left Shift | right button |
| Jump | ✕ | Space | |
| Switch buddy | △ | Q | wheel |
| Action, taunt (multiplayer) | ○ | E | |
| Give orders | L1 | R | middle button |
| Build: tap = what to build, hold = the team builds by itself | L2 | B | back side button |
| Binoculars | R2 | V | forward side button |
| Rotate the view | Select | C | |
| Pause | Start | Esc, Enter | |
| Fast-forward (held, offline) | | Tab | |

In menus WASD or the arrows move, and the prompts show the key that chooses. The mouse buttons count only over the game's
picture; each notch of the wheel is one press. *Classic* keys, the ones the game had first: arrows = D-pad, Z = ✕,
X = ○, A = □, S = △, Q/W = L1/R1, E/R = L2/R2, Enter = Start, Backspace or Right Shift = Select. The launcher's
Settings, Buttons tab switches between the two and moves any PlayStation button, on the keyboard, the mouse and
controllers (click a key slot, then press the new key or click the slot with the mouse button; Reset tab restores
the defaults); so do `key_*` / `pad_*` in `teambuddies.ini`, fast-forward only there (`key_fast_forward`,
`pad_fast_forward`). A `teambuddies.ini` from before keeps its keys until you pick *Modern*. Button prompts show
the keys you chose. The launcher's Play page lists them too.
Controllers (Xbox, DualShock 4, DualSense, Switch Pro and other SDL-supported pads,
hot-pluggable) are players 1–4; the first shares player 1 with the keyboard. Button prompts in menus switch
between PlayStation, Xbox and keyboard glyphs to match the device you last used.

Hotkeys: F1 anti-aliasing, F2/F3 internal resolution, F4 widescreen hack, F5 smooth output, F6 aspect ratio,
F7 texture filtering, F8 true color, F9 online play, F10 frame rate (original / the configured rate),
Shift+F10 FPS counter, F11 or Alt+Enter fullscreen, F12 screenshot (`screenshots\`), hold Tab (or the key set for fast-forward) to fast-forward.
Online, Shift+F1 to F4 are quick chat (below).

## Online play (2-6 players)

Online play is still experimental: if a match stops with a connection problem or "the games diverged", please
report it with every player's `teambuddies.log`. Everyone needs the same version of the game and the same disc
image; an older version cannot join a newer one.

### Getting into a game

On the main menu pick *ONLINE* (right of *MULTI*), then:

- *QUICK MATCH*: puts you in a game with other players looking for one (up to 6) and picks the host.
- *ROOM LIST*: the open public rooms, the fullest first. Pick one to join it.
- *CREATE ROOM*: makes your own room and asks which kind. *PUBLIC*: anyone can join, from the room list or
  Quick Match. *PRIVATE*: only those you give the room code can join. Either way the waiting room shows a
  5-letter room code you can send to your friends.
- *JOIN GAME*: type the room code (or the host's address). Keyboard: Enter connects, Esc goes back.
  Controller: up/down change the last character, right adds one, left deletes.

No port forwarding is needed for room codes and Quick Match: players find each other through the matchmaking
server (`match_server`, by default the project's public one; you can run your own `server/tbmatch`). The game
connects players straight to each other where it can, and passes the moves on for those who can't. If the server
can't be reached, a *PRIVATE* room opens without a code and says why; friends then join with your address.

F9 opens the same choice as a window (on Linux the address is asked by `zenity` or `kdialog`). Command line:
`--quick [port]`, `--room [port]`, `--listed [port]`, `--code <CODE>`, `--host [port]`, `--join <address>[:port]`,
`--server <host[:port]>` (overrides `match_server`), `--delay N` (input delay, up to 15 frames),
`--exit-after-session` (leaving the waiting room or the session closes the game instead of restarting it offline).

The launcher's *Online* page does the same with the mouse and keyboard: Quick Match, a new public or private room,
a room code to type, and the open rooms of the server for your disc, each with a Join button. The game opens in
that room's waiting room, and the launcher comes back once you leave it or the session ends. The waiting room itself
shows in the launcher (the game runs it unseen): the room code, the players, quick chat, and for the host the battle
(type, map, limit and toys, the maps that fit the room's players), the rules (radar, the others' health and buddies)
and *Start match*. Every player's game then goes
through BATTLE SELECT and TEAM SELECT by itself and opens in the battle. After the battle (and its results) the game
window goes away and the launcher shows the room again: the host picks the next battle and presses *Next battle*,
and every game opens straight in it; *Leave* ends the session.

### Waiting room

Everyone waits in the waiting room on the main menu. It shows the room code, each player's ping and who is
ready, and the progress while the host's memory cards are sent. The host is player 1; the others become players
2-6 in the order they join. When everyone is ready the host presses the start button shown on screen; the
screen says *STARTING* for a moment while every PC gets ready. The leave button shown on screen leaves the
waiting room.

Quick chat: L1 says GG, R1 WAIT, L2 GO and R2 THANKS in the waiting room, Battle Select and Team Select;
Shift+F1 to F4 say the same at any time, battles included. Everyone sees it at the top of the screen for a few
seconds.

### Picking the battle

- *Battle Select* opens by itself. Player 1 picks the battle type, map, limit and toys while the others watch,
  then presses *NEXT*. Every map, battle type, toy and option is open online, whatever your story progress (your
  save is not changed).
- *Team Select*: everyone picks a colour (left/right) and presses *READY*. There are no strength stars: every team
  plays at full strength. When everyone is ready, player 1 presses *START*; *BACK* returns to Battle Select.
  With 2 or 3 players, player 1's Square fills the empty slots with computer teams (or empties them again).
  A player who leaves turns into a computer team from the next battle.
- Triangle in Battle Select or Team Select opens the party menu: *LEAVE* takes you back to the online menu while
  the others play on; for player 1 it is *DISBAND*, which ends the party for everyone.
- The host's analog stick setting counts for everyone.
- After each Death Match the top of the screen says who won (the last team left) and every player's wins so
  far. Other battle types are not counted. The score starts again with a new session or when a player leaves.

### What's different online

- Every battle starts with the teams' bases shuffled.
- With 3 or more players the multitap is turned on for everyone.
- With 5 or 6 players every battle type can be played (Capture with two neutral teams instead of four). Players
  5 and 6 have their own colours, every map gets two more bases with a house and flag, and every team can have
  up to four buddies. Six Death Match maps (Quarrelsome Quarry to Temple Tantrum) get a reshaped version, and
  Battle Hill gets four more bases around the middle.
- Battle Hill with 3 or more teams has its bases further apart than the original, which was made for 2.
  With 2 teams it is the original map.
- Four Fords and The Great Flood can be played by 2 to 6 players.
- The two boxes at the top right, left of your team's pods (where the game shows its build icon), give your team its
  build instructions with the mouse, as L2 does on the pad. The right one shows the game's picture of what the team
  builds now (a crate when nothing); a click opens a row of every picture the map has, and a click on one sets it
  at once, without going through the others as L2 does: the game's own picture of it floats over the stacking pad,
  as after an L2 tap (online it travels with your input, so everyone's game does the same in the same frame). The left one is the game's free build globe (L2 held), dimmed under a "no" sign
  while free build is off; a click turns it on or off (the game's globe floats over the pad, as when L2 is held),
  and picking an item turns it off. L2 on the pad works as in
  the game. While the battle's menu is
  open the boxes are hidden. With the modern HUD the game's own build icon is never shown, and your team's pods (a
  capsule a buddy, filled as far as its health, the marker under the one you steer) are drawn again from the game's
  own pictures, crisp, at the top right by the HUD's margin.
- Over the buddy each player steers, everyone sees that player's nickname (your own in yellow).
- START (or the MENU button above health and ammo) in a battle does not pause the game: it opens the menu only on
  your screen (CONTINUE, EFFECTS and MUSIC for your PC's sound, LEAVE MATCH) and the battle goes on for everyone,
  your buddies standing still until you close it. The game's own options (camera, controls, its sound levels) are
  the match's, so they are set offline. Leaving lets the others play on;
  the host's leaving ends the match for everyone. The battle against the computer started from the launcher has the
  same menu (LEAVE BATTLE goes back to the launcher).
- Each PC shows only its own player, full screen. The radar map is round and turns red while your base is under
  attack. The host picks what it shows in the launcher's waiting room (`online_radar`): the map and every team's
  base with your own buddies, not the other players' (default), everything, or no radar at all. With 3 or more
  players the HUD looks like the 2-player one.
- With the modern HUD a player list in the bottom-right corner shows every player's team colour, nickname and ping,
  and your own health and buddies; the others' too if the host allows it (`online_stats`).
- European disc: the match runs in English on every PC, so all the games stay the same; each PC shows the game's
  text in its own `language` when `hd_text` is on and `font` is `pixel`. The spoken lines and the titles drawn as
  pictures (map and battle type names) stay English, and a long translation can be cut where the game's box ends.

### Connections

- All PCs run the whole game in lockstep and send only the pad input, so play feels like local multiplayer with
  a small input delay picked from the slowest connection. A check every 2 seconds spots desyncs.
- In a room made through the matchmaking server (room code, room list, Quick Match) the server keeps the
  clock and collects everyone's input. When one player's connection is late the others do not stop: that
  player's buddies repeat their last move for up to a quarter of a second, then stand still until its
  input arrives again. The ping lines then show every player's ping to the server, your own too, all marked
  `S`, and a line turns orange while the server has nothing from that player. A PC that cannot draw every
  frame in time skips pictures to keep up, so only its own picture gets less smooth. A game joined by
  address works as described above: everyone waits for everyone.
- While you play, the top-right corner shows your ping to every other player, like `P2  34 MS`, about once a
  second. One slow connection slows everyone, so this shows whose it is. `H` after it: that player reaches you
  through the host; `S`: through the matchmaking server. A line turns orange when the game just had to wait for
  that player. `--`: not known yet. A player whose version never answers (0.8.1 or older) gets no line.
  `show_ping = false` hides it.
- When the game waits over a second for a player, the screen says who it is waiting for.
- If a player leaves or drops, a short message at the top says so ("Player 3 left", "Player 3 disconnected") and
  the others play on; that player's buddies stand still.
- In a room code or Quick Match game, two players who lose the link to each other both stay: the host passes
  their moves on. In a game joined by address, one of them leaves.
- If the host leaves in the middle of a battle, you keep your team and camera until that battle is over; then
  the game continues offline. The same happens when only one player is left.
- Port: UDP 7845 (`online_port`). The game asks your router to open it (UPnP and other common methods) and
  closes it again when you leave. Only for games joined by address must the host's port be reachable: if the
  router won't open it, forward it by hand and allow the game through the firewall.

## Problems

If the game crashes or stalls, the reason and a stack trace are written to `teambuddies.log`; attach it (and
`teambuddies.ini`) to a bug report.
