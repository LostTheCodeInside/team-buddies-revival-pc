# Custom levels (.tbmap)

A `.tbmap` file is one custom level. Put it in the `maps` folder next to the game (`TB_MAPS` names another folder
for tests): at start the game reads every `.tbmap` there and BATTLE SELECT lists each one after the game's own maps
(and after Four Fords and the 48th map). Nothing from a package runs as code: it is a level the game reads as one of
its own.

## What is in one

A zip file (stored or deflated) with:

| File | What it is |
| --- | --- |
| `manifest.json` | what the level is (below) |
| `level.bind` | the level: the BIND of a `BUDDIES.DAT` level entry, as the level editor writes it |
| `level/` | or the same files one by one: `<NAME>.TIM`, `TIM.BND`, `MDL.BND`, `<NAME>.PLD`, `<NAME>.PND`, `<NAME>.CL2`, `<NAME>.PTH` |

Other files are left alone (room for later: a preview, a loading picture, textures).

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

## Online

The disc check of a session takes in the custom levels and the disc's own levels: everybody needs the same `.tbmap`
files (sending them to the other players is a later step).

## Limits for now

- 2 to 4 players: the map variants for 5 and 6 are the game's maps'.
- The loading picture is the base map's.
- Not on the SCES-01923 disc (its address of the index is not checked yet).
- The map stays 64 x 64 cells, the textures fit the console's 1 MB of video memory.
