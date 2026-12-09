#!/bin/sh
# prepare_game.sh - the Linux launcher makes the game from the player's own disc. A package made by
# tools/package_linux_kit.sh holds the launcher and the port's source (source/) but no game: when the disc's game is
# missing, the launcher runs this. It installs what the build needs (Arch: pkexec pacman, which asks for the system
# password; other systems: it says the command), then builds the game (build.sh game) and puts it next to the launcher.
#   tools/prepare_game.sh <disc .cue> <the launcher's folder> <game: TeamBuddies, TeamBuddiesEU or TeamBuddiesEU2>
# Its output is the launcher's log: "PROGRESS <percent> <step>" lines for the bar, "NEEDS <command>" when the
# packages are missing and could not be installed (exit 3); any other failure ends with the build's last lines (exit 1).
set -eu
SRC=$(cd "$(dirname "$0")/.." && pwd)
CUE=${1:?usage: prepare_game.sh <disc .cue> <folder> <game>}
DEST=${2:?usage: prepare_game.sh <disc .cue> <folder> <game>}
GAME=${3:?usage: prepare_game.sh <disc .cue> <folder> <game>}
case "$GAME" in
TeamBuddies) SEEDS=$SRC/extra_seeds.txt ;;
TeamBuddiesEU | TeamBuddiesEU2) SEEDS=$SRC/extra_seeds_pal.txt ;;
*) echo "unknown game: $GAME"; exit 2 ;;
esac
progress() { echo "PROGRESS $1 $2"; }

# what the build needs: a C++ compiler, pkg-config and SDL 3.4's headers; on Arch also the Vulkan loader and the
# graphics card's Vulkan driver (without them the game draws with its software renderer)
missing() {
    m=""
    command -v g++ >/dev/null 2>&1 || m="$m gcc"
    command -v pkg-config >/dev/null 2>&1 || m="$m pkgconf"
    pkg-config --atleast-version=3.4 sdl3 2>/dev/null || m="$m sdl3"
    if command -v pacman >/dev/null 2>&1; then
        pacman -Q vulkan-icd-loader >/dev/null 2>&1 || m="$m vulkan-icd-loader"
        if ! ls /usr/share/vulkan/icd.d/*.json >/dev/null 2>&1; then
            for v in /sys/class/drm/card*/device/vendor; do
                [ -r "$v" ] || continue
                case "$(cat "$v")" in
                0x1002) d=vulkan-radeon ;;
                0x8086) d=vulkan-intel ;;
                0x10de) [ -e /proc/driver/nvidia ] && d="" || d=vulkan-nouveau ;;
                *) d="" ;;
                esac
                [ -z "$d" ] || case " $m " in *" $d "*) ;; *) m="$m $d" ;; esac
            done
        fi
    fi
    echo "$m"
}

progress 1 "Checking what the build needs"
need=$(missing)
if [ -n "$need" ]; then
    if command -v pacman >/dev/null 2>&1; then
        cmd="pacman -S --needed --noconfirm$need"
        if command -v pkexec >/dev/null 2>&1; then
            progress 3 "Installing$need (asks for your password)"
            pkexec $cmd || true
        fi
    elif command -v apt-get >/dev/null 2>&1; then cmd="apt-get install g++ pkg-config libsdl3-dev"
    elif command -v dnf >/dev/null 2>&1; then cmd="dnf install gcc-c++ pkgconf SDL3-devel"
    elif command -v zypper >/dev/null 2>&1; then cmd="zypper install gcc-c++ pkgconf SDL3-devel"
    else cmd="(your package manager) a C++ compiler, pkg-config and SDL 3.4 or newer with its headers"
    fi
    need=$(missing)
    if [ -n "$need" ]; then
        echo "missing:$need"
        echo "NEEDS sudo $cmd"
        exit 3
    fi
fi

# build in a folder of its own, then put only the game next to the launcher
OUT=${DEST%/}/build-cache
GEN=$OUT/generated-$GAME
OBJ=$OUT/obj GENOBJ=$OUT/gen
[ "$GAME" = TeamBuddies ] || { OBJ=$OUT/obj-$GAME; GENOBJ=$OUT/gen-$GAME; }
mkdir -p "$OUT"
LOG=$OUT/build.log
progress 5 "Reading the game's code from your disc"
OUT=$OUT GEN=$GEN GAME=$GAME SEEDS=$SEEDS DISC=$CUE sh "$SRC/build.sh" game > "$LOG" 2>&1 &
pid=$!
nrt=$(ls "$SRC/runtime/"*.cpp "$SRC/runtime/sdl/"*.cpp | wc -l)
nrt=$((nrt - 4)) # the Windows-only files build.sh leaves out
last=""
count() { ls "$1" 2>/dev/null | grep -c '\.o$' || true; }
while kill -0 "$pid" 2>/dev/null; do
    sleep 1
    if grep -q '^=== linking' "$LOG"; then p="98 Putting the game together"
    elif grep -q '^=== compiling runtime' "$LOG"; then
        p="$((85 + 12 * $(count "$OBJ") / nrt)) Compiling the port"
    elif grep -q '^=== compiling recompiled' "$LOG"; then
        total=$(ls "$GEN" 2>/dev/null | grep -c '\.cpp$' || true)
        [ "$total" -gt 0 ] || total=1
        p="$((10 + 75 * $(count "$GENOBJ") / total)) Compiling the game's code"
    elif grep -q '^=== recompiling' "$LOG"; then p="8 Reading the game's code from your disc"
    else p="5 Getting the build ready"
    fi
    [ "$p" = "$last" ] || { echo "PROGRESS $p"; last=$p; }
done
if ! wait "$pid"; then
    tail -n 30 "$LOG"
    echo "The build stopped (its log: build-cache/build.log)"
    exit 1
fi
DEST=${DEST%/}
cp "$OUT/$GAME" "$DEST/$GAME.partial"
chmod 755 "$DEST/$GAME.partial"
mv -f "$DEST/$GAME.partial" "$DEST/$GAME"
rm -rf "$OUT"
progress 100 "Ready"
