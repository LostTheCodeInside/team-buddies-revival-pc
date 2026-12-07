"""Tests of tools/check_arch.py: for each kind of rule, a tree that keeps it and one that breaks it, and the
baseline (a known violation passes, a stale entry fails). Run: python3 -m unittest discover -s tools/tests"""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import check_arch  # noqa: E402

POLICY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "arch_policy.json")


def tree(files):
    """a temporary checkout holding files {path: text}"""
    d = tempfile.TemporaryDirectory()
    for rel, text in files.items():
        path = os.path.join(d.name, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
    return d


def policy(rule_id, baseline=None):
    with open(POLICY, encoding="utf-8") as f:
        p = json.load(f)
    return {"rules": [r for r in p["rules"] if r["id"] == rule_id], "baseline": baseline or {}}


class Includes(unittest.TestCase):
    def test_server_with_its_protocol_header_passes(self):
        with tree({"server/tbmatch.cpp": '#include "tbmatch_proto.h"\n', "server/tbmatch_proto.h": ""}) as d:
            self.assertEqual(check_arch.run(d, policy("server-alone"))[0], [])

    def test_server_including_the_runtime_fails(self):
        with tree({"server/tbmatch.cpp": '#include "../runtime/psx.h"\n', "runtime/psx.h": ""}) as d:
            failures = check_arch.run(d, policy("server-alone"))[0]
            self.assertEqual(failures, ["server-alone  server/tbmatch.cpp: runtime/psx.h"])

    def test_launcher_reaching_past_settings_fails(self):
        files = {"launcher/app.cpp": '#include "settings.h"\n#include "psx.h"\n',
                 "runtime/settings.h": '#include "keys.h"\n', "runtime/keys.h": "", "runtime/psx.h": ""}
        with tree(files) as d:
            self.assertEqual(check_arch.run(d, policy("launcher-runtime"))[0],
                             ["launcher-runtime  launcher/app.cpp: runtime/psx.h"])


class GuardedHeaders(unittest.TestCase):
    def test_guarded_windows_header_passes(self):
        src = "#ifdef _WIN32\n#include <windows.h>\n#else\n#include <unistd.h>\n#endif\n"
        with tree({"runtime/files.h": src}) as d:
            self.assertEqual(check_arch.run(d, policy("windows-headers"))[0], [])

    def test_bare_or_else_branch_windows_header_fails(self):
        src = "#include <winsock2.h>\n#ifndef _WIN32\n#include <unistd.h>\n#else\n#include <windows.h>\n#endif\n" \
              "#if !defined(_WIN32)\n#include <d3d11.h>\n#endif\n"
        with tree({"runtime/netplay.cpp": src}) as d:
            self.assertEqual(check_arch.run(d, policy("windows-headers"))[0],
                             ["windows-headers  runtime/netplay.cpp: <winsock2.h>",
                              "windows-headers  runtime/netplay.cpp: <d3d11.h>"])

    def test_windows_only_file_is_exempt(self):
        with tree({"runtime/platform.cpp": "#include <windows.h>\n"}) as d:
            self.assertEqual(check_arch.run(d, policy("windows-headers"))[0], [])


class Addresses(unittest.TestCase):
    SRC = ("const u32 A = ra(0x800CF392u); // 0x800CF392 in a comment\n"
           "const u32 SCRATCH = 0x8000A000u; u32 mask = 0x80000000u;\n"
           "u32 b = r32(0x8001020C);\n")

    def test_inactive_without_region_h(self):
        with tree({"runtime/cdrom.cpp": self.SRC}) as d:
            failures, known, inactive = check_arch.run(d, policy("game-addresses"))
            self.assertEqual((failures, inactive), ([], ["game-addresses"]))

    def test_bare_game_address_fails(self):
        with tree({"runtime/region.h": "", "runtime/cdrom.cpp": self.SRC}) as d:
            self.assertEqual(check_arch.run(d, policy("game-addresses"))[0],
                             ["game-addresses  runtime/cdrom.cpp: 0x8001020C"])

    def test_baseline_passes_and_stale_baseline_fails(self):
        known = {"game-addresses": ["runtime/cdrom.cpp: 0x8001020C"]}
        stale = {"game-addresses": ["runtime/cdrom.cpp: 0x8001020C", "runtime/gone.cpp: 0x80012345"]}
        with tree({"runtime/region.h": "", "runtime/cdrom.cpp": self.SRC}) as d:
            self.assertEqual(check_arch.run(d, policy("game-addresses", known))[0], [])
            self.assertEqual(check_arch.run(d, policy("game-addresses", stale))[0],
                             ["game-addresses  baseline entry no longer found, remove it: runtime/gone.cpp: 0x80012345"])


if __name__ == "__main__":
    unittest.main()
