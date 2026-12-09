#!/usr/bin/env python3
# make_launcher_fonts.py - the fonts the Linux launcher builds in (launcher/linux/fonts/), cut down from Google's
# variable fonts to the weights and characters it draws. Needs fontTools (pip install fonttools).
#   python3 tools/make_launcher_fonts.py <Roboto[wdth,wght].ttf> <MaterialSymbolsOutlined[FILL,GRAD,opsz,wght].ttf> <its .codepoints>
# Sources (2026-11-10): github.com/google/fonts ofl/roboto @ 1c627bfa (SIL OFL 1.1, licenses/Roboto-OFL.txt) and
# github.com/google/material-design-icons variablefont/ @ 10ecc147 (Apache 2.0, licenses/MaterialSymbols-Apache-2.0.txt).
import os
import sys

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "launcher", "linux", "fonts")

# Roboto weights the launcher uses (launcher/ui.h fonts: body, semi-bold labels/titles, bold display, black wordmark)
WEIGHTS = {"Regular": 400, "SemiBold": 600, "Bold": 700, "Black": 900}
# the characters: printable ASCII, Latin-1, the punctuation the launcher's text has (· × … – — ’ “ ” •)
TEXT = list(range(0x20, 0x7F)) + list(range(0xA0, 0x100)) + list(range(0x2010, 0x2028)) + [0x2122]

# icons by name, in the order of launcher/linux/ui_soft.cpp's table
ICONS = ["play_arrow", "settings", "article", "album", "sports_esports", "save", "expand_more", "expand_less", "check",
         "remove", "close", "restart_alt", "folder_open", "warning", "keyboard", "info", "download", "sync", "edit",
         "arrow_back", "arrow_upward", "arrow_forward", "arrow_downward"]


def cut(font, unicodes, path):
    opts = subset.Options()
    opts.layout_features = ["kern"]  # pair kerning (GPOS) only: stb_truetype reads nothing else
    opts.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]  # copyright, names, version, licence (OFL: keep the notices)
    opts.notdef_outline = True
    opts.hinting = False
    s = subset.Subsetter(opts)
    s.populate(unicodes=unicodes)
    s.subset(font)
    font.save(path)
    print(f"{path}  {os.path.getsize(path)} bytes")


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__ or "usage: make_launcher_fonts.py <Roboto.ttf> <MaterialSymbols.ttf> <codepoints>")
    roboto, symbols, codepoints = sys.argv[1:]
    os.makedirs(OUT, exist_ok=True)
    for name, w in WEIGHTS.items():
        f = instancer.instantiateVariableFont(TTFont(roboto), {"wght": w, "wdth": 100})
        cut(f, TEXT, os.path.join(OUT, f"Roboto-{name}.ttf"))
    # the outlined icons at 20 px optical size, regular weight, not filled
    table = {}
    with open(codepoints, encoding="utf-8") as fp:
        for line in fp:
            parts = line.split()
            if len(parts) == 2:
                table.setdefault(parts[0], []).append(int(parts[1], 16))
    font = TTFont(symbols)
    cmap = font.getBestCmap()
    picked = []
    for n in ICONS:
        cps = [c for c in table.get(n, []) if c in cmap and c < 0x10000]
        if not cps:
            sys.exit(f"icon {n} is not in the font")
        picked.append(cps[0])
        print(f"  {n:16} U+{cps[0]:04X}")
    f = instancer.instantiateVariableFont(font, {"FILL": 0, "GRAD": 0, "opsz": 20, "wght": 400})
    cut(f, picked, os.path.join(OUT, "MaterialSymbols.ttf"))


if __name__ == "__main__":
    main()
