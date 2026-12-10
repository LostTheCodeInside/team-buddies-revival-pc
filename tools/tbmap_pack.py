"""tbmap_pack.py - make a custom level package (.tbmap) from a folder, or show what a package holds.

    python tools/tbmap_pack.py <folder> <out.tbmap>     pack: <folder> holds manifest.json and level.bind or level/
    python tools/tbmap_pack.py --show <file.tbmap>      the manifest and the files of a package

The format is described in docs/TBMAP_FORMAT.md. The game reads packages from the maps/ folder next to it.
"""
import json
import os
import sys
import zipfile

MODES = ("deathmatch", "bombball", "domination", "capture")


def check_manifest(m):
    if not isinstance(m, dict):
        raise SystemExit("manifest.json is not a JSON object")
    if m.get("format") not in (1, 2):
        raise SystemExit('manifest.json: "format" must be 1 or 2')
    mid = m.get("id", "")
    if not mid or any(c not in "abcdefghijklmnopqrstuvwxyz0123456789.-_" for c in mid):
        raise SystemExit('manifest.json: "id" is required, a-z 0-9 . - _ only')
    stem = mid.split(".")[0]
    if mid[0] == "." or mid[-1] == "." or stem in ("con", "prn", "aux", "nul") or (
            len(stem) == 4 and stem[:3] in ("com", "lpt") and stem[3].isdigit()):
        raise SystemExit('manifest.json: "id" cannot start or end with a dot, or be a Windows device name '
                         '(con, prn, aux, nul, com1-9, lpt1-9)')
    base = m.get("base")
    if not isinstance(base, int) or not 0 <= base <= 45:
        raise SystemExit('manifest.json: "base" must be one of the game\'s maps, 0 to 45')
    for mode in m.get("modes", []):
        if mode not in MODES:
            raise SystemExit("manifest.json: unknown mode %r (one of %s)" % (mode, ", ".join(MODES)))
    battles = m.get("battles")
    if battles is not None:   # format 2
        if not isinstance(battles, list) or not 1 <= len(battles) <= 4:
            raise SystemExit('manifest.json: "battles" must be a list of 1 to 4 battles')
        seen = set()
        for b in battles:
            t = b.get("type") if isinstance(b, dict) else None
            if t not in MODES or t in seen:
                raise SystemExit('manifest.json: each battle needs its own "type" (one of %s)' % ", ".join(MODES))
            seen.add(t)
            if not (isinstance(b.get("players", 4), int) and 2 <= b.get("players", 4) <= 6):
                raise SystemExit('manifest.json: a battle\'s "players" must be 2 to 6')
            r = b.get("rules", 0)
            if not (isinstance(r, int) and 0 <= r <= 45):
                raise SystemExit('manifest.json: a battle\'s "rules" must be one of the game\'s maps, 0 to 45')


def pack(folder, out):
    with open(os.path.join(folder, "manifest.json"), "rb") as f:
        check_manifest(json.load(f))
    names = []
    for root, _, files in os.walk(folder):
        for name in files:
            path = os.path.join(root, name)
            names.append((os.path.relpath(path, folder).replace(os.sep, "/"), path))
    names.sort()
    if not any(n == "level.bind" or n.startswith("level/") for n, _ in names):
        raise SystemExit("no level: put level.bind or the level/ folder next to manifest.json")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for rel, path in names:
            z.write(path, rel)
    print("wrote %s (%d files, %d bytes)" % (out, len(names), os.path.getsize(out)))


def show(path):
    with zipfile.ZipFile(path) as z:
        print(json.dumps(json.loads(z.read("manifest.json")), indent=2))
        for info in z.infolist():
            print("%10d  %s" % (info.file_size, info.filename))


def main(argv):
    if len(argv) == 3 and argv[1] == "--show":
        show(argv[2])
    elif len(argv) == 3:
        pack(argv[1], argv[2])
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv)
