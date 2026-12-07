# Task brief

Fill this in before handing a task to an AI agent (or opening an issue for one). The agent answers with a plan
first and waits; it writes code only after the plan is approved. One task, one branch, one PR to `main`.

```text
Goal: <what must be true at the end, one or two sentences>
Disc build: <USA (SLUS-00869) / European (SCES-02986) / both / none: tooling or docs only>
Target files: <exact paths, e.g. runtime/cdrom.cpp, recomp/recomp.cpp>
Context to read: AGENTS.md, CONTEXT.md, <a real file of the same kind to copy the shape from>
Invariants: <what must not change, e.g. online play between Windows, Linux and macOS stays in step;
             the USA build's behaviour; save files; teambuddies.ini keys>
Online: <does it change what the peers compute or send? then PROTO in runtime/netplay.cpp goes up>
Forbidden: <e.g. no new dependencies, no edits under third_party/, no reformatting, no changes to CI>
Validation: sh tools/check.sh full; <with the disc: ./build_mac.sh, then what to play or which TB_ variables>
Output: first the plan, then wait; at the end a diff summary, risks, and the commands run with their output.
```

## Example

```text
Goal: the extra maps on the European disc show their own loading picture instead of Quarry's.
Disc build: European (SCES-02986); the USA build must not change.
Target files: runtime/cdrom.cpp
Context to read: AGENTS.md, CONTEXT.md, docs/BUILDING.md (the European disc), runtime/cdrom.cpp
Invariants: the USA build's loading pictures; online play USA with USA and European with European.
Online: no (loading pictures are drawn locally).
Forbidden: no files from the disc in the repository; no new dependencies.
Validation: sh tools/check.sh full; on the Mac with the European disc: build_mac.sh with SEEDS, GEN, OUT and
            DISC as in docs/BUILDING.md, then load each extra map.
Output: plan first; then diff summary, risks, command output.
```
