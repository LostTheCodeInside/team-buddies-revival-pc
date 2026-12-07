# Team Buddies native port — contract for AI agents

Read `CONTEXT.md` next: where code goes and who owns what. Keep this file under 4 KiB (`tools/check.sh` fails above).

## Stack
- C++17: MSVC (VS 2022 Build Tools) on Windows, GCC or Clang on Linux, Apple clang on macOS. SDL3 3.4 (`third_party/SDL3`).
- Python 3 for `tools/*.py`, standard library only. No other dependencies without asking.

## Commands
- No disc image here, so no full build: `sh tools/check.sh full` is the check (syntax-only compile of every
  non-Windows source, USA and European build, warnings as errors; architecture rules). Seconds.
- `sh tools/check.sh fast` before a commit. One-time: `git config --local core.hooksPath .githooks`.
- Full build only with the disc: `./build_mac.sh` (macOS), `./build.sh` (Linux), `build.bat` (Windows).
- Architecture rules: `python3 tools/check_arch.py`; their tests `python3 -m unittest discover -s tools/tests`.

## Priority
1. The checks in the repo (`tools/check.sh`, CI). 2. Boundaries in `CONTEXT.md`. 3. This file. 4. The code nearby.

## Rules for every change
- Nothing from the game in the repository: no disc files, no code from `generated/`, no extracted data.
- Small diffs, no unrequested refactors, no new dependencies.
- Online play needs the same game build and the same float results on every platform: never feed `misses.txt` into
  a normal build (move a real find into `extra_seeds.txt`), keep `-fwrapv -fno-strict-aliasing` and macOS's
  `-ffp-contract=off`.
- A change that alters what the peers compute or send bumps `PROTO` in `runtime/netplay.cpp` with a comment line
  saying why, like the ones there; a change to the server's messages bumps `VERSION` in `server/tbmatch_proto.h`.
- A runtime file that is Windows-only must be left out in `build.sh`, `build_mac.sh` and `build.bat` (`sdl`).
- After editing `runtime/shaders/*.hlsl`, run `python tools/build_shaders.py` and commit its outputs.
- `.bat`, `.cmd`, `.ps1`, `.rc` stay CRLF; `.sh` and `.githooks/*` stay LF (`.gitattributes`).
- Do not use `git stash`.

## Verify before calling it done
1. `sh tools/check.sh full` passes with no new warnings and no new baseline entry.
2. A change to game behaviour also needs a run with the disc; say so in the PR if you could not run it.

## Git
- One task, one branch, one PR to `main`; squash merge. Never push to `main` or force-push.
- A task starts from a brief (`docs/task-brief.md`): plan first, code after the plan is approved.
- Commit messages: one plain English sentence saying what changes, like `git log`.
