#!/bin/sh
# package_linux_kit.sh - a Linux package with no game in it: the launcher, libSDL3.so.0 and the port's source
# (source/). The launcher makes the game from the player's own disc the first time (tools/prepare_game.sh), so the
# package can be given to anyone. Every player builds the same source: online play needs the same commit.
#   tools/package_linux_kit.sh <label>     (OUT = the build folder with the launcher, default build-linux; DIST = dist/)
# Build the launcher first with SDL 3.4 from SDL3_DIR, so libSDL3.so.0 is next to it: SDL3_DIR=... ./build.sh launcher
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-$ROOT/build-linux}
LABEL=${1:?usage: package_linux_kit.sh <label>}
echo "$LABEL" | grep -Eq '^[0-9A-Za-z.+-]+$' || { echo "bad label: $LABEL"; exit 1; }
NAME=TeamBuddies-$LABEL-linux-kit
DIST=${DIST:-$ROOT/dist}

for f in TeamBuddiesLauncher libSDL3.so.0; do [ -f "$OUT/$f" ] || { echo "missing $OUT/$f - run SDL3_DIR=... ./build.sh launcher first"; exit 1; }; done
newer=$(find "$ROOT/launcher" "$ROOT/runtime/settings.cpp" "$ROOT/runtime/settings.h" "$ROOT/CHANGELOG.md" -type f -newer "$OUT/TeamBuddiesLauncher" | head -n 1)
[ -z "$newer" ] || { echo "$newer is newer than the launcher - run build.sh launcher first"; exit 1; }
[ -z "$(git -C "$ROOT" status --porcelain)" ] || echo "warning: uncommitted changes are left out: source/ is the commit $(git -C "$ROOT" rev-parse --short HEAD)"

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
D=$STAGE/$NAME
mkdir -p "$D/licenses" "$D/source"
cp "$OUT/TeamBuddiesLauncher" "$OUT/libSDL3.so.0" "$ROOT/LICENSE" "$D/"
cp "$ROOT/licenses/"* "$D/licenses/"
git -C "$ROOT" archive HEAD | tar -x -C "$D/source"
COMMIT=$(git -C "$ROOT" rev-parse --short HEAD)
sed -e "s|{LABEL}|$LABEL|g" -e "s|{COMMIT}|$COMMIT|g" "$ROOT/tools/release/README-linux-kit.txt" | tr -d '\r' > "$D/README.txt"
chmod 755 "$D/TeamBuddiesLauncher" "$D/source/tools/prepare_game.sh"

# no game: no recompiled code, no game binary, nothing from a disc
bad=$(cd "$D" && find . \( -name 'TeamBuddies' -o -name 'TeamBuddiesEU*' -o -path '*/generated*' -o -iname '*.bin' \
    -o -iname '*.cue' -o -iname '*.iso' -o -iname '*.img' -o -iname '*.exe' -o -iname 'SCES*' -o -iname 'SLUS*' \) -print | head -n 5)
[ -z "$bad" ] || { echo "the package must hold no game: $bad"; exit 1; }

mkdir -p "$DIST"
tar -C "$STAGE" --sort=name --owner=0 --group=0 --numeric-owner -czf "$DIST/$NAME.tar.gz.partial" "$NAME"
mv "$DIST/$NAME.tar.gz.partial" "$DIST/$NAME.tar.gz"
echo "$DIST/$NAME.tar.gz  $(du -h "$DIST/$NAME.tar.gz" | cut -f1)  (source: $COMMIT)"
