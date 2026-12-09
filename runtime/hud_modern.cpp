// hud_modern.cpp - hud_style = modern: the battle HUD's health, ammo and timer redrawn as crisp pixel art at the
// window's own resolution (hardware renderer, with widescreen_2d).
//
// gpu.cpp's widescreen 2D pass (w2_flush) hands every HUD group of a frame here before drawing it. A group that is
// the health (an icon from the HUD sheet and the big digits, bottom right), the ammo (the same, bottom left) or the
// timer (big digits and a colon, top middle) is taken: the game's primitives are not drawn, and what they said (the
// digits, which icon) is drawn instead in an overlay over the picture (platform_common.h), like the FPS counter:
// health above ammo in the bottom-left corner, the timer at the top, each number centred on its icon. The icons are
// drawn here as 32 x 32 pixel art (the heart, the default ammo shell); an icon not known (other weapons) is the game's
// own texels, at the same size. Digits: Pixel Operator Bold (pixel_font.inc, licenses/PixelOperator.txt), one font pixel two
// icon pixels, with a 1-pixel outline and a hard shadow like the icons'. Everything is drawn at a whole number of
// window pixels per icon pixel, so nothing is filtered. Presentation only: nothing emulated reads any of this.
#include "psx.h"
#include "platform_common.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

// ---------------------------------------------------------------- the game's HUD pieces
// font H (the battle HUD's big digits, glyph_hashes.inc): FNV-1a of w, h and the palette indices, as hd_text.cpp
static const struct { u64 hash; char ch; } k_digits[] = {
    {0x4246012258FFDD3Full, '1'}, {0x50792F099876012Aull, '2'}, {0x1311DE49BE8840C6ull, '3'}, {0x50E74DD2A6876C44ull, '4'},
    {0xFB31E5CA367F66BEull, '5'}, {0x4E88BBEF9A0A7B07ull, '6'}, {0xFD7F3FB11FD05D81ull, '7'}, {0xBDDF3188F7A091AFull, '8'},
    {0xE8B24C2DDB4140D7ull, '9'}, {0xEAAA13896CA8B949ull, '0'}, {0xA5123495E1AEA1ADull, ':'}, {0x78AAA32822946047ull, '/'},
};
// icons of the HUD sheet drawn by this file instead (hash of the 32 x 32 decoded texels, as icons.cpp's hash_rect)
enum { ART_NONE = -1, ART_HEART, ART_AMMO, ART_COUNT };
static const struct { u64 hash; int art; } k_icons[] = {
    {0xB661BAD67586966Bull, ART_HEART}, // the health's heart
    {0x9FDD01F8AE825095ull, ART_AMMO},  // the default weapon's shell
};

static u16 texel4(u16 texpage, u16 clut, int u, int v, int* index = nullptr) {
    const u16* vram = gpu_vram();
    const int tx = (texpage & 0xF) * 64, ty = ((texpage >> 4) & 1) * 256;
    const int cx = (clut & 0x3F) * 16, cy = (clut >> 6) & 0x1FF;
    u &= 255;
    const u16 w = vram[((ty + (v & 255)) & 511) * 1024 + ((tx + u / 4) & 1023)];
    const int k = (w >> ((u & 3) * 4)) & 0xF;
    if (index) *index = k;
    return vram[cy * 1024 + ((cx + k) & 1023)];
}

static void mix(u64& x, u32 b) { x = (x ^ b) * 1099511628211ull; }

// the character a big-digit sprite draws, or 0
static char digit_of(const GpuDrawState& ds, int u0, int v0, int w, int h) {
    if (w < 8 || w > 16 || h != 18 || ((ds.texpage >> 7) & 3) != 0) return 0;
    u64 x = 1469598103934665603ull;
    mix(x, w);
    mix(x, h);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int k;
            texel4(ds.texpage, ds.clut, u0 + i, v0 + j, &k);
            mix(x, k);
        }
    for (const auto& d : k_digits) if (d.hash == x) return d.ch;
    return 0;
}

static u64 icon_hash(const GpuDrawState& ds, int u0, int v0) {
    u64 x = 1469598103934665603ull;
    mix(x, 32);
    mix(x, 32);
    for (int j = 0; j < 32; j++)
        for (int i = 0; i < 32; i++) mix(x, texel4(ds.texpage, ds.clut, u0 + i, v0 + j) & 0x7FFF);
    return x;
}

// ---------------------------------------------------------------- what this frame's HUD says
struct Piece {
    bool on = false;
    std::string text;
    int art = ART_NONE;          // ART_*, or the game's icon in game[]
    std::vector<u32> game;       // 32 x 32 premultiplied RGBA when art = ART_NONE and an icon was drawn
    bool icon = false;
};
enum { P_HEALTH, P_AMMO, P_TIMER, P_COUNT };
static Piece s_next[P_COUNT], s_shown[P_COUNT];
static bool s_changed = true;

static u32 premul(int r, int g, int b, int a) {
    return (u32)(r * a / 255) | (u32)(g * a / 255) << 8 | (u32)(b * a / 255) << 16 | (u32)a << 24;
}
static u32 rgb555(u16 c) {
    const int r = (c & 31) * 255 / 31, g = ((c >> 5) & 31) * 255 / 31, b = ((c >> 10) & 31) * 255 / 31;
    return premul(r, g, b, 255);
}

bool hud_modern_on() { return g_settings.hud_style == 1; }

static bool s_battle, s_battle_next; // the battle HUD (health or ammo) was seen in the last frame shown / this one

bool hud_battle() { return s_battle; }

bool hud_modern_take(const HudPrim* p, int n, int area_x, int area_y, int area_w, int area_h, int display_w) {
    if (n <= 0) return false;
    if (std::abs(area_w - display_w) > 16) return false; // split screen: each half keeps the game's HUD
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    struct D { int x; char ch; };
    std::vector<D> digits;
    int icon = -1, others = 0;
    for (int i = 0; i < n; i++) {
        x0 = std::min(x0, p[i].x0); y0 = std::min(y0, p[i].y0);
        x1 = std::max(x1, p[i].x1); y1 = std::max(y1, p[i].y1);
        if (!(p[i].flags & PF_TEXTURED)) { others++; continue; }
        char ch = 0;
        if (p[i].rect && p[i].ds.glyph >= 0) // a letter hd_text.cpp knows (font = pixel sets it again: its own size)
            if (const HdGlyph* g = hd_text_glyph(p[i].ds.glyph))
                if (g->font == 5 && g->code) ch = (char)g->code; // font H, the battle HUD's big digits
        if (!ch && p[i].rect) ch = digit_of(p[i].ds, p[i].u0, p[i].v0, p[i].tw, p[i].th);
        if (ch) { digits.push_back({p[i].x0, ch}); continue; }
        if (p[i].tw == 32 && p[i].th == 32 && !p[i].rect) { if (!(p[i].flags & PF_SEMI)) icon = i; continue; } // the icon, its shadow
        others++;
    }
    if (others || (digits.empty() && icon < 0)) return false;
    const float mx = (x0 + x1 + 1) * 0.5f - area_x, my = (y0 + y1 + 1) * 0.5f - area_y;
    int kind;
    if (my > area_h * 2 / 3 && icon >= 0) kind = mx < area_w / 3 ? P_AMMO : mx > area_w * 2 / 3 ? P_HEALTH : -1;
    else if (my < area_h / 3 && icon < 0 && mx > area_w / 3 && mx < area_w * 2 / 3) kind = P_TIMER;
    else kind = -1;
    if (kind < 0) return false;
    if (kind != P_TIMER) s_battle_next = true;
    if (!hud_modern_on()) return false; // hud_style = original: only noted
    std::sort(digits.begin(), digits.end(), [](const D& a, const D& b) { return a.x < b.x; });
    Piece& pc = s_next[kind];
    pc.on = true;
    pc.text.clear();
    for (const D& d : digits) pc.text += d.ch;
    pc.icon = icon >= 0;
    pc.art = ART_NONE;
    if (icon >= 0) {
        const HudPrim& ic = p[icon];
        const u64 h = icon_hash(ic.ds, ic.u0, ic.v0);
        for (const auto& k : k_icons) if (k.hash == h) pc.art = k.art;
        if (pc.art == ART_NONE) {
            pc.game.resize(32 * 32);
            for (int j = 0; j < 32; j++)
                for (int i = 0; i < 32; i++) {
                    const u16 c = texel4(ic.ds.texpage, ic.ds.clut, ic.u0 + i, ic.v0 + j);
                    pc.game[j * 32 + i] = c ? rgb555(c) : 0;
                }
        }
    }
    return true;
}

static bool same(const Piece& a, const Piece& b) {
    return a.on == b.on && a.text == b.text && a.art == b.art && a.icon == b.icon && (a.art != ART_NONE || a.game == b.game);
}

void hud_modern_frame() {
    s_battle = s_battle_next;
    s_battle_next = false;
    for (int i = 0; i < P_COUNT; i++) {
        if (!same(s_next[i], s_shown[i])) { s_shown[i] = s_next[i]; s_changed = true; }
        s_next[i].on = false;
    }
}

// ---------------------------------------------------------------- pixel art
// 32 x 32, Habbo-like: the shape's region map, a 1-pixel dark outline (also between two parts), a lit band top left,
// a shaded band bottom right, a few highlight pixels, a hard shadow 2 pixels down-right
struct Part { u32 base, light, dark; };
static const u32 OUTLINE = 0x2A1414;

static u32 opaque(u32 rgb) { return premul((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255); }

static void paint(const std::vector<int>& reg, const std::vector<Part>& parts, u32* out) {
    auto R = [&](int x, int y) { return x < 0 || y < 0 || x >= 32 || y >= 32 ? 0 : reg[y * 32 + x]; };
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            const int r = R(x, y);
            u32& o = out[y * 32 + x];
            if (!r) { o = R(x - 2, y - 2) ? premul(0, 0, 0, 102) : 0; continue; }
            const bool edge = !R(x - 1, y) || !R(x + 1, y) || !R(x, y - 1) || !R(x, y + 1);
            const bool seam = R(x, y - 1) && R(x, y - 1) != r;
            if (edge || seam) { o = opaque(OUTLINE); continue; }
            const Part& p = parts[r - 1];
            auto out_k = [&](int dx, int dy) { for (int i = 1; i <= 2; i++) if (R(x + dx * i, y + dy * i) != r) return true; return false; };
            u32 c = p.base;
            if (out_k(1, 0) || out_k(0, 1)) c = p.dark;
            if (out_k(-1, 0) || out_k(0, -1)) c = p.light;
            o = opaque(c);
        }
}

static const u32* art(int which) {
    static u32 px[ART_COUNT][32 * 32];
    static bool made = false;
    if (!made) {
        made = true;
        std::vector<int> reg(32 * 32);
        // the heart: (x^2 + y^2 - 1)^3 - x^2 y^3 <= 0
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) {
                const double fx = (x + 1.5 - 16) / 10.5, fy = -(y + 1.5 - 16) / 10.5, a = fx * fx + fy * fy - 1;
                reg[y * 32 + x] = a * a * a - fx * fx * fy * fy * fy <= 0 ? 1 : 0;
            }
        paint(reg, {{0xE8401C, 0xFF7A4A, 0xA8240C}}, px[ART_HEART]);
        for (const auto& h : {std::pair<int, int>{8, 10}, {9, 9}, {10, 9}, {7, 11}, {7, 12}}) px[ART_HEART][h.second * 32 + h.first] = opaque(0xFFF4E8);
        // the shell: a rounded grey tip, an orange body, a wider grey base
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) {
                const double cx = x + 0.5 - 16;
                int r = 0;
                if (y >= 3 && y < 12) { const double dy = 12 - (y + 0.5); if (cx * cx / (7.5 * 7.5) + dy * dy / (8.5 * 8.5) <= 1) r = 1; }
                if (y >= 12 && y < 25 && std::fabs(cx) <= 7.5) r = 2;
                if (y >= 25 && y < 29 && std::fabs(cx) <= 11) r = 3;
                reg[y * 32 + x] = r;
            }
        paint(reg, {{0xA4A8BC, 0xD6D8E4, 0x6E7288}, {0xE0561E, 0xFF8A4E, 0xA83810}, {0xA4A8BC, 0xD6D8E4, 0x6E7288}}, px[ART_AMMO]);
        for (const auto& h : {std::pair<int, int>{12, 6}, {11, 7}, {11, 8}, {11, 14}, {11, 15}, {11, 16}, {11, 17}, {11, 18}, {11, 19}})
            px[ART_AMMO][h.second * 32 + h.first] = opaque(0xFFF4E8);
    }
    return px[which];
}

// ---------------------------------------------------------------- the digits
static const PixelGlyph* glyph(char c) { return pixel_glyph((u8)c); }
static int text_w(const std::string& s) {
    int w = 0;
    for (char c : s) if (const PixelGlyph* g = glyph(c)) w += g->w;
    return w;
}
// the text's mask, 2 pixels of room on every side for the outline and the shadow (font pixels)
static void text_mask(const std::string& s, std::vector<u8>& m, int& w, int& h) {
    w = text_w(s) + 4;
    h = PIXEL_CAP + 4;
    m.assign((size_t)w * h, 0);
    int x = 2;
    for (char c : s) {
        const PixelGlyph* g = glyph(c);
        if (!g) continue;
        for (int r = 0; r < PIXEL_CAP; r++) // the digits' rows: from the capitals' top to the baseline
            for (int i = 0; i < g->w; i++)
                if (g->rows[PIXEL_TOP - PIXEL_CAP + 1 + r] >> i & 1) m[(size_t)(r + 2) * w + x + i] = 1;
        x += g->w;
    }
}

// ---------------------------------------------------------------- the overlay
struct Canvas {
    std::vector<u32> px;
    int w = 0, h = 0;
    void blend(int x, int y, u32 c) {
        if (x < 0 || y < 0 || x >= w || y >= h || !(c >> 24)) return;
        u32& o = px[(size_t)y * w + x];
        const u32 a = c >> 24;
        u32 r = 0;
        for (int k = 0; k < 32; k += 8) r |= std::min<u32>(255, ((c >> k) & 255) + ((o >> k) & 255) * (255 - a) / 255) << k;
        o = r;
    }
    void image(const u32* src, int sw, int sh, int x0, int y0, int k) {
        for (int y = 0; y < sh * k; y++)
            for (int x = 0; x < sw * k; x++) blend(x0 + x, y0 + y, src[(y / k) * sw + x / k]);
    }
    // white digits, a 1-pixel dark outline, a hard shadow one pixel down-right (font pixels of k window pixels)
    void text(const std::string& s, int x0, int y0, int k) {
        std::vector<u8> m;
        int w, h;
        text_mask(s, m, w, h);
        auto M = [&](int x, int y) { return x >= 0 && y >= 0 && x < w && y < h && m[(size_t)y * w + x]; };
        std::vector<u32> img((size_t)w * h, 0);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                bool ol = false, sh = false;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) { ol |= M(x + dx, y + dy); sh |= M(x - 1 + dx, y - 1 + dy); }
                u32 c = sh ? premul(0, 0, 0, 102) : 0;
                if (ol) c = opaque(0x14141A);
                if (M(x, y)) c = opaque(0xFFFFFF);
                img[(size_t)y * w + x] = c;
            }
        image(img.data(), w, h, x0, y0, k);
    }
};

static Canvas s_left, s_top;
static FpsOverlay s_ov[2];

// the icon pixel's size in window pixels for a picture vh lines tall: about the game's own HUD at hud_scale
static int unit(double vh) { return std::max(1, (int)std::lround(vh * std::clamp(g_settings.hud_scale, 50, 100) / 100.0 / 340)); }

// the margin every HUD piece keeps from the picture's edges, in window pixels, as of the last overlay drawn
static int s_margin = 0;
static double s_vw = 0, s_vh = 0;

bool hud_modern_margin(int area_w, int area_h, float& mx, float& my) {
    if (!hud_modern_on() || s_margin <= 0 || s_vw <= 0 || s_vh <= 0) return false;
    mx = (float)(s_margin * area_w / s_vw); // VRAM pixels, as the picture shows the drawing area
    my = (float)(s_margin * area_h / s_vh);
    return true;
}

int hud_modern_overlays(int ww, int wh, const FpsOverlay** out) {
    int n = 0;
    if (!hud_modern_on() || ww <= 0 || wh <= 0) return 0;
    const bool any = s_shown[P_HEALTH].on || s_shown[P_AMMO].on || s_shown[P_TIMER].on;
    if (!any) return 0;
    double vw, vh;
    picture_size(ww, wh, 240, vw, vh);
    const int px0 = (int)std::floor((ww - vw) / 2), py0 = (int)std::floor((wh - vh) / 2);
    const int k = unit(vh), f = 2 * k, icon = 32 * k, margin = 12 * k, gap = 2 * k;
    s_margin = margin;
    s_vw = vw;
    s_vh = vh;
    static int last_k = -1, last_ww = -1, last_wh = -1;
    if (k != last_k || ww != last_ww || wh != last_wh) { s_changed = true; last_k = k; last_ww = ww; last_wh = wh; }
    if (s_changed) {
        s_changed = false;
        // bottom left: health above ammo, each number centred on its icon (its digits: font rows 2.. of the mask)
        const int rows = (s_shown[P_HEALTH].on ? 1 : 0) + (s_shown[P_AMMO].on ? 1 : 0);
        int tw = 0;
        for (int i : {P_HEALTH, P_AMMO}) if (s_shown[i].on) tw = std::max(tw, (text_w(s_shown[i].text) + 4) * f);
        s_left.w = icon + gap + tw + 2 * k;
        s_left.h = rows ? rows * icon + (rows - 1) * gap * 2 + 2 * k : 0;
        s_left.px.assign((size_t)s_left.w * std::max(0, s_left.h), 0);
        int y = 0;
        for (int i : {P_HEALTH, P_AMMO}) {
            const Piece& pc = s_shown[i];
            if (!pc.on) continue;
            if (pc.icon) s_left.image(pc.art != ART_NONE ? art(pc.art) : pc.game.data(), 32, 32, 0, y, k);
            if (!pc.text.empty()) s_left.text(pc.text, icon + gap - 2 * f, y + icon / 2 - (2 * f + PIXEL_CAP * f / 2), f);
            y += icon + gap * 2;
        }
        s_ov[0].rgba = s_left.px.data();
        s_ov[0].w = s_left.w;
        s_ov[0].h = s_left.h;
        s_ov[0].version++;
        // the timer, top middle
        const Piece& t = s_shown[P_TIMER];
        s_top.w = t.on ? (text_w(t.text) + 4) * f : 0;
        s_top.h = t.on ? (PIXEL_CAP + 4) * f : 0;
        s_top.px.assign((size_t)s_top.w * s_top.h, 0);
        if (t.on) s_top.text(t.text, 0, 0, f);
        s_ov[1].rgba = s_top.px.data();
        s_ov[1].w = s_top.w;
        s_ov[1].h = s_top.h;
        s_ov[1].version++;
    }
    if ((s_shown[P_HEALTH].on || s_shown[P_AMMO].on) && s_left.w > 0 && s_left.h > 0) {
        // the icons' art leaves 4 pixels clear on the left and 3 (with the shadow's 2) below: the visible edges sit
        // at the margin, like the game's pieces gpu.cpp moves there (hud_modern_margin)
        s_ov[0].x = px0 + margin - 4 * k;
        s_ov[0].y = py0 + (int)vh - margin - s_left.h + 3 * k;
        out[n++] = &s_ov[0];
    }
    if (s_shown[P_TIMER].on && s_top.w > 0) {
        s_ov[1].x = px0 + ((int)vw - s_top.w) / 2;
        s_ov[1].y = py0 + margin - f;
        out[n++] = &s_ov[1];
    }
    return n;
}
