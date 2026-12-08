// ui_soft.cpp - the launcher's drawing on Linux and macOS: shapes and text rasterised on the CPU into a 32-bit buffer,
// shown through an SDL texture. Edges are anti-aliased from exact box coverage (rectangles) or a signed distance
// (rounded shapes, circles); text is Roboto and Material Symbols (built in, launcher/linux/fonts) through
// stb_truetype, laid out on Segoe UI's line box so every page lines up as it does on Windows.
#include "../ui_backend.h"
#include "../plat.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

// the font files, in .rodata (build.sh / build_mac.sh pass TB_FONT_DIR)
#ifdef __APPLE__ // Mach-O: read-only data is __TEXT,__const and C names carry a leading underscore
#define TB_INCBIN(sym, file)                                                                                        \
    __asm__(".section __TEXT,__const\n.p2align 4\n.globl _" #sym "\n.private_extern _" #sym "\n_" #sym ":\n.incbin \"" \
            file "\"\n.byte 0\n.previous\n");                                                                       \
    extern "C" const unsigned char sym[];
#else
#define TB_INCBIN(sym, file)                                                                                   \
    __asm__(".section .rodata\n.balign 16\n.globl " #sym "\n.hidden " #sym "\n" #sym ":\n.incbin \"" file "\"\n" \
            ".byte 0\n.previous\n");                                                                           \
    extern "C" const unsigned char sym[];
#endif
TB_INCBIN(tb_font_regular, TB_FONT_DIR "/Roboto-Regular.ttf")
TB_INCBIN(tb_font_semibold, TB_FONT_DIR "/Roboto-SemiBold.ttf")
TB_INCBIN(tb_font_bold, TB_FONT_DIR "/Roboto-Bold.ttf")
TB_INCBIN(tb_font_black, TB_FONT_DIR "/Roboto-Black.ttf")
TB_INCBIN(tb_font_icons, TB_FONT_DIR "/MaterialSymbols.ttf")

namespace ui {
namespace {
enum { FACE_REGULAR, FACE_SEMIBOLD, FACE_BOLD, FACE_BLACK, FACE_ICONS, FACE_COUNT };
struct Face {
    stbtt_fontinfo info;
    float upem = 1;
    bool ok = false;
};
Face s_face[FACE_COUNT];

// the sizes and weights of the Windows fonts (ui_d2d.cpp)
struct Spec { int face; float size; };
const Spec kSpec[F_COUNT] = {
    {FACE_REGULAR, 15},  // F_BODY
    {FACE_REGULAR, 13},  // F_BODY_SMALL
    {FACE_SEMIBOLD, 14}, // F_LABEL
    {FACE_SEMIBOLD, 12}, // F_LABEL_SMALL
    {FACE_SEMIBOLD, 16}, // F_TITLE
    {FACE_SEMIBOLD, 22}, // F_TITLE_LARGE
    {FACE_SEMIBOLD, 30}, // F_HEADLINE
    {FACE_BOLD, 42},     // F_DISPLAY
    {FACE_BLACK, 27},    // F_WORDMARK
    {FACE_ICONS, 16},    // F_ICON
    {FACE_ICONS, 20},    // F_ICON_LARGE
};
const float kLine = 1.33f, kAscent = 1.079f; // Segoe UI's line height and baseline, in em
const float kIconScale = 1.25f;              // Material Symbols draw a 20-unit icon in a 24-unit em: as big as Segoe's

// ui.h's glyphs (Segoe Fluent Icons) and the arrows Roboto lacks, as Material Symbols
struct IconMap { unsigned from, to; };
const IconMap kIcons[] = {
    {0xE768, 0xE037}, {0xE713, 0xE8B8}, {0xE8A5, 0xEF42}, {0xE958, 0xE019}, {0xE7FC, 0xEA28}, {0xE74E, 0xE161},
    {0xE70D, 0xE5CF}, {0xE70E, 0xE5CE}, {0xE73E, 0xE668}, {0xE921, 0xE15B}, {0xE8BB, 0xE5CD}, {0xE72C, 0xF053},
    {0xE8B7, 0xE2C8}, {0xE7BA, 0xF083}, {0xE765, 0xE312}, {0xE946, 0xE88E}, {0xE896, 0xF090}, {0xE895, 0xE627}, {0xE70F, 0xF097},
    {0x2190, 0xE5C4}, {0x2191, 0xE5D8}, {0x2192, 0xE5C8}, {0x2193, 0xE5DB},
};
unsigned icon_cp(unsigned c) {
    for (const IconMap& m : kIcons)
        if (m.from == c) return m.to;
    return 0;
}
// Segoe's caption glyphs (minimize, close) fill their em; Material's leave a margin
float icon_scale(unsigned c) { return c == 0xE921 || c == 0xE8BB ? kIconScale * 1.6f : kIconScale; }

// ---------------------------------------------------------------- the canvas
struct IRc { int x0, y0, x1, y1; };
struct Canvas {
    uint32_t* px = nullptr; // 0xAARRGGBB, always opaque
    int w = 0, h = 0;
    float scale = 1;        // pixels per DIP
};
Canvas s_cv;
IRc s_clip;
std::vector<IRc> s_clips;
std::vector<uint32_t> s_window_px;
SDL_Window* s_window;
SDL_Renderer* s_renderer;
SDL_Texture* s_texture;
int s_tex_w, s_tex_h;
float s_dpi_scale = 1;
bool s_snap;
uint64_t s_last_ns;

inline void blend(uint32_t& d, uint32_t c, int a) { // a: 0..255
    if (a <= 0) return;
    if (a >= 255) { d = c | 0xFF000000u; return; }
    int dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
    int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
    dr += ((cr - dr) * a + 127) / 255;
    dg += ((cg - dg) * a + 127) / 255;
    db += ((cb - db) * a + 127) / 255;
    d = 0xFF000000u | (uint32_t)dr << 16 | (uint32_t)dg << 8 | (uint32_t)db;
}
inline int alpha_of(u32 c, float cov) { return (int)((c >> 24) * cov + 0.5f); }

void span(int y, int x0, int x1, u32 c) { // solid, x0..x1-1, already clipped
    if (x1 <= x0) return;
    uint32_t* p = s_cv.px + (size_t)y * s_cv.w;
    const int a = c >> 24;
    if (a >= 255) std::fill(p + x0, p + x1, c | 0xFF000000u);
    else
        for (int x = x0; x < x1; x++) blend(p[x], c, a);
}

// exact area coverage of the box x0..x1 x y0..y1 (pixels)
void box(float x0, float y0, float x1, float y1, u32 c) {
    if (x1 <= x0 || y1 <= y0) return;
    const int ix0 = std::max(s_clip.x0, (int)std::floor(x0)), ix1 = std::min(s_clip.x1, (int)std::ceil(x1));
    const int iy0 = std::max(s_clip.y0, (int)std::floor(y0)), iy1 = std::min(s_clip.y1, (int)std::ceil(y1));
    if (ix1 <= ix0 || iy1 <= iy0) return;
    auto cover = [](int p, float a, float b) { return std::max(0.0f, std::min((float)p + 1, b) - std::max((float)p, a)); };
    // the columns cut by the left edge, the full ones, those cut by the right edge
    const int fx0 = std::clamp((int)std::ceil(x0), ix0, ix1), fx1 = std::clamp((int)std::floor(x1), fx0, ix1);
    for (int y = iy0; y < iy1; y++) {
        const float cy = cover(y, y0, y1);
        uint32_t* p = s_cv.px + (size_t)y * s_cv.w;
        for (int x = ix0; x < fx0; x++) blend(p[x], c, alpha_of(c, cy * cover(x, x0, x1)));
        if (cy >= 1.0f) span(y, fx0, fx1, c);
        else
            for (int x = fx0; x < fx1; x++) blend(p[x], c, alpha_of(c, cy));
        for (int x = fx1; x < ix1; x++) blend(p[x], c, alpha_of(c, cy * cover(x, x0, x1)));
    }
}

// signed distance to a rounded box (centre cx, cy; half size hw, hh; corner radius r)
inline float sd_rrect(float px, float py, float cx, float cy, float hw, float hh, float r) {
    const float qx = std::fabs(px - cx) - (hw - r), qy = std::fabs(py - cy) - (hh - r);
    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::min(std::max(qx, qy), 0.0f) + std::sqrt(ox * ox + oy * oy) - r;
}
inline float cov_of(float sd) { return std::clamp(0.5f - sd, 0.0f, 1.0f); }

struct RR {
    float cx, cy, hw, hh, r;
    bool empty;
    RR(float x0, float y0, float x1, float y1, float rad) {
        cx = (x0 + x1) / 2;
        cy = (y0 + y1) / 2;
        hw = (x1 - x0) / 2;
        hh = (y1 - y0) / 2;
        empty = hw <= 0 || hh <= 0;
        r = std::clamp(rad, 0.0f, std::max(0.0f, std::min(hw, hh)));
    }
    float sd(float px, float py) const { return sd_rrect(px, py, cx, cy, hw, hh, r); }
    // pixels on row y whose centres are surely fully inside: [a, b)
    void inner(int y, int& a, int& b) const {
        a = b = 0;
        if (empty) return;
        const float py = y + 0.5f, ay = std::fabs(py - cy);
        if (ay > hh - 0.5f) return;
        float ihw;
        const float dy = ay - (hh - r);
        if (dy <= 0) ihw = hw - 0.5f;
        else {
            const float rr = r - 0.5f;
            if (rr <= 0 || dy >= rr) return;
            ihw = (hw - r) + std::sqrt(rr * rr - dy * dy);
        }
        if (ihw <= 0) return;
        a = (int)std::ceil(cx - ihw - 0.5f);
        b = (int)std::floor(cx + ihw - 0.5f) + 1;
    }
};

void rrect_fill(float x0, float y0, float x1, float y1, float rad, u32 c) {
    RR o(x0, y0, x1, y1, rad);
    if (o.empty) return;
    const int ix0 = std::max(s_clip.x0, (int)std::floor(x0)), ix1 = std::min(s_clip.x1, (int)std::ceil(x1));
    const int iy0 = std::max(s_clip.y0, (int)std::floor(y0)), iy1 = std::min(s_clip.y1, (int)std::ceil(y1));
    for (int y = iy0; y < iy1; y++) {
        int a, b;
        o.inner(y, a, b);
        a = std::clamp(a, ix0, ix1);
        b = std::clamp(b, a, ix1);
        uint32_t* p = s_cv.px + (size_t)y * s_cv.w;
        const float py = y + 0.5f;
        for (int x = ix0; x < a; x++) blend(p[x], c, alpha_of(c, cov_of(o.sd(x + 0.5f, py))));
        span(y, a, b, c);
        for (int x = b; x < ix1; x++) blend(p[x], c, alpha_of(c, cov_of(o.sd(x + 0.5f, py))));
    }
}

// the ring between the box (radius rad) and the box inset by w (radius rad - w)
void rrect_ring(float x0, float y0, float x1, float y1, float rad, float w, u32 c) {
    RR o(x0, y0, x1, y1, rad), i(x0 + w, y0 + w, x1 - w, y1 - w, std::max(0.0f, rad - w));
    if (o.empty) return;
    const int ix0 = std::max(s_clip.x0, (int)std::floor(x0)), ix1 = std::min(s_clip.x1, (int)std::ceil(x1));
    const int iy0 = std::max(s_clip.y0, (int)std::floor(y0)), iy1 = std::min(s_clip.y1, (int)std::ceil(y1));
    for (int y = iy0; y < iy1; y++) {
        int a, b; // inside the inner box: nothing to draw
        i.inner(y, a, b);
        a = std::clamp(a, ix0, ix1);
        b = std::clamp(b, a, ix1);
        uint32_t* p = s_cv.px + (size_t)y * s_cv.w;
        const float py = y + 0.5f;
        for (int x = ix0; x < ix1; x++) {
            if (x == a && b > a) { x = b - 1; continue; }
            const float px = x + 0.5f;
            const float k = cov_of(o.sd(px, py)) - (i.empty ? 0.0f : cov_of(i.sd(px, py)));
            if (k > 0) blend(p[x], c, alpha_of(c, k));
        }
    }
}

// ---------------------------------------------------------------- text
struct Glyph {
    std::vector<uint8_t> bmp;
    int w = 0, h = 0, x0 = 0, y0 = 0;
};
std::unordered_map<uint64_t, Glyph> s_glyphs;
uint8_t s_gamma_light[256], s_gamma_dark[256]; // coverage for light text on dark, and dark text on light

const Glyph& glyph(int face, int g, float px_size, int sub) { // sub: quarter-pixel x offset 0..3
    const uint64_t key = (uint64_t)face << 56 | (uint64_t)(sub & 3) << 52 | (uint64_t)std::lround(px_size * 64) << 24 | (uint64_t)(g & 0xFFFFFF);
    auto it = s_glyphs.find(key);
    if (it != s_glyphs.end()) return it->second;
    if (s_glyphs.size() > 8192) s_glyphs.clear(); // bounded: a few hundred are ever used
    Glyph& out = s_glyphs[key];
    const stbtt_fontinfo* f = &s_face[face].info;
    const float sc = stbtt_ScaleForMappingEmToPixels(f, px_size);
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBoxSubpixel(f, g, sc, sc, sub * 0.25f, 0, &x0, &y0, &x1, &y1);
    out.w = x1 - x0;
    out.h = y1 - y0;
    out.x0 = x0;
    out.y0 = y0;
    if (out.w > 0 && out.h > 0 && out.w < 1024 && out.h < 1024) {
        out.bmp.assign((size_t)out.w * out.h, 0);
        stbtt_MakeGlyphBitmapSubpixel(f, out.bmp.data(), out.w, out.h, out.w, sc, sc, sub * 0.25f, 0, g);
    } else out.w = out.h = 0;
    return out;
}

struct Shaped { int face; int g; float x, adv; float size; }; // x: pen position in DIPs from the text's start

// a text as glyphs, one per character (0 for a line break): Roboto, with Material Symbols for icons and for the
// arrows Roboto lacks
std::vector<Shaped> shape_text(const std::wstring& s, Font f) {
    std::vector<Shaped> v;
    v.reserve(s.size());
    const Spec sp = kSpec[f];
    float x = 0;
    int prev_face = -1, prev_g = 0;
    for (size_t i = 0; i < s.size(); i++) {
        unsigned c = (unsigned)s[i];
        if (c == L'\n' || c == L'\r') { v.push_back({sp.face, 0, x, 0, sp.size}); prev_g = 0; continue; }
        int face = sp.face;
        float size = sp.size;
        int g = 0;
        if (face == FACE_ICONS) {
            const unsigned m = icon_cp(c);
            g = stbtt_FindGlyphIndex(&s_face[FACE_ICONS].info, m ? m : c);
            size *= icon_scale(c);
        } else {
            g = stbtt_FindGlyphIndex(&s_face[face].info, c);
            if (!g) {
                if (const unsigned m = icon_cp(c)) {
                    face = FACE_ICONS;
                    g = stbtt_FindGlyphIndex(&s_face[FACE_ICONS].info, m);
                }
                if (!g) { face = sp.face; g = stbtt_FindGlyphIndex(&s_face[face].info, L'?'); }
            }
        }
        const float sc = size / s_face[face].upem;
        if (face == prev_face && prev_g) x += stbtt_GetGlyphKernAdvance(&s_face[face].info, prev_g, g) * sc;
        int adv, lsb;
        stbtt_GetGlyphHMetrics(&s_face[face].info, g, &adv, &lsb);
        v.push_back({face, g, x, adv * sc, size});
        x += adv * sc;
        prev_face = face;
        prev_g = g;
    }
    return v;
}

// the same texts are measured and drawn every frame: their glyphs are kept (bounded)
std::unordered_map<std::wstring, std::vector<Shaped>> s_shaped[F_COUNT];
size_t s_shaped_n;
const std::vector<Shaped>& shape(const std::wstring& s, Font f) {
    auto it = s_shaped[f].find(s);
    if (it != s_shaped[f].end()) return it->second;
    s_shaped_n++; // emptied between frames once it is big (what a frame holds stays put until then)
    return s_shaped[f][s] = shape_text(s, f);
}

// width of characters [a, b) of a shaped text
float width_of(const std::vector<Shaped>& v, size_t a, size_t b) { return b > a ? v[b - 1].x + v[b - 1].adv - v[a].x : 0; }
float run_width(const std::vector<Shaped>& v) { return width_of(v, 0, v.size()); }

// draws characters [a, b) of v with the first one's pen at x_dip
void draw_run(const std::vector<Shaped>& v, size_t a, size_t b, float x_dip, float base_dip, u32 c, const IRc& clip) {
    const float s = s_cv.scale;
    const float by = std::round(base_dip * s);
    const int r = (c >> 16) & 255, g = (c >> 8) & 255, bl = c & 255;
    const uint8_t* lut = (r * 3 + g * 6 + bl) / 10 > 128 ? s_gamma_light : s_gamma_dark;
    const int ca = c >> 24;
    const float x_base = a < v.size() ? v[a].x : 0;
    for (size_t i = a; i < b; i++) {
        const Shaped& q = v[i];
        if (!q.g) continue;
        const int quarter = (int)std::floor((x_dip + q.x - x_base) * s * 4 + 0.5f); // quarter pixels
        const int ox = quarter >> 2, sub = quarter & 3;
        const Glyph& gl = glyph(q.face, q.g, q.size * s, sub);
        const int px0 = ox + gl.x0, py0 = (int)by + gl.y0;
        const int x0 = std::max(px0, clip.x0), x1 = std::min(px0 + gl.w, clip.x1);
        const int y0 = std::max(py0, clip.y0), y1 = std::min(py0 + gl.h, clip.y1);
        for (int y = y0; y < y1; y++) {
            uint32_t* p = s_cv.px + (size_t)y * s_cv.w;
            const uint8_t* m = gl.bmp.data() + (size_t)(y - py0) * gl.w - px0;
            for (int x = x0; x < x1; x++)
                if (m[x]) blend(p[x], c, (lut[m[x]] * ca + 127) / 255);
        }
    }
}

IRc snap_rect(Rc r) {
    const float s = s_cv.scale;
    return {(int)std::floor(r.x * s + 0.5f), (int)std::floor(r.y * s + 0.5f), (int)std::floor((r.x + r.w) * s + 0.5f), (int)std::floor((r.y + r.h) * s + 0.5f)};
}
IRc intersect(IRc a, IRc b) { return {std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)}; }

// lines of a wrapped text: [from, to) into s; breaks at spaces (the spaces stay at the line's end) or, for a word
// wider than the line, between characters
std::vector<std::pair<size_t, size_t>> wrap_lines(const std::wstring& s, Font f, float width) {
    const std::vector<Shaped>& v = shape(s, f);
    std::vector<std::pair<size_t, size_t>> lines;
    size_t start = 0;
    while (start <= s.size()) {
        size_t nl = s.find(L'\n', start);
        const size_t para_end = nl == std::wstring::npos ? s.size() : nl;
        size_t ls = start;
        while (true) {
            // the longest piece from ls that fits, ending after a space (or at the paragraph's end)
            size_t best = std::wstring::npos, i = ls;
            while (i < para_end) {
                size_t we = i;
                while (we < para_end && s[we] != L' ') we++;      // end of the word
                size_t se = we;
                while (se < para_end && s[se] == L' ') se++;      // and its spaces
                if (width_of(v, ls, we) > width + 0.01f) break;
                best = se;
                i = se;
            }
            if (best == std::wstring::npos) { // not one word fits: as many characters as fit (at least one)
                if (ls >= para_end) { lines.push_back({ls, ls}); break; }
                size_t e = ls + 1;
                while (e < para_end && width_of(v, ls, e + 1) <= width + 0.01f) e++;
                best = e;
            }
            lines.push_back({ls, best});
            ls = best;
            if (ls >= para_end) break;
        }
        if (nl == std::wstring::npos) break;
        start = nl + 1;
    }
    return lines;
}

// ---------------------------------------------------------------- PNG (stored, uncompressed: harness pictures only)
uint32_t s_crc[256];
void crc_init() {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        s_crc[n] = c;
    }
}
uint32_t crc(const uint8_t* p, size_t n, uint32_t c = 0xFFFFFFFFu) {
    for (size_t i = 0; i < n; i++) c = s_crc[(c ^ p[i]) & 255] ^ (c >> 8);
    return c;
}
void be32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 3; i >= 0; i--) v.push_back((uint8_t)(x >> (i * 8))); }
void chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    be32(out, (uint32_t)data.size());
    std::vector<uint8_t> td(type, type + 4);
    td.insert(td.end(), data.begin(), data.end());
    out.insert(out.end(), td.begin(), td.end());
    be32(out, crc(td.data(), td.size()) ^ 0xFFFFFFFFu);
}
bool write_png(const std::wstring& path, const uint32_t* px, int w, int h) {
    std::vector<uint8_t> raw;
    raw.reserve((size_t)(w * 3 + 1) * h);
    for (int y = 0; y < h; y++) {
        raw.push_back(0);
        for (int x = 0; x < w; x++) {
            const uint32_t c = px[(size_t)y * w + x];
            raw.push_back((uint8_t)(c >> 16));
            raw.push_back((uint8_t)(c >> 8));
            raw.push_back((uint8_t)c);
        }
    }
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    for (size_t p = 0; p < raw.size() || p == 0;) {
        const size_t n = std::min<size_t>(65535, raw.size() - p);
        z.push_back(p + n >= raw.size() ? 1 : 0);
        z.push_back((uint8_t)n);
        z.push_back((uint8_t)(n >> 8));
        z.push_back((uint8_t)~n);
        z.push_back((uint8_t)(~n >> 8));
        z.insert(z.end(), raw.begin() + p, raw.begin() + p + n);
        p += n;
        if (n == 0) break;
    }
    be32(z, b << 16 | a);
    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', 13, 10, 26, 10}, ihdr;
    be32(ihdr, (uint32_t)w);
    be32(ihdr, (uint32_t)h);
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", {});
    FILE* f = plat::open_file(path, "wb");
    if (!f) return false;
    const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    return fclose(f) == 0 && ok;
}

void clear(u32 c) {
    std::fill(s_cv.px, s_cv.px + (size_t)s_cv.w * s_cv.h, c | 0xFF000000u);
    s_clips.clear();
    s_clip = {0, 0, s_cv.w, s_cv.h};
}

void present() {
    if (!s_renderer) return;
    if (!s_texture || s_tex_w != s_cv.w || s_tex_h != s_cv.h) {
        if (s_texture) SDL_DestroyTexture(s_texture);
        s_texture = SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, s_cv.w, s_cv.h);
        s_tex_w = s_cv.w;
        s_tex_h = s_cv.h;
    }
    if (!s_texture) return;
    SDL_UpdateTexture(s_texture, nullptr, s_cv.px, s_cv.w * 4);
    SDL_RenderClear(s_renderer);
    SDL_RenderTexture(s_renderer, s_texture, nullptr, nullptr);
    SDL_RenderPresent(s_renderer);
}
} // namespace

// ---------------------------------------------------------------- the frame
bool init(void* window) {
    const unsigned char* data[FACE_COUNT] = {tb_font_regular, tb_font_semibold, tb_font_bold, tb_font_black, tb_font_icons};
    for (int i = 0; i < FACE_COUNT; i++) {
        Face& f = s_face[i];
        f.ok = stbtt_InitFont(&f.info, data[i], stbtt_GetFontOffsetForIndex(data[i], 0)) != 0;
        if (!f.ok) return false;
        f.upem = 1.0f / stbtt_ScaleForMappingEmToPixels(&f.info, 1.0f);
    }
    for (int i = 0; i < 256; i++) {
        const float v = i / 255.0f;
        s_gamma_light[i] = (uint8_t)std::lround(std::pow(v, 1.15f) * 255);
        s_gamma_dark[i] = (uint8_t)std::lround(std::pow(v, 0.80f) * 255);
    }
    crc_init();
    s_window = (SDL_Window*)window;
    s_last_ns = SDL_GetTicksNS();
    if (!s_window) return true; // snapshots only
    s_renderer = SDL_CreateRenderer(s_window, nullptr);
    if (!s_renderer) return false;
    SDL_SetRenderVSync(s_renderer, 1);
    return true;
}

void shutdown() {
    if (s_texture) SDL_DestroyTexture(s_texture);
    if (s_renderer) SDL_DestroyRenderer(s_renderer);
    s_texture = nullptr;
    s_renderer = nullptr;
    s_glyphs.clear();
    for (auto& m : s_shaped) m.clear();
}

void on_resize() {}

void set_dpi(float dpi) { s_dpi_scale = std::max(0.5f, dpi / 96.0f); }

bool begin_frame() {
    if (s_shaped_n > 2048) {
        for (auto& m : s_shaped) m.clear();
        s_shaped_n = 0;
    }
    if (s_snap) {
        detail::frame_start(1.0, true);
        clear(col::surface);
        return true;
    }
    if (!s_renderer) return false;
    const uint64_t now = SDL_GetTicksNS();
    detail::frame_start(std::clamp((now - s_last_ns) / 1e9, 0.0, 0.1), false);
    s_last_ns = now;
    int pw = 0, ph = 0;
    SDL_GetCurrentRenderOutputSize(s_renderer, &pw, &ph);
    pw = std::max(pw, 1);
    ph = std::max(ph, 1);
    if ((size_t)pw * ph != s_window_px.size()) s_window_px.assign((size_t)pw * ph, 0);
    s_cv = {s_window_px.data(), pw, ph, s_dpi_scale};
    W = pw / s_dpi_scale;
    H = ph / s_dpi_scale;
    clear(col::surface);
    return true;
}

void end_frame() {
    if (!s_snap) {
        // the window's edge, as Windows draws it (DWMWA_BORDER_COLOR)
        s_clips.clear();
        s_clip = {0, 0, s_cv.w, s_cv.h};
        const float w = std::max(1.0f, std::round(s_cv.scale));
        rrect_ring(0, 0, (float)s_cv.w, (float)s_cv.h, 0, w, col::outline_variant);
        present();
    }
    if (detail::frame_finish() && !s_snap) plat::redraw();
}

bool snapshot(const std::wstring& png, void (*frame)(), int frames) {
    const float sc = 1.5f; // as the Windows snapshots (144 dpi)
    const int pw = (int)std::lround(W * sc), ph = (int)std::lround(H * sc);
    if (pw <= 0 || ph <= 0) return false;
    std::vector<uint32_t> buf((size_t)pw * ph);
    const Canvas saved = s_cv;
    s_cv = {buf.data(), pw, ph, sc};
    s_snap = true;
    for (int i = 0; i < frames; i++) frame();
    s_snap = false;
    s_cv = saved;
    return write_png(png, buf.data(), pw, ph);
}

// ---------------------------------------------------------------- drawing
void fill(Rc r, u32 c, float radius) {
    if (!(c >> 24)) return;
    const float s = s_cv.scale;
    if (radius <= 0) box(r.x * s, r.y * s, (r.x + r.w) * s, (r.y + r.h) * s, c);
    else rrect_fill(r.x * s, r.y * s, (r.x + r.w) * s, (r.y + r.h) * s, radius * s, c);
}

void stroke(Rc r, u32 c, float radius, float width) {
    if (!(c >> 24) || width <= 0) return;
    const float s = s_cv.scale, x0 = r.x * s, y0 = r.y * s, x1 = (r.x + r.w) * s, y1 = (r.y + r.h) * s, w = width * s;
    if (radius > 0) { rrect_ring(x0, y0, x1, y1, radius * s, w, c); return; }
    box(x0, y0, x1, y0 + w, c);
    box(x0, y1 - w, x1, y1, c);
    box(x0, y0 + w, x0 + w, y1 - w, c);
    box(x1 - w, y0 + w, x1, y1 - w, c);
}

void circle(float cx, float cy, float rad, u32 c) {
    if (!(c >> 24) || rad <= 0) return;
    const float s = s_cv.scale;
    rrect_fill((cx - rad) * s, (cy - rad) * s, (cx + rad) * s, (cy + rad) * s, rad * s, c);
}

void line(float x0, float y0, float x1, float y1, u32 c, float width) {
    if (!(c >> 24)) return;
    const float s = s_cv.scale, hw = width / 2;
    if (y0 == y1) { box(std::min(x0, x1) * s, (y0 - hw) * s, std::max(x0, x1) * s, (y0 + hw) * s, c); return; }
    if (x0 == x1) { box((x0 - hw) * s, std::min(y0, y1) * s, (x0 + hw) * s, std::max(y0, y1) * s, c); return; }
    // any other direction: a box along the line (flat ends), by distance
    const float ax = x0 * s, ay = y0 * s, bx = x1 * s, by = y1 * s, len = std::hypot(bx - ax, by - ay), w = width * s / 2;
    const float ux = (bx - ax) / len, uy = (by - ay) / len;
    const int ix0 = std::max(s_clip.x0, (int)std::floor(std::min(ax, bx) - w)), ix1 = std::min(s_clip.x1, (int)std::ceil(std::max(ax, bx) + w));
    const int iy0 = std::max(s_clip.y0, (int)std::floor(std::min(ay, by) - w)), iy1 = std::min(s_clip.y1, (int)std::ceil(std::max(ay, by) + w));
    for (int y = iy0; y < iy1; y++)
        for (int x = ix0; x < ix1; x++) {
            const float px = x + 0.5f - ax, py = y + 0.5f - ay;
            const float along = px * ux + py * uy, across = -px * uy + py * ux;
            const float d = std::max(std::fabs(along - len / 2) - len / 2, std::fabs(across) - w);
            blend(s_cv.px[(size_t)y * s_cv.w + x], c, alpha_of(c, cov_of(d)));
        }
}

void text(const std::wstring& s, Rc r, Font f, u32 c, Align a, bool wrap) {
    if (s.empty() || !(c >> 24)) return;
    const float size = kSpec[f].size, lh = size * kLine;
    const IRc clip = intersect(s_clip, snap_rect(r));
    if (clip.x1 <= clip.x0 || clip.y1 <= clip.y0) return;
    auto place = [&](float w) { return a == A_CENTER ? r.x + (r.w - w) / 2 : a == A_RIGHT ? r.x + r.w - w : r.x; };
    if (wrap) {
        const std::vector<Shaped>& v = shape(s, f);
        float y = r.y;
        for (auto& ln : wrap_lines(s, f, r.w)) {
            size_t e = ln.second;
            while (e > ln.first && (s[e - 1] == L' ' || s[e - 1] == L'\n')) e--; // trailing spaces hang past the line
            if ((y + lh) * s_cv.scale >= clip.y0) draw_run(v, ln.first, e, place(width_of(v, ln.first, e)), y + size * kAscent, c, clip);
            y += lh;
            if (y * s_cv.scale > clip.y1) break;
        }
        return;
    }
    const float base = r.y + (r.h - lh) / 2 + size * kAscent;
    const std::vector<Shaped>& v = shape(s, f);
    if (run_width(v) <= r.w + 0.01f) { draw_run(v, 0, v.size(), place(run_width(v)), base, c, clip); return; }
    // trimmed to what fits, with an ellipsis (the spaces before it go)
    const float room = r.w - run_width(shape(L"…", f));
    size_t n = 0;
    while (n < v.size() && width_of(v, 0, n + 1) <= room) n++;
    std::wstring t = s.substr(0, n);
    while (!t.empty() && (t.back() == L' ' || t.back() == L'\n' || t.back() == L'\r')) t.pop_back();
    const std::vector<Shaped>& tv = shape(t + L"…", f);
    draw_run(tv, 0, tv.size(), place(run_width(tv)), base, c, clip);
}

void icon(wchar_t g, Rc r, u32 c, Font f) {
    if (!(c >> 24)) return;
    const unsigned m = icon_cp((unsigned)g);
    if (!m) { text(std::wstring(1, g), r, f, c, A_CENTER); return; }
    const float em = kSpec[f].size * icon_scale((unsigned)g);
    const int gi = stbtt_FindGlyphIndex(&s_face[FACE_ICONS].info, m);
    if (!gi) return;
    // the em square centred in r (the icons are drawn on it, 0..1 em above the baseline)
    const std::vector<Shaped> v = {{FACE_ICONS, gi, 0, em, em}};
    draw_run(v, 0, 1, r.x + (r.w - em) / 2, r.y + (r.h - em) / 2 + em, c, s_clip);
}

void image(const Picture& p, Rc r, float radius) {
    if (p.w <= 0 || p.h <= 0 || p.rgba.size() < (size_t)p.w * p.h) return;
    const float s = s_cv.scale, x0 = r.x * s, y0 = r.y * s, x1 = (r.x + r.w) * s, y1 = (r.y + r.h) * s, rad = radius * s;
    const int ix0 = std::max(s_clip.x0, (int)std::floor(x0)), ix1 = std::min(s_clip.x1, (int)std::ceil(x1));
    const int iy0 = std::max(s_clip.y0, (int)std::floor(y0)), iy1 = std::min(s_clip.y1, (int)std::ceil(y1));
    for (int y = iy0; y < iy1; y++) {
        const float py = y + 0.5f;
        const int sy = std::clamp((int)((py - y0) / (y1 - y0) * p.h), 0, p.h - 1);
        uint32_t* row = s_cv.px + (size_t)y * s_cv.w;
        for (int x = ix0; x < ix1; x++) {
            const float px = x + 0.5f;
            float cov = 1;
            if (rad > 0) { // outside the rounded corners: none, with an anti-aliased edge
                const float dx = std::max({x0 + rad - px, px - (x1 - rad), 0.0f}), dy = std::max({y0 + rad - py, py - (y1 - rad), 0.0f});
                cov = std::clamp(rad - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f);
            }
            const int sx = std::clamp((int)((px - x0) / (x1 - x0) * p.w), 0, p.w - 1);
            const u32 c = p.rgba[(size_t)sy * p.w + sx];
            const u32 argb = (c & 0xFF00FF00u) | (c & 255) << 16 | (c >> 16 & 255);
            blend(row[x], argb, (int)((c >> 24) * cov + 0.5f));
        }
    }
}

float text_width(const std::wstring& s, Font f) { return run_width(shape(s, f)); }

float text_height(const std::wstring& s, Font f, float width) { return wrap_lines(s, f, width).size() * kSpec[f].size * kLine; }

void push_clip(Rc r) {
    s_clips.push_back(s_clip);
    s_clip = intersect(s_clip, snap_rect(r));
}

void pop_clip() {
    if (s_clips.empty()) return;
    s_clip = s_clips.back();
    s_clips.pop_back();
}
} // namespace ui
