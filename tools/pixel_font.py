"""The Pixel Operator Bold pixel font as bits (writes runtime/pixel_font.inc), for the letters hd_text.cpp draws in
their place (font = pixel) and the modern HUD's digits (hud_modern.cpp).

Usage: python -I tools/pixel_font.py <PixelOperator-Bold.ttf> > runtime/pixel_font.inc
Pixel Operator (Jayvee Enaguas, CC0 1.0, licenses/PixelOperator.txt) draws every glyph as squares of 100 font units on
a 1600-unit em. Each glyph from 0x21 to 0xFF is sampled at its pixel centres into ROWS rows of bits (bit 0 = the
leftmost pixel): rows 0..3 are above the capitals (accents), row TOP the baseline row (capitals and digits stand on
it, CAP = 9 pixels tall, rows TOP - 8 .. TOP), the two rows after it go below (descenders). The font leaves a pixel
of room on each side of a letter; the left one is dropped (the glyph moved a pixel left, its width a pixel less), so
letters set with these widths have one pixel between them, as the game's own.
Standard library only: a TrueType file's cmap (format 4), loca, glyf (simple and composite glyphs) and hmtx tables.
"""
import struct
import sys

UNIT = 100
TOP = 12
ROWS = TOP + 3


class Font:
    def __init__(self, data):
        self.d = data
        n = struct.unpack(">H", data[4:6])[0]
        self.t = {}
        for i in range(n):
            tag, _, off, ln = struct.unpack(">4sIII", data[12 + 16 * i:28 + 16 * i])
            self.t[tag.decode("latin-1")] = (off, ln)
        head = self.t["head"][0]
        self.long_loca = struct.unpack(">h", data[head + 50:head + 52])[0] == 1
        self.glyphs = struct.unpack(">H", data[self.t["maxp"][0] + 4:self.t["maxp"][0] + 6])[0]
        self.hmetrics = struct.unpack(">H", data[self.t["hhea"][0] + 34:self.t["hhea"][0] + 36])[0]
        self.cmap = self._cmap()

    def _cmap(self):
        base = self.t["cmap"][0]
        n = struct.unpack(">H", self.d[base + 2:base + 4])[0]
        for i in range(n):
            pid, eid, off = struct.unpack(">HHI", self.d[base + 4 + 8 * i:base + 12 + 8 * i])
            sub = base + off
            if struct.unpack(">H", self.d[sub:sub + 2])[0] == 4 and (pid, eid) in ((3, 1), (0, 3), (0, 4)):
                return self._format4(sub)
        raise SystemExit("no Unicode cmap (format 4)")

    def _format4(self, sub):
        segs = struct.unpack(">H", self.d[sub + 6:sub + 8])[0] // 2
        arr = lambda k: struct.unpack(">%dH" % segs, self.d[sub + 14 + k * 2 * segs + (2 if k else 0):][:2 * segs])
        ends, starts, deltas, ro = arr(0), arr(1), arr(2), arr(3)
        ro_base = sub + 16 + 6 * segs
        out = {}
        for s in range(segs):
            for c in range(starts[s], ends[s] + 1):
                if c == 0xFFFF:
                    continue
                if ro[s] == 0:
                    g = (c + deltas[s]) & 0xFFFF
                else:
                    a = ro_base + 2 * s + ro[s] + 2 * (c - starts[s])
                    g = struct.unpack(">H", self.d[a:a + 2])[0]
                    g = (g + deltas[s]) & 0xFFFF if g else 0
                if g:
                    out[c] = g
        return out

    def advance(self, g):
        i = min(g, self.hmetrics - 1)
        return struct.unpack(">H", self.d[self.t["hmtx"][0] + 4 * i:self.t["hmtx"][0] + 4 * i + 2])[0]

    def _range(self, g):
        loca = self.t["loca"][0]
        if self.long_loca:
            a, b = struct.unpack(">II", self.d[loca + 4 * g:loca + 4 * g + 8])
        else:
            a, b = (2 * v for v in struct.unpack(">HH", self.d[loca + 2 * g:loca + 2 * g + 4]))
        return self.t["glyf"][0] + a, b - a

    def contours(self, g, dx=0, dy=0):
        """the glyph's closed outlines as lists of points (only straight lines: a pixel font has no curves)"""
        off, ln = self._range(g)
        if ln == 0:
            return []
        nc = struct.unpack(">h", self.d[off:off + 2])[0]
        p = off + 10
        if nc < 0:  # composite
            out = []
            while True:
                flags, gi = struct.unpack(">HH", self.d[p:p + 4])
                p += 4
                if flags & 1:
                    a, b = struct.unpack(">hh", self.d[p:p + 4])
                    p += 4
                else:
                    a, b = struct.unpack(">bb", self.d[p:p + 2])
                    p += 2
                if not flags & 2:
                    raise SystemExit("glyph %d: point-matched component" % g)
                if flags & 8:
                    p += 2
                elif flags & 0x40:
                    p += 4
                elif flags & 0x80:
                    p += 8
                out += self.contours(gi, dx + a, dy + b)
                if not flags & 0x20:
                    return out
        ends = struct.unpack(">%dH" % nc, self.d[p:p + 2 * nc])
        p += 2 * nc
        p += 2 + struct.unpack(">H", self.d[p:p + 2])[0]  # instructions
        npts = ends[-1] + 1 if nc else 0
        flags = []
        while len(flags) < npts:
            f = self.d[p]
            p += 1
            flags.append(f)
            if f & 8:
                flags += [f] * self.d[p]
                p += 1
        coords = []
        for short, same in ((2, 16), (4, 32)):
            v, vals = 0, []
            for f in flags:
                if f & short:
                    d = self.d[p]
                    p += 1
                    v += d if f & same else -d
                elif not f & same:
                    v += struct.unpack(">h", self.d[p:p + 2])[0]
                    p += 2
                vals.append(v)
            coords.append(vals)
        if any(not f & 1 for f in flags):
            raise SystemExit("glyph %d has curves: not a pixel font" % g)
        out, s = [], 0
        for e in ends:
            out.append([(coords[0][i] + dx, coords[1][i] + dy) for i in range(s, e + 1)])
            s = e + 1
        return out


def inside(polys, px, py):
    """non-zero winding rule"""
    w = 0
    for poly in polys:
        for a in range(len(poly)):
            xa, ya = poly[a - 1]
            xb, yb = poly[a]
            if ya <= py < yb or yb <= py < ya:
                if px < xa + (py - ya) * (xb - xa) / (yb - ya):
                    w += 1 if yb > ya else -1
    return w != 0


def main():
    font = Font(open(sys.argv[1], "rb").read())
    print("// generated by tools/pixel_font.py from Pixel Operator Bold (CC0, licenses/PixelOperator.txt): "
          "{code, width, rows from the top}")
    for code in range(0x21, 0x100):
        g = font.cmap.get(code)
        if not g:
            continue
        polys = font.contours(g)
        if not polys:
            continue
        x0 = min(x for p in polys for x, _ in p) // UNIT
        x1 = -(-max(x for p in polys for x, _ in p) // UNIT)
        shift = 1 if x0 >= 1 else 0  # a letter that reaches the left edge (I with a circumflex) keeps its column
        width = max(round(font.advance(g) / UNIT) - shift, x1 - shift)
        if not 0 < width <= 16:
            continue
        rows = []
        for r in range(ROWS):
            bits = 0
            for c in range(width):
                if inside(polys, (c + shift + 0.5) * UNIT, (TOP - r + 0.5) * UNIT):
                    bits |= 1 << c
            rows.append("0x%04X" % bits)
        print("{0x%02X, %d, {%s}}," % (code, width, ", ".join(rows)))


if __name__ == "__main__":
    main()
