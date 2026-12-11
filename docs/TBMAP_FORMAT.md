# The .tbmap format (custom levels)

A `.tbmap` file is one custom level for the PC port: a level of the game, packed with what the port needs to show it
and to send it to other players. This page is the reference for whoever writes or reads one: the level editor
(`tools/tb_tbmap.py` in teambuddies-level-editor), `tools/tbmap_pack.py` here, the game (`runtime/tbmap.cpp`,
`runtime/cdrom.cpp`) and the launcher (`launcher/app.cpp`, Maps page). How to use them is in
[CUSTOM_LEVELS.md](CUSTOM_LEVELS.md).

Format version: **2** (`tbmap::FORMAT`). Format 1 packages are read as before; format 2 adds the settings of the
base map a level may change ([Format 2](#format-2-the-levels-own-settings)).

## In short

```
my-level.tbmap                 a zip archive (stored or deflated)
├── manifest.json              what the level is: id, name, author, base map, battle types
├── level.bind                 the level as one BIND (the game's own container) ...
├── level/                     ... or its 7 files one by one
│   ├── <NAME>.TIM             ground texture atlas
│   ├── TIM.BND                more textures
│   ├── MDL.BND                3D models
│   ├── <NAME>.PLD             placements: spawns, bases, units, crates, AI paths
│   ├── <NAME>.PND             terrain: heights, tiles, objects
│   ├── <NAME>.CL2             collision
│   └── <NAME>.PTH             AI path grid
├── textures/                  optional: pictures drawn in place of the game's textures
│   └── <16 hex digits>.png
│                              format 2, all optional:
├── rules/<type>.bin           a battle type's own rules (mission script)
├── units/ST<NAME>.BIN         unit stats in place of the base map's
├── loading.png                the battle's loading picture
└── music.mp3                  the battle's own music, in place of the game's track
```

Nothing in a package runs as code: the game reads the level as one of its own, and the pictures are only drawn.

## The archive

- A zip file: each entry **stored** (method 0) or **deflated** (method 8). No encryption, no zip64, at most 4096
  entries. Folder entries are ignored. A `\` in a name counts as `/`.
- Whole file at most **32 MB** (`MAX_PACKAGE_BYTES`); one entry at most 32 MB unpacked, all entries together at most
  64 MB unpacked.
- Every entry's CRC-32 is checked.
- Pictures (`textures/*.png`, `loading.png`): at most **2048 × 2048** each (`PNG_MAX_SIDE`) and **16 million pixels**
  together (`MAX_LEVEL_PIXELS`, four such pictures): a PNG is small on disk and 4 bytes a pixel once read. The sizes
  are read from the PNG headers before any picture is; a package over either limit is not used (the game, the
  launcher, and a level that came from the host).
- The files may sit at the top of the archive or all inside one folder (a zip made from the package's folder):
  the folder that holds `manifest.json` is the package's top. Entries outside it are ignored.
- Names are compared without regard to case (`MANIFEST.JSON`, `Level/`, `Textures/` are fine).
- Any other file is left alone: room for later formats and for tools (a preview, a loading picture, notes).
- The extension is `.tbmap`; the game and the launcher look only at files with it.

## manifest.json

A UTF-8 JSON object (nesting at most 32 deep).

```json
{
  "format": 1,
  "id": "mattia.flat-quarry",
  "version": "1.0.0",
  "name": "Flat Quarry",
  "author": "Mattia",
  "description": "Quarrelsome Quarry without its cliffs",
  "base": 6,
  "modes": ["deathmatch", "capture"]
}
```

| Key | Type | Required | Meaning |
| --- | --- | --- | --- |
| `format` | number | yes | 1 or 2. A package with a newer format than the game knows is left out (with a line in the log): the player needs a newer game. |
| `id` | string | yes | The package's identity: `a-z`, `0-9`, `.`, `-`, `_`, at most 64 characters. Convention: `author.level-name`. Two packages with the same id: the second one read (by file name) is left out. A newer version of a level keeps its id. |
| `version` | string | no | Free text (at most 32), shown in the launcher. Convention: `1.0.0`. |
| `name` | string | no | The level's name (at most 64): the launcher, the waiting room, BATTLE SELECT. Missing: the id. |
| `author` | string | no | At most 64 characters. |
| `description` | string | no | At most 512 characters. |
| `base` | integer | yes | The game's BATTLE SELECT map (0 to 45) the level stands in for (below). |
| `made_from` | integer | no | The game's level (0 to 47, numbered as `base`) the level was made from, when it is not `base`: a story level or the tutorial made a battle map. Only shown by the launcher ("Made from"); a value out of range is ignored. |
| `modes` | list of strings | no | The battle types offered: `deathmatch`, `bombball`, `domination`, `capture`. Only those the base map has count. Missing or empty: all of the base map's. An unknown name makes the package invalid. |

Control characters in the texts become spaces; longer texts are cut.

### The base map

A level does not stand alone: the game knows a map by its BATTLE SELECT number, and from that number it takes the
battles (types, most players and each one's rules), the unit stats, the loading picture and the music. `base` names
that map; the package's level replaces its files while the custom level is picked. In format 1 everything else is the
base map's; format 2 can change each of them (below). The sky and the look are the level's own files.

`base` = n is the game's BUDDIES.DAT level entry 512 + n in the level editor's numbering (the European disc,
SCES-02986; entry 513 + n in the port's own count, 213 + n on the USA disc). The level editor's `--import` puts a
package back as the edit of entry 512 + `base`.

| base | map | base | map |
| --- | --- | --- | --- |
| 0 | Battle Hill | 25 | Temple Tantrum |
| 6 | Quarrelsome Quarry | 31 | Space City |
| 8 | Sphinx Jinx | 34 | Footie Loose |
| 11 | Flock Rocking Bleats | 35-41 | Virtual Brutality ... Pork Scratchin' |
| 17 | Ice Scream | 42-45 | Flog Raw ... That's Rubbish |
| 21 | Chocks Wahay! | | (the launcher's table: `kMapNames`) |

## The level

The level is what the game reads for a map: the **BIND** of a BUDDIES.DAT level entry, 7 files in a fixed order.
A package has it either way:

**`level.bind`**: the BIND as it is.

**`level/`**: the 7 files one by one, directly in `level/` (no subfolders). The game puts them together in its own
order, by their names' endings:

| # | File | What it is |
| --- | --- | --- |
| 1 | `<NAME>.TIM` | the ground's texture atlas (PlayStation TIM, 4 bpp, 1024 x 256: 64 x 64 cells, with CLUTs) |
| 2 | `TIM.BND` | a BIND of more textures (objects, units) |
| 3 | `MDL.BND` | a BIND of the 3D models (LOD) |
| 4 | `<NAME>.PLD` | placements: spawns, bases, units, crates, turrets, AI paths |
| 5 | `<NAME>.PND` | terrain: 65 x 65 heights, 64 x 64 tiles, object instances |
| 6 | `<NAME>.CL2` | collision |
| 7 | `<NAME>.PTH` | AI path grid (16416 bytes) |

`<NAME>` is the level's internal name (`QUARRELSOMEQUARRY`); it must be the same for the four files that carry it.
Exactly one file per ending; any other file in `level/` makes the package invalid. The file formats themselves are
the game's, described in the level editor's `docs/FORMATS.md`.

### BIND layout

```
offset  size   field
0       4      "BIND"
4       4      file count (u32, little-endian): 7
8       40 x 7 table, per file: name (32 bytes, zero-padded, upper case, no path),
               offset (u32, from the start of the BIND), size (u32)
...            the files' data, in table order
```

As the game's own BINDs are laid out (`tbmap::make_bind`): the first file starts right after the table; each next one
starts at the next multiple of 4 after the one before, plus a 4-byte gap; the BIND ends with the same alignment and
gap. The game finds files by the table, so another layout still loads, but this one is byte-identical to the disc's.

Checks: the BIND starts with `BIND`, has exactly 7 files, each inside it, and is at most **8 MB** (`MAX_LEVEL_BYTES`).
The PC port gives the game 16 MB of RAM, so a level may be much bigger than the disc's (about 320 KB); the grid stays
64 x 64 cells.

Units: a level may place up to 24 humans and mechs (PLD block 6) and list 64 units to load; past that a unit is left
out. In battles the game places no PLD block-6 units for now.

## textures/

Optional pictures drawn by the hardware renderer in place of the game's texels while the level is picked
(`runtime/texpack.h`). Each is `textures/<hash>.png`:

- `<hash>`: 16 lower-case hex digits, the 64-bit hash of the texels it replaces. The renderer hashes the 64 x 64 texel
  square of the texture page that holds what a primitive draws (or the primitive's own box when it crosses squares),
  with 6 texels of its edge repeated around it, as straight RGBA8 colours after the CLUT
  (`ai_up::hash`, `runtime/ai_upscale.cpp`). Do not compute it by hand: run the game with
  `TB_TEXTURE_DUMP=<folder>` and it writes every square it draws as `<hash>.png`; redraw those and keep their names.
- The PNG: 8-bit grey, grey + alpha, RGB, RGBA or palette (1 to 8 bits), not interlaced, any size: it covers the same
  square, scaled (a 256 x 256 picture over a 64 x 64 square shows its detail at resolution scale 4).
- Alpha: opaque or not at 50% (the game's texels have nothing in between).
- A package's pictures win over the `textures/` folder next to the game. Other names in `textures/` are ignored; a PNG
  that cannot be read counts as none (one line in the log).

Pictures change only what is drawn, never the game's memory.

## Format 2: the level's own settings

`"format": 2` and any of these; whatever is left out stays the base map's.

```json
{
  "format": 2, "id": "mattia.quarry-wars", "name": "Quarry Wars", "author": "Mattia", "base": 6,
  "battles": [
    {"type": "deathmatch", "players": 6},
    {"type": "capture", "players": 4, "rules": 38}
  ],
  "music": 5,
  "crates": [[38, 112], [39, 113], [28, 104], [40, 114], [30, 106], [2, 3]]
}
```

| Key / file | Meaning |
| --- | --- |
| `battles` | The battles BATTLE SELECT offers on the level: 1 to 4, one per `type` (`deathmatch`, `bombball`, `domination`, `capture`). `players`: the most players, 2 to 6 (default 4). `rules`: the game's map (0 to 45) whose battle of that type gives the rules (its mission script: teams, alliances, win conditions, spawns); default the base map's, else the first of the game's maps with that type. With `battles`, `modes` is not used. |
| `music` | The battle music: one of the game's 8 tracks, 0 to 7 (the channels of `TEAMBUDG.XA`; Battle Hill plays 0, Space City 7). |
| `crates` | The 6 crates' toys: 6 pairs `[normal, mega]`, toy numbers 0 to 179 (`TOYS.BIN`'s order; the level editor's toy list names them). They replace every choice of BATTLE SELECT's TOYS row on this level. |
| `zones` | The crate zones' own settings: a list of rows, one per crate zone in the order of the level's PLD block 3 (zones past the list run with the game's default: a crate every 61 ticks of each kind, at most 5). A row is 10 integers `[init0, init1, start0, start1, end0, end1, rate0, rate1, max0, max1]`, stream 0 the normal crates, 1 the mega ones, times in game ticks (25 a second on the European disc, 30 on the USA one): `init` crates dropped at the start (both values drop normal crates), `start` the first timed crate, `end` when the stream stops (below 0 never, 0 no timed crates), a crate every `rate` + 1 ticks, `max` the most of that stream lying in the zone (0: none). A `rate` of 0 with an `end` that is not 0 makes the package invalid (the game would divide by zero). Missing: the base map's settings. |
| `rules/<type>.bin` | A battle type's own mission script (`deathmatch.bin`, `bombball.bin`, `domination.bin`, `capture.bin`; the level editor's `tb_mission.py` reads and writes them), in place of the one `battles` (or the base map) gives that type. 56 bytes to 256 KB. |
| `units/ST<NAME>.BIN` | Unit stats (`STCOMMANDO.BIN`, `STPIG.BIN` ...): each file replaces the one of the same name in the base map's unit stats; the others stay. A name the game does not have is left out (a line in the log). At most 64 KB each. |
| `loading.png` | The battle's loading picture, any size: scaled to 640 x 512 and shown in place of the base map's. |
| `music.mp3` | The battle's own music: an MP3 file (any bit rate, mono or stereo, 8 to 48 kHz), played over and over in place of the game's track (`music` is then not used). A file that is not an MP3 leaves the package out; one the decoder cannot read plays the game's track (a line in the log). Older builds of the port ignore it and play `music`. |

How the port does it (`runtime/cdrom.cpp`):

- **battles**: BATTLE SELECT's map table (MNU file 2; per map a list of records: most players, battle type, mission)
  is copied to the port's RAM (`MAPS_TABLE`) with records of the level's own (`maps_table`). The mission of a record
  picks the script: BUDDIES.DAT entry levels + 46 + mission (European 559 + mission, USA 259 + mission).
- **crates**: the config bundle (the BIND whose first file is `TOYS.BIN`) is served with every `*_BT_*.BIN` recipe
  (the TOYS row's 25 choices) replaced: `u32 6`, then 6 `u16` pairs.
- **zones**: the game reads every map's settings from `LEVELS.BIN` as a resource of its own (SYS `8003C378`,
  resource 454), not through the BUDDIES.DAT index. Where it sets up a battle's crate zones (USA ENG `8006DDC8`,
  European `800702F4`: a0 the map's record, a1 `LEVELS.BIN`) the port hands it a copy (`LEVELS_COPY` in the port's
  RAM) whose record for the base map points at the package's rows, appended after the game's own (`zones_levels`).
- **rules, units**: served in place of the battle's mission script and of the base map's unit stats BIND (the BIND
  whose first file is `STCOMMANDO.BIN` is map 0's, map n's is n entries after it).
- **loading.png**: made a 15-bit TIM (640 x 512, as the game's own) and given when the game loads its loading screen
  (SYS `8003C4E0`, the first 640 x 512 picture after BATTLE SELECT's START).
- **music**: the CD emulation decodes the level's channel of `TEAMBUDG.XA` instead of the one the game asked for.
- **music.mp3**: `runtime/mp3.cpp` (dr_mp3) decodes it; each sector of `TEAMBUDG.XA` the game would have heard
  plays as much of the song instead, so the song keeps the stream's pace and pauses with it. It starts again from
  the beginning when the level is read (each battle on it). The drive reads the same sectors at the same times with
  or without it: only the sound changes, so online play does not depend on it.

Like the level, all of it is served from sectors past the end of the disc while the level is picked; nothing else
of the game changes. Online every player has the same package (its hash), so the same settings.

## How the port uses a package

1. **At start** the game reads every `.tbmap` in `maps/` next to it (`TB_MAPS`: another folder), sorted by file name.
   A package that fails a check above is left out with a line in the log (`cd: custom level ... left out: <why>`).
2. **BATTLE SELECT** lists them after the game's maps: the first package is file 48, the next 49 and so on. The
   name shows when the game's map-label letters have it (A D E F G H I L M N O P R S T U), else the base map's name.
3. **When one is picked**, the base map's entry in the game's copy of the BUDDIES.DAT index (in RAM: `0x80043B60` USA,
   `0x800450E4` European) points at sectors past the end of the disc, and the CD emulation serves the package's BIND
   from there. Its pictures go to the renderer. Nothing is written to the disc image.
4. **The launcher** (Maps page) lists the same folder: name, version, author, base map, battle types, level size,
   pictures; Add from file copies a package in as `<id>.tbmap` (replacing one with the same id), Remove deletes it,
   Play opens it against the computer, Edit opens it in the level editor.

## Online

- A package is known by the **FNV-1a 64-bit hash of the whole `.tbmap` file** (`tbmap::fnv`): two files are the same
  level only if they are byte-identical. Pictures are part of the file, so they are part of the hash.
- The host picks a custom level in the launcher's waiting room. Every player whose `maps/` lacks that hash asks the
  host for it (`P_PACKNEED`) and gets it in 1 KB chunks (`P_PACK`, through the match server's relay when needed); it
  is saved as `maps/<id>-<hash>.tbmap` (16 hex digits), so it never replaces a level of your own with that id; it is
  written as `<name>.part` first and renamed once all of it is on disk. Of two levels with one id, your own is the one
  BATTLE SELECT shows (the host's copy is then left out, and sent again if that host plays it). Start waits until every player has it.
- During the session BATTLE SELECT offers that level alone, at file 48 and at the same sectors on every machine, so
  every game computes the same. Afterwards each machine has its own levels again.
- The disc check that decides who can play together does not include `maps/`: players with different custom levels
  meet in the same rooms.

## Making one

- **The level editor**: Save, then Export .tbmap (`tools/tb_tbmap.py <entry> <out.tbmap> --name ... --author ...`).
  It writes `level/`, takes the edited level (`mods/<entry>/`) and its `textures/`, and `base` = entry - 512. A level
  brought in with `--import` (the launcher's Edit) keeps its id, name and author, so the export replaces it.
- **By hand**: `python tools/tbmap_pack.py <folder> <file.tbmap>` packs a folder holding `manifest.json`, `level/` or
  `level.bind`, and `textures/`, `rules/`, `units/`, `loading.png`; `--show <file.tbmap>` lists what one holds.
- Format 2 in the level editor: `battles`, `crates` and `music` in the level's `mods/<entry>/tbmap.json`, and its
  `rules/`, `units/` and `loading.png` next to it; Export puts them in the package, `--import` puts them back.

## Not yet

Room left for later formats (a game that knows an older format leaves newer packages out rather than misreading
them): maps bigger than 64 x 64 cells, new battle types, a preview picture, units placed in battles, and custom
logic.
