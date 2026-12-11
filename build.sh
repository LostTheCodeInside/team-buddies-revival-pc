#!/bin/sh
# Builds the Team Buddies native port on Linux (GCC or Clang, SDL3 3.4).
#   ./build.sh            recompile the game from the disc image and build everything
#   ./build.sh misses     the same, and also turn the code logged in $OUT/misses.txt into native code (development
#                         only: such a build may differ from the other platforms' and then cannot play online with them)
#   ./build.sh runtime    rebuild only the runtime (reuses the recompiled game code), and the launcher
#   ./build.sh launcher   build only the launcher
#   ./build.sh game       recompile and build the game only, not the launcher (tools/prepare_game.sh)
# The disc image is looked up next to this folder ("../Team Buddies.cue") unless DISC is set. SDL3 comes from
# SDL3_DIR (an install prefix; its libSDL3.so.0 is copied next to the game) or else from pkg-config.
# GEN (the recompiled code's folder), RECOMP_FLAGS (e.g. --no-patches) and SEEDS (the hand-written seeds file) can
# be set: one GEN and OUT per disc build (the European disc: docs/BUILDING.md).
set -eu
ROOT=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$ROOT/build-linux}
GEN=${GEN:-$ROOT/generated}
RECOMP_FLAGS=${RECOMP_FLAGS:-}
SEEDS=${SEEDS:-$ROOT/extra_seeds.txt}
GAME=${GAME:-TeamBuddies}               # the game's file name: TeamBuddiesEU for the European disc, which the launcher
                                        # starts for that disc; both games can then share one $OUT folder
OBJ=$OUT/obj GENOBJ=$OUT/gen            # objects of the runtime and of the recompiled code, per game
[ "$GAME" = TeamBuddies ] || { OBJ=$OUT/obj-$GAME; GENOBJ=$OUT/gen-$GAME; }
DISC=${DISC:-"$ROOT/../Team Buddies.cue"}
CXX=${CXX:-g++}
JOBS=${JOBS:-$(nproc)}

SDL_CFLAGS="" SDL_LIBS=""
if [ -n "${SDL3_DIR:-}" ]; then
    : # its include and lib folders are passed quoted below (paths may have spaces)
elif pkg-config --exists sdl3 2>/dev/null; then
    SDL_CFLAGS=$(pkg-config --cflags sdl3)
    SDL_LIBS=$(pkg-config --libs sdl3)
else
    echo "SDL3 not found: install SDL 3.4 or newer, or set SDL3_DIR to where it is installed"
    exit 1
fi

# -fwrapv / -fno-strict-aliasing: the recompiled MIPS code relies on wrapping arithmetic and on reading memory
# through other types, as it does when MSVC builds it
CFLAGS="-std=c++17 -O2 -g0 -fwrapv -fno-strict-aliasing -DNDEBUG -Wall -Wno-unknown-pragmas -Wno-unused-function \
-Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-label -Wno-sign-compare -Wno-format-truncation -Wno-vexing-parse"
mkdir -p "$OBJ" "$GENOBJ" "$GEN"

# compile <folder> <extra flags> <files...>: one object each, in parallel; stops at the first error
compile() {
    DEST=$1 EXTRA=$2 SDL_INC=${SDL3_DIR:+$SDL3_DIR/include}
    shift 2
    export CXX CFLAGS ROOT GEN DEST EXTRA SDL_INC
    printf '%s\n' "$@" | xargs -d '\n' -P "$JOBS" -I{} sh -c \
        'f="$1"; o="$DEST/$(basename "${f%.cpp}").o"
         $CXX $CFLAGS $EXTRA ${SDL_INC:+"-I$SDL_INC"} -I"$ROOT/runtime" -I"$GEN" -c "$f" -o "$o" || exit 255' _ {}
}

MODE=${1:-all}
if [ "$MODE" = all ] || [ "$MODE" = misses ] || [ "$MODE" = game ]; then
    echo "=== building recompiler"
    $CXX $CFLAGS -w "$ROOT/recomp/recomp.cpp" -o "$OUT/recomp"
    echo "=== recompiling game code from \"$DISC\""
    rm -f "$GEN/"*.cpp
    set --
    [ -f "$SEEDS" ] && set -- "$@" "$SEEDS"
    if [ -f "$OUT/misses.txt" ]; then
        if [ "$MODE" = misses ]; then set -- "$@" "$OUT/misses.txt"
        else echo "note: $OUT/misses.txt left out, \"./build.sh misses\" adds it"; fi
    fi
    "$OUT/recomp" $RECOMP_FLAGS "$DISC" "$GEN" "$@"
    echo "=== compiling recompiled code (this takes a while)"
    rm -f "$GENOBJ/"*.o
    compile "$GENOBJ" "-w" "$GEN/"*.cpp
fi

if [ "$MODE" != launcher ]; then
echo "=== compiling runtime"
rm -f "$OBJ/"*.o
# the Windows-only parts (Win32 window and Direct3D 11, GDI+ prompts, the Win32 online dialogs) are replaced by runtime/sdl
set --
for f in "$ROOT/runtime/"*.cpp "$ROOT/runtime/sdl/"*.cpp; do
    case "$(basename "$f")" in
    platform.cpp | gpu_d3d11.cpp | icon_atlas.cpp | netplay_ui.cpp) ;;
    *) set -- "$@" "$f" ;;
    esac
done
compile "$OBJ" "$SDL_CFLAGS" "$@"

echo "=== linking"
# -rdynamic: crash and hang reports name the recompiled functions; $ORIGIN: libSDL3.so.0 next to the game;
# the C++ runtime linked in, so the binary runs on distributions with an older one
$CXX -o "$OUT/$GAME" "$OBJ/"*.o "$GENOBJ/"*.o ${SDL3_DIR:+"-L$SDL3_DIR/lib"} ${SDL3_DIR:+-lSDL3} $SDL_LIBS \
    -rdynamic -Wl,-rpath,'$ORIGIN' -static-libstdc++ -static-libgcc -lpthread -ldl
echo "=== done: $OUT/$GAME"
fi

[ "$MODE" != game ] || exit 0
echo "=== building launcher"
# the shared launcher code (launcher/*.cpp but the Windows parts) with the SDL3 window and the software renderer
# of launcher/linux; the fonts and CHANGELOG.md are built into the binary
mkdir -p "$OUT/launcher"
rm -f "$OUT/launcher/"*.o
PIDS=""
for f in "$ROOT/launcher/app.cpp" "$ROOT/launcher/ui.cpp" "$ROOT/launcher/update_common.cpp" "$ROOT/launcher/online.cpp" "$ROOT/launcher/linux/"*.cpp \
    "$ROOT/runtime/settings.cpp" "$ROOT/runtime/tbmap.cpp" "$ROOT/runtime/sdl/app_icon.cpp"; do
    $CXX $CFLAGS $SDL_CFLAGS ${SDL3_DIR:+"-I$SDL3_DIR/include"} -I"$ROOT/launcher" -I"$ROOT/runtime" -I"$ROOT/third_party/stb" \
        "-DTB_FONT_DIR=\"$ROOT/launcher/linux/fonts\"" "-DTB_CHANGELOG=\"$ROOT/CHANGELOG.md\"" \
        -c "$f" -o "$OUT/launcher/$(basename "${f%.cpp}").o" &
    PIDS="$PIDS $!"
done
FAILED=0
for p in $PIDS; do wait "$p" || FAILED=1; done
[ "$FAILED" = 0 ] || exit 1
$CXX -o "$OUT/TeamBuddiesLauncher" "$OUT/launcher/"*.o ${SDL3_DIR:+"-L$SDL3_DIR/lib"} ${SDL3_DIR:+-lSDL3} $SDL_LIBS \
    -Wl,-rpath,'$ORIGIN' -static-libstdc++ -static-libgcc -lpthread -ldl
if [ -n "${SDL3_DIR:-}" ]; then cp -L "$SDL3_DIR/lib/libSDL3.so.0" "$OUT/"; fi
echo "=== done: $OUT/TeamBuddiesLauncher"
