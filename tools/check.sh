#!/bin/sh
# check.sh - the repository's checks, the same in the Git hooks and in CI; none of them needs the disc image.
#   tools/check.sh fast   seconds: nothing from the game in the commit, shell and Python syntax, shader includes
#                         made from the HLSL at hand, the agent contract files (present, AGENTS.md under 4 KiB,
#                         the paths they name exist) (the pre-commit hook)
#   tools/check.sh full   fast, then every C++ source the Linux and macOS builds compile (recompiler, server, runtime
#                         for the USA and the European build, launcher), syntax only and with warnings as errors
#                         (the pre-push hook and CI), and the boundaries of tools/arch_policy.json (tools/check_arch.py,
#                         with its tests)
# fast looks at the staged files in a commit (CHECK_FILES=staged, the hook's default) or at every tracked file
# (CHECK_FILES=all, the default otherwise). CXX (default c++) and JOBS can be set. The four Windows-only runtime files
# are left out, as in build.sh: CI compiles them on Windows.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
MODE=${1:-}
case "$MODE" in fast | full) ;; *) echo "usage: tools/check.sh fast|full"; exit 2 ;; esac
CXX=${CXX:-c++}
PYTHON=${PYTHON:-python3}
if [ -z "${JOBS:-}" ]; then JOBS=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2); fi
FAILED=0
fail() { echo "FAIL: $*"; FAILED=1; }

# --- fast ---------------------------------------------------------------------------------------------------------
echo "=== nothing from the game"
if [ "${CHECK_FILES:-all}" = staged ]; then
    FILES=$(git diff --cached --name-only --diff-filter=ACMR)
else
    FILES=$(git ls-files)
fi
# the .gitignore's disc images, recompiler output, extracted disc files and memory cards, also when forced past it
BAD=$(printf '%s\n' "$FILES" | grep -iE '\.(cue|bin|iso|img|ccd|sub|mdf|mds|chd|ecm|pbp|mcd)$|^(generated|generated-[^/]*|disc|build|build-[^/]*)/|(^|/)(rec_region\.h|misses\.txt)$' || true)
[ -z "$BAD" ] || fail "files from the disc or the build:
$BAD"
# anything over 5 MB outside third_party/ (the largest tracked file elsewhere is 1.5 MB)
BIG=$(printf '%s\n' "$FILES" | while IFS= read -r f; do
    [ -f "$f" ] || continue
    case "$f" in third_party/*) continue ;; esac
    [ "$(wc -c < "$f")" -le 5242880 ] || echo "$f"
done)
[ -z "$BIG" ] || fail "files over 5 MB outside third_party/:
$BIG"

echo "=== shell scripts"
for f in build.sh build_mac.sh tools/*.sh .githooks/*; do
    [ -f "$f" ] || continue
    sh -n "$f" || fail "sh -n $f"
done

echo "=== Python scripts"
for f in tools/*.py; do
    "$PYTHON" -c 'import ast, sys; ast.parse(open(sys.argv[1], encoding="utf-8").read(), sys.argv[1])' "$f" \
        || fail "python syntax $f"
done

echo "=== shader includes match the HLSL"
# build.bat makes the same comparison; the hash is the one tools/build_shaders.py writes (the text with \n line ends)
"$PYTHON" - <<'EOF' || fail "shader includes out of date: run tools/build_shaders.py"
import hashlib, re, sys
ok = True
for name in ("gpu", "present"):
    sha = hashlib.sha256(open("runtime/shaders/%s.hlsl" % name, encoding="utf-8").read().encode("utf-8")).hexdigest()
    for kind in ("hlsl", "dxbc"):
        inc = open("runtime/shaders/%s_%s.inc" % (name, kind), encoding="utf-8").read()
        m = re.search(r'#define %s_%s_SHA256 "([0-9a-f]+)"' % (name.upper(), kind.upper()), inc)
        if not m or m.group(1) != sha:
            print("runtime/shaders/%s_%s.inc was not made from runtime/shaders/%s.hlsl" % (name, kind, name))
            ok = False
sys.exit(0 if ok else 1)
EOF

echo "=== agent contract (AGENTS.md, CONTEXT.md, CLAUDE.md)"
for f in AGENTS.md CONTEXT.md CLAUDE.md; do [ -f "$f" ] || fail "$f is missing"; done
if [ -f AGENTS.md ] && [ "$(wc -c < AGENTS.md)" -gt 4096 ]; then
    fail "AGENTS.md is $(wc -c < AGENTS.md | tr -d ' ') bytes, over 4096: move area rules to docs/"
fi
grep -qx '@AGENTS.md' CLAUDE.md 2>/dev/null && grep -qx '@CONTEXT.md' CLAUDE.md || fail "CLAUDE.md must import @AGENTS.md and @CONTEXT.md"
# every repository path the two files name in `backticks` must exist (folders end in /, no wildcards checked)
"$PYTHON" - <<'PY' || fail "AGENTS.md / CONTEXT.md name paths that do not exist"
import os, re, sys
ok = True
for doc in ("AGENTS.md", "CONTEXT.md"):
    if not os.path.isfile(doc):
        continue
    for m in re.finditer(r"`([A-Za-z0-9_.][A-Za-z0-9_./-]*/[A-Za-z0-9_./-]*)`", open(doc, encoding="utf-8").read()):
        path = m.group(1)
        if path.startswith("generated") or "*" in path or path.startswith("./"):
            continue
        if not os.path.exists(path):
            print("%s names %s, which does not exist" % (doc, path))
            ok = False
sys.exit(0 if ok else 1)
PY

if [ "$MODE" = fast ]; then
    [ "$FAILED" = 0 ] && echo "=== fast: ok" || echo "=== fast: FAILED"
    exit "$FAILED"
fi

# --- full ---------------------------------------------------------------------------------------------------------
# the warning flags of build.sh (Linux) or build_mac.sh (macOS), as errors
if [ "$(uname -s)" = Darwin ]; then
    WARN="-Wall -Wno-unknown-pragmas -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable \
-Wno-unused-label -Wno-sign-compare -Wno-vexing-parse -Wno-deprecated-declarations"
else
    WARN="-Wall -Wno-unknown-pragmas -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable \
-Wno-unused-label -Wno-sign-compare -Wno-format-truncation -Wno-vexing-parse"
fi
case "$("$CXX" --version 2>/dev/null)" in *clang*) WARN="$WARN -Wno-unknown-warning-option" ;; esac
CFLAGS="-std=c++17 -fsyntax-only -fwrapv -fno-strict-aliasing -DNDEBUG $WARN -Werror"
echo "=== compiler: $("$CXX" --version | head -n 1)"

# rec_region.h comes from the recompiler (generated/): one made up for each build of the game, outside the repository
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
mkdir "$TMP/usa" "$TMP/pal"
printf '#pragma once\n#define TB_REGION_PAL 0\n' > "$TMP/usa/rec_region.h"
printf '#pragma once\n#define TB_REGION_PAL 1\n' > "$TMP/pal/rec_region.h"

# check <name> <flags> <files...>: every file in parallel; lists the ones that fail
check() {
    NAME=$1 EXTRA=$2
    shift 2
    echo "=== $NAME ($# files)"
    export CXX CFLAGS EXTRA
    printf '%s\0' "$@" | xargs -0 -n 1 -P "$JOBS" sh -c '$CXX $CFLAGS $EXTRA "$1" || { echo "FAIL: $1"; exit 1; }' _ \
        || fail "$NAME"
}

check recomp "" recomp/recomp.cpp
check server "" server/tbmatch.cpp

# the Windows-only parts (Win32, Direct3D 11) are replaced by runtime/sdl, as in build.sh and build_mac.sh
set --
for f in runtime/*.cpp runtime/sdl/*.cpp; do
    case "$(basename "$f")" in
    platform.cpp | gpu_d3d11.cpp | icon_atlas.cpp | netplay_ui.cpp) ;;
    *) set -- "$@" "$f" ;;
    esac
done
check "runtime, USA build" "-Ithird_party/SDL3/include -Iruntime -I$TMP/usa" "$@"
check "runtime, European build" "-Ithird_party/SDL3/include -Iruntime -I$TMP/pal" "$@"

check launcher "-Ithird_party/SDL3/include -Ilauncher -Iruntime -Ithird_party/stb -DTB_FONT_DIR=\"fonts\" -DTB_CHANGELOG=\"CHANGELOG.md\"" \
    launcher/app.cpp launcher/ui.cpp launcher/update_common.cpp launcher/linux/*.cpp runtime/settings.cpp runtime/sdl/app_icon.cpp

echo "=== architecture boundaries (tools/arch_policy.json)"
"$PYTHON" -B -m unittest discover -s tools/tests -q 2>&1 | tail -n 1 | grep -qx OK \
    || { "$PYTHON" -B -m unittest discover -s tools/tests; fail "tools/tests"; }
"$PYTHON" -B tools/check_arch.py || fail "architecture boundaries"

[ "$FAILED" = 0 ] && echo "=== full: ok" || echo "=== full: FAILED"
exit "$FAILED"
