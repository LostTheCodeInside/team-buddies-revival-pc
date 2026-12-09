#!/bin/sh
# Builds the Team Buddies native port on macOS (Apple Silicon or Intel, Apple clang, SDL3 3.4).
#   ./build_mac.sh            recompile the game from the disc image and build everything
#   ./build_mac.sh misses     the same, and also turn the code logged in $OUT/misses.txt into native code (development
#                             only: such a build may differ from the other platforms' and then cannot play online with them)
#   ./build_mac.sh runtime    rebuild only the runtime (reuses the recompiled game code), and the launcher
#   ./build_mac.sh launcher   build only the launcher (needs the bundled libSDL3.0.dylib of an earlier build)
# The disc image is looked up next to this folder ("../Team Buddies.cue") unless DISC is set. SDL3 comes from
# SDL3_DIR (an install prefix, default /opt/homebrew when it has SDL3); it and libMoltenVK.dylib are bundled next to the game.
# MACOSX_DEPLOYMENT_TARGET (default 26.0) is the oldest macOS the programs run on, whatever the SDK.
set -eu
ROOT=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$ROOT/build-macos}
GEN=${GEN:-$ROOT/generated}             # where the recompiled game code goes (one folder per disc build)
RECOMP_FLAGS=${RECOMP_FLAGS:-}          # e.g. --no-patches: the game's code without the port's patches (another region)
SEEDS=${SEEDS:-$ROOT/extra_seeds.txt}      # hand-written seeds for this disc (extra_seeds_pal.txt for the European one)
GAME=${GAME:-TeamBuddies}               # the game's file name: TeamBuddiesEU for the European disc, which the launcher
                                        # starts for that disc; both games can then share one $OUT folder
OBJ=$OUT/obj GENOBJ=$OUT/gen            # objects of the runtime and of the recompiled code, per game
[ "$GAME" = TeamBuddies ] || { OBJ=$OUT/obj-$GAME; GENOBJ=$OUT/gen-$GAME; }
DISC=${DISC:-"$ROOT/../Team Buddies.cue"}
CXX=${CXX:-clang++}
JOBS=${JOBS:-$(sysctl -n hw.ncpu)}
MACOSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-26.0}
export MACOSX_DEPLOYMENT_TARGET
MINOS=-mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET
MODE=${1:-}
if [ -z "${SDL3_DIR:-}" ]; then
    for p in /opt/homebrew /usr/local; do [ -e "$p/lib/libSDL3.0.dylib" ] && SDL3_DIR=$p && break; done
fi
[ -n "${SDL3_DIR:-}" ] || { echo "SDL3 not found: brew install sdl3, or set SDL3_DIR to its install prefix"; exit 1; }

# -fwrapv / -fno-strict-aliasing: the recompiled MIPS code relies on wrapping arithmetic and on reading memory through
# other types. -ffp-contract=off: clang on arm64 fuses a*b+c into FMA by default, which rounds differently from x86 and
# would desync online play between Mac and Windows/Linux.
CFLAGS="-std=c++17 -O2 -g0 -fwrapv -fno-strict-aliasing -ffp-contract=off -DNDEBUG -Wall -Wno-unknown-pragmas -Wno-unused-function \
-Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-label -Wno-sign-compare -Wno-vexing-parse -Wno-deprecated-declarations"
# the oldest macOS (also in both links below; without it clang targets the Mac it builds on)
CFLAGS="$MINOS $CFLAGS"
mkdir -p "$OBJ" "$GENOBJ" "$GEN"

# compile <folder> <extra flags> <files...>: one object each, in parallel; stops at the first error
compile() {
    DEST=$1 EXTRA=$2
    shift 2
    export CXX CFLAGS ROOT GEN DEST EXTRA SDL3_DIR
    printf '%s\0' "$@" | xargs -0 -n 1 -P "$JOBS" sh -c \
        'f="$1"; o="$DEST/$(basename "${f%.cpp}").o"
         $CXX $CFLAGS $EXTRA -I"$SDL3_DIR/include" -I"$ROOT/runtime" -I"$GEN" -c "$f" -o "$o" || exit 255' _
}

if [ "$MODE" != runtime ] && [ "$MODE" != launcher ]; then
    echo "=== building recompiler"
    $CXX $CFLAGS -w "$ROOT/recomp/recomp.cpp" -o "$OUT/recomp"
    echo "=== recompiling game code from \"$DISC\""
    rm -f "$GEN/"*.cpp
    set --
    [ -f "$SEEDS" ] && set -- "$@" "$SEEDS"
    if [ -f "$OUT/misses.txt" ]; then
        if [ "$MODE" = misses ]; then set -- "$@" "$OUT/misses.txt"
        else echo "note: $OUT/misses.txt left out, \"./build_mac.sh misses\" adds it"; fi
    fi
    "$OUT/recomp" $RECOMP_FLAGS "$DISC" "$GEN" "$@"
    echo "=== compiling recompiled code (this takes a while)"
    rm -f "$GENOBJ/"*.o "$GENOBJ/target.txt"
    compile "$GENOBJ" "-w" "$GEN/"*.cpp
    echo "$MACOSX_DEPLOYMENT_TARGET" > "$GENOBJ/target.txt"
elif [ "$MODE" = runtime ] && [ "$(cat "$GENOBJ/target.txt" 2>/dev/null)" != "$MACOSX_DEPLOYMENT_TARGET" ]; then
    # the recompiled code's objects carry the deployment target too: built for another one (or before it was
    # noted), they are compiled again from $GEN/ (the recompiler is not run)
    set -- "$GEN/"*.cpp
    [ -f "$1" ] || { echo "no recompiled code in $GEN - run ./build_mac.sh first"; exit 1; }
    echo "=== compiling recompiled code again for macOS $MACOSX_DEPLOYMENT_TARGET (this takes a while)"
    rm -f "$GENOBJ/"*.o "$GENOBJ/target.txt"
    compile "$GENOBJ" "-w" "$@"
    echo "$MACOSX_DEPLOYMENT_TARGET" > "$GENOBJ/target.txt"
fi

if [ "$MODE" != launcher ]; then
echo "=== compiling runtime"
rm -f "$OBJ/"*.o
# the Windows-only parts are replaced by runtime/sdl
set --
for f in "$ROOT/runtime/"*.cpp "$ROOT/runtime/sdl/"*.cpp; do
    case "$(basename "$f")" in
    platform.cpp | gpu_d3d11.cpp | icon_atlas.cpp | netplay_ui.cpp) ;;
    *) set -- "$@" "$f" ;;
    esac
done
compile "$OBJ" "" "$@"

echo "=== linking"
# -export_dynamic: crash and hang reports name the recompiled functions; @executable_path: the libraries next to the game;
# -stack_size: the recompiled code nests calls deeply (the Windows exe reserves 32 MB), the main thread gets 64 MB
$CXX $MINOS -o "$OUT/$GAME" "$OBJ/"*.o "$GENOBJ/"*.o -L"$SDL3_DIR/lib" -lSDL3 \
    -Wl,-export_dynamic -Wl,-stack_size,0x4000000 -Wl,-rpath,@executable_path -lpthread

echo "=== bundling SDL3 and MoltenVK (Vulkan on macOS) next to the game"
# Homebrew's copies are read-only and linked by absolute path: copy, give them @rpath names, point the game at them
rm -f "$OUT/libSDL3.0.dylib" "$OUT/libMoltenVK.dylib"
cp -L "$SDL3_DIR/lib/libSDL3.0.dylib" "$SDL3_DIR/lib/libMoltenVK.dylib" "$OUT/" 2>/dev/null || {
    cp -L "$SDL3_DIR/lib/libSDL3.0.dylib" "$OUT/"
    echo "libMoltenVK.dylib not found in $SDL3_DIR/lib: brew install molten-vk (the hardware renderer needs it)"; exit 1; }
chmod u+w "$OUT/libSDL3.0.dylib" "$OUT/libMoltenVK.dylib"
install_name_tool -id @rpath/libSDL3.0.dylib "$OUT/libSDL3.0.dylib"
install_name_tool -id @rpath/libMoltenVK.dylib "$OUT/libMoltenVK.dylib"
install_name_tool -change "$(otool -L "$OUT/$GAME" | awk '/libSDL3/ {print $1; exit}')" @rpath/libSDL3.0.dylib "$OUT/$GAME"
# arm64 refuses unsigned or modified binaries: an ad-hoc signature (not notarized, see README)
for f in libSDL3.0.dylib libMoltenVK.dylib "$GAME"; do codesign --force --sign - "$OUT/$f"; done
echo "=== done: $OUT/$GAME"
fi

echo "=== building launcher"
# the shared launcher code (launcher/*.cpp but the Windows parts) with the SDL3 window and the software renderer of
# launcher/linux (POSIX, also macOS); the fonts and CHANGELOG.md are built into the binary. Updates: the system's
# libcurl (opened when needed), CommonCrypto and Security.framework for the signature check.
[ -f "$OUT/libSDL3.0.dylib" ] || { echo "missing $OUT/libSDL3.0.dylib - run build_mac.sh or build_mac.sh runtime first"; exit 1; }
mkdir -p "$OUT/launcher"
rm -f "$OUT/launcher/"*.o
PIDS=""
for f in "$ROOT/launcher/app.cpp" "$ROOT/launcher/ui.cpp" "$ROOT/launcher/update_common.cpp" "$ROOT/launcher/online.cpp" "$ROOT/launcher/linux/"*.cpp \
    "$ROOT/runtime/settings.cpp" "$ROOT/runtime/tbmap.cpp" "$ROOT/runtime/sdl/app_icon.cpp"; do
    $CXX $CFLAGS -I"$SDL3_DIR/include" -I"$ROOT/launcher" -I"$ROOT/runtime" -I"$ROOT/third_party/stb" \
        "-DTB_FONT_DIR=\"$ROOT/launcher/linux/fonts\"" "-DTB_CHANGELOG=\"$ROOT/CHANGELOG.md\"" \
        -c "$f" -o "$OUT/launcher/$(basename "${f%.cpp}").o" &
    PIDS="$PIDS $!"
done
FAILED=0
for p in $PIDS; do wait "$p" || FAILED=1; done
[ "$FAILED" = 0 ] || exit 1
# linked to the bundled libSDL3.0.dylib (already @rpath/libSDL3.0.dylib), found next to the launcher
$CXX $MINOS -o "$OUT/TeamBuddiesLauncher" "$OUT/launcher/"*.o "$OUT/libSDL3.0.dylib" -Wl,-rpath,@executable_path \
    -framework Security -framework CoreFoundation -lpthread
codesign --force --sign - "$OUT/TeamBuddiesLauncher"
echo "=== done: $OUT/TeamBuddiesLauncher"
