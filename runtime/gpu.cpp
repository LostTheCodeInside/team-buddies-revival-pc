// gpu.cpp - GPU command processor (GP0/GP1), VRAM transfers and display state.
// Drawing is delegated to a Renderer (software reference or Direct3D 11 with upscaling).
#include "psx.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

static u16* s_vram;           // CPU-visible copy of VRAM (1024x512, 15-bit)
Renderer* g_renderer;

static GpuDrawState st;
static u32 s_e1;              // last GP0(E1) value
static s16 s_offx, s_offy;
static bool s_tex_disable_allowed;

// display
static u32 s_disp_x, s_disp_y, s_hrange = 0xC60260, s_vrange = 0x3FC10, s_dmode;
u32 g_cycles_per_line = 2152, g_lines_per_frame = 263;   // NTSC until the game says otherwise (GP1(08h))

// GP1(08h), and 0 at a reset: the display mode, and with its bit 3 the video timing (PAL 50 Hz / NTSC 60 Hz).
// The timing is part of what the game computes (cycles a frame), so a reset puts it back to NTSC like the
// rest of the GPU: online every machine then switches to PAL at the same frame, when the game asks.
static void set_display_mode(u32 mode) {
    s_dmode = mode;
    const bool pal = (s_dmode & 0x08) != 0;
    const u32 cpl = pal ? 2168 : 2152, lpf = pal ? 314 : 263;
    if (cpl != g_cycles_per_line || lpf != g_lines_per_frame) {
        g_cycles_per_line = cpl;
        g_lines_per_frame = lpf;
        plog("gpu: %s video mode, %u lines a frame (%.2f Hz)\n", pal ? "PAL" : "NTSC", lpf, (double)CPU_HZ / (double)cycles_per_frame());
    }
}
static bool s_disp_off = true;
static u64 s_flips; // frames the game has shown (display start moved)
u64 gpu_flips() { return s_flips; }
static void w2_vblank(); // widescreen 2D (below)
static void text_flush(); // font = pixel (below)
static void w2_flip();
static void w2_flush(bool world = false);
static u32 s_dma_dir;
static bool s_irq;
static u32 s_field;

// command assembly
static u32 s_cmd[64];
static int s_cmd_len, s_cmd_need;
static bool s_polyline;

// CPU -> VRAM transfer
static bool s_upload;
static int s_up_x, s_up_y, s_up_w, s_up_h, s_up_n, s_up_total;
static std::vector<u16> s_up_buf;
// VRAM -> CPU transfer
static bool s_download;
static int s_dn_x, s_dn_y, s_dn_w, s_dn_h, s_dn_i, s_dn_total;
static u32 s_gpuread;

// VRAM as the game's commands alone make it: uploads, fills and copies, nothing drawn. s_vram is not the same on
// every machine of an online session: the renderer puts what it drew (at its own scale) into it, and online each
// machine leaves out the other players' views. A game read of VRAM that differs makes the games diverge (Bomb-Ball:
// debris takes its colours from 16 VRAM pixels), so in a session the game reads from here.
static u16* s_vram_shared;
static bool s_dn_shared;      // the read under way comes from s_vram_shared

static u16& shared_px(int x, int y) { return s_vram_shared[(y & 511) * 1024 + (x & 1023)]; }

static void shared_fill(int x, int y, int w, int h, u32 c) { // as the renderers fill: no mask bits
    const u16 p = (u16)(((c & 0xFF) >> 3) | (((c >> 11) & 0x1F) << 5) | (((c >> 19) & 0x1F) << 10));
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++) shared_px(x + xx, y + yy) = p;
}

static void shared_write(int x, int y, int w, int h, const u16* data) {
    const u16 m = st.set_mask ? 0x8000 : 0;
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++) {
            u16& d = shared_px(x + xx, y + yy);
            if (!(st.check_mask && (d & 0x8000))) d = data[yy * w + xx] | m;
        }
}

static void shared_copy(int sx, int sy, int dx, int dy, int w, int h) {
    std::vector<u16> tmp((size_t)w * h);
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++) tmp[(size_t)yy * w + xx] = shared_px(sx + xx, sy + yy);
    shared_write(dx, dy, w, h, tmp.data());
}

u16* gpu_vram() { return s_vram; }
const u16* gpu_vram_shared() { return s_vram_shared; }

void gpu_init() {
    s_vram = new u16[1024 * 512];
    s_vram_shared = new u16[1024 * 512];
    gpu_power_on();
}

// everything as at power-on (GP1(00) below keeps VRAM and the rest): the soft reset that starts an online
// session; the renderer's own copy of VRAM is cleared too
void gpu_power_on() {
    memset(s_vram, 0, 1024 * 512 * 2);
    memset(s_vram_shared, 0, 1024 * 512 * 2);
    s_dn_shared = false;
    icons_vram_changed(); // the HD text / icon lookups keyed on the old VRAM are stale now
    hd_text_vram_changed();
    gpu_reset();
    s_tex_disable_allowed = false;
    s_field = 0;
    memset(s_cmd, 0, sizeof s_cmd);
    s_cmd_need = 0;
    s_polyline = false;
    s_up_x = s_up_y = s_up_w = s_up_h = s_up_n = s_up_total = 0;
    s_up_buf.clear();
    s_dn_x = s_dn_y = s_dn_w = s_dn_h = s_dn_i = s_dn_total = 0;
    s_gpuread = 0;
    if (g_renderer) {
        g_renderer->vram_write(0, 0, 1024, 512, s_vram, st);
        g_renderer->flush();
    }
}

void gpu_reset() {
    st = GpuDrawState{}; // not memset: icon must stay -1, or untextured primitives get drawn as glyphs
    st.clip_x2 = 1023; st.clip_y2 = 511;
    s_e1 = 0;
    s_offx = s_offy = 0;
    s_disp_x = s_disp_y = 0;
    s_hrange = 0xC60260; s_vrange = 0x3FC10;
    set_display_mode(0);   // NTSC timing again: every machine of an online session must count the same cycles a frame
    s_disp_off = true;
    s_dma_dir = 0;
    s_irq = false;
    s_cmd_len = 0;
    s_upload = s_download = false;
}

static u32 gpustat() {
    u32 v = s_e1 & 0x7FF;
    if (st.set_mask) v |= 1u << 11;
    if (st.check_mask) v |= 1u << 12;
    v |= 1u << 13;                         // interlace field (always "odd" when not interlaced)
    if (s_e1 & 0x800) v |= 1u << 15;
    v |= ((s_dmode >> 6) & 1) << 16;
    v |= (s_dmode & 3) << 17;
    v |= ((s_dmode >> 2) & 1) << 19;
    v |= ((s_dmode >> 3) & 1) << 20;
    v |= ((s_dmode >> 4) & 1) << 21;
    v |= ((s_dmode >> 5) & 1) << 22;
    if (s_disp_off) v |= 1u << 23;
    if (s_irq) v |= 1u << 24;
    v |= 1u << 26;                         // ready for command
    if (s_download) v |= 1u << 27;         // ready to send VRAM
    v |= 1u << 28;                         // ready for DMA block
    v |= s_dma_dir << 29;
    switch (s_dma_dir) {
    case 1: case 2: v |= 1u << 25; break;
    case 3: if (s_download) v |= 1u << 25; break;
    }
    // even/odd line: toggles per scanline (or per field when interlaced)
    u64 line = (cpu_now() / g_cycles_per_line) % g_lines_per_frame;
    bool interlaced = (s_dmode & 0x24) == 0x24;
    if (interlaced) { if (s_field) v |= 1u << 31; v &= ~(1u << 13); if (s_field) v |= 1u << 13; }
    else if (line & 1) v |= 1u << 31;
    if (line >= 240) v &= ~(1u << 31);
    return v;
}

DisplayInfo gpu_display() {
    static const int hres[4] = {256, 320, 512, 640};
    DisplayInfo d;
    d.x = (int)s_disp_x;
    d.y = (int)s_disp_y;
    d.w = (s_dmode & 0x40) ? 368 : hres[s_dmode & 3];
    int y1 = (int)(s_vrange & 0x3FF), y2 = (int)((s_vrange >> 10) & 0x3FF);
    int h = y2 - y1;
    if (h <= 0 || h > 256) h = 240;
    d.interlaced = (s_dmode & 0x24) == 0x24;
    d.h = d.interlaced ? h * 2 : h;
    d.depth24 = (s_dmode & 0x10) != 0;
    d.enabled = !s_disp_off;
    return d;
}

void gpu_vblank() {
    w2_vblank();
    s_field ^= 1;
    if (g_renderer) {
        static bool held = false;
        // an online session starting: the game runs ahead, the window keeps its picture (so does the restart after
        // a session, up to the ONLINE screen; a fast load: most frames)
        // a frame run to catch up with the input referee: not shown either (a PC too slow to draw every
        // frame shows fewer pictures and stays with the others)
        if (netplay_warping() || netplay_rushing() || platform_restart_hidden() || platform_loading_hold() || launcher_background()) {
            g_renderer->flush();
            platform_hold_frame();
            held = true;
        } else {
            if (held) interp_reset(); // nothing of the frames nobody saw is blended in
            held = false;
            DisplayInfo d = gpu_display();
            g_renderer->next_frame(); // xBR cache / AI upkeep, however the picture is shown
            if (!interp_present(d)) g_renderer->present(d); // frame_rate 60: an in-between frame instead
        }
    }
    extern u64 g_dbg_frames;
    icons_frame_start(g_dbg_frames + 1);
}

// ---------------------------------------------------------------- command helpers
static inline s32 sx11(u32 v) { return ((s32)(v << 21)) >> 21; }

static void set_texpage(u32 v) {
    // polygon texpage attribute (bits 0-8 and 11) or full E1 word
    s_e1 = (s_e1 & ~0x9FFu) | (v & 0x9FF);
    st.texpage = (u16)(s_e1 & 0x3FFF);
}


// ---------------------------------------------------------------- widescreen 2D (presentation only)
// The widescreen hack squeezes the 3D world's projected X (gte.cpp) and the picture is stretched to 16:9, so what the
// game draws in 2D came out a third too wide. Frames without 3D (menus, loading screens, movies) are shown at 4:3 in
// the middle of the picture (gpu_frame_flat, picture_size). In 3D frames the hardware renderer narrows the HUD by the
// same factor (GpuDrawState::w2k about w2c). A polygon or line is the 3D world's when two or more of its vertices are
// screen positions RTPS / RTPT produced lately (gte.cpp marks them; one alone can be a HUD corner that lands on a
// mark); the rest, and every rectangle, is 2D. 2D primitives drawn one after another that touch (a string, an icon
// with its number) form a group. Groups are held until it is
// known what they are: when the 3D world goes on drawing in the same area they belong to it (shadows, sprites) and
// are narrowed about their own middle; otherwise (the frame ends, anything else is drawn) they are the HUD and keep
// their distance to the left or right edge of the drawing area when their middle is in that third, else to its
// middle. Primitives as wide as most of the area (fades, tints) and drawing areas that are not the screen or half of
// it (pictures drawn into VRAM for later use) stay as they are. Nothing emulated reads any of this; offline, a
// read-back of the frame would see the 2D where it is drawn.
struct W2Prim { u8 kind, n; bool fx, fy; int flags; Vertex v[4]; s32 w, h; u32 col; GpuDrawState ds; };
struct W2Group { size_t first; int x0, y0, x1, y1; }; // its first primitive in s_w2, bounds (VRAM pixels, inclusive)
enum { W2_POLY, W2_RECT, W2_LINE };
static std::vector<W2Prim> s_w2;           // 2D primitives of a 3D frame not drawn yet, in order
static std::vector<W2Group> s_w2g;         // their groups
static int s_w2_flat_run, s_w2_vbl;        // frames in a row without 3D; vblanks since the last frame
static bool s_w2_flat;                     // the frame shown has no 3D

static bool w2_marked(s32 x, s32 y) {
    const u32 k = ((u32)x & 0x7FF) | ((u32)y & 0x7FF) << 11;
    return ((g_gte_marks[0][k >> 6] | g_gte_marks[1][k >> 6]) >> (k & 63)) & 1;
}
static bool w2_frame3d() { return g_gte_mark_n[0] + g_gte_mark_n[1] >= 64; } // 3D for this frame or the last one

// a frame shown (or 4 vblanks without one: screens drawn in place): whether it had 3D, and the older marks make room
static void w2_flip() {
    s_w2_vbl = 0;
    g_gte_frame++; // PGXP: what RTPS / RTPT left before the last frame is stale
    hud_modern_frame();
    if (!g_wide2d) return;
    s_w2_flat_run = w2_frame3d() ? 0 : s_w2_flat_run + 1;
    s_w2_flat = s_w2_flat_run >= 2; // two in a row: one odd frame does not switch
    g_gte_mark_cur ^= 1;
    memset(g_gte_marks[g_gte_mark_cur], 0, sizeof g_gte_marks[0]);
    g_gte_mark_n[g_gte_mark_cur] = 0;
}

// the widescreen hack's squeeze of x (1: off; the pass then only makes the HUD smaller, hud_scale)
static bool w2_hack() { return g_gpu_widescreen_hack && g_gpu_widescreen_q16 < 65536; }
static float w2_narrow() { return w2_hack() ? g_gpu_widescreen_q16 / 65536.f : 1.f; }

bool gpu_frame_flat() { return g_wide2d && s_w2_flat && w2_hack(); }

static void w2_emit(const W2Prim& p) {
    const GpuDrawState& ds = p.ds;
    if (p.kind == W2_RECT) {
        const Vertex& a = p.v[0];
        if (g_interp_on) interp_rec_rect(a.x, a.y, p.w, p.h, p.col, a.u, a.v, p.flags, ds, p.fx, p.fy);
        g_renderer->rect(a.x, a.y, p.w, p.h, (u8)p.col, (u8)(p.col >> 8), (u8)(p.col >> 16), a.u, a.v, p.flags, ds, p.fx, p.fy);
        return;
    }
    if (p.kind == W2_LINE) {
        if (g_interp_on) interp_rec_line(p.v[0], p.v[1], p.flags, ds);
        g_renderer->line(p.v[0], p.v[1], p.flags, ds);
        return;
    }
    auto big = [](const Vertex& a, const Vertex& b, const Vertex& c) {
        s32 minx = std::min(a.x, std::min(b.x, c.x)), maxx = std::max(a.x, std::max(b.x, c.x));
        s32 miny = std::min(a.y, std::min(b.y, c.y)), maxy = std::max(a.y, std::max(b.y, c.y));
        return (maxx - minx) >= 1024 || (maxy - miny) >= 512;
    };
    if (g_interp_on) interp_rec_poly(p.v, p.n, p.flags, ds);
    if (!big(p.v[0], p.v[1], p.v[2])) g_renderer->triangle(p.v, p.flags, ds);
    if (p.n == 4) {
        Vertex t[3] = {p.v[1], p.v[2], p.v[3]};
        if (!big(t[0], t[1], t[2])) g_renderer->triangle(t, p.flags, ds);
    }
}

// hud_style = modern: per corner or edge of the drawing area, the pivots that put the largest HUD group anchored there
// (the radar, the buddies' pods) at the modern HUD's margin from the edges; the other groups there (the radar's
// marks) move with it. Groups taken by hud_modern.cpp count too: harmless, they are not drawn.
struct W2Corner { float px, py, cx, cy; int area; };
static std::vector<W2Corner> s_w2_corners;

static void w2_anchor(const W2Group& gr, float left, float w, float top, float h, float& pivot, float& pivoty) {
    const float mid = (gr.x0 + gr.x1 + 1) * 0.5f, midy = (gr.y0 + gr.y1 + 1) * 0.5f;
    pivot = mid - left < w / 3 ? left : mid - left > w * 2 / 3 ? left + w : left + w / 2;
    pivoty = midy - top < h / 3 ? top : midy - top > h * 2 / 3 ? top + h : top + h / 2;
}

// In a battle the HUD sits at the edges: every piece of it reaches into the outer fifth of the drawing area (radar,
// pod, health and ammo, timer, the radar's marks). A group that does not is a marker the game draws over the battle
// at a unit's place after the world (the target ring of R1, an arrow over a buddy): it is the world's, narrowed about
// its own middle, and hud_scale and the HUD's margins do not move it off its unit.
static bool w2_marker(const W2Group& gr, float left, float w, float top, float h) {
    if (!hud_battle()) return false;
    return gr.x0 >= left + w / 5 && gr.x1 + 1 <= left + w * 4 / 5 && gr.y0 >= top + h / 5 && gr.y1 + 1 <= top + h * 4 / 5;
}

static void w2_corners(float left, float w, float top, float h, float kx, float ky) {
    s_w2_corners.clear();
    float mx, my;
    if (!hud_modern_on() || !hud_battle() || !hud_modern_margin((int)w, (int)h, mx, my)) return;
    for (const W2Group& gr : s_w2g) {
        if ((gr.x1 - gr.x0 + 1) * 5 >= w * 3) continue; // wide: drawn as it is
        if (w2_marker(gr, left, w, top, h)) continue;   // over a unit: not the HUD
        float px, py;
        w2_anchor(gr, left, w, top, h, px, py);
        const int area = (gr.x1 - gr.x0 + 1) * (gr.y1 - gr.y0 + 1);
        float cx = px, cy = py;
        if (kx < 0.999f && px == left) cx = (left + mx - gr.x0 * kx) / (1 - kx);
        if (kx < 0.999f && px == left + w) cx = (left + w - mx - (gr.x1 + 1) * kx) / (1 - kx);
        if (ky < 0.999f && py == top) cy = (top + my - gr.y0 * ky) / (1 - ky);
        if (ky < 0.999f && py == top + h) cy = (top + h - my - (gr.y1 + 1) * ky) / (1 - ky);
        W2Corner* c = nullptr;
        for (W2Corner& e : s_w2_corners) if (e.px == px && e.py == py) c = &e;
        if (!c) { s_w2_corners.push_back({px, py, cx, cy, area}); continue; }
        if (area > c->area) { c->cx = cx; c->cy = cy; c->area = area; }
    }
}

static void w2_corner_pivots(float px, float py, float kx, float ky, float& cx, float& cy) {
    for (const W2Corner& e : s_w2_corners)
        if (e.px == px && e.py == py) { if (kx < 0.999f) cx = e.cx; if (ky < 0.999f) cy = e.cy; return; }
}

// hud_style = modern: the 2-player radar's dark disc, which the game draws as four quarters of a 64 x 64 texture with a
// blurred edge, is drawn instead as a fan of see-through triangles in the texture's own colour and blend, between
// sub-pixel points of the ellipse the quarters fill: a sharp edge at any resolution. Only what is drawn changes.
static size_t s_w2_disc_first;
static float s_w2_disc[4];      // the disc's box: x0, y0, x1, y1 (VRAM pixels)
static u32 s_w2_disc_rgb;       // its colour (a GP0 colour), semi: s_w2_disc_semi
static bool s_w2_disc_semi;

static bool w2_radar_quad(const W2Prim& p) {
    if (p.kind != W2_POLY || p.n != 4 || !(p.flags & PF_TEXTURED) || !(p.flags & PF_SEMI)) return false;
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    for (int k = 0; k < 4; k++) {
        u0 = std::min<int>(u0, p.v[k].u); u1 = std::max<int>(u1, p.v[k].u);
        v0 = std::min<int>(v0, p.v[k].v); v1 = std::max<int>(v1, p.v[k].v);
    }
    return u1 - u0 + 1 == 64 && v1 - v0 + 1 == 64;
}

static u16 w2_texel(const GpuDrawState& ds, int u, int v) {
    const u16* vram = gpu_vram();
    const int tx = (ds.texpage & 0xF) * 64, ty = ((ds.texpage >> 4) & 1) * 256, depth = (ds.texpage >> 7) & 3;
    const int cx = (ds.clut & 0x3F) * 16, cy = (ds.clut >> 6) & 0x1FF;
    u &= 255;
    v &= 255;
    const int row = ((ty + v) & 511) * 1024;
    if (depth == 0) return vram[cy * 1024 + ((cx + ((vram[row + ((tx + u / 4) & 1023)] >> ((u & 3) * 4)) & 0xF)) & 1023)];
    if (depth == 1) return vram[cy * 1024 + ((cx + ((vram[row + ((tx + u / 2) & 1023)] >> ((u & 1) * 8)) & 0xFF)) & 1023)];
    return vram[row + ((tx + u) & 1023)];
}

// the group [first, end) holds the radar's four quarters: their box and colour noted (s_w2_disc_*)
static bool w2_radar_disc(size_t first, size_t end) {
    int n = 0;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (size_t i = first; i < end; i++) {
        const W2Prim& p = s_w2[i];
        if (!w2_radar_quad(p)) continue;
        if (!n++) s_w2_disc_first = i;
        for (int k = 0; k < 4; k++) {
            x0 = std::min(x0, (float)p.v[k].x); x1 = std::max(x1, (float)p.v[k].x);
            y0 = std::min(y0, (float)p.v[k].y); y1 = std::max(y1, (float)p.v[k].y);
        }
    }
    if (n != 4 || x1 - x0 < 16 || y1 - y0 < 8) return false;
    // the colour: the texture's most common opaque texel (the disc's inside), as the quad's colour tints it
    const W2Prim& q = s_w2[s_w2_disc_first];
    int u0 = 255, v0 = 255;
    for (int k = 0; k < 4; k++) { u0 = std::min<int>(u0, q.v[k].u); v0 = std::min<int>(v0, q.v[k].v); }
    std::unordered_map<u16, int> count;
    for (int j = 0; j < 64; j += 2)
        for (int i = 0; i < 64; i += 2)
            if (const u16 t = w2_texel(q.ds, u0 + i, v0 + j)) count[t]++;
    if (count.empty()) return false;
    u16 t = 0;
    int best = 0;
    for (const auto& c : count) if (c.second > best) { best = c.second; t = c.first; }
    const bool raw = (q.flags & PF_RAW) != 0;
    auto ch = [&](int v, u8 m) { return std::min(255, raw ? v * 255 / 31 : v * 255 / 31 * m / 128); };
    s_w2_disc_rgb = (u32)ch(t & 31, q.v[0].r) | (u32)ch((t >> 5) & 31, q.v[0].g) << 8 | (u32)ch((t >> 10) & 31, q.v[0].b) << 16;
    s_w2_disc_semi = (t & 0x8000) != 0;
    s_w2_disc[0] = x0; s_w2_disc[1] = y0; s_w2_disc[2] = x1; s_w2_disc[3] = y1;
    return true;
}

static void w2_emit_disc(const GpuDrawState& ds0) {
    const int N = 96;
    const float mx = (s_w2_disc[0] + s_w2_disc[2]) / 2, my = (s_w2_disc[1] + s_w2_disc[3]) / 2;
    const float rx = (s_w2_disc[2] - s_w2_disc[0]) / 2 - 0.5f, ry = (s_w2_disc[3] - s_w2_disc[1]) / 2 - 0.25f;
    GpuDrawState ds = ds0;
    ds.dither = false;
    auto vert = [&](float x, float y) {
        Vertex v;
        v.x = (s32)std::floor(x);
        v.y = (s32)std::floor(y);
        v.px = x - v.x;
        v.py = y - v.y;
        v.r = (u8)s_w2_disc_rgb; v.g = (u8)(s_w2_disc_rgb >> 8); v.b = (u8)(s_w2_disc_rgb >> 16);
        v.u = v.v = 0;
        return v;
    };
    const Vertex mid = vert(mx, my);
    for (int i = 0; i < N; i++) {
        const float a = 6.2831853f * i / N, b = 6.2831853f * (i + 1) / N;
        W2Prim t = {W2_POLY, 3, false, false, s_w2_disc_semi ? PF_SEMI : 0,
                    {mid, vert(mx + rx * cosf(a), my + ry * sinf(a)), vert(mx + rx * cosf(b), my + ry * sinf(b))}, 0, 0, 0, ds};
        w2_emit(t);
    }
}

// a HUD primitive's screen box and the corner of its texels
static void w2_box(const W2Prim& p, float& x0, float& y0, float& x1, float& y1, int& u0, int& v0) {
    if (p.kind == W2_RECT) {
        x0 = (float)p.v[0].x; y0 = (float)p.v[0].y; x1 = x0 + p.w; y1 = y0 + p.h;
        u0 = p.v[0].u; v0 = p.v[0].v;
        return;
    }
    x0 = y0 = 1e9f; x1 = y1 = -1e9f; u0 = v0 = 255;
    for (int k = 0; k < p.n; k++) {
        x0 = std::min(x0, (float)p.v[k].x); x1 = std::max(x1, (float)p.v[k].x + 1);
        y0 = std::min(y0, (float)p.v[k].y); y1 = std::max(y1, (float)p.v[k].y + 1);
        u0 = std::min<int>(u0, p.v[k].u); v0 = std::min<int>(v0, p.v[k].v);
    }
}

// the game's build icon, left of the pods (build_hud.cpp's boxes stand in for it while they are shown)
static bool w2_build_icon(const W2Prim& p) {
    if (!(p.flags & PF_TEXTURED)) return false;
    float x0, y0, x1, y1;
    int u0, v0;
    w2_box(p, x0, y0, x1, y1, u0, v0);
    return build_hud_game_icon(p.ds.texpage, p.ds.clut, u0, v0);
}

// draws what is held: in the world (narrowed about each group's middle) or the HUD (anchored to an edge or the middle)
static void w2_flush(bool in_world) {
    if (s_w2.empty()) return;
    // hud_scale: the battle HUD only (menus over a 3D scene, like the park map's frame, keep their shape)
    const float k = w2_narrow(), hs = hud_battle() ? std::clamp(g_settings.hud_scale, 50, 100) / 100.f : 1.f;
    const GpuDrawState& a = s_w2[0].ds; // one drawing area for all of them
    const float left = a.clip_x1, w = (float)(a.clip_x2 - a.clip_x1 + 1);
    const float top = a.clip_y1, h = (float)(a.clip_y2 - a.clip_y1 + 1);
    if (!in_world) w2_corners(left, w, top, h, k * hs, hs);
    for (size_t g = 0; g < s_w2g.size(); g++) {
        const W2Group& gr = s_w2g[g];
        const size_t end = g + 1 < s_w2g.size() ? s_w2g[g + 1].first : s_w2.size();
        const bool world = in_world || w2_marker(gr, left, w, top, h); // the world's: drawn on in it, or over a unit
        const float mid = (gr.x0 + gr.x1 + 1) * 0.5f, midy = (gr.y0 + gr.y1 + 1) * 0.5f;
        const float pivot = world ? mid : mid - left < w / 3 ? left : mid - left > w * 2 / 3 ? left + w : left + w / 2;
        // hud_scale: the HUD smaller, towards the top or bottom edge it is near (or the middle)
        const float pivoty = midy - top < h / 3 ? top : midy - top > h * 2 / 3 ? top + h : top + h / 2;
        const bool wide = (gr.x1 - gr.x0 + 1) * 5 >= w * 3; // pieces of a background or a bar across: as they are
        if (gpu_tracing())
            plog("  w2 %s %d: %d,%d-%d,%d anchor %.0f,%.0f\n", wide ? "wide" : world ? "world" : "hud", (int)(end - gr.first), gr.x0,
                 gr.y0, gr.x1, gr.y1, pivot, pivoty);
        if (!world && !wide) { // health, ammo and timer: drawn by hud_modern.cpp (hud_style = modern), or noted
            std::vector<HudPrim> hp;
            for (size_t i = gr.first; i < end; i++) {
                const W2Prim& p = s_w2[i];
                HudPrim h = {p.ds, p.flags, p.kind == W2_RECT, 0, 0, 0, 0, 0, 0, 0, 0};
                if (p.kind == W2_RECT) {
                    h.x0 = p.v[0].x; h.y0 = p.v[0].y; h.x1 = p.v[0].x + p.w - 1; h.y1 = p.v[0].y + p.h - 1;
                    h.u0 = p.v[0].u; h.v0 = p.v[0].v; h.tw = p.w; h.th = p.h;
                } else {
                    int u1 = 0, v1 = 0;
                    h.x0 = h.y0 = 1 << 20; h.x1 = h.y1 = -(1 << 20); h.u0 = h.v0 = 255;
                    for (int k = 0; k < p.n; k++) {
                        h.x0 = std::min(h.x0, (int)p.v[k].x); h.x1 = std::max(h.x1, (int)p.v[k].x);
                        h.y0 = std::min(h.y0, (int)p.v[k].y); h.y1 = std::max(h.y1, (int)p.v[k].y);
                        h.u0 = std::min<int>(h.u0, p.v[k].u); u1 = std::max<int>(u1, p.v[k].u);
                        h.v0 = std::min<int>(h.v0, p.v[k].v); v1 = std::max<int>(v1, p.v[k].v);
                    }
                    h.tw = u1 - h.u0 + 1;
                    h.th = v1 - h.v0 + 1;
                }
                hp.push_back(h);
            }
            if (hud_modern_take(hp.data(), (int)hp.size(), a.clip_x1, a.clip_y1, (int)w, (int)h, gpu_display().w)) continue;
        }
        // hud_style = modern: a piece the game draws itself in a corner or at an edge keeps the modern HUD's margin
        // there (w2_corners: every group of that corner moved alike)
        const float kx = k * hs;
        float cx = pivot, cy = pivoty;
        if (!world && !wide) w2_corner_pivots(pivot, pivoty, kx, hs, cx, cy);
        const bool disc = !world && !wide && hud_modern_on() && w2_radar_disc(gr.first, end);
        // the pods at the top right: the game's build icon there is left out, and build_hud.cpp hears where it was
        // drawn and where the rest begins, as moved here (its boxes go there)
        bool icon = false;
        if (!world && !wide && pivot == left + w && pivoty == top) {
            float rx0 = 1e9f, ry0 = 1e9f, iy0 = 1e9f, iy1 = -1e9f;
            for (size_t i = gr.first; i < end; i++) {
                float x0, y0, x1, y1;
                int u0, v0;
                w2_box(s_w2[i], x0, y0, x1, y1, u0, v0);
                if (w2_build_icon(s_w2[i])) { icon = true; iy0 = std::min(iy0, y0); iy1 = std::max(iy1, y1); }
                else { rx0 = std::min(rx0, x0); ry0 = std::min(ry0, y0); }
            }
            if (!icon) { iy0 = ry0 - 5; iy1 = ry0 + 11; } // no icon (nothing built): where the game puts it, by the pods' top
            if (rx0 < 1e9f)
                build_hud_anchor((cx + (rx0 - cx) * kx - left) / w, (cy + (iy0 - cy) * hs - top) / h, (cy + (iy1 - cy) * hs - top) / h);
        }
        for (size_t i = gr.first; i < end; i++) {
            W2Prim& p = s_w2[i];
            if (icon && w2_build_icon(p)) continue;
            if (!wide) {
                p.ds.w2k = world ? k : kx;
                p.ds.w2c = world ? pivot : cx;
                if (!world) {
                    p.ds.w2ky = hs;
                    p.ds.w2cy = cy;
                }
            }
            if (disc && w2_radar_quad(p)) { // the radar's disc: drawn once, smooth, in place of its four quarters
                if (i == s_w2_disc_first) w2_emit_disc(p.ds);
                continue;
            }
            w2_emit(p);
        }
    }
    s_w2.clear();
    s_w2g.clear();
}

// a primitive ready to draw: now, or held with the 2D group it belongs to
static void w2_submit(const W2Prim& p) {
    s32 x0 = p.v[0].x, y0 = p.v[0].y, x1 = x0, y1 = y0;
    if (p.kind == W2_RECT) {
        x1 = x0 + p.w - 1;
        y1 = y0 + p.h - 1;
    } else {
        for (int k = 1; k < p.n; k++) {
            x0 = std::min(x0, p.v[k].x); x1 = std::max(x1, p.v[k].x);
            y0 = std::min(y0, p.v[k].y); y1 = std::max(y1, p.v[k].y);
        }
    }
    const GpuDrawState& ds = p.ds;
    const int aw = ds.clip_x2 - ds.clip_x1 + 1, ah = ds.clip_y2 - ds.clip_y1 + 1;
    bool live = g_wide2d && g_renderer->wide2d() && w2_frame3d() && ah >= 64;
    if (live) {
        const int dw = gpu_display().w; // the screen or half of it (split screen)
        live = std::abs(aw - dw) <= 16 || std::abs(aw * 2 - dw) <= 16;
    }
    int marked = 0; // the 3D world's own primitive: two or more vertices from RTPS / RTPT
    if (live && p.kind != W2_RECT && !g_gpu_flat2d)
        for (int k = 0; k < p.n && marked < 2; k++) marked += w2_marked(p.v[k].x - s_offx, p.v[k].y - s_offy);
    const bool world = marked >= 2;
    const bool same = !s_w2.empty() && ds.clip_x1 == s_w2[0].ds.clip_x1 && ds.clip_x2 == s_w2[0].ds.clip_x2 &&
                      ds.clip_y1 == s_w2[0].ds.clip_y1 && ds.clip_y2 == s_w2[0].ds.clip_y2;
    if (!live || world || (x1 - x0 + 1) * 5 >= aw * 3) {
        w2_flush(world && same); // the world drawing on in the same area: what was held is in it
        w2_emit(p);
        return;
    }
    if (!s_w2.empty() && (!same || s_w2.size() >= 1024)) w2_flush(false); // another area (split screen): the HUD
    if (!s_w2g.empty()) {
        W2Group& g = s_w2g.back();
        const int gap = std::max(4, aw / 40);
        if (s_w2.size() - g.first < 256 && x0 <= g.x1 + gap && x1 >= g.x0 - gap && y0 <= g.y1 + gap && y1 >= g.y0 - gap) {
            g.x0 = std::min(g.x0, x0); g.y0 = std::min(g.y0, y0);
            g.x1 = std::max(g.x1, x1); g.y1 = std::max(g.y1, y1);
            s_w2.push_back(p);
            return;
        }
    }
    s_w2g.push_back(W2Group{s_w2.size(), x0, y0, x1, y1});
    s_w2.push_back(p);
}

// every vblank: draw what is left, follow the settings, count vblanks without a new frame
static void w2_vblank() {
    text_flush();
    w2_flush();
    const bool on = g_settings.widescreen_2d && (w2_hack() || g_settings.hud_scale < 100 || hud_modern_on());
    if (on != g_wide2d) {
        g_wide2d = on;
        memset(g_gte_marks, 0, sizeof g_gte_marks);
        g_gte_mark_n[0] = g_gte_mark_n[1] = 0;
        s_w2_flat_run = 0;
        s_w2_flat = false;
    }
    g_pgxp = g_settings.pgxp;
    if (++s_w2_vbl >= 4) w2_flip();
}

// PGXP: vertices at a screen position RTPS / RTPT gave lately take their sub-pixel place; with all of them found the
// polygon also gets perspective. One found alone is not trusted (a 2D corner that happens to sit on a 3D vertex).
static void pgxp_apply(Vertex* v, int n) {
    const PgxpEntry* e[4] = {};
    int found = 0;
    for (int k = 0; k < n; k++) {
        const u32 key = ((u32)(v[k].x - s_offx) & 0x7FF) | ((u32)(v[k].y - s_offy) & 0x7FF) << 11;
        const PgxpEntry& p = g_pgxp_tab[pgxp_slot(key)];
        if (p.key == key && p.w > 0 && g_gte_frame - p.gen <= 1) { e[k] = &p; found++; }
    }
    if (found < 2) return;
    for (int k = 0; k < n; k++) {
        if (!e[k]) continue;
        v[k].px = e[k]->dx;
        v[k].py = e[k]->dy;
        if (found == n) v[k].pw = e[k]->w;
    }
}

// ---------------------------------------------------------------- font = pixel: lines set again
// Letters drawn in the pixel font (hd_text.cpp: HdGlyph::vw) are held while they come one after another on one line (in either
// direction), then set
// with the font's own advances: whole font pixels, the game's word gaps as one space of the font. A line around the middle
// of the drawing area stays centred there, any other keeps its left edge; all of it on the line's most common baseline.
struct TextLetter { W2Prim p; const HdGlyph* g; };
static std::vector<TextLetter> s_line;

static void text_flush() {
    if (s_line.empty()) return;
    // the game writes some lines right to left: in reading order (they are one batch, nothing between them)
    std::stable_sort(s_line.begin(), s_line.end(), [](const TextLetter& a, const TextLetter& b) { return a.p.v[0].x < b.p.v[0].x; });
    const HdGlyph& g0 = *s_line[0].g;
    const float fpx = g0.vp * g0.vsq * 0.25f; // a font pixel's width, VRAM pixels
    // words: letters closer than a few pixels to the one before
    std::vector<int> word_of(s_line.size());
    int words = 0, pen = 0; // pen: font pixels
    for (size_t i = 0; i < s_line.size(); i++) {
        if (i > 0) {
            const W2Prim& a = s_line[i - 1].p;
            const W2Prim& b = s_line[i].p;
            if (b.v[0].x - (a.v[0].x + a.w) > 3 * g0.vsq) words++;
        }
        word_of[i] = words;
    }
    const int x0 = s_line.front().p.v[0].x, x1 = s_line.back().p.v[0].x + s_line.back().p.w;
    const GpuDrawState& ds = s_line[0].p.ds;
    const int cx = (ds.clip_x1 + ds.clip_x2 + 1) / 2, aw = ds.clip_x2 - ds.clip_x1 + 1;
    const bool centred = std::abs((x0 + x1) / 2 - cx) * 25 <= aw && (x1 - x0) * 2 < aw; // a label, a title: not a paragraph
    // the baseline: the most common bottom of the game's letters
    std::vector<int> bottoms;
    for (const TextLetter& t : s_line) bottoms.push_back(t.p.v[0].y + t.p.h);
    std::sort(bottoms.begin(), bottoms.end());
    int base = bottoms[0], best = 0;
    for (size_t i = 0, j; i < bottoms.size(); i = j) {
        for (j = i; j < bottoms.size() && bottoms[j] == bottoms[i]; j++) {}
        if ((int)(j - i) > best) { best = (int)(j - i); base = bottoms[i]; }
    }
    // the shown language (hd_text.cpp): a line of the game's English text set in the player's language instead, at the
    // same place, in letters like the game's first one
    bool translated = false;
    {
        std::string letters;
        for (const TextLetter& t : s_line) letters += t.g->code ? (char)t.g->code : '\1';
        if (const std::string* local = hd_text_translate(letters)) {
            std::vector<int> ids;
            bool ok = true;
            for (char c : *local)
                if (c != ' ') ok &= (ids.push_back(hd_text_synth(s_line[0].p.ds.glyph, (u8)c)), ids.back() >= 0);
            if (ok && !ids.empty()) {
                translated = true;
                const W2Prim first = s_line[0].p;
                s_line.clear();
                word_of.clear();
                words = 0;
                size_t k = 0;
                for (size_t i = 0; i < local->size(); i++) {
                    if ((*local)[i] == ' ') { if (!word_of.empty() && (i + 1 < local->size() && (*local)[i + 1] != ' ')) words++; continue; }
                    W2Prim p = first;
                    p.ds.glyph = (s16)ids[k++];
                    s_line.push_back({p, nullptr});
                    word_of.push_back(words);
                }
            }
            for (TextLetter& t : s_line) t.g = hd_text_glyph(t.p.ds.glyph); // new letters may have moved the list
        }
    }
    int total = 0;
    for (size_t i = 0; i < s_line.size(); i++) total += s_line[i].g->vadv;
    total += words * PIXEL_SPACE - 1; // the last letter's spacing column is not ink
    float start = centred ? (x0 + x1) * 0.5f - total * fpx / 2 : (float)x0;
    // a translation longer than the room the game's drawing area leaves it: letters one font pixel closer, and if that
    // is still too long the area widened for this line, so the whole word shows (the game's box is only where it
    // draws, nothing else is cut by it)
    int squeeze = 0;
    const float lo = (float)ds.clip_x1, hi = (float)(ds.clip_x2 + 1);
    auto fits = [&] { return start >= lo && start + total * fpx <= hi; };
    if (translated && !fits() && s_line.size() > 1) {
        squeeze = 1;
        total -= (int)s_line.size() - 1;
        start = centred ? (x0 + x1) * 0.5f - total * fpx / 2 : (float)x0;
    }
    // a left-set translation longer than the English line: centred on where the English was, and its right end no
    // further than a few pixels past the English one (the game may draw something right after it, HOME's tiles)
    if (translated && !centred && total * fpx > x1 - x0) {
        if (!squeeze && s_line.size() > 1) { squeeze = 1; total -= (int)s_line.size() - 1; }
        start = (x0 + x1) * 0.5f - total * fpx / 2;
        start = std::min(start, x1 + 4.f - total * fpx);
        start = std::max(start, lo);
    }
    const bool widen = translated && !fits();
    for (size_t i = 0; i < s_line.size(); i++) {
        if (i > 0 && word_of[i] != word_of[i - 1]) pen += PIXEL_SPACE;
        W2Prim p = s_line[i].p;
        const HdGlyph& g = *s_line[i].g;
        if (widen) {
            p.ds.clip_x1 = (s16)std::min<int>(p.ds.clip_x1, (int)std::floor(start));
            p.ds.clip_x2 = (s16)std::max<int>(p.ds.clip_x2, (int)std::ceil(start + total * fpx));
        }
        // the sprite's left outline column at the game's edge: a masked scrolling text (briefings) never draws left of it
        p.v[0].x = (s32)std::lround(start + pen * fpx);
        p.v[0].y = base - ((PIXEL_TOP + 3) * g.vp + 2) / 4;
        p.w = g.vw;
        p.h = g.vh;
        pen += g.vadv - squeeze;
w2_submit(p);
    }
    s_line.clear();
}

// a sprite of a letter the pixel font draws: held for its line (true), or anything else: the line before goes out first
static bool text_take(const W2Prim& p) {
    const HdGlyph* g = p.kind == W2_RECT && p.ds.glyph >= 0 ? hd_text_glyph(p.ds.glyph) : nullptr;
    if (!g || !g->vw) { text_flush(); return false; }
    if (!s_line.empty()) {
        const W2Prim& a = s_line.back().p;
        const HdGlyph& ga = *s_line.back().g;
        const bool same = ga.font == g->font && ga.vsq == g->vsq &&
                          std::abs((2 * a.v[0].y + a.h) - (2 * p.v[0].y + p.h)) <= std::max(a.h, p.h) && // overlapping rows
                          std::max(p.v[0].x - (a.v[0].x + a.w), a.v[0].x - (p.v[0].x + p.w)) < 3 * a.h && a.ds.clip_x1 == p.ds.clip_x1 &&
                          a.ds.clip_y1 == p.ds.clip_y1 && a.flags == p.flags && a.col == p.col;
        if (!same) text_flush();
    }
    s_line.push_back({p, g});
    return true;
}

static void draw_polygon() {
    text_flush();
    u32 cmd = s_cmd[0] >> 24;
    bool gouraud = cmd & 0x10, quad = cmd & 0x08, tex = cmd & 0x04, semi = cmd & 0x02, raw = cmd & 0x01;
    int n = quad ? 4 : 3;
    Vertex v[4] = {};
    int i = 1;
    u32 col0 = s_cmd[0] & 0xFFFFFF;
    u32 uvw[4] = {0, 0, 0, 0};
    for (int k = 0; k < n; k++) {
        if (k > 0 && gouraud) col0 = s_cmd[i++] & 0xFFFFFF;
        u32 xy = s_cmd[i++];
        v[k].x = sx11(xy) + s_offx;
        v[k].y = sx11(xy >> 16) + s_offy;
        v[k].r = (u8)col0; v[k].g = (u8)(col0 >> 8); v[k].b = (u8)(col0 >> 16);
        v[k].u = v[k].v = 0;
        if (tex) { uvw[k] = s_cmd[i++]; v[k].u = (u8)uvw[k]; v[k].v = (u8)(uvw[k] >> 8); }
        if (!gouraud) col0 = s_cmd[0] & 0xFFFFFF;
    }
    if (tex) {
        st.clut = (u16)(uvw[0] >> 16);
        set_texpage(uvw[1] >> 16);
    }
    if (g_gpu_skip_draw) return; // online: another player's view (the state above is still set, as the game expects)
    if (g_pgxp && !g_gpu_flat2d) pgxp_apply(v, n);
    int flags = (tex ? PF_TEXTURED : 0) | (semi ? PF_SEMI : 0) | (raw && tex ? PF_RAW : 0) | (gouraud ? PF_GOURAUD : 0);
    if (tex && (s_e1 & 0x800) && s_tex_disable_allowed) flags &= ~PF_TEXTURED;
    GpuDrawState ds = st;
    ds.dither = (s_e1 & 0x200) && ((flags & PF_GOURAUD) || ((flags & PF_TEXTURED) && !(flags & PF_RAW)));
    if (tex) {
        int u0 = 255, v0 = 255, u1 = 0, v1 = 0, x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
        for (int k = 0; k < n; k++) {
            u0 = std::min<int>(u0, v[k].u); u1 = std::max<int>(u1, v[k].u); v0 = std::min<int>(v0, v[k].v); v1 = std::max<int>(v1, v[k].v);
            x0 = std::min(x0, v[k].x); x1 = std::max(x1, v[k].x); y0 = std::min(y0, v[k].y); y1 = std::max(y1, v[k].y);
        }
        icons_trace(quad ? "quad" : "tri", x0, y0, x1 - x0, y1 - y0, u0, v0, u1 + 1, v1 + 1, flags, ds);
        if (quad) { icons_apply(ds, u0, v0, u1 - u0, v1 - v0); if (ds.icon < 0) icons_apply(ds, u0, v0, u1 - u0 + 1, v1 - v0 + 1); }
    }
    w2_submit(W2Prim{W2_POLY, (u8)n, false, false, flags, {v[0], v[1], v[2], v[3]}, 0, 0, 0, ds});
}

static void draw_rect() {
    u32 cmd = s_cmd[0] >> 24;
    bool tex = cmd & 0x04, semi = cmd & 0x02, raw = cmd & 0x01;
    int size = (cmd >> 3) & 3;
    int i = 1;
    u32 xy = s_cmd[i++];
    s32 x = sx11(xy) + s_offx, y = sx11(xy >> 16) + s_offy;
    u8 u = 0, vv = 0;
    if (tex) { u32 uv = s_cmd[i++]; u = (u8)uv; vv = (u8)(uv >> 8); st.clut = (u16)(uv >> 16); }
    if (g_gpu_skip_draw) return;
    s32 w, h;
    switch (size) {
    case 0: { u32 wh = s_cmd[i++]; w = wh & 0x3FF; h = (wh >> 16) & 0x1FF; break; }
    case 1: w = h = 1; break;
    case 2: w = h = 8; break;
    default: w = h = 16; break;
    }
    if (w == 0 || h == 0) return;
    u32 col = s_cmd[0] & 0xFFFFFF;
    int flags = (tex ? PF_TEXTURED : 0) | (semi ? PF_SEMI : 0) | (raw && tex ? PF_RAW : 0);
    GpuDrawState ds = st;
    ds.dither = false;
    if (tex && !(s_e1 & 0x3000)) {
        icons_apply(ds, u, vv, w, h);   // button prompts follow the input device
        hd_text_apply(ds, u, vv, w, h); // letters drawn from their HD reconstruction
    }
    if (!tex && gpu_tracing()) plog("  rect color %06X\n", col);
    icons_trace("rect", x, y, w, h, u, vv, u + w, vv + h, flags, ds);
    const W2Prim p{W2_RECT, 1, ((s_e1 >> 12) & 1) != 0, ((s_e1 >> 13) & 1) != 0, flags, {Vertex{x, y, 0, 0, 0, u, vv}}, w, h, col, ds};
    if (!text_take(p)) w2_submit(p);
}

static void draw_line_seg(u32 c0, u32 xy0, u32 c1, u32 xy1, bool semi, bool gouraud) {
    text_flush();
    if (g_gpu_skip_draw) return;
    Vertex a, b;
    a.x = sx11(xy0) + s_offx; a.y = sx11(xy0 >> 16) + s_offy;
    b.x = sx11(xy1) + s_offx; b.y = sx11(xy1 >> 16) + s_offy;
    a.r = (u8)c0; a.g = (u8)(c0 >> 8); a.b = (u8)(c0 >> 16);
    if (!gouraud) c1 = c0;
    b.r = (u8)c1; b.g = (u8)(c1 >> 8); b.b = (u8)(c1 >> 16);
    a.u = a.v = b.u = b.v = 0;
    if (std::abs(a.x - b.x) >= 1024 || std::abs(a.y - b.y) >= 512) return;
    GpuDrawState ds = st;
    ds.dither = (s_e1 & 0x200) && gouraud;
    int flags = (semi ? PF_SEMI : 0) | (gouraud ? PF_GOURAUD : 0);
    w2_submit(W2Prim{W2_LINE, 2, false, false, flags, {a, b}, 0, 0, 0, ds});
}

static int cmd_length(u32 w) {
    u32 c = w >> 24;
    if (c >= 0x20 && c < 0x40) {
        bool g = c & 0x10, q = c & 0x08, t = c & 0x04;
        int n = q ? 4 : 3;
        return 1 + n * (1 + (t ? 1 : 0)) + (g ? n - 1 : 0);
    }
    if (c >= 0x40 && c < 0x60) {
        if (c & 0x08) return -1; // polyline, variable
        return (c & 0x10) ? 4 : 3;
    }
    if (c >= 0x60 && c < 0x80) {
        int len = 2;
        if (c & 0x04) len++;
        if (((c >> 3) & 3) == 0) len++;
        return len;
    }
    if (c == 0x02) return 3;
    if (c >= 0x80 && c < 0xA0) return 4;
    if (c >= 0xA0 && c < 0xE0) return 3;
    return 1;
}

static void exec_command() {
    u32 w = s_cmd[0];
    u32 c = w >> 24;
    if (c > 0x01 && (c < 0x20 || c >= 0x80) && (c < 0xE1 || c > 0xE6)) { text_flush(); w2_flush(); } // fills, copies, transfers: the HUD first
    if (c >= 0x20 && c < 0x40) { draw_polygon(); return; }
    if (c >= 0x60 && c < 0x80) { draw_rect(); return; }
    if (c >= 0x40 && c < 0x60) {
        bool g = c & 0x10, semi = c & 0x02;
        if (g) draw_line_seg(s_cmd[0], s_cmd[1], s_cmd[2], s_cmd[3], semi, true);
        else draw_line_seg(s_cmd[0], s_cmd[1], s_cmd[0], s_cmd[2], semi, false);
        return;
    }
    switch (c) {
    case 0x00: case 0x01: break;
    case 0x02: {
        u32 xy = s_cmd[1], wh = s_cmd[2];
        int x = xy & 0x3F0, y = (xy >> 16) & 0x1FF;
        int fw = ((wh & 0x3FF) + 0xF) & ~0xF, fh = (wh >> 16) & 0x1FF;
        shared_fill(x, y, fw, fh, w & 0xFFFFFF); // also for another player's view: the same on every machine
        if (g_gpu_skip_draw) break;
        if (gpu_tracing()) plog("  fill %d,%d %dx%d c=%06X\n", x, y, fw, fh, w & 0xFFFFFF);
        if (g_interp_on) interp_rec_fill(x, y, fw, fh, w & 0xFFFFFF);
        g_renderer->fill(x, y, fw, fh, w & 0xFFFFFF);
        break;
    }
    case 0x1F: s_irq = true; irq_raise(IRQ_GPU); break;
    case 0xE1: s_e1 = w & 0x3FFF; st.texpage = (u16)s_e1; break;
    case 0xE2: st.tex_mask_x = w & 0x1F; st.tex_mask_y = (w >> 5) & 0x1F; st.tex_off_x = (w >> 10) & 0x1F; st.tex_off_y = (w >> 15) & 0x1F; break;
    case 0xE3: st.clip_x1 = w & 0x3FF; st.clip_y1 = (w >> 10) & 0x1FF; break;
    case 0xE4: st.clip_x2 = w & 0x3FF; st.clip_y2 = (w >> 10) & 0x1FF; break;
    case 0xE5: s_offx = (s16)sx11(w); s_offy = (s16)sx11(w >> 11); break;
    case 0xE6:
        st.set_mask = w & 1; st.check_mask = (w >> 1) & 1;
        if (gpu_tracing()) plog("  e6 %X\n", w & 3);
        break;
    default:
        if (c >= 0x80 && c < 0xA0) {
            u32 s = s_cmd[1], d = s_cmd[2], wh = s_cmd[3];
            int cw = ((wh & 0x3FF) - 1) & 0x3FF, ch = (((wh >> 16) & 0x1FF) - 1) & 0x1FF;
            if (gpu_tracing()) plog("  copy %d,%d -> %d,%d %dx%d\n", s & 0x3FF, (s >> 16) & 0x1FF, d & 0x3FF, (d >> 16) & 0x1FF, cw + 1, ch + 1);
            shared_copy(s & 0x3FF, (s >> 16) & 0x1FF, d & 0x3FF, (d >> 16) & 0x1FF, cw + 1, ch + 1);
            g_renderer->vram_copy(s & 0x3FF, (s >> 16) & 0x1FF, d & 0x3FF, (d >> 16) & 0x1FF, cw + 1, ch + 1, st);
            icons_vram_changed();
            hd_text_vram_changed();
        } else if (c >= 0xA0 && c < 0xC0) {
            u32 xy = s_cmd[1], wh = s_cmd[2];
            s_up_x = xy & 0x3FF; s_up_y = (xy >> 16) & 0x1FF;
            s_up_w = (((wh & 0x3FF) - 1) & 0x3FF) + 1;
            s_up_h = ((((wh >> 16) & 0x1FF) - 1) & 0x1FF) + 1;
            s_up_total = s_up_w * s_up_h;
            s_up_n = 0;
            s_up_buf.resize(s_up_total + 1);
            s_upload = true;
        } else if (c >= 0xC0 && c < 0xE0) {
            u32 xy = s_cmd[1], wh = s_cmd[2];
            s_dn_x = xy & 0x3FF; s_dn_y = (xy >> 16) & 0x1FF;
            s_dn_w = (((wh & 0x3FF) - 1) & 0x3FF) + 1;
            s_dn_h = ((((wh >> 16) & 0x1FF) - 1) & 0x1FF) + 1;
            s_dn_total = s_dn_w * s_dn_h;
            s_dn_i = 0;
            if (gpu_tracing()) plog("  read %d,%d %dx%d\n", s_dn_x, s_dn_y, s_dn_w, s_dn_h);
            s_dn_shared = netplay_active();
            if (!s_dn_shared) g_renderer->vram_read(s_dn_x, s_dn_y, s_dn_w, s_dn_h);
            s_download = true;
        }
        break;
    }
}

static void finish_upload() {
    s_upload = false;
    if (gpu_tracing()) plog("  write %d,%d %dx%d\n", s_up_x, s_up_y, s_up_w, s_up_h);
    shared_write(s_up_x, s_up_y, s_up_w, s_up_h, s_up_buf.data());
    // what the renderer draws may differ (cdrom.cpp: Four Fords' loading picture); the shared VRAM has the game's
    g_renderer->vram_write(s_up_x, s_up_y, s_up_w, s_up_h, extra_loading(s_up_x, s_up_y, s_up_w, s_up_h, s_up_buf.data()), st);
    icons_vram_changed();
    hd_text_vram_changed();
}

// A rectangle of VRAM written from outside the GP0 stream (cdrom.cpp: the Four Fords label): what a finished upload
// does, without touching a command or an upload the game has under way
void gpu_vram_write(int x, int y, int w, int h, const u16* data) {
    w2_flush();
    shared_write(x, y, w, h, data);
    g_renderer->vram_write(x, y, w, h, data, st);
    icons_vram_changed();
    hd_text_vram_changed();
}

void gpu_gp0(u32 w) {
    if (s_upload) {
        for (int k = 0; k < 2 && s_up_n < s_up_total; k++) s_up_buf[s_up_n++] = (u16)(w >> (16 * k));
        if (s_up_n >= s_up_total) finish_upload();
        return;
    }
    if (s_cmd_len == 0) {
        s_cmd[0] = w;
        s_cmd_len = 1;
        s_cmd_need = cmd_length(w);
        s_polyline = s_cmd_need < 0;
        if (!s_polyline && s_cmd_need == 1) { exec_command(); s_cmd_len = 0; }
        return;
    }
    if (s_polyline) {
        u32 c = s_cmd[0] >> 24;
        bool g = c & 0x10;
        // terminator is accepted where a new vertex starts (after the first segment)
        int per = g ? 2 : 1;
        bool at_vertex = s_cmd_len >= (g ? 4 : 3) && ((s_cmd_len - 1) % per) == 0;
        if (at_vertex && (w & 0xF000F000) == 0x50005000) { s_cmd_len = 0; return; }
        s_cmd[s_cmd_len++] = w;
        // draw the newest segment when it is complete
        if (g) {
            if (s_cmd_len >= 4 && (s_cmd_len % 2) == 0) {
                int n = s_cmd_len;
                draw_line_seg(s_cmd[n - 4], s_cmd[n - 3], s_cmd[n - 2], s_cmd[n - 1], c & 0x02, true);
                if (s_cmd_len >= 62) { s_cmd[0] = (s_cmd[n - 2] & 0xFFFFFF) | (s_cmd[0] & 0xFF000000); s_cmd[1] = s_cmd[n - 1]; s_cmd_len = 2; }
            }
        } else {
            if (s_cmd_len >= 3) {
                int n = s_cmd_len;
                draw_line_seg(s_cmd[0], s_cmd[n - 2], s_cmd[0], s_cmd[n - 1], c & 0x02, false);
                if (s_cmd_len >= 62) { s_cmd[1] = s_cmd[n - 1]; s_cmd_len = 2; }
            }
        }
        return;
    }
    s_cmd[s_cmd_len++] = w;
    if (s_cmd_len >= s_cmd_need) {
        exec_command();
        s_cmd_len = 0;
    }
}

void gpu_gp1(u32 v) {
    w2_flush();
    u32 c = (v >> 24) & 0x3F;
    switch (c) {
    case 0x00: gpu_reset(); break;
    case 0x01: s_cmd_len = 0; s_upload = false; break;
    case 0x02: s_irq = false; break;
    case 0x03: s_disp_off = v & 1; break;
    case 0x04: s_dma_dir = v & 3; break;
    case 0x05: {
        u32 ox = s_disp_x, oy = s_disp_y;
        s_disp_x = v & 0x3FE; s_disp_y = (v >> 10) & 0x1FF;
        if (s_disp_x != ox || s_disp_y != oy) { // a finished frame is shown
            interp_flip(gpu_display());
            fps_game_frame();
            s_flips++;
            w2_flip();
        }
        if (gpu_tracing()) {
            plog("  display %d,%d\n", s_disp_x, s_disp_y);
            static int stacks = 0; // the first few flips: who presents (finds the game's main loop)
            if (stacks++ < 2) { void platform_log_stack_here(); platform_log_stack_here(); }
        }
        break;
    }
    case 0x06: s_hrange = v & 0xFFFFFF; break;
    case 0x07: s_vrange = v & 0xFFFFF; break;
    case 0x08: set_display_mode(v & 0x7F); break;
    case 0x09: s_tex_disable_allowed = v & 1; break;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F:
        switch (v & 7) {
        case 2: s_gpuread = st.tex_mask_x | (st.tex_mask_y << 5) | (st.tex_off_x << 10) | (st.tex_off_y << 15); break;
        case 3: s_gpuread = st.clip_x1 | (st.clip_y1 << 10); break;
        case 4: s_gpuread = st.clip_x2 | (st.clip_y2 << 10); break;
        case 5: s_gpuread = ((u32)s_offx & 0x7FF) | (((u32)s_offy & 0x7FF) << 11); break;
        case 7: s_gpuread = 2; break;
        }
        break;
    default: break;
    }
}

u32 gpu_read_data() {
    if (!s_download) return s_gpuread;
    const u16* src = s_dn_shared ? s_vram_shared : s_vram;
    u32 v = 0;
    for (int k = 0; k < 2; k++) {
        if (s_dn_i < s_dn_total) {
            int x = (s_dn_x + s_dn_i % s_dn_w) & 1023, y = (s_dn_y + s_dn_i / s_dn_w) & 511;
            v |= (u32)src[y * 1024 + x] << (16 * k);
            s_dn_i++;
        }
    }
    if (s_dn_i >= s_dn_total) s_download = false;
    s_gpuread = v;
    return v;
}

void gpu_dma_write(const u32* words, int n) {
    for (int i = 0; i < n; i++) {
        if (s_upload) {
            // fast path for large uploads
            while (i < n && s_up_n + 2 <= s_up_total) {
                s_up_buf[s_up_n++] = (u16)words[i];
                s_up_buf[s_up_n++] = (u16)(words[i] >> 16);
                i++;
            }
            if (i >= n) { if (s_up_n >= s_up_total) finish_upload(); break; }
        }
        gpu_gp0(words[i]);
    }
}

u32 gpu_read(u32 off) {
    if (off == 0) return gpu_read_data();
    return gpustat();
}

void gpu_write(u32 off, u32 v) {
    if (off == 0) gpu_gp0(v);
    else gpu_gp1(v);
}
