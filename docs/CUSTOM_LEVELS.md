# Custom levels (.tbmap)

A `.tbmap` file is one custom level. Put it in the `maps` folder next to the game (`TB_MAPS` names another folder
for tests): at start the game reads every `.tbmap` there and BATTLE SELECT lists each one after the game's own maps
(and after Four Fords and the 48th map). Nothing from a package runs as code: it is a level the game reads as one of
its own.

## What is in one

The full reference of the format (every check, the BIND layout, the texture hash, how the game and online play use a
package) is [TBMAP_FORMAT.md](TBMAP_FORMAT.md); in short:

A zip file (stored or deflated) with:

| File | What it is |
| --- | --- |
| `manifest.json` | what the level is (below) |
| `level.bind` | the level: the BIND of a `BUDDIES.DAT` level entry, as the level editor writes it |
| `level/` | or the same files one by one: `<NAME>.TIM`, `TIM.BND`, `MDL.BND`, `<NAME>.PLD`, `<NAME>.PND`, `<NAME>.CL2`, `<NAME>.PTH` |
| `textures/<hash>.png` | texture pictures, drawn while the level is picked (below) |

Other files are left alone (room for later: a preview, a loading picture).

Pictures are at most **2048 × 2048** each (`PNG_MAX_SIDE`) and **16 million pixels** together (`MAX_LEVEL_PIXELS`):
a PNG is small on disk and 4 bytes a pixel once read. The sizes come from the PNG headers before any picture is read;
a package over either limit is not used (by the game, the launcher, or a player who got it from the host).

```json
{
  "format": 1,
  "id": "mattia.flat-quarry",
  "version": "1.0.0",
  "name": "Flat Quarry",
  "author": "Mattia",
  "description": "Quarrelsome Quarry without its cliffs",
  "base": 6,
  "modes": ["deathmatch"]
}
```

- `format`: 1. A newer format than the game knows is left out, with a line in the log.
- `id`: a-z, 0-9, `.`, `-`, `_`; two packages with the same id: the second is left out.
- `base`: the game's BATTLE SELECT map (0 to 45) the level stands in for. The game is told that map: its world
  (crates, music), its rules, its player count and its battle types come from it.
- `modes`: the battle types offered, among the base map's: `deathmatch`, `bombball`, `domination`, `capture`.
  None given: all the base map's.
- `name` is shown in BATTLE SELECT when the letters of the game's map labels have it (A D E F G H I L M N O P R S T U),
  else the base map's name shows.

The launcher's **Maps** page lists them, adds one from a file (a package with the same `id` is replaced: an update)
and removes them. The level editor (the **Editor** page) makes new ones from the game's maps and changes them.

## The level editor in the launcher

The **Editor** page runs the level editor (github.com/mattiadelfranco/teambuddies-level-editor) in the browser,
nothing to install (`launcher/app.cpp`, `ed_*`):

The page offers two things, and never changes the game's own maps: **New map from a game map** (the map picker, the
game's 20 BATTLE SELECT maps, and the story's levels and the tutorial, which the editor makes Death Match maps
without the story: `tb_tbmap.py --new`; their pictures are the editor's ground pictures) and **Edit** on one of your custom maps (listed there and on the Maps page).

1. The first time the editor's latest release for this system is downloaded (`teambuddies-editor-<version>-<system>.zip`,
   checked against its `SHA256SUMS.txt`, which must carry a valid `SHA256SUMS.txt.sig` by the editor's key
   (`launcher/editor_key.inc`, made and used by `tools/sign_editor.sh`); `editor_latest` / `editor_download` in `update.cpp` and
   `linux/update_linux.cpp`): the editor and a Python of its own with numpy and Pillow, unpacked into `leveleditor/`
   next to the launcher (`editor/`, `python/`). A newer release shows an Update button.
2. The game copies the disc's files the editor reads (`--editor-data <dir>`, `runtime/cdrom.cpp`: BUDDIES.DAT and the
   code files, no mkpsxiso) into `leveleditor/data/<disc code>/`, and the editor's `prepare.py` unpacks the levels and
   draws their terrain (the first time: a minute). The editor only reads that folder.
3. The map goes into an empty `leveleditor/work/` (`TB_EDITOR_WORK`): `tb_tbmap.py --new <entry> --name ...` copies one
   of the game's maps there under a new id and writes it at once into `maps/` as a custom map; `tb_tbmap.py --import
   <file.tbmap>` puts one of yours there.
4. `editor_server.py` starts on 127.0.0.1 (port 8790, or the next free one) with `TB_EDITOR_DATA`, `TB_PORT_MAPS` (the
   `maps` folder), `TB_EDITOR_WORK` and `TB_EDIT_LEVEL` (the map's base entry): the page shows that map alone, **Save
   map** writes it into `maps/` under its id (replacing the package), **Map settings** sets its name, battles, music,
   crates and loading picture. Changes to any other level, or from a page of a map opened before, are refused. Opening
   another map stops the server and starts again from step 3; it stops with the launcher, or with Stop. It answers
   only this machine's page: the `Host` header must be `127.0.0.1` or `localhost` at its port, and each request carries
   a token the launcher makes at every start (`TB_EDITOR_TOKEN`), kept by the browser in an HttpOnly, SameSite=Strict
   cookie and never in an address. The address the launcher opens has a key instead (`?key=`), good once: the
   launcher adds a new one to `leveleditor/keys.txt` (`TB_EDITOR_KEYS_FILE`) each time it opens the page and the
   server swaps it for the cookie, so the address in the browser's history opens nothing. The launcher runs editor
   v0.1.5 or newer (`kEditorMin`), which checks that the level a request changes is the open map, one of the game's,
   and that its edit is its own folder inside the data folder; an older one is replaced before a map opens.

The editor knows the European disc's numbering: the page asks for SCES-02986. `TB_EDITOR_TEST=new:<map>|<file.tbmap>`
runs New map on a BATTLE SELECT map (0-45) or Edit on a package at start for tests (the address goes to
`TB_UPDATE_LOG` instead of the browser).

**Solo vs computer** (the Online page) and a level's own **Play** (the Maps page) open the waiting room alone, with
computer teams (`--solo`, `runtime/launcher_link.cpp`); its Start plays the battle picked there through `--battle-now map=<BATTLE SELECT map, or a custom level's id> type=<0-3|auto> cpus=<1-3|auto>
limit=<0-4> toys=<0-24>` (`runtime/online_menu.cpp`: the menus are driven from HOME through TEAM SELECT and BATTLE
SELECT, then the player plays; after the battle the menus are the game's again).

Make one from a folder with `python tools/tbmap_pack.py <folder> <file.tbmap>`; `--show <file.tbmap>` lists one.

## How the game loads it

The level is not copied into the disc image. While a package is picked, the base map's entry in the game's copy of
the `BUDDIES.DAT` index (SYS, `0x80043B60` on the USA disc) points at sectors past the end of the disc, and the CD
emulation serves them from the package (`runtime/cdrom.cpp`, `cd_packs`), four times as fast as the disc.

The emulated console has 16 MB of RAM (`runtime/rec.h`): the game is told so at start and its heap takes the room
above the console's 2 MB, so a level can be many MB (a package at most 32 MB, its level 8 MB). 16 MB is the most the
console's DMA reaches (24-bit addresses). The top 1 MB is the port's.

A level may place more units than the game had room for: 24 humans and mechs (PLD block 6; the game: 9) and a list of
64 to load (the game: 20). Past that a unit is left out, where the game showed a black screen.

## Texture pictures

With the hardware renderer the game's texels can be drawn from pictures of any size (`runtime/texpack.h`). The
renderer knows the texels a primitive draws by a hash of their colours, wherever they are in VRAM: the 64 x 64 texel
square of the texture page that holds them (a ground cell, a model's texture), or the sprite's own box when it is not
in one square. A PNG named `<16 hex digits>.png` after that hash is drawn instead, scaled to the internal
resolution (a 256 x 256 picture over a 64 x 64 square shows its detail at resolution scale 4).

- `TB_TEXTURE_DUMP=<folder>` writes every square drawn as such a PNG (once each): redraw them, keep the names.
- The `textures/` folder next to the game (`TB_TEXTURES`: another one): pictures for the whole game.
- `textures/` in a `.tbmap`: pictures for that level, while it is picked (they win over the folder's).

A picture's alpha is opaque or not at 50% (the game's texels have no in-between). Pictures change only what is drawn,
never the game's memory: online play does not depend on them, but a package's pictures are part of its hash.

## Online

The disc check of a session takes in the disc's own levels (an edited disc image does not meet the original), not
the `maps` folder: players with different custom levels meet in the same rooms.

The host picks a custom level in the launcher's waiting room (its Death Match, Capture ... lists show the custom
levels after the game's maps). Before the start, every player that lacks it (same file, by its hash) gets it from the
host (`P_PACKNEED` / `P_PACK`, chunks of 1 KB, through the server's relay when needed; the waiting room shows "Getting
the host's map: N%") and keeps it in its `maps` folder as `<id>-<hash>.tbmap` (16 hex digits), so it never replaces a
level of its own with that id; the file is written as `<name>.part` first and renamed once all of it is on disk. A
file counts as a host's copy only when the 16 digits are lower case and are the hash of its bytes: a level of the
player's own that merely has such a name is never touched. Of two levels with one id the first is used: the player's
own (in the order of their file names' bytes, on every system), then the host copies, the newest file first; the
launcher's Maps page shows the other as left out. `maps/` keeps one host copy an id: when one is saved the other
copies of that id from a host are deleted, except one the game has loaded, which goes at the next start, where a host
copy whose id is taken is deleted. A package that cannot be parsed is left out and kept. Start waits until everyone has it. During the session
BATTLE SELECT offers that level alone, at file 48 and at the same sectors on every machine, so every game computes
the same (`cd_session_pack`); after the session each machine has all its own levels again.

## Limits for now

- In format 1 the battles, rules, unit stats, crates, music and loading picture are the base map's; format 2 changes
  them ([TBMAP_FORMAT.md](TBMAP_FORMAT.md#format-2-the-levels-own-settings)).
- Not on the SCES-01923 disc (its address of the index is not checked yet).
- The map stays 64 x 64 cells; texture pictures replace the level's own textures, the number of textures a level has
  stays what the console's 1 MB of video memory holds.
