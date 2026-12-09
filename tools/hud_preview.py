"""The modern HUD's pieces as the launcher shows them in its preview (writes launcher/hud_preview.inc).

Usage: python -I tools/hud_preview.py > launcher/hud_preview.inc
The launcher's first start asks whether to turn hud_style = modern on and shows what it looks like. The game's own
pictures cannot be in the repository, so the preview is made only of what the port draws itself: the pieces
runtime/hud_modern.cpp makes at one window pixel per icon pixel (its pixel art, the same shapes and colours, and the
digits of runtime/pixel_font.inc), health above ammo and the timer. The launcher puts them on a plain backdrop.
Keep this in step with hud_modern.cpp's art(), paint() and Canvas::text(). Standard library only.
Output: two pictures, RGBA8 (r in the low byte, straight alpha), run-length coded as {count, colour} pairs.
"""
import math
import os
import re

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
OUTLINE = 0x2A1414


def opaque(rgb):
    return (rgb >> 16 & 255) | (rgb >> 8 & 255) << 8 | (rgb & 255) << 16 | 255 << 24


SHADOW = 102 << 24  # black, 40%


def paint(reg, parts):
    def R(x, y):
        return 0 if x < 0 or y < 0 or x >= 32 or y >= 32 else reg[y * 32 + x]
    out = [0] * 1024
    for y in range(32):
        for x in range(32):
            r = R(x, y)
            if not r:
                out[y * 32 + x] = SHADOW if R(x - 2, y - 2) else 0
                continue
            edge = not R(x - 1, y) or not R(x + 1, y) or not R(x, y - 1) or not R(x, y + 1)
            seam = R(x, y - 1) and R(x, y - 1) != r
            if edge or seam:
                out[y * 32 + x] = opaque(OUTLINE)
                continue
            base, light, dark = parts[r - 1]

            def out_k(dx, dy):
                return any(R(x + dx * i, y + dy * i) != r for i in (1, 2))
            c = base
            if out_k(1, 0) or out_k(0, 1):
                c = dark
            if out_k(-1, 0) or out_k(0, -1):
                c = light
            out[y * 32 + x] = opaque(c)
    return out


def heart():
    reg = [0] * 1024
    for y in range(32):
        for x in range(32):
            fx, fy = (x + 1.5 - 16) / 10.5, -(y + 1.5 - 16) / 10.5
            a = fx * fx + fy * fy - 1
            reg[y * 32 + x] = 1 if a * a * a - fx * fx * fy * fy * fy <= 0 else 0
    px = paint(reg, [(0xE8401C, 0xFF7A4A, 0xA8240C)])
    for x, y in ((8, 10), (9, 9), (10, 9), (7, 11), (7, 12)):
        px[y * 32 + x] = opaque(0xFFF4E8)
    return px


def shell():
    reg = [0] * 1024
    for y in range(32):
        for x in range(32):
            cx, r = x + 0.5 - 16, 0
            if 3 <= y < 12:
                dy = 12 - (y + 0.5)
                if cx * cx / (7.5 * 7.5) + dy * dy / (8.5 * 8.5) <= 1:
                    r = 1
            if 12 <= y < 25 and math.fabs(cx) <= 7.5:
                r = 2
            if 25 <= y < 29 and math.fabs(cx) <= 11:
                r = 3
            reg[y * 32 + x] = r
    grey = (0xA4A8BC, 0xD6D8E4, 0x6E7288)
    px = paint(reg, [grey, (0xE0561E, 0xFF8A4E, 0xA83810), grey])
    for x, y in ((12, 6), (11, 7), (11, 8), (11, 14), (11, 15), (11, 16), (11, 17), (11, 18), (11, 19)):
        px[y * 32 + x] = opaque(0xFFF4E8)
    return px


def font():
    src = open(os.path.join(ROOT, "runtime", "pixel_font.inc"), encoding="utf-8").read()
    psx = open(os.path.join(ROOT, "runtime", "psx.h"), encoding="utf-8").read()
    top = int(re.search(r"PIXEL_TOP = (\d+)", psx).group(1))
    cap = int(re.search(r"PIXEL_CAP = (\d+)", psx).group(1))
    glyphs = {}
    for m in re.finditer(r"\{0x([0-9A-F]{2}), (\d+), \{([^}]*)\}\}", src):
        glyphs[chr(int(m.group(1), 16))] = (int(m.group(2)), [int(v, 16) for v in m.group(3).split(",")])
    return glyphs, top, cap


class Canvas:
    def __init__(self, w, h):
        self.w, self.h, self.px = w, h, [0] * (w * h)

    def blend(self, x, y, c):
        if x < 0 or y < 0 or x >= self.w or y >= self.h or not c >> 24:
            return
        o, a = self.px[y * self.w + x], c >> 24  # premultiplied, as hud_modern's Canvas::blend
        self.px[y * self.w + x] = sum(min(255, (c >> s & 255) + (o >> s & 255) * (255 - a) // 255) << s
                                      for s in (0, 8, 16, 24))

    def image(self, src, sw, sh, x0, y0, k):
        for y in range(sh * k):
            for x in range(sw * k):
                self.blend(x0 + x, y0 + y, src[(y // k) * sw + x // k])

    def text(self, s, x0, y0, k, f):
        glyphs, top, cap = f
        w = sum(glyphs[c][0] for c in s) + 4
        h = cap + 4
        m = [0] * (w * h)
        x = 2
        for c in s:
            gw, rows = glyphs[c]
            for r in range(cap):
                for i in range(gw):
                    if rows[top - cap + 1 + r] >> i & 1:
                        m[(r + 2) * w + x + i] = 1
            x += gw

        def M(x, y):
            return 0 <= x < w and 0 <= y < h and m[y * w + x]
        img = []
        for y in range(h):
            for x in range(w):
                ol = any(M(x + dx, y + dy) for dy in (-1, 0, 1) for dx in (-1, 0, 1))
                sh = any(M(x - 1 + dx, y - 1 + dy) for dy in (-1, 0, 1) for dx in (-1, 0, 1))
                c = SHADOW if sh else 0
                if ol:
                    c = opaque(0x14141A)
                if M(x, y):
                    c = opaque(0xFFFFFF)
                img.append(c)
        self.image(img, w, h, x0, y0, k)
        return w


def rle(px):
    out, i = [], 0
    while i < len(px):
        j = i
        while j < len(px) and px[j] == px[i] and j - i < 0xFFFF:
            j += 1
        out += [j - i, px[i]]
        i = j
    return out


def emit(name, c):
    straight = []
    for v in c.px:
        a = v >> 24
        straight.append(0 if not a else sum(min(255, (v >> s & 255) * 255 // a) << s for s in (0, 8, 16)) | a << 24)
    data = rle(straight)
    print("static const int k_%s_w = %d, k_%s_h = %d;" % (name, c.w, name, c.h))
    print("static const u32 k_%s[] = {" % name)
    for i in range(0, len(data), 12):
        print("    " + ", ".join("0x%X" % v if v > 9 else str(v) for v in data[i:i + 12]) + ",")
    print("};")


def main():
    f = font()
    glyphs = f[0]
    k, fk, icon, gap = 1, 2, 32, 2  # hud_modern_overlays at one window pixel per icon pixel
    health, ammo, timer = "100", "25", "2:59"
    tw = max(sum(glyphs[c][0] for c in s) + 4 for s in (health, ammo)) * fk
    left = Canvas(icon + gap + tw + 2 * k, 2 * icon + gap * 2 + 2 * k)
    y = 0
    for art, s in ((heart(), health), (shell(), ammo)):
        left.image(art, 32, 32, 0, y, k)
        left.text(s, icon + gap - 2 * fk, y + icon // 2 - (2 * fk + f[2] * fk // 2), fk, f)
        y += icon + gap * 2
    top = Canvas((sum(glyphs[c][0] for c in timer) + 4) * fk, (f[2] + 4) * fk)
    top.text(timer, 0, 0, fk, f)
    print("// generated by tools/hud_preview.py: the modern HUD's pieces (hud_modern.cpp at one window pixel per icon")
    print("// pixel), RGBA8 run-length coded as {count, colour}; the launcher's first start shows them (app.cpp)")
    emit("hud_left", left)
    emit("hud_top", top)


if __name__ == "__main__":
    main()
