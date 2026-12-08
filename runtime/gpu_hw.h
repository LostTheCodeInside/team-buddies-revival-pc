// gpu_hw.h - what the hardware renderers share (Direct3D 11: gpu_d3d11.cpp, SDL GPU: sdl/gpu_sdlgpu.cpp): the
// vertex and constant layouts of gpu.hlsl, batching of PS1 primitives, the CPU copy of VRAM, dirty tiles and the
// HD letter atlas's layout. A backend supplies the render targets and the drawing.
#pragma once
#include "psx.h"
#include "ai_upscale.h"
#include "texpack.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

const int HW_SHARP = 0x100; // renderer-only primitive flag: never texture-filtered

struct HwVertex {
    float x, y;
    u32 color;
    float u, v;
    u32 a0, a1;
    u32 box; // texels the primitive uses: u0 | v0 << 8 | u1 << 16 | v1 << 24 (filters stay inside)
    u32 xc;  // xBR cache: the primitive's cell in the atlas, x | y << 14 (flag 128)
    float w = 1.f; // perspective (PGXP): the vertex shader multiplies the position by it
};
static_assert(sizeof(HwVertex) == 40, "the vertex layouts of gpu_sdlgpu.cpp and gpu_d3d11.cpp");

struct DrawCB {
    s32 pass_mode;
    float src_factor;
    s32 scale;
    s32 true_color;
    float rect[4];
    float fill[4];
    s32 filter;
    s32 samples;
    s32 copy_off[2];
};

struct HwRect { int x0, y0, x1, y1; }; // render target pixels, x1 / y1 exclusive

void write_png(const std::string& path, const u8* rgba, int w, int h, int pitch); // platform_common.cpp

static inline u32 rgb555_to_rgba(u16 p) {
    u32 r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
    auto e = [](u32 c) { return (c * 255 + 15) / 31; };
    return e(r) | (e(g) << 8) | (e(b) << 16) | ((p & 0x8000) ? 0xFF000000u : 0);
}
static inline u16 rgba_to_555(u32 c) {
    auto q = [](u32 v) { return (v * 31 + 127) / 255; };
    return (u16)(q(c & 0xFF) | (q((c >> 8) & 0xFF) << 5) | (q((c >> 16) & 0xFF) << 10) | ((c >> 24) > 127 ? 0x8000 : 0));
}

struct HwRenderer : Renderer {
    u16* shadow;
    int S = 1;
    int MS = 1;                    // samples per pixel of the render target (MSAA / SSAA)
    int want_ms = 1;               // what the setting asked for when it was made (the GPU may give fewer)
    int want_s = 1;                // the same for S (Direct3D 11 may make it smaller: video memory)
    // HD letters (hd_text.cpp): reconstructions packed in rows of equal height, uploaded when first drawn. The
    // atlas is GLYPH_ATLAS wide and starts GLYPH_FIRST high (the game's menus fill about a quarter of the
    // square); it doubles in height, letters kept where they are, before a new row comes within GLYPH_EDGE of
    // its bottom, so the mip levels a letter is drawn from see the same empty texels below it as in the square
    static const int GLYPH_ATLAS = 4096, GLYPH_FIRST = 1024, GLYPH_EDGE = 64;
    static_assert(HD_TEXT_K == 12 && HD_TEXT_PAD == 1, "gpu.hlsl's HD_K and HD_PAD");
    static const int GLYPH_SRC_W = 64, GLYPH_SRC_H = 32;
    static_assert(HD_TEXT_MAX_W + 2 * HD_TEXT_PAD + 4 <= GLYPH_SRC_W && HD_TEXT_MAX_H + 2 * HD_TEXT_PAD + 4 <= GLYPH_SRC_H,
                  "hd_text_source's grid fits glyph_src");
    bool glyph_ok = false;                       // the backend made the atlas
    std::vector<u32> glyph_cell;                 // per glyph id: x | y << 16, ~0u = not in the atlas
    struct Shelf { int y, h, x; };
    std::vector<Shelf> glyph_shelves;
    int glyph_top = 0;
    int glyph_h = 0;                             // the atlas's height now (the backend sets it)
    int glyph_most = GLYPH_ATLAS;                // the most it may grow to (less once glyph_grow failed)
    bool glyph_mips = false;                     // top level changed since the mip chain was made
    int copy_off[2] = {0, 0};      // for the next constants (ps_copy / ps_copy_ms)
    std::vector<HwVertex> batch;
    int batch_kind = -1;          // 0 opaque, 1 blended, 2 two-pass
    int batch_mode = 0;
    bool batch_rep = false;       // the batch's primitives show texture pictures (texpack.h): drawn through their cells
    HwRect batch_scissor = {};
    bool dirty[16][32] = {};       // 32x32 tiles needing a copy to the sampling texture
    bool any_dirty = false;
    std::vector<u32> frame24;
    // frame interpolation: in-between frames are drawn into a target covering only the displayed buffer; the
    // viewport is shifted so primitives keep their VRAM coordinates
    bool redirect = false;          // drawing an in-between frame
    int tox = 0, toy = 0;           // that target's origin in render-target pixels

    explicit HwRenderer(u16* v) : shadow(v) {}

    // ------------------------------------------------------------ the backend
    virtual void create_targets(int scale, int samples) = 0; // sets S, MS, want_s, want_ms
    virtual void sync_copy() = 0;                    // dirty tiles of the render target into the copy textures read from
    virtual void glyph_clear() = 0;                  // the atlas emptied
    virtual bool glyph_grow(int h) = 0;              // the atlas made h high, its top level kept; sets glyph_h
    virtual void glyph_draw(const HdGlyph& g, int x, int y, int w, int h) = 0; // letter g reconstructed into a cell
    virtual void upload_pixels(int x, int y, int w, int h, const u32* rgba) = 0; // native pixels into the render target
    virtual void fill_rect(int x, int y, int w, int h, const float* col) = 0;
    virtual void copy_rect(int sx, int sy, int dx, int dy, int w, int h) = 0; // within the render target, no wrapping
    virtual void download(int x, int y, int w, int h) = 0; // the render target, downsampled, into shadow
    virtual void show_vram(const DisplayInfo& d) = 0;      // present() of a 15-bit display
    virtual bool xc_create(int side) { (void)side; return false; } // the xBR cache's atlas (0: released); false = none
    virtual void xc_upload(int x, int y, int w, int h, const u32* rgba) = 0; // pixels into that atlas (an AI picture)

    // the resolution or the sample count changed since the targets were made
    bool targets_stale() const {
        return want_s != render_scale() || want_ms != aa_samples(g_settings.anti_aliasing);
    }

    DrawCB make_cb(int pass, float factor, const float* rect = nullptr, const float* fillc = nullptr) const {
        DrawCB c = {};
        c.pass_mode = pass;
        c.src_factor = factor;
        c.scale = S;
        c.true_color = g_settings.true_color ? 1 : 0;
        // 1 bilinear, 2 xBR (ai too: its pictures are shown through the xBR cache's cells)
        c.filter = g_settings.texture_filter == TEX_AI || batch_rep ? (int)TEX_XBR : std::clamp(g_settings.texture_filter, 0, (int)TEX_XBR);
        c.samples = MS;
        c.copy_off[0] = copy_off[0];
        c.copy_off[1] = copy_off[1];
        if (rect) memcpy(c.rect, rect, sizeof c.rect);
        if (fillc) memcpy(c.fill, fillc, sizeof c.fill);
        return c;
    }

    // ------------------------------------------------------------ dirty tracking
    void mark_dirty(int x0, int y0, int x1, int y1) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(1023, x1); y1 = std::min(511, y1);
        if (x0 > x1 || y0 > y1) return;
        for (int ty = y0 >> 5; ty <= (y1 >> 5); ty++)
            for (int tx = x0 >> 5; tx <= (x1 >> 5); tx++) dirty[ty][tx] = true;
        any_dirty = true;
        if (xc_side) { // the xBR cache's cells drawn from here are out of date
            xc_serial++;
            for (int ry = y0 >> 3; ry <= (y1 >> 3); ry++)
                for (int tx = x0 >> 5; tx <= (x1 >> 5); tx++) xc_written[ry][tx] = xc_serial;
        }
    }
    bool region_dirty(int x0, int y0, int w, int h) {
        if (!any_dirty) return false;
        for (int ty = y0 >> 5; ty <= ((y0 + h - 1) >> 5); ty++)
            for (int tx = x0 >> 5; tx <= ((x0 + w - 1) >> 5); tx++)
                if (dirty[ty & 15][tx & 31]) return true;
        return false;
    }

    // ------------------------------------------------------------ HD letter atlas
    void glyph_reset() {
        glyph_clear();
        glyph_cell.assign(glyph_cell.size(), ~0u);
        glyph_shelves.clear();
        glyph_top = 0;
        glyph_mips = true;
    }

    bool glyph_alloc(int w, int h, int& x, int& y) {
        const int gap = 8; // between cells, so a letter's coarse mip levels stay clear of the next
        for (Shelf& s : glyph_shelves)
            if (s.h == h && s.x + w <= GLYPH_ATLAS) { x = s.x; y = s.y; s.x += w + gap; return true; }
        if (w > GLYPH_ATLAS) return false;
        while (glyph_h < glyph_most && glyph_top + h + GLYPH_EDGE > glyph_h) { // grow it first
            flush(); // the letters batched so far, from the atlas as it was
            if (!glyph_grow(std::min(glyph_h * 2, glyph_most))) glyph_most = glyph_h;
        }
        if (glyph_top + h + (glyph_h < GLYPH_ATLAS ? GLYPH_EDGE : 0) > glyph_h) return false;
        glyph_shelves.push_back({glyph_top, h, w + gap});
        x = 0;
        y = glyph_top;
        glyph_top += h + gap;
        return true;
    }

    // a letter's cell in the atlas (its reconstruction is uploaded the first time) and its rim / letter
    // palette entries (+ a gradient letter's fill: first entry, entries after it, bit 16); false = the game's sprite
    bool glyph_place(int id, u32& cell, u32& lohi) {
        const HdGlyph* g = hd_text_glyph(id);
        if (!g || !glyph_ok) return false;
        if ((size_t)id >= glyph_cell.size()) glyph_cell.resize(id + 1, ~0u);
        if (glyph_cell[id] == ~0u) {
            const int gw = g->vw ? g->vw : g->w, gh = g->vw ? g->vh : g->h; // font = volter: the glyph's own sprite
            const int w = (gw + 2 * HD_TEXT_PAD) * HD_TEXT_K, h = (gh + 2 * HD_TEXT_PAD) * HD_TEXT_K;
            int x, y;
            if (!glyph_alloc(w, h, x, y)) { // full: start over (primitives already batched read the old cells)
                flush();
                glyph_reset();
                if (!glyph_alloc(w, h, x, y)) return false;
            }
            glyph_draw(*g, x, y, w, h);
            glyph_cell[id] = (u32)x | (u32)y << 16;
            glyph_mips = true;
            if (g_settings.log_level >= 2) plog("hd text: letter %d (%dx%d texels) at %d,%d\n", id, g->w, g->h, x, y);
        }
        cell = glyph_cell[id];
        lohi = g->lo | g->hi << 4 | (g->fill ? (u32)g->f0 << 8 | (u32)(g->f1 - g->f0) << 12 | 1u << 16 : 0u);
        return true;
    }

    // ------------------------------------------------------------ xBR cache
    // xBR (texture_filtering = xbr) redraws pixel art per pixel, every frame. The cache draws a primitive's texels
    // (texture page, CLUT, texture window and the box of texels it uses: the inputs of ps_main's xBR) once at the
    // internal resolution into a cell of an atlas, and ps_main samples that cell instead. A cell stays valid while
    // nothing writes to its texels or its CLUT (write serials per 32x8 VRAM pixels, bumped by mark_dirty, which
    // every draw, upload, fill and copy goes through); texels that keep changing are drawn per pixel instead of
    // into a cell every frame. Size: xbr_cache_mb; when full, cells unused for two frames are taken over. A texture
    // pack could later fill cells from its own pictures, found by a hash of the same texels, instead of drawing.
    struct XcKey {
        u32 page, win, box; // texpage's page and depth bits | clut << 16, texture window, box
        bool operator==(const XcKey& o) const { return page == o.page && win == o.win && box == o.box; }
    };
    struct XcHash {
        size_t operator()(const XcKey& k) const {
            const u64 h = (k.page * 0x9E3779B97F4A7C15ull) ^ (k.win * 0xC2B2AE3D27D4EB4Full) ^ (k.box * 0x165667B19E3779F9ull);
            return (size_t)(h ^ (h >> 31));
        }
    };
    struct XcEntry {
        XcKey key;
        u32 cell;    // x | y << 14 in the atlas
        u32 serial;  // xc_serial when it was drawn
        u32 seen;    // the newest write to its texels seen so far
        u32 checked; // xc_serial when last found valid
        int used;    // xc_frame of the last primitive that used it
        int changed; // xc_frame its texels were last seen written to
        int since;   // xc_frame the cell was last drawn (15-bit: its texels last taken)
        int ai;      // texture_filtering = ai: AI_* below
        u64 ai_hash; // its picture's (ai_up::hash)
        const texpack::Image* rep; // a texture picture for its texels (texpack.h), shown in the cell; nullptr none
        u32 rbox;    // the square of texels that picture covers
        bool rep_up; // the picture is in the cell
    };
    struct XcBucket { std::vector<int> cells; size_t hand = 0; int full = -1; }; // cells of one size; full: frame none was free
    struct XcShelf { int y, h, x; };
    std::unordered_map<XcKey, int, XcHash> xc_map;
    std::vector<XcEntry> xc_entries;
    std::unordered_map<u32, XcBucket> xc_buckets; // per cell size: width | height << 16 (powers of two, 16 and up)
    std::vector<XcShelf> xc_shelves;
    int xc_top = 0;
    u32 xc_written[64][32] = {}; // per 32x8 VRAM pixels: xc_serial of the last write
    u32 xc_serial = 1;
    u32 xc_pre = 1;              // xc_serial before the current primitive's own write (prepare)
    int xc_frame = 0;
    int xc_side = 0;             // the atlas: side in pixels, 0 = none
    int xc_scale = 0;            // the internal resolution its cells were drawn at
    int xc_mb = -1;              // the setting it was made for
    long long xc_budget = 0;     // pixels it may still draw this frame
    int xc_starved = -1;         // last frame a primitive found no cell
    int xc_cleared = 0;          // frame it was last emptied
    std::vector<HwVertex> xc_bakes; // cells to draw at the next flush, before the batch that uses them
    struct { long long hit, miss, baked, px, reused; } xc_n = {};

    static int xc_pow2(int n) { int p = 16; while (p < n) p <<= 1; return p; }

    void xc_clear() {
        tp_none.clear();
        xc_map.clear();
        xc_entries.clear();
        xc_buckets.clear();
        xc_shelves.clear();
        xc_bakes.clear();
        xc_top = 0;
        xc_cleared = xc_frame;
    }

    // the atlas for xbr_cache_mb = mb at the current internal resolution (made, kept, remade or released), emptied
    void xc_setup(int mb) {
        int side = 0;
        if (mb >= 4) {
            side = 1024;
            while (side < 16384 && 4.0 * (2 * side) * (2 * side) <= mb * 1048576.0) side *= 2;
        }
        // texture_filtering = ai: the default 4096 at least (a screen of pictures up to 256x256 texels at 8x)
        if (side && g_settings.texture_filter == TEX_AI) side = std::max(side, 4096);
        flush(); // primitives batched with cells of the old atlas
        xc_clear();
        if (side != xc_side) {
            xc_side = xc_create(side) ? side : 0;
            if (side) plog(xc_side ? "xbr cache: %dx%d atlas, %d MB\n" : "xbr cache: no %dx%d atlas (%d MB), xBR runs per pixel\n",
                           side, side, side / 1024 * (side / 1024) * 4);
        }
        xc_mb = mb;
        xc_scale = S;
        xc_budget = 512LL * 512 * S * S;
    }

    bool xc_shelf(int w, int h, int& x, int& y) {
        for (XcShelf& s : xc_shelves)
            if (s.h == h && s.x + w <= xc_side) { x = s.x; y = s.y; s.x += w; return true; }
        if (xc_top + h > xc_side) return false;
        xc_shelves.push_back({xc_top, h, w});
        x = 0;
        y = xc_top;
        xc_top += h;
        return true;
    }

    // the newest write to what a cell is drawn from: its box of texels in the page (any of the page's when a
    // texture window bends the coordinates) and its CLUT row (15-bit: one texel per VRAM pixel, no CLUT)
    u32 xc_source(const XcKey& k) const {
        const u32 tp = k.page & 0xFFFF, clut = k.page >> 16;
        const int depth = (tp >> 7) & 3, tpx = (tp & 15) * 64, tpy = ((tp >> 4) & 1) * 256, sh = depth == 0 ? 2 : depth == 1 ? 1 : 0;
        int u0 = k.box & 255, v0 = (k.box >> 8) & 255, u1 = (k.box >> 16) & 255, v1 = k.box >> 24;
        if (k.win & 0x3FF) { u0 = v0 = 0; u1 = v1 = 255; }
        u32 m = 0;
        for (int ry = (tpy + v0) >> 3; ry <= ((tpy + v1) >> 3); ry++)
            for (int tx = (tpx + (u0 >> sh)) >> 5; tx <= ((tpx + (u1 >> sh)) >> 5); tx++) m = std::max(m, xc_written[ry][tx & 31]);
        if (depth >= 2) return m;
        const int cx = (clut & 63) * 16, cy = (clut >> 6) & 511;
        for (int tx = cx >> 5; tx <= ((cx + (depth == 0 ? 15 : 255)) >> 5); tx++) m = std::max(m, xc_written[cy >> 3][tx & 31]);
        return m;
    }

    // a cell of pw x ph pixels for k: a new one, else one of the same size unused in the last two frames; -1 = none
    int xc_place(const XcKey& k, int pw, int ph) {
        const u32 size = (u32)xc_pow2(pw) | (u32)xc_pow2(ph) << 16;
        XcBucket& b = xc_buckets[size];
        int x, y, idx = -1;
        if (xc_shelf((int)(size & 0xFFFF), (int)(size >> 16), x, y)) {
            idx = (int)xc_entries.size();
            xc_entries.push_back({});
            xc_entries[idx].cell = (u32)x | (u32)y << 14;
            b.cells.push_back(idx);
        } else if (b.full != xc_frame) {
            for (size_t n = 0; n < b.cells.size() && idx < 0; n++) { // clock: the oldest come round first
                const int c = b.cells[b.hand];
                b.hand = (b.hand + 1) % b.cells.size();
                if (xc_entries[c].used < xc_frame - 1) idx = c;
            }
            if (idx < 0) b.full = xc_frame;
            else { xc_map.erase(xc_entries[idx].key); xc_n.reused++; }
        }
        if (idx < 0) { xc_starved = xc_frame; return -1; }
        XcEntry& e = xc_entries[idx];
        e.key = k;
        e.serial = e.checked = 0;
        e.seen = xc_source(k);
        e.changed = -1000;
        e.rep = nullptr;
        e.rep_up = false;
        xc_map[k] = idx;
        return idx;
    }

    // xBR runs on this primitive (ps_main's mode 2): textured, 4 / 8-bit, not a replaced button prompt. With
    // texture_filtering = ai also 15-bit rectangles (pictures): their cells only ever show an AI picture
    bool xc_wanted(int flags, const GpuDrawState& st, bool rect) const {
        const int f = g_settings.texture_filter;
        if (!(flags & PF_TEXTURED) || (st.icon >= 0 && st.icon_w && st.icon_h)) return false;
        if (texpack::active() && !(st.tex_mask_x | st.tex_mask_y)) return true;   // texture pictures: any depth
        if (f != TEX_XBR && f != TEX_AI) return false;
        return ((st.texpage >> 7) & 3) < 2 || (f == TEX_AI && rect);
    }

    // the cell for this primitive's texels (drawn at the next flush when new or out of date); false: xBR runs per
    // pixel (cache off, too big, no room, texels that keep changing, this frame's drawing spent). rect: a rectangle
    // (sprite); texture_filtering = ai redraws every cell's texels (xc_ai), rectangles and polygons; 15-bit ones (only
    // rectangles) get a cell only once their AI picture is in
    bool xc_cell(const GpuDrawState& st, u32 box, u32& cell, bool rect) {
        xc_rep = false;
        if (xc_mb != g_settings.xbr_cache_mb || xc_scale != S) xc_setup(g_settings.xbr_cache_mb);
        if (!xc_side) return false;
        const bool filt = g_settings.texture_filter == TEX_XBR || g_settings.texture_filter == TEX_AI;
        const int pw = ((int)((box >> 16) & 255) - (int)(box & 255) + 1) * S, ph = ((int)(box >> 24) - (int)((box >> 8) & 255) + 1) * S;
        // too big: over a quarter of the atlas side; a rectangle texture_filtering = ai redraws (a picture, at most
        // 256x256 texels) up to the whole side, so it still gets its cell (and its AI picture) at scales 6-8
        const bool ai = g_settings.texture_filter == TEX_AI;
        const int most = ai && rect ? xc_side : xc_side / 4;
        if (pw <= 0 || ph <= 0 || pw > most || ph > most) { xc_n.miss++; return false; }
        const u32 win = st.tex_mask_x | (st.tex_mask_y << 5) | (st.tex_off_x << 10) | (st.tex_off_y << 15);
        const XcKey k = {((u32)st.texpage & 0x19F) | (u32)st.clut << 16, win, box};
        const bool deep = ((st.texpage >> 7) & 3) >= 2; // 15-bit: never drawn by xBR
        const long long px = deep ? 0 : (long long)pw * ph; // what drawing the cell costs
        int idx;
        auto it = xc_map.find(k);
        if (it != xc_map.end()) {
            idx = it->second;
            XcEntry& e = xc_entries[idx];
            e.used = xc_frame;
            bool valid = e.checked == xc_serial; // nothing written since
            if (!valid) {
                const u32 m = xc_source(k);
                if (m <= e.serial) { e.checked = xc_serial; valid = true; }
                else if (m != e.seen) { e.seen = m; e.changed = xc_frame; }
            }
            if (valid) {
                xc_n.hit++;
                xc_rep = e.rep != nullptr;
                if (e.rep) { if (!e.rep_up) tp_upload(e, box, pw, ph); cell = e.cell; return true; }
                if (!filt) return false;   // here for its picture only, and it has none
                if (ai) xc_ai(e, st, box);
                if (deep && e.ai != AI_SHOWN) return false;
                cell = e.cell;
                return true;
            }
            // written to: drawn again once it has held still for two frames
            if (xc_frame - e.changed < 2 || px > xc_budget) { xc_n.miss++; return false; }
        } else {
            // without xBR / ai the cache is there for texture pictures only: none, no cell (asked again when its
            // texels change)
            if (!filt) {
                auto no = tp_none.find(k);
                if (no != tp_none.end() && xc_source(k) <= no->second) return false;
            }
            u32 rb = 0;
            const texpack::Image* pic = texpack::active() ? tp_find(st, box, rb) : nullptr;
            if (!filt && !pic) { tp_none[k] = xc_pre; return false; }
            if (px > xc_budget || (idx = xc_place(k, pw, ph)) < 0) { xc_n.miss++; return false; }
            xc_entries[idx].rep = pic;
            xc_entries[idx].rbox = rb;
            xc_entries[idx].rep_up = false;
            tp_found = true;
        }
        XcEntry& e = xc_entries[idx];
        // drawn from copy as it was before this primitive's own write (a primitive drawing onto its own texels
        // makes the cell out of date at once, as it should)
        e.serial = e.checked = xc_pre;
        e.used = xc_frame;
        e.since = xc_frame;
        e.ai = AI_NEW;
        if (!tp_found) { // texels written to since: their picture again
            e.rep = texpack::active() ? tp_find(st, box, e.rbox) : nullptr;
            e.rep_up = false;
        }
        tp_found = false;
        xc_rep = e.rep != nullptr;
        if (e.rep) {
            tp_upload(e, box, pw, ph);
            cell = e.cell;
            return true;
        }
        if (!filt) return false;
        if (!deep) {
            xc_budget -= px;
            xc_n.baked++;
            xc_n.px += px;
            // the cell: pw x ph atlas pixels showing texels u0..u1 x v0..v1 (pixel centres at texel + (i + 0.5) / S)
            const float x0 = (float)(e.cell & 0x3FFF), y0 = (float)(e.cell >> 14);
            const float u0 = (float)(box & 255), v0 = (float)((box >> 8) & 255);
            const float u1 = (float)((box >> 16) & 255) + 1.0f, v1 = (float)(box >> 24) + 1.0f;
            HwVertex q[4];
            for (int c = 0; c < 4; c++) {
                q[c] = HwVertex{};
                q[c].x = x0 + ((c & 1) ? (float)pw : 0.0f);
                q[c].y = y0 + ((c & 2) ? (float)ph : 0.0f);
                q[c].color = 0xFFFFFFFFu;
                q[c].u = (c & 1) ? u1 : u0;
                q[c].v = (c & 2) ? v1 : v0;
                q[c].a0 = k.page;
                q[c].a1 = win | (1u << 20);
                q[c].box = box;
            }
            xc_bakes.insert(xc_bakes.end(), {q[0], q[1], q[2], q[1], q[3], q[2]});
        }
        if (ai) xc_ai(e, st, box);
        if (deep && e.ai != AI_SHOWN) return false;
        cell = e.cell;
        return true;
    }

    // ------------------------------------------------------------ texture pictures (texpack.h)
    // A primitive's texels are found by the hash of a square: the 64 x 64 texels of its page that hold its box, or
    // the box when it crosses one (then a picture covers that box alone). Without xBR / ai the cache gets cells for
    // primitives that have a picture only; tp_none remembers the keys that have none (until their texels change).
    std::unordered_map<XcKey, u32, XcHash> tp_none;
    bool xc_rep = false;    // the last xc_cell's cell holds a texture picture
    bool tp_found = false;  // xc_cell: the new entry's picture is looked up already
    u32 tp_gen = 0;         // texpack::generation() the cells were made with

    static u32 tp_region(u32 box) {
        const u32 u0 = box & 255, v0 = (box >> 8) & 255, u1 = (box >> 16) & 255, v1 = box >> 24;
        if ((u0 >> 6) != (u1 >> 6) || (v0 >> 6) != (v1 >> 6)) return box;
        const u32 ru = u0 & ~63u, rv = v0 & ~63u;
        return ru | rv << 8 | (ru + 63) << 16 | (rv + 63) << 24;
    }

    // the picture for the box's square (rbox), nullptr none; with TB_TEXTURE_DUMP the square is written out
    const texpack::Image* tp_find(const GpuDrawState& st, u32 box, u32& rbox) {
        rbox = tp_region(box);
        if (!ai_texels(st, rbox)) return nullptr;
        const int w = (int)((rbox >> 16) & 255) - (int)(rbox & 255) + 1, h = (int)(rbox >> 24) - (int)((rbox >> 8) & 255) + 1;
        const int P = ai_up::PAD, W = w + 2 * P;
        const u64 hash = ai_up::hash(ai_px.data(), W, h + 2 * P);
        if (const texpack::Image* img = texpack::find(hash)) return img;
        std::vector<u32> t((size_t)w * h);
        for (int y = 0; y < h; y++) memcpy(&t[(size_t)y * w], &ai_px[(size_t)(y + P) * W + P], (size_t)w * 4);
        texpack::dump(hash, t.data(), w, h);
        return nullptr;
    }

    // the cell (pw x ph atlas pixels for the box's texels) from e's picture, which covers e.rbox: bilinear,
    // premultiplied as the atlas holds it
    void tp_upload(XcEntry& e, u32 box, int pw, int ph) {
        const texpack::Image& im = *e.rep;
        const float ru = (float)(e.rbox & 255), rv = (float)((e.rbox >> 8) & 255);
        const float rw = (float)(((e.rbox >> 16) & 255) - (e.rbox & 255) + 1), rh = (float)((e.rbox >> 24) - ((e.rbox >> 8) & 255) + 1);
        const float sx = im.w / rw, sy = im.h / rh;   // picture pixels per texel
        const float u0 = (float)(box & 255) - ru, v0 = (float)((box >> 8) & 255) - rv;
        std::vector<u32> px((size_t)pw * ph);
        auto at = [&](int x, int y) { return im.rgba[(size_t)std::clamp(y, 0, im.h - 1) * im.w + std::clamp(x, 0, im.w - 1)]; };
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                const float fx = (u0 + (x + 0.5f) / S) * sx - 0.5f, fy = (v0 + (y + 0.5f) / S) * sy - 0.5f;
                const int ix = (int)std::floor(fx), iy = (int)std::floor(fy);
                const float ax = fx - ix, ay = fy - iy;
                float c[4] = {0, 0, 0, 0};
                for (int k = 0; k < 4; k++) {
                    const u32 p = at(ix + (k & 1), iy + (k >> 1));
                    const float wgt = ((k & 1) ? ax : 1 - ax) * ((k >> 1) ? ay : 1 - ay), a = (p >> 24) / 255.0f * wgt;
                    c[0] += (p & 255) * a; c[1] += ((p >> 8) & 255) * a; c[2] += ((p >> 16) & 255) * a; c[3] += a;
                }
                const u32 a = (u32)std::lround(std::min(1.0f, c[3]) * 255.0f);
                // a picture's alpha is either way: the game's texels are opaque or not, never between
                px[(size_t)y * pw + x] = a < 128 ? 0u : (u32)std::lround(std::min(255.0f, c[0] / c[3])) |
                                                       (u32)std::lround(std::min(255.0f, c[1] / c[3])) << 8 |
                                                       (u32)std::lround(std::min(255.0f, c[2] / c[3])) << 16 | 0xFF000000u;
            }
        flush(); // what was batched before comes first
        xc_upload((int)(e.cell & 0x3FFF), (int)(e.cell >> 14), pw, ph, px.data());
        e.rep_up = true;
    }

    // ------------------------------------------------------------ texture_filtering = ai (ai_upscale.cpp)
    // A rectangle's texels, read from the CPU copy of VRAM (shadow), go to the background thread once they have held
    // still for AI_STABLE frames; when the picture comes back it is uploaded into the primitive's cell, over the xBR
    // drawing. Pictures are found again by a hash of their texels (other places in VRAM, the cache emptied). Not
    // redrawn: texels the GPU drew (shadow does not have them: ai_gpu), texture windows, pictures over 256x256 texels.
    // A picture is padded with its own edge repeated: a polygon's texels wrapped around brought the far edge's colour
    // into the near edge (ground tiles are cut along their diagonal, cliff on one side, grass on the other).
    enum { AI_NEW, AI_HASHED, AI_ASKED, AI_SHOWN, AI_NO };
    // why a picture is not redrawn (log_level 2): S < 2, texture window, too big, texels / CLUT drawn by the GPU,
    // all transparent, no picture (the AI failed or it came back in another size)
    enum { NO_SCALE, NO_WINDOW, NO_BIG, NO_GPU, NO_CLUT, NO_EMPTY, NO_FAILED, NO_COUNT };
    long long ai_no[NO_COUNT] = {};
    int ai_why = NO_EMPTY; // set by ai_texels when it returns false
    static const int AI_STABLE = 10;
    u8 ai_gpu[64][32] = {};  // per 32x8 VRAM pixels: drawn by the GPU since the CPU last wrote all of it
    std::vector<u32> ai_px;  // a picture's texels; an AI picture at S
    bool ai_on = false;      // texture_filtering was ai last frame

    // x0..x1 x y0..y1 (inclusive) drawn by the GPU, or written by the CPU (only whole blocks count as written)
    void ai_mark(int x0, int y0, int x1, int y1, bool gpu) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(1023, x1); y1 = std::min(511, y1);
        for (int ry = y0 >> 3; ry <= (y1 >> 3) && x0 <= x1; ry++)
            for (int tx = x0 >> 5; tx <= (x1 >> 5); tx++)
                if (gpu) ai_gpu[ry][tx] = 1;
                else if (x0 <= tx * 32 && x1 >= tx * 32 + 31 && y0 <= ry * 8 && y1 >= ry * 8 + 7) ai_gpu[ry][tx] = 0;
    }
    bool ai_drawn(int x0, int y0, int x1, int y1) const { // x may run past 1023 (wraps)
        for (int ry = std::max(0, y0) >> 3; ry <= (std::min(511, y1) >> 3); ry++)
            for (int tx = x0 >> 5; tx <= (x1 >> 5); tx++)
                if (ai_gpu[ry][tx & 31]) return true;
        return false;
    }

    // the box's texels with ai_up::PAD around (its edge repeated) into ai_px, straight RGBA (0 = transparent);
    // false: not redrawn
    bool ai_texels(const GpuDrawState& st, u32 box) {
        const int u0 = box & 255, v0 = (box >> 8) & 255, w = (int)((box >> 16) & 255) - u0 + 1, h = (int)(box >> 24) - v0 + 1;
        const int depth = std::min(2, (st.texpage >> 7) & 3), sh = depth == 0 ? 2 : depth == 1 ? 1 : 0;
        const int tpx = (st.texpage & 15) * 64, tpy = ((st.texpage >> 4) & 1) * 256;
        const int cx = (st.clut & 63) * 16, cy = (st.clut >> 6) & 511;
        const int P = ai_up::PAD, W = w + 2 * P, H = h + 2 * P;
        if (st.tex_mask_x | st.tex_mask_y) { ai_why = NO_WINDOW; return false; }
        if (w * h > ai_up::MAX_TEXELS) { ai_why = NO_BIG; return false; }
        const bool gpu = ai_drawn(tpx + (u0 >> sh), tpy + v0, tpx + ((u0 + w - 1) >> sh), tpy + v0 + h - 1);
        if (gpu) { ai_why = NO_GPU; return false; }
        if (depth < 2 && ai_drawn(cx, cy, cx + (depth == 0 ? 15 : 255), cy)) { ai_why = NO_CLUT; return false; }
        ai_px.resize((size_t)W * H);
        bool any = false;
        for (int y = 0; y < H; y++) {
            const u16* row = shadow + ((tpy + v0 + std::clamp(y - P, 0, h - 1)) & 511) * 1024;
            for (int x = 0; x < W; x++) {
                const int u = u0 + std::clamp(x - P, 0, w - 1);
                u16 p;
                if (depth == 0) p = shadow[cy * 1024 + ((cx + ((row[(tpx + (u >> 2)) & 1023] >> ((u & 3) * 4)) & 15)) & 1023)];
                else if (depth == 1) p = shadow[cy * 1024 + ((cx + ((row[(tpx + (u >> 1)) & 1023] >> ((u & 1) * 8)) & 255)) & 1023)];
                else p = row[(tpx + u) & 1023];
                ai_px[(size_t)y * W + x] = p ? rgb555_to_rgba(p) | 0xFF000000u : 0u;
                any |= p != 0;
            }
        }
        ai_why = NO_EMPTY;
        return any;
    }

    // e's picture: its hash taken, asked for once still, uploaded when done
    void xc_ai(XcEntry& e, const GpuDrawState& st, u32 box) {
        if (e.ai == AI_SHOWN || e.ai == AI_NO) return;
        const int w = (int)((box >> 16) & 255) - (int)(box & 255) + 1, h = (int)(box >> 24) - (int)((box >> 8) & 255) + 1;
        const int W = w + 2 * ai_up::PAD, H = h + 2 * ai_up::PAD;
        bool have = false; // ai_px holds its texels
        if (e.ai == AI_NEW) {
            if (S < 2) { e.ai = AI_NO; ai_no[NO_SCALE]++; return; }
            if (!ai_texels(st, box)) { e.ai = AI_NO; ai_no[ai_why]++; return; }
            e.ai_hash = ai_up::hash(ai_px.data(), W, H);
            e.ai = AI_HASHED;
            have = true;
        }
        const ai_up::Result* r = nullptr;
        const int f = ai_up::find(e.ai_hash, r, S);
        if (f < 0) { e.ai = AI_NO; ai_no[NO_FAILED]++; return; }
        if (f == 0 && xc_frame - e.since >= AI_STABLE) { // not asked for yet (or dropped meanwhile)
            if (!have && !ai_texels(st, box)) { e.ai = AI_NO; ai_no[ai_why]++; return; }
            std::vector<u32> px;
            px.swap(ai_px);
            r = ai_up::ask(e.ai_hash, std::move(px), W, H, S);
            e.ai = AI_ASKED;
        }
        if (!r) return;
        if (r->w != w * 4 || r->h != h * 4) { e.ai = AI_NO; ai_no[NO_FAILED]++; return; }
        const u32* px = ai_up::pixels(*r, S, ai_px); // already at S unless the resolution changed since
        flush(); // what was batched before, and the cell's own xBR drawing, come first
        xc_upload((int)(e.cell & 0x3FFF), (int)(e.cell >> 14), w * S, h * S, px);
        e.ai = AI_SHOWN;
    }

    // once per frame: the drawing budget, numbers in the log (log_level 2), emptied when a primitive found no room
    // (cells of earlier scenes in sizes this one does not use), at most every 10 s; released when xBR is off
    void xc_next_frame() {
        const bool ai = g_settings.texture_filter == TEX_AI;
        if (ai != ai_on) { // cells of the other mode (15-bit pictures, AI pictures) go
            if (xc_side) xc_setup(xc_mb); // also its size (ai: 4096 at least)
            if (!ai) ai_up::release();
            ai_on = ai;
        }
        if (ai) ai_up::next_frame(g_settings.log_level);
        if (xc_side && g_settings.texture_filter != TEX_XBR && !ai && !texpack::active()) xc_setup(0);
        xc_frame++;
        xc_budget = 512LL * 512 * S * S;
        if (tp_gen != texpack::generation()) { // other pictures (a custom level picked or left): cells drawn again
            tp_gen = texpack::generation();
            if (xc_side) { flush(); xc_clear(); }
        }
        if (tp_none.size() > 65536) tp_none.clear();
        if (!xc_side) return;
        if (xc_starved == xc_frame - 1 && xc_frame - xc_cleared > 600) {
            flush();
            xc_clear();
        }
        if (g_settings.log_level >= 2 && xc_frame % 600 == 0) {
            plog("xbr cache: %zu cells, %d%% of the atlas; last 600 frames: %lld from cells, %lld per pixel, %lld cells drawn "
                 "(%.1f Mpx), %lld taken over\n", xc_entries.size(), xc_top * 100 / xc_side, xc_n.hit, xc_n.miss, xc_n.baked,
                 xc_n.px / 1e6, xc_n.reused);
            if (ai_on)
                plog("ai: last 600 frames not redrawn: %lld scale, %lld texture window, %lld too big, %lld texels"
                     " drawn by the GPU, %lld CLUT drawn by the GPU, %lld transparent, %lld failed\n", ai_no[NO_SCALE],
                     ai_no[NO_WINDOW], ai_no[NO_BIG], ai_no[NO_GPU], ai_no[NO_CLUT], ai_no[NO_EMPTY], ai_no[NO_FAILED]);
            xc_n = {};
            std::fill(std::begin(ai_no), std::end(ai_no), 0);
        }
    }

    // ------------------------------------------------------------ batching
    void prepare(int flags, const GpuDrawState& st, int kind, int x0, int y0, int x1, int y1) {
        if (targets_stale() && !redirect) rescale();
        // textures read from areas we rendered to need a fresh copy
        if (flags & PF_TEXTURED) {
            int depth = (st.texpage >> 7) & 3;
            int tpx = (st.texpage & 0xF) * 64, tpy = ((st.texpage >> 4) & 1) * 256;
            int tw = depth == 0 ? 64 : depth == 1 ? 128 : 256;
            bool need = region_dirty(tpx, tpy, std::min(tw, 1024 - tpx), 256);
            if (!need && depth < 2) {
                int cx = (st.clut & 0x3F) * 16, cy = (st.clut >> 6) & 0x1FF;
                need = region_dirty(cx, cy, std::min(depth == 0 ? 16 : 256, 1024 - cx), 1);
            }
            if (need) { flush(); sync_copy(); }
        }
        int mode = (st.texpage >> 5) & 3;
        HwRect sc = {st.clip_x1 * S - tox, st.clip_y1 * S - toy, (st.clip_x2 + 1) * S - tox, (st.clip_y2 + 1) * S - toy};
        if (kind != batch_kind || (kind != 0 && mode != batch_mode) || memcmp(&sc, &batch_scissor, sizeof sc) != 0 || batch.size() > 600000) {
            flush();
            batch_kind = kind;
            batch_mode = mode;
            batch_scissor = sc;
        }
        xc_pre = xc_serial; // the xBR cache: this primitive's texels as they were before its own write
        if (!redirect) { // in-between frames never change VRAM
            const int cx0 = std::max<int>(x0, st.clip_x1), cy0 = std::max<int>(y0, st.clip_y1);
            const int cx1 = std::min<int>(x1, st.clip_x2), cy1 = std::min<int>(y1, st.clip_y2);
            mark_dirty(cx0, cy0, cx1, cy1);
            ai_mark(cx0, cy0, cx1, cy1, true);
        }
    }

    static int kind_of(int flags) {
        if (!(flags & PF_SEMI)) return 0;
        return (flags & PF_TEXTURED) ? 2 : 1;
    }

    HwVertex hv(float x, float y, u8 r, u8 g, u8 b, float u, float v, int flags, const GpuDrawState& st, u32 box = 0) {
        HwVertex o;
        o.x = x;
        o.y = y;
        o.color = r | (g << 8) | (b << 16) | 0xFF000000u;
        o.u = u;
        o.v = v;
        o.box = box;
        o.xc = 0;
        o.a0 = (u32)st.texpage | ((u32)st.clut << 16);
        u32 win = st.tex_mask_x | (st.tex_mask_y << 5) | (st.tex_off_x << 10) | (st.tex_off_y << 15);
        u32 f = ((flags & PF_TEXTURED) ? 1 : 0) | ((flags & PF_RAW) ? 2 : 0) | (st.dither ? 4 : 0) | (st.set_mask ? 8 : 0) |
                ((flags & HW_SHARP) ? 32 : 0);
        o.a1 = win | (f << 20);
        if (st.icon >= 0 && (flags & PF_TEXTURED) && st.icon_w && st.icon_h) { // button prompt drawn from the glyph atlas (icons.cpp)
            o.a0 = (u32)st.icon | ((u32)(st.icon_w | (st.icon_h << 8)) << 16);
            o.a1 = win | ((f | 16) << 20);
            o.u -= st.icon_u;
            o.v -= st.icon_v;
        }
        return o;
    }

    static VertexF vf(const Vertex& v) { return VertexF{(float)v.x + v.px, (float)v.y + v.py, v.r, v.g, v.b, v.u, v.v, v.pw}; }

    // widescreen 2D (gpu.cpp): a HUD primitive's x, narrowed about its anchor, on whole pixels of the render target
    float w2x(const GpuDrawState& st, float x) const { return std::round((st.w2c + (x - st.w2c) * st.w2k) * S) / S; }
    float w2y(const GpuDrawState& st, float y) const { return std::round((st.w2cy + (y - st.w2cy) * st.w2ky) * S) / S; }
    static bool w2on(const GpuDrawState& st) { return st.w2k != 1.f || st.w2ky != 1.f; }

    // positions are floats: in-between frames place primitives between pixels
    void tri_f(const VertexF* v, int flags, const GpuDrawState& st) {
        VertexF m[3];
        if (w2on(st)) {
            for (int k = 0; k < 3; k++) { m[k] = v[k]; m[k].x = w2x(st, v[k].x); m[k].y = w2y(st, v[k].y); }
            v = m;
        }
        float fx0 = std::min(v[0].x, std::min(v[1].x, v[2].x)), fx1 = std::max(v[0].x, std::max(v[1].x, v[2].x));
        float fy0 = std::min(v[0].y, std::min(v[1].y, v[2].y)), fy1 = std::max(v[0].y, std::max(v[1].y, v[2].y));
        prepare(flags, st, kind_of(flags), (int)std::floor(fx0), (int)std::floor(fy0), (int)std::ceil(fx1), (int)std::ceil(fy1));
        const u32 box = (u32)std::min(v[0].u, std::min(v[1].u, v[2].u)) | (u32)std::min(v[0].v, std::min(v[1].v, v[2].v)) << 8 |
                        (u32)std::max(v[0].u, std::max(v[1].u, v[2].u)) << 16 | (u32)std::max(v[0].v, std::max(v[1].v, v[2].v)) << 24;
        u32 xc = 0;
        const bool cached = xc_wanted(flags, st, false) && xc_cell(st, box, xc, false);
        if ((cached && xc_rep) != batch_rep) { flush(); batch_rep = cached && xc_rep; }
        for (int k = 0; k < 3; k++) {
            HwVertex o = hv(v[k].x, v[k].y, v[k].r, v[k].g, v[k].b, v[k].u, v[k].v, flags, st, box);
            o.w = v[k].w;
            if (cached) { o.xc = xc; o.a1 |= 128u << 20; }
            batch.push_back(o);
        }
    }

    void triangle(const Vertex* v, int flags, const GpuDrawState& st) override {
        VertexF f[3] = {vf(v[0]), vf(v[1]), vf(v[2])};
        tri_f(f, flags, st);
    }

    void rect_f(float x, float y, s32 w, s32 h, u8 r, u8 g, u8 b, u8 u0, u8 v0, int flags, const GpuDrawState& st, bool fx, bool fy) {
        // edges (narrower for the HUD in widescreen, smaller with hud_scale, never under a pixel)
        float xl = x, xr = x + w, yt = y, yb = y + h;
        if (w2on(st)) {
            xl = w2x(st, x); xr = std::max(w2x(st, x + w), xl + 1.0f / S);
            yt = w2y(st, y); yb = std::max(w2y(st, y + h), yt + 1.0f / S);
        }
        prepare(flags, st, kind_of(flags), (int)std::floor(xl), (int)std::floor(yt), (int)std::ceil(xr) - 1, (int)std::ceil(yb) - 1);
        // texture filtering smears small sprites (the game's letters are 8x8 texels): those stay sharp, while
        // larger 2D art, like the main menu's 192x80 pictures, is smoothed with the 3D textures
        if (w < 32 || h < 32) flags |= HW_SHARP;
        float ul = fx ? u0 + 1.0f : (float)u0, ur = fx ? u0 + 1.0f - w : (float)(u0 + w);
        float vt = fy ? v0 + 1.0f : (float)v0, vb2 = fy ? v0 + 1.0f - h : (float)(v0 + h);
        // the texels it covers, flipped or not (u wraps within the page like the GPU's)
        const u32 bu0 = (u32)(int)std::min(ul, ur) & 255, bv0 = (u32)(int)std::min(vt, vb2) & 255;
        const u32 bu1 = std::min<u32>(255, bu0 + (u32)std::max(w, 1) - 1), bv1 = std::min<u32>(255, bv0 + (u32)std::max(h, 1) - 1);
        const u32 box = bu0 | bv0 << 8 | bu1 << 16 | bv1 << 24;
        u32 cell = 0, lohi = 0;
        const bool hd = st.glyph >= 0 && st.icon < 0 && (flags & PF_TEXTURED) && !fx && !fy && glyph_place(st.glyph, cell, lohi);
        u32 xc = 0;
        const bool cached = !hd && xc_wanted(flags, st, true) && xc_cell(st, box, xc, true);
        if ((cached && xc_rep) != batch_rep) { flush(); batch_rep = cached && xc_rep; }
        auto vert = [&](float px, float py, float u, float v) {
            HwVertex o = hv(px, py, r, g, b, u, v, flags, st, box);
            if (hd) { // HD letter: its atlas cell, rim / letter palette entries, uv from the sprite's corner
                o.box = cell;
                o.a1 = lohi | (o.a1 & 0xFFF00000u) | (64u << 20);
                o.u -= u0;
                o.v -= v0;
            } else if (cached) {
                o.xc = xc;
                o.a1 |= 128u << 20;
            }
            return o;
        };
        HwVertex a = vert(xl, yt, ul, vt);
        HwVertex bq = vert(xr, yt, ur, vt);
        HwVertex c = vert(xl, yb, ul, vb2);
        HwVertex d = vert(xr, yb, ur, vb2);
        batch.push_back(a); batch.push_back(bq); batch.push_back(c);
        batch.push_back(bq); batch.push_back(d); batch.push_back(c);
    }

    void rect(s32 x, s32 y, s32 w, s32 h, u8 r, u8 g, u8 b, u8 u0, u8 v0, int flags, const GpuDrawState& st, bool fx, bool fy) override {
        rect_f((float)x, (float)y, w, h, r, g, b, u0, v0, flags, st, fx, fy);
    }

    void line(const Vertex& a, const Vertex& b, int flags, const GpuDrawState& st) override { line_f(vf(a), vf(b), flags, st); }

    void line_f(const VertexF& a, const VertexF& b, int flags, const GpuDrawState& st) {
        if (w2on(st)) { // widescreen 2D: the ends move, the line stays a pixel wide
            VertexF ma = a, mb = b;
            ma.x = w2x(st, a.x); ma.y = w2y(st, a.y);
            mb.x = w2x(st, b.x); mb.y = w2y(st, b.y);
            GpuDrawState s2 = st;
            s2.w2k = s2.w2ky = 1.f;
            line_f(ma, mb, flags, s2);
            return;
        }
        prepare(flags, st, kind_of(flags), (int)std::floor(std::min(a.x, b.x)), (int)std::floor(std::min(a.y, b.y)),
                (int)std::ceil(std::max(a.x, b.x)), (int)std::ceil(std::max(a.y, b.y)));
        // expand the line into a quad one native pixel wide
        float dx = b.x - a.x, dy = b.y - a.y;
        float ax = a.x + 0.5f, ay = a.y + 0.5f, bx = b.x + 0.5f, by = b.y + 0.5f;
        float len = std::sqrt(dx * dx + dy * dy);
        float nx = 0, ny = 0;
        if (len > 0) { dx /= len; dy /= len; nx = -dy * 0.5f; ny = dx * 0.5f; }
        else { nx = 0.5f; dx = 0.5f; dy = 0; }
        ax -= dx * 0.5f; ay -= dy * 0.5f; bx += dx * 0.5f; by += dy * 0.5f;
        HwVertex p0 = hv(ax + nx, ay + ny, a.r, a.g, a.b, 0, 0, flags, st);
        HwVertex p1 = hv(ax - nx, ay - ny, a.r, a.g, a.b, 0, 0, flags, st);
        HwVertex p2 = hv(bx + nx, by + ny, b.r, b.g, b.b, 0, 0, flags, st);
        HwVertex p3 = hv(bx - nx, by - ny, b.r, b.g, b.b, 0, 0, flags, st);
        batch.push_back(p0); batch.push_back(p1); batch.push_back(p2);
        batch.push_back(p1); batch.push_back(p3); batch.push_back(p2);
    }

    // ------------------------------------------------------------ vram operations
    // split a possibly wrapping VRAM rectangle into up to four pieces
    template <typename F> static void split(int x, int y, int w, int h, F fn) {
        int w0 = std::min(w, 1024 - x), h0 = std::min(h, 512 - y);
        fn(x, y, w0, h0);
        if (w0 < w) fn(0, y, w - w0, h0);
        if (h0 < h) fn(x, 0, w0, h - h0);
        if (w0 < w && h0 < h) fn(0, 0, w - w0, h - h0);
    }

    void upload_rect(int x, int y, int w, int h) {
        std::vector<u32> tmp((size_t)w * h);
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++) tmp[yy * w + xx] = rgb555_to_rgba(shadow[(y + yy) * 1024 + x + xx]);
        upload_pixels(x, y, w, h, tmp.data());
    }

    static void fill_color(u32 c, float* col) {
        col[0] = (c & 0xFF) / 255.0f;
        col[1] = ((c >> 8) & 0xFF) / 255.0f;
        col[2] = ((c >> 16) & 0xFF) / 255.0f;
        col[3] = 0;
        if (!g_settings.true_color) for (int k = 0; k < 3; k++) col[k] = std::floor(col[k] * 255.0f / 8.0f) / 31.0f;
    }

    void fill(int x, int y, int w, int h, u32 c) override {
        flush();
        if (w <= 0 || h <= 0) return;
        u16 p = (u16)(((c & 0xFF) >> 3) | (((c >> 11) & 0x1F) << 5) | (((c >> 19) & 0x1F) << 10));
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++) shadow[((y + yy) & 511) * 1024 + ((x + xx) & 1023)] = p;
        split(x, y, w, h, [&](int a, int b, int cw, int ch) { ai_mark(a, b, a + cw - 1, b + ch - 1, false); });
        float col[4];
        fill_color(c, col);
        split(x, y, w, h, [&](int a, int b, int cw, int ch) { fill_rect(a, b, cw, ch, col); });
    }

    void vram_write(int x, int y, int w, int h, const u16* data, const GpuDrawState& st) override {
        flush();
        u16 m = st.set_mask ? 0x8000 : 0;
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++) {
                u16& d = shadow[((y + yy) & 511) * 1024 + ((x + xx) & 1023)];
                if (st.check_mask && (d & 0x8000)) continue;
                d = data[yy * w + xx] | m;
            }
        if (!st.check_mask) split(x, y, w, h, [&](int a, int b, int cw, int ch) { ai_mark(a, b, a + cw - 1, b + ch - 1, false); });
        split(x, y, w, h, [&](int a, int b, int cw, int ch) { upload_rect(a, b, cw, ch); });
    }

    void vram_copy(int sx, int sy, int dx, int dy, int w, int h, const GpuDrawState& st) override {
        // a copy onto itself without the mask bit changes no pixel (the game does a 2x1 one twice a frame): no flush,
        // and no resolve of the whole multisampled target
        if (sx == dx && sy == dy && !st.set_mask) return;
        flush();
        // keep the CPU copy coherent
        std::vector<u16> tmp((size_t)w * h);
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++) tmp[yy * w + xx] = shadow[((sy + yy) & 511) * 1024 + ((sx + xx) & 1023)];
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++) {
                u16& d = shadow[((dy + yy) & 511) * 1024 + ((dx + xx) & 1023)];
                if (st.check_mask && (d & 0x8000)) continue;
                d = tmp[yy * w + xx] | (st.set_mask ? 0x8000 : 0);
            }
        bool gpu = false; // what the GPU drew moves with the copy
        split(sx, sy, w, h, [&](int a, int b, int cw, int ch) { gpu |= ai_drawn(a, b, a + cw - 1, b + ch - 1); });
        if (gpu || !st.check_mask) split(dx, dy, w, h, [&](int a, int b, int cw, int ch) { ai_mark(a, b, a + cw - 1, b + ch - 1, gpu); });
        sync_copy();
        bool wraps = sx + w > 1024 || sy + h > 512 || dx + w > 1024 || dy + h > 512;
        if (wraps) {
            split(dx, dy, w, h, [&](int a, int b, int cw, int ch) { upload_rect(a, b, cw, ch); });
            return;
        }
        copy_rect(sx, sy, dx, dy, w, h);
    }

    void vram_read(int x, int y, int w, int h) override {
        flush();
        split(x, y, w, h, [&](int a, int b, int cw, int ch) { download(a, b, cw, ch); });
    }

    void rescale() {
        flush();
        download(0, 0, 1024, 512);
        create_targets(render_scale(), aa_samples(g_settings.anti_aliasing));
        memset(dirty, 0, sizeof dirty);
        any_dirty = false;
        upload_rect(0, 0, 1024, 512);
    }

    // ------------------------------------------------------------ in-between frames (interp.cpp)
    bool interp_supported() const override { return true; }
    bool wide2d() const override { return true; }
    void interp_tri(const VertexF* v, int flags, const GpuDrawState& st) override { tri_f(v, flags, st); }
    void interp_rect(float x, float y, s32 w, s32 h, u8 r, u8 g, u8 b, u8 u0, u8 v0, int flags, const GpuDrawState& st, bool fx, bool fy) override {
        rect_f(x, y, w, h, r, g, b, u0, v0, flags, st, fx, fy);
    }
    void interp_line(const VertexF& a, const VertexF& b, int flags, const GpuDrawState& st) override { line_f(a, b, flags, st); }

    void interp_fill(int x, int y, int w, int h, u32 c) override { // like fill(), without touching VRAM
        flush();
        if (w <= 0 || h <= 0) return;
        float col[4];
        fill_color(c, col);
        split(x, y, w, h, [&](int a, int b, int cw, int ch) { fill_rect(a, b, cw, ch, col); });
        batch_kind = -1;
    }

    // ------------------------------------------------------------ the picture on screen
    // once per shown vblank, before present() or interp_present(): in-between frames (frame_rate above the
    // game's own) take present()'s place, and the xBR cache / AI pictures still need their frame count and budget
    void next_frame() override {
        flush();
        if (targets_stale()) rescale();
        xc_next_frame();
    }

    void present(const DisplayInfo& d) override {
        flush();
        if (targets_stale()) rescale();
        static int dump_at = getenv("TB_VRAM_DUMP") ? atoi(getenv("TB_VRAM_DUMP")) : -1, presents = 0;
        if (++presents == dump_at) { // debugging aid: CPU copy and downsampled GPU copy of VRAM
            std::string dir = getenv("TB_SHOT_DIR") ? getenv("TB_SHOT_DIR") : g_base_dir;
            std::vector<u32> px(1024 * 512);
            for (int i = 0; i < 1024 * 512; i++) px[i] = rgb555_to_rgba(shadow[i]) | 0xFF000000u;
            write_png(dir + PATH_SEP "vram_cpu.png", (const u8*)px.data(), 1024, 512, 4096);
            download(0, 0, 1024, 512);
            for (int i = 0; i < 1024 * 512; i++) px[i] = rgb555_to_rgba(shadow[i]) | 0xFF000000u;
            write_png(dir + PATH_SEP "vram_gpu.png", (const u8*)px.data(), 1024, 512, 4096);
        }
        if (d.depth24) {
            // 24-bit (FMV) frames come from CPU uploads, so the CPU copy is exact
            frame24.resize((size_t)d.w * d.h);
            const u8* bytes = (const u8*)shadow;
            for (int y = 0; y < d.h; y++) {
                int row = ((d.y + y) & 511) * 2048;
                for (int x = 0; x < d.w; x++) {
                    int o = d.x * 2 + x * 3;
                    frame24[y * d.w + x] = bytes[row + (o & 2047)] | (bytes[row + ((o + 1) & 2047)] << 8) | (bytes[row + ((o + 2) & 2047)] << 16) | 0xFF000000u;
                }
            }
            platform_present_movie(frame24.data(), d.w, d.h, d.w, d.enabled);
            return;
        }
        show_vram(d);
    }
};
