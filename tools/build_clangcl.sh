#!/bin/sh
# build_clangcl.sh - cross-builds the Windows game and launcher on Linux with LLVM's clang-cl and lld-link, against
# the MSVC CRT and the Windows SDK as xwin lays them out (`xwin --accept-license splat --output <dir>`). It compiles
# the same sources with the same switches as build.bat. Releases are built with MSVC (build.bat); this build is for
# contributors without Windows and as a second compiler's check of the code.
#   tools/build_clangcl.sh            recompile the game from the disc image and build everything
#   tools/build_clangcl.sh misses     the same, and also turn the code logged in $OUT/misses.txt into native code
#   tools/build_clangcl.sh runtime    rebuild only the runtime (reuses the recompiled game code)
#   tools/build_clangcl.sh launcher   build only the launcher
# LLVM (an official LLVM release: bin/clang-cl, lld-link, llvm-rc), XWIN (xwin's output), OUT (default build-clangcl),
# GEN (the recompiled code's folder, default generated), DISC, SEEDS, RECOMP_FLAGS, GAME and JOBS work as in build.bat
# and build.sh. The recompiler itself runs on Linux, built with CXX (default c++).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LLVM=${LLVM:-$HOME/toolchains/LLVM-23.1.3-Linux-X64}
XWIN=${XWIN:-$HOME/toolchains/xwin}
OUT=${OUT:-$ROOT/build-clangcl}
GEN=${GEN:-$ROOT/generated}
RECOMP_FLAGS=${RECOMP_FLAGS:-}
SEEDS=${SEEDS:-$ROOT/extra_seeds.txt}
GAME=${GAME:-TeamBuddies}
DISC=${DISC:-"$ROOT/../Team Buddies.cue"}
CXX=${CXX:-c++}
JOBS=${JOBS:-$(nproc)}
OBJ=$OUT/obj GENOBJ=$OUT/gen
[ "$GAME" = TeamBuddies ] || { OBJ=$OUT/obj-$GAME; GENOBJ=$OUT/gen-$GAME; }
SDL=$ROOT/third_party/SDL3

for t in clang-cl lld-link llvm-rc; do
    [ -x "$LLVM/bin/$t" ] || { echo "$LLVM/bin/$t not found: set LLVM to an LLVM release folder"; exit 1; }
done
[ -d "$XWIN/crt/include" ] && [ -d "$XWIN/sdk/lib/um/x86_64" ] ||
    { echo "no MSVC CRT / Windows SDK in $XWIN: set XWIN to the output of xwin splat"; exit 1; }

# build.bat's switches. Also: wrapping signed arithmetic, as the recompiled MIPS code expects (build.sh: -fwrapv);
# no FMA contraction, as with MSVC's /fp:precise. clang-cl already reads memory through other types as MSVC does.
CL_FLAGS="/nologo /std:c++17 /EHsc /O2 /Z7 /bigobj /utf-8 /W3 /wd4100 /wd4244 /wd4267 /wd4996 /DNDEBUG
--target=x86_64-pc-windows-msvc /clang:-fwrapv /clang:-ffp-contract=off"
# clang warnings that MSVC reports only at /W4 (C4102 unreferenced label, C4189 unused local, C4505 unused function)
# or not at all, as build.sh leaves them out for gcc; the recompiled code has thousands of unused labels
CL_QUIET="-Wno-unused-label -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-global -Wno-vexing-parse"
export LLVM XWIN ROOT GEN SDL CL_FLAGS CL_QUIET

mkdir -p "$OUT" "$OBJ" "$GENOBJ" "$GEN"

# compile <folder> <files...>: one object each, in parallel; stops at the first error
compile() {
    DEST=$1
    shift
    export DEST
    printf '%s\n' "$@" | xargs -d '\n' -P "$JOBS" -I{} sh -c \
        'f="$1"; o="$DEST/$(basename "${f%.cpp}").obj"
         "$LLVM/bin/clang-cl" $CL_FLAGS $CL_QUIET \
             "/imsvc$XWIN/crt/include" "/imsvc$XWIN/sdk/include/ucrt" "/imsvc$XWIN/sdk/include/um" \
             "/imsvc$XWIN/sdk/include/shared" "/imsvc$XWIN/sdk/include/winrt" \
             -I"$ROOT/runtime" -I"$GEN" -I"$SDL/include" -c "$f" "/Fo$o" || exit 255' _ {}
}

# link <switches and inputs...>; /ignore:4099: xwin leaves out the CRT's .pdb files, so its code has no debug info
link() {
    "$LLVM/bin/lld-link" /nologo /DEBUG "/PDBALTPATH:%_PDB%" /ignore:4099 "/libpath:$XWIN/crt/lib/x86_64" \
        "/libpath:$XWIN/sdk/lib/um/x86_64" "/libpath:$XWIN/sdk/lib/ucrt/x86_64" "$@"
}

# rc <out.res> <file.rc>: llvm-rc takes the file names in it literally, so a copy with / for \\ is compiled, from
# the .rc's folder so that its relative paths resolve
rc() {
    sed 's#\\\\#/#g' "$2" > "${1%.res}.rc"
    (cd "$(dirname "$2")" && "$LLVM/bin/llvm-rc" /nologo /I "$XWIN/sdk/include/um" /I "$XWIN/sdk/include/shared" \
        /fo "$1" "${1%.res}.rc")
}

# the precompiled Direct3D shaders must be made from the HLSL the game embeds (as build.bat checks)
shaders() {
    for s in gpu present; do
        u=$(echo "$s" | tr a-z A-Z)
        hs=$(sed -n "s/^#define ${u}_HLSL_SHA256 \"\\(.*\\)\"/\\1/p" "$ROOT/runtime/shaders/${s}_hlsl.inc")
        if [ -f "$ROOT/runtime/shaders/${s}_dxbc.inc" ]; then
            ds=$(sed -n "s/^#define ${u}_DXBC_SHA256 \"\\(.*\\)\"/\\1/p" "$ROOT/runtime/shaders/${s}_dxbc.inc")
            if [ "$ds" != "$hs" ]; then
                echo "error: runtime/shaders/${s}_dxbc.inc was not made from the HLSL in runtime/shaders/${s}_hlsl.inc"
                echo "       run tools/build_shaders.py (it needs fxc.exe from the Windows SDK), then build again"
                exit 1
            fi
        else
            echo "note: no runtime/shaders/${s}_dxbc.inc, the game compiles those shaders at start"
        fi
    done
}

MODE=${1:-all}
case $MODE in all|misses|runtime|launcher) ;; *) echo "usage: build_clangcl.sh [all|misses|runtime|launcher]"; exit 1;;
esac

if [ "$MODE" = all ] || [ "$MODE" = misses ]; then
    echo "=== building recompiler (for this machine)"
    $CXX -std=c++17 -O2 -w -I"$ROOT/runtime" "$ROOT/recomp/recomp.cpp" -o "$OUT/recomp"
    echo "=== recompiling game code from \"$DISC\""
    rm -f "$GEN/"*.cpp
    set --
    [ -f "$SEEDS" ] && set -- "$@" "$SEEDS"
    if [ -f "$OUT/misses.txt" ]; then
        if [ "$MODE" = misses ]; then set -- "$@" "$OUT/misses.txt"
        else echo "note: $OUT/misses.txt left out, \"build_clangcl.sh misses\" adds it"; fi
    fi
    "$OUT/recomp" $RECOMP_FLAGS "$DISC" "$GEN" "$@"
    echo "=== compiling recompiled code (this takes a while)"
    rm -f "$GENOBJ/"*.obj
    compile "$GENOBJ" "$GEN/"*.cpp
fi

if [ "$MODE" != launcher ]; then
    shaders
    echo "=== compiling runtime"
    rm -f "$OBJ/"*.obj
    set --
    for f in "$ROOT/runtime/"*.cpp; do [ "$(basename "$f")" = recomp.cpp ] || set -- "$@" "$f"; done
    compile "$OBJ" "$@"
    rc "$OUT/game.res" "$ROOT/runtime/game.rc"
    ls "$GENOBJ/"*.obj > /dev/null 2>&1 || { echo "no recompiled code in $GENOBJ: build everything first"; exit 1; }
    echo "=== linking"
    # /PDBALTPATH: the exe names only its .pdb file, not the folder it was built in
    link "/OUT:$OUT/$GAME.exe" /STACK:33554432 /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /MANIFEST:EMBED \
        "/MANIFESTINPUT:$ROOT/runtime/game.manifest" "$OBJ/"*.obj "$GENOBJ/"*.obj "$OUT/game.res" \
        "$SDL/lib/x64/SDL3.lib"
    cp "$SDL/lib/x64/SDL3.dll" "$OUT/"
    echo "=== done: $OUT/$GAME.exe"
fi

# as in build.bat, every mode ends with the launcher
echo "=== building launcher"
mkdir -p "$OUT/launcher"
rm -f "$OUT/launcher/"*.obj
compile "$OUT/launcher" "$ROOT/launcher/"*.cpp "$ROOT/runtime/settings.cpp" "$ROOT/runtime/tbmap.cpp"
rc "$OUT/launcher/launcher.res" "$ROOT/launcher/launcher.rc"
link "/OUT:$OUT/TeamBuddiesLauncher.exe" /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "$OUT/launcher/"*.obj \
    "$OUT/launcher/launcher.res" "$SDL/lib/x64/SDL3.lib" user32.lib gdi32.lib
cp "$SDL/lib/x64/SDL3.dll" "$OUT/"
echo "=== done: $OUT/TeamBuddiesLauncher.exe"
