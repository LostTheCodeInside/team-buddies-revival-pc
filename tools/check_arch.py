#!/usr/bin/env python3
"""check_arch.py - the boundaries between the repository's parts (tools/arch_policy.json), checked on the sources.

  python3 tools/check_arch.py            check the repository this script is in
  python3 tools/check_arch.py <root>     check another checkout

Three kinds of rule:
  includes        the files matched by "sources" may #include "..." only files under "allowed" (path prefixes);
                  a quoted include is looked up next to the file, then in "search" (the builds' -I folders)
  guarded_headers outside "exempt" files, the system headers in "headers" (<...>) only inside an #if/#ifdef
                  whose condition names one of "guards" (and not in its #else)
  addresses       game RAM and code addresses (literals from "low" up to "high") in "sources" only as ra(literal),
                  except in "exempt" files; active only when "requires" exists (runtime/region.h, the European build)
A violation listed in the policy's "baseline" (rule id -> list of "file: what") is reported as known, not as a
failure; a baseline entry no longer found fails, so the baseline only shrinks. Only the standard library is used.
"""
import fnmatch
import json
import os
import re
import sys

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')
COND_RE = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)")
HEX_RE = re.compile(r"\b0x([0-9A-Fa-f]{8})[uUlL]*\b")


def files_matching(root, patterns):
    """repository paths (with /) matched by fnmatch patterns, sorted"""
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if not d.startswith(".")]
        for name in filenames:
            rel = os.path.relpath(os.path.join(dirpath, name), root).replace(os.sep, "/")
            if any(fnmatch.fnmatchcase(rel, p) for p in patterns):
                out.append(rel)
    return sorted(out)


def read(root, rel):
    with open(os.path.join(root, rel), encoding="utf-8", errors="replace") as f:
        return f.read()


def strip_comments_and_strings(text):
    """the source with comments and string/char literals blanked, line breaks kept"""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, j))
            i = j
        elif c == 'R' and text.startswith('R"', i):
            m = re.match(r'R"([^(\s]*)\(', text[i:])
            if not m:
                out.append(c)
                i += 1
                continue
            end = ")" + m.group(1) + '"'
            j = text.find(end, i + m.end())
            j = n if j < 0 else j + len(end)
            out.append("\n" * text.count("\n", i, j))
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def check_includes(root, rule):
    found = []
    for rel in files_matching(root, rule["sources"]):
        here = os.path.dirname(rel)
        for line in read(root, rel).splitlines():
            m = INCLUDE_RE.match(line)
            if not m or m.group(1) != '"':
                continue
            name = m.group(2)
            target = None
            for base in [here] + rule.get("search", []):
                cand = os.path.normpath(os.path.join(base, name)).replace(os.sep, "/")
                if os.path.isfile(os.path.join(root, cand)):
                    target = cand
                    break
            if target is None:
                if name in rule.get("generated", []):
                    continue  # written by the recompiler next to the recompiled code
                found.append("%s: %s (not found)" % (rel, name))
            elif not any(target == a or target.startswith(a) for a in rule["allowed"]):
                found.append("%s: %s" % (rel, target))
    return found


def check_guarded_headers(root, rule):
    headers, guards = set(rule["headers"]), rule["guards"]
    found = []
    for rel in files_matching(root, rule["sources"]):
        if any(fnmatch.fnmatchcase(rel, p) for p in rule.get("exempt", [])):
            continue
        stack = []  # per open #if: [condition names a guard, negated, in the #else part]
        for line in strip_comments_and_strings(read(root, rel)).splitlines():
            m = COND_RE.match(line)
            if m:
                kind, cond = m.group(1), m.group(2)
                names = any(g in cond for g in guards)
                negated = kind == "ifndef" or bool(re.search(r"!\s*defined\s*\(?\s*(%s)" % "|".join(guards), cond))
                if kind in ("if", "ifdef", "ifndef"):
                    stack.append([names, negated, False])
                elif kind == "elif" and stack:
                    stack[-1] = [names, negated, False]
                elif kind == "else" and stack:
                    stack[-1][2] = True
                elif kind == "endif" and stack:
                    stack.pop()
                continue
            m = INCLUDE_RE.match(line)  # <...> survives the stripping, "..." does not (this rule needs only <...>)
            if not m or m.group(1) != "<" or m.group(2).lower() not in headers:
                continue
            guarded = any(names and (negated == in_else) for names, negated, in_else in stack)
            if not guarded:
                found.append("%s: <%s>" % (rel, m.group(2)))
    return found


def check_addresses(root, rule):
    if not os.path.isfile(os.path.join(root, rule["requires"])):
        return None  # not active on this checkout
    low, high = int(rule["low"], 16), int(rule["high"], 16)
    found = []
    for rel in files_matching(root, rule["sources"]):
        if any(fnmatch.fnmatchcase(rel, p) for p in rule.get("exempt", [])):
            continue
        code = strip_comments_and_strings(read(root, rel))
        for m in HEX_RE.finditer(code):
            value = int(m.group(1), 16)
            if not low <= value < high:
                continue
            if re.search(r"\bra\(\s*$", code[max(0, m.start() - 16):m.start()]):
                continue
            found.append("%s: 0x%s" % (rel, m.group(1).upper()))
    return sorted(set(found))


CHECKS = {"includes": check_includes, "guarded_headers": check_guarded_headers, "addresses": check_addresses}


def run(root, policy):
    """(failures, known, inactive) - lines to print; failures empty when the checkout keeps the policy"""
    failures, known, inactive = [], [], []
    baseline = policy.get("baseline", {})
    for rule in policy["rules"]:
        found = CHECKS[rule["kind"]](root, rule)
        if found is None:
            inactive.append(rule["id"])
            continue
        allowed = set(baseline.get(rule["id"], []))
        for v in found:
            (known if v in allowed else failures).append("%s  %s" % (rule["id"], v))
        for stale in sorted(allowed - set(found)):
            failures.append("%s  baseline entry no longer found, remove it: %s" % (rule["id"], stale))
    return failures, known, inactive


def main(argv):
    root = os.path.abspath(argv[1] if len(argv) > 1 else os.path.join(os.path.dirname(__file__), ".."))
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "arch_policy.json"), encoding="utf-8") as f:
        policy = json.load(f)
    failures, known, inactive = run(root, policy)
    for rule in policy["rules"]:
        state = "inactive (%s missing)" % rule.get("requires") if rule["id"] in inactive else "checked"
        print("  %-18s %s" % (rule["id"], state))
    for k in known:
        print("known (baseline): " + k)
    for f in failures:
        print("FAIL: " + f)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
