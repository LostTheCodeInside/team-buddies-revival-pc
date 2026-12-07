// online_view.cpp - online play: every machine shows only its own player's view, full screen.
//
// The game draws a match once per view. Its frame loop (f_ENG_800A0958) builds view 0 and sends it to the GPU, then
// view 1 and so on; what all players share (timer, messages) is built first in the last round and goes out with the
// last view. Two things turn that into one full-screen picture per machine:
//   1. The split layout is set to "one full-screen view" for the whole match. That is emulated state, so every
//      machine does the same write at the same point (before each step of the match loop, f_SYS_80039C64); the
//      game then creates all views full screen, on top of each other.
//   2. The port leaves out the primitives of the other players' views. Which primitives belong to a view is known
//      from where the game put them: the primitive buffer's write position before and after the view's two build
//      functions. This never touches emulated memory; the machines differ only in what they draw.
//   3. The radar stays, without the other players' units and the other teams' bases (online_radar_mark): nobody
//      sees where the others are, but everyone sees the map, their own base and their own team. With 3 or more
//      players it moves to a corner, is drawn as a circle and turns red while this player's base is under attack
//      (radar_move). With 3 or more players the rest of the HUD is drawn like the 2-player one too (hud_2p). Also
//      drawing only.
//   4. Building views 3 and 4 takes no emulated time (view_build_begin): with them a step of the match took longer
//      than its 2 vblanks, so matches of 4 ran in slow motion. No event runs inside such a build; when it is done the
//      clock is put back. Every machine does this alike (part of the online protocol, netplay.cpp PROTO).
// Offline nothing changes: without a session the layout and the clock are left alone and no primitive is left out.
#include "psx.h"
#include "region.h"
#include "platform_common.h"
#include "rec.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

bool g_view_filter;
bool g_gpu_skip_draw;
bool g_gpu_flat2d;
extern u64 g_dbg_frames;

namespace {

const u32 CFG = ra(0x8004B394u);       // match setup: u16 +0 views, u16 +2 human players, u32 +8 split layout (0 = full screen)
inline u32 links() { return g_six ? 0x8000B000u : ra(0x800BB37Cu); }   // per view 12 bytes: view, camera, player
const u32 DRAW_BUF = ra(0x80042F50u);  // -> frame buffer record in use; its first word = where the next primitive goes
const u32 SCREEN_W = ra(0x80046B2Cu), SCREEN_H = ra(0x80046B2Eu); // u16 each
const u32 MAX_VIEWS = 6;   // four in the game; six with g_six (six.cpp)

struct Range { u32 lo, hi, view; };
Range s_range[16];  // primitives built since the last list that drew some of them
int s_ranges;
u32 s_open_lo, s_open_view;
const u32 FREE_VIEWS = 2;        // from this view on building one takes no time
const u64 FREE_MAX = 1000000;    // instructions; the longest builds take about 220000. One that waits for something
                                 // runs into this: then events go on and it costs its time
u64 s_open_at, s_open_next;      // clock and next event when the build began
bool s_free;                     // the open build takes no time
bool s_drawn;       // the list being sent holds primitives of these ranges
u32 s_local;        // view of this machine's player
u32 s_first;        // lowest primitive of a view in this list: what lies below was built before it, for everyone
int s_timer_from, s_timer_x; // where the shared match timer sits with 2+ players (y; -1 = where it belongs already)

// The radar. The marks of the other players' units are left out, found like the views: the primitive buffer's write
// position when the game's mark function starts and when it returns (online_radar_mark), for the calls from the
// loops over the units (2 players: one circle per view, ENG 80089240; 3 or more: one rectangle for all, ENG
// 80089C50). The other teams' bases (the computer teams' too) are left out the same way, for the calls from the
// loops over the bases in the same functions; those pass a copy of the base's position, so the base is found by
// it (base_team). Everything else on it stays: this player's base, crates, Capture's neutral units, this
// player's team.
// The rectangle sits in the middle of the screen, where the views met; online it goes to the top left corner. It is
// found by its background, then the marks drawn on it after that in the same list move with it.
struct Box { int x0, y0, x1, y1; };
Box s_radar;
bool s_radar_on;
bool s_rect;      // the radar found in this list is the rectangle
struct Span { u32 lo, hi; };
Span s_hide[128]; // primitives of the marks left out, since the last list that drew some of them
Span s_menu[8];   // the online menus: the other players' dialogs (every machine builds all of them), for the next list
int s_menus;
bool s_menu_list; // the list going out is the menus'
int s_hides;
u32 s_mark_lo;    // where the open mark began (s_mark_open: it is one to leave out)
bool s_mark_open;
const u32 UNIT_MARK_2P = ra(0x8008960Cu), UNIT_MARK_3P = ra(0x80089D0Cu); // where the unit loops' calls return to
const u32 BASE_MARK_2P = ra(0x80089A64u), BASE_MARK_2P_B = ra(0x80089A8Cu), BASE_MARK_3P = ra(0x80089FC0u); // the base loops'
const u32 BASES = ra(0x801166A0u), BASE_N = ra(0x8011669Cu), BASE_SIZE = 328;
const u32 TEAMS = ra(0x800BAC58u), TEAM_SIZE = 228, PLAYER_TEAMS = ra(0x800BDFBCu), NOW = ra(0x800BDF9Cu);
const int RADAR_X = 70, RADAR_Y = 25, RADAR_W = 128, RADAR_H = 64; // online: the 2-player circle's box

inline u32 rd32(u32 a) { u32 v; memcpy(&v, g_ram + (a & 0x1FFFFC), 4); return v; }
inline u32 rd16(u32 a) { u16 v; memcpy(&v, g_ram + (a & 0x1FFFFE), 2); return v; }

u32 prim_pos() { return rd32(rd32(DRAW_BUF)) & 0x1FFFFF; }
inline bool in_ram(u32 a) { return a >= 0x80000000u && a < 0x80200000u; }

// this machine's player's team: the view's player (+8), the unit it steers (+0), its team (+792); 0 if none
u32 local_team() {
    const u32 p = rd32(links() + 12 * s_local + 8), u = in_ram(p) ? rd32(p) : 0;
    return in_ram(u) ? rd32(u + 792) : 0;
}

// Is this machine's player's base under attack? What the 2-player radar turns red for (ENG 80089240): its base
// (team +216) was hit (base +320, the clock at 800BDF9C) less than 200 ticks ago.
bool base_hit() {
    const u32 t = local_team(), b = in_ram(t) ? rd32(t + 216) : 0;
    return in_ram(b) && rd32(NOW) - rd32(b + 320) < 200;
}

bool hidden(u32 addr) {
    for (int i = 0; i < s_hides; i++)
        if (addr >= s_hide[i].lo && addr < s_hide[i].hi) return true;
    return false;
}

inline u32 moved(u32 xy, int dx, int dy) {
    return (u32)(u16)((s16)xy + dx) | (u32)(u16)((s16)(xy >> 16) + dy) << 16;
}

// One letter of a text line at height y: a 5-word packet (texture page + sprite), 24 bytes with its tag.
bool letter_at(u32 a, int y) {
    return a >= 0x18 && a < 0x1FFFE0 && rd32(a) >> 24 == 5 && rd32(a + 4) >> 24 == 0xE1 && rd32(a + 8) >> 26 == 0x19 &&
           (s16)(rd32(a + 12) >> 16) == y;
}

// Is the letter at a part of a button prompt ("press X to continue")? Those lines hold a button picture, 24 wide;
// the letters of one line lie next to each other in memory.
bool prompt_line(u32 a, int y) {
    for (int dir = -24; dir <= 24; dir += 48)
        for (u32 p = a, i = 0; i < 40 && letter_at(p, y); i++, p += dir)
            if ((rd32(p + 20) & 0xFFFF) == 24) return true;
    return false;
}

// The box of a quad's four vertices (w[i], w[i + step], ...); false if they are not the corners of an upright rectangle.
bool quad_box(const u32* w, int i, int step, Box& b) {
    int x[4], y[4];
    for (int k = 0; k < 4; k++) x[k] = (s16)w[i + k * step], y[k] = (s16)(w[i + k * step] >> 16);
    b = {x[0], y[0], x[0], y[0]};
    for (int k = 1; k < 4; k++) {
        b.x0 = x[k] < b.x0 ? x[k] : b.x0, b.x1 = x[k] > b.x1 ? x[k] : b.x1;
        b.y0 = y[k] < b.y0 ? y[k] : b.y0, b.y1 = y[k] > b.y1 ? y[k] : b.y1;
    }
    for (int k = 0; k < 4; k++)
        if ((x[k] != b.x0 && x[k] != b.x1) || (y[k] != b.y0 && y[k] != b.y1)) return false;
    return true;
}

bool on_radar(u32 xy, int m = 8) {
    const int x = (s16)xy, y = (s16)(xy >> 16);
    return x >= s_radar.x0 - m && x < s_radar.x1 + m && y >= s_radar.y0 - m && y < s_radar.y1 + m;
}

// The radar's marks come from one corner of the HUD texture (clut << 16 | v << 8 | u).
bool hud_uv(u32 cu) {
    const u32 u = cu & 0xFF, v = (cu >> 8) & 0xFF;
    return u >= 128 && u < 160 && v >= 112 && v < 128;
}

// Is the packet after the one at a a radar mark (texture page + sprite)?
bool mark_follows(u32 a) {
    const u32 nx = rd32(a) & 0x1FFFFC;
    return rd32(nx) >> 24 >= 5 && rd32(nx + 4) >> 24 == 0xE1 && ((rd32(nx + 8) >> 24) & ~2u) == 0x64 && hud_uv(rd32(nx + 16));
}

// Is this packet part of the radar? Its background: with 3-4 players one dark see-through rectangle (after a
// texture page) with the marks right after it, with 2 a grey circle in four 64x32 quarters. On it: small sprites
// from the HUD texture's corner (bases, players) and dots. Around the circle: the arrows to what lies outside it, whose
// tips are 76 x 38 from the middle of the 128 x 64 circle (ENG 80088E24).
bool radar_part(u32 addr, const u32* w, u32 n) {
    Box b;
    const bool bg = (n == 6 && w[0] >> 24 == 0xE1 && w[1] >> 24 == 0x2A && quad_box(w, 2, 1, b) && b.x1 - b.x0 >= 96 &&
                     b.x1 - b.x0 <= 160 && b.y1 - b.y0 >= 48 && b.y1 - b.y0 <= 80 && mark_follows(addr)) ||
                    (n == 9 && w[0] == 0x2E606060 && quad_box(w, 1, 2, b) && b.x1 - b.x0 == 64 && b.y1 - b.y0 == 32);
    if (bg) {
        if (!s_radar_on) s_radar = b, s_radar_on = true;
        s_radar = {b.x0 < s_radar.x0 ? b.x0 : s_radar.x0, b.y0 < s_radar.y0 ? b.y0 : s_radar.y0,
                   b.x1 > s_radar.x1 ? b.x1 : s_radar.x1, b.y1 > s_radar.y1 ? b.y1 : s_radar.y1};
        return true;
    }
    if (!s_radar_on) return false;
    const u32 o = w[0] >> 24 == 0xE1 ? 1 : 0; // a texture page first
    if (n <= o) return false;
    const u32 cmd = (w[o] >> 24) & ~2u;           // see-through or not
    if (cmd == 0x64 && n - o >= 4)                // sprite, any size
        return on_radar(w[o + 1]) && hud_uv(w[o + 2]) && (w[o + 3] & 0xFFFF) <= 16 && (w[o + 3] >> 16) <= 8;
    if (cmd == 0x74 && n - o >= 3) return on_radar(w[o + 1]) && hud_uv(w[o + 2]); // 8x8 sprite
    if (o) return false;
    if (cmd == 0x60 && n >= 3) return on_radar(w[1]) && (w[2] & 0xFFFF) <= 8 && (w[2] >> 16) <= 4; // dot
    if (cmd == 0x68 && n >= 2) return on_radar(w[1]);                                                // 1x1 dot
    if (cmd == 0x20 && n == 4) return on_radar(w[1], 13) && on_radar(w[2], 13) && on_radar(w[3], 13); // arrow
    return false;
}

// The rectangle radar (3 or more players) is drawn as a circle where the 2-player one is, of its size, red while this
// player's base is under attack. The game's rectangle is left out and a fan of see-through triangles goes to the GPU
// in its place (same colour, same blend); the marks keep their size (a base gets the 2-player one) and move toward the
// middle, so that the rectangle's corners fit in the circle. Only what is drawn changes. Returns whether the packet
// is a part of the radar.
const int RADAR_FAN = 48;      // triangles of the circle
float s_ox, s_oy, s_nx, s_ny;  // the rectangle's middle, the circle's middle
float s_k = 1;                 // the marks' distance from the middle, scaled

// the top left corner of a mark (half its size: hw, hh) on the circle
u32 placed(u32 xy, float hw, float hh) {
    const float x = (float)(s16)xy + hw, y = (float)(s16)(xy >> 16) + hh;
    const int nx = (int)lroundf(s_nx + (x - s_ox) * s_k - hw), ny = (int)lroundf(s_ny + (y - s_oy) * s_k - hh);
    return (u32)(u16)(s16)nx | (u32)(u16)(s16)ny << 16;
}

void radar_circle(u32 addr, u32* w) {
    const float a = (float)(s_radar.x1 - s_radar.x0) / 2, b = (float)(s_radar.y1 - s_radar.y0) / 2;
    const float sw = (float)std::max<u32>(rd16(SCREEN_W), 1), sh = (float)std::max<u32>(rd16(SCREEN_H), 1);
    const float px = 4 / sw, py = 3 / sh;       // a 4:3 picture: the size of one unit across and down
    const float rx = (float)RADAR_W / 2, ry = (float)RADAR_H / 2;
    s_ox = (float)(s_radar.x0 + s_radar.x1) / 2, s_oy = (float)(s_radar.y0 + s_radar.y1) / 2;
    s_nx = (float)RADAR_X + rx, s_ny = (float)RADAR_Y + ry;
    s_k = (rx - 3) * px / std::max(hypotf(a * px, b * py), 1e-6f);
    const u32 colour = base_hit() ? 0x0000FFu : (w[1] & 0xFFFFFFu);
    u32 rim[RADAR_FAN + 1];
    for (int i = 0; i <= RADAR_FAN; i++) {
        const float t = 6.2831853f * (float)(i % RADAR_FAN) / RADAR_FAN;
        rim[i] = (u32)(u16)(s16)lroundf(s_nx + rx * cosf(t)) | (u32)(u16)(s16)lroundf(s_ny + ry * sinf(t)) << 16;
    }
    const u32 mid = (u32)(u16)(s16)lroundf(s_nx) | (u32)(u16)(s16)lroundf(s_ny) << 16;
    const bool skip = g_gpu_skip_draw;
    g_gpu_skip_draw = false;
    g_gpu_flat2d = true; // a corner of the fan can lie on a position the 3D world's vertices just had: still the HUD
    g_gpu_packet = addr;
    gpu_dma_write(w, 1); // the rectangle's texture page: its blend
    for (int i = 0; i < RADAR_FAN; i++) {
        const u32 tri[4] = {0x22000000u | colour, mid, rim[i], rim[i + 1]};
        gpu_dma_write(tri, 4);
    }
    g_gpu_packet = 0;
    g_gpu_flat2d = false;
    g_gpu_skip_draw = skip;
    // the rectangle itself: no-ops. (Collapsed to a point it was still a polygon: with the point on a position the
    // 3D world had just used, the widescreen 2D pass drew the circle held before it as the world's.)
    for (u32 k = 1; k < 6; k++) w[k] = 0;
}

bool radar_move(u32 addr, u32* w, u32 n) {
    const bool was = s_radar_on;
    if (!radar_part(addr, w, n)) return false;
    if (!was) s_rect = n == 6;
    if (!s_rect) return true;
    if (!was) {
        radar_circle(addr, w);
        return true;
    }
    const u32 o = w[0] >> 24 == 0xE1 ? 1 : 0;
    const u32 cmd = (w[o] >> 24) & ~2u;
    if (cmd == 0x64 && n - o >= 4) {
        w[o + 1] = placed(w[o + 1], (float)(w[o + 3] & 0xFFFF) / 2, (float)(w[o + 3] >> 16) / 2);
        if ((w[o + 2] & 0xFFFF) == (120u << 8 | 136) && w[o + 3] == (4u << 16 | 8)) { // a base: 16 x 8, as with 2
            w[o + 1] = moved(w[o + 1], -4, -2);
            w[o + 3] = 8u << 16 | 16;
        }
    } else if (cmd == 0x74 && n - o >= 3) {
        w[o + 1] = placed(w[o + 1], 4, 4);
    } else if (cmd == 0x60 && n >= 3) {
        w[1] = placed(w[1], (float)(w[2] & 0xFFFF) / 2, (float)(w[2] >> 16) / 2);
    } else if (cmd == 0x68 && n >= 2) {
        w[1] = placed(w[1], 0.5f, 0.5f);
    } else if (cmd == 0x20 && n == 4) { // an arrow: moved whole, by its middle
        float x = 0, y = 0;
        for (u32 k = 1; k <= 3; k++) x += (float)(s16)w[k] / 3, y += (float)(s16)(w[k] >> 16) / 3;
        const int dx = (int)lroundf(s_nx + (x - s_ox) * s_k - x), dy = (int)lroundf(s_ny + (y - s_oy) * s_k - y);
        for (u32 k = 1; k <= 3; k++) w[k] = moved(w[k], dx, dy);
    }
    return true;
}

// With 3 or more players the game draws its small HUD (made for a quarter of the screen). Online, with one view on the
// whole screen, it is drawn like the 2-player HUD: the capsule top right, the ammo and health pictures twice the size
// (the same texture), their numbers and the timer in the big digits (in VRAM all the same), the radar as the 2-player
// circle (radar_circle). Only what is drawn changes.
const u32 DIGITS_BIG = ra(0x801630D0u), DIGITS_SMALL = ra(0x80163238u); // the HUD's digits, 8 bytes each (u, v, w, h): 1-9, 0, :
bool s_hud2;          // this list's HUD is drawn the 2-player way
Box s_icon[4];        // the ammo and health pictures of this list (as the game put them): where their numbers begin
int s_icons;
Box s_cap;            // the capsule of this list (as the game put it)
bool s_cap_on;

inline const u8* glyph(u32 table, int g) { return g_ram + (table & 0x1FFFFF) + g * 8; }

// Are both digit tables there? (small: 10 high on line 22; big: 18 high)
bool digits_ok() {
    for (int g = 0; g < 11; g++)
        if (glyph(DIGITS_SMALL, g)[1] != 22 || glyph(DIGITS_SMALL, g)[3] != 10 || glyph(DIGITS_BIG, g)[3] != 18)
            return false;
    return true;
}

// A digit of the small font: a sprite, after a texture page or not (o: where the sprite begins). Its glyph, or -1.
int small_digit(const u32* w, u32 n, u32& o) {
    o = n && w[0] >> 24 == 0xE1 ? 1 : 0;
    if (n < o + 4 || ((w[o] >> 24) & ~2u) != 0x64 || ((w[o + 2] >> 8) & 0xFF) != 22 || (w[o + 3] >> 16) != 10)
        return -1;
    for (int g = 0; g < 11; g++) {
        const u8* s = glyph(DIGITS_SMALL, g);
        if (s[0] == (w[o + 2] & 0xFF) && s[2] == (w[o + 3] & 0xFFFF)) return g;
    }
    return -1;
}

// The game draws a number from its right end, a sprite per digit. The digits after the one at addr in the list that
// lie left of it (x) on its line (y), nearest first.
struct Digit { int x, w, g; };
int digits_left(u32 addr, int x, int y, Digit* d, int max) {
    int k = 0;
    for (u32 p = rd32(addr) & 0x1FFFFC; k < max && p >= 8 && p < 0x1FFFE0; p = rd32(p) & 0x1FFFFC) {
        u32 q[5], o;
        const u32 n = std::min<u32>(rd32(p) >> 24, 5);
        for (u32 i = 0; i < n; i++) q[i] = rd32(p + 4 + i * 4);
        const int g = small_digit(q, n, o);
        if (g < 0) break;
        const int qx = (s16)q[o + 1], qy = (s16)(q[o + 1] >> 16);
        if (qy != y || qx >= x) break;
        d[k++] = {qx, (int)(q[o + 3] & 0xFFFF), g};
        x = qx;
    }
    return k;
}

// The digit (glyph g at x; d: the k digits left of it) in the big font: the number's left end goes to nx, its line to
// ny; the gaps between its digits stay.
void big_digit(u32* w, u32 o, int g, int x, const Digit* d, int k, int nx, int ny) {
    for (int j = k - 1; j >= 0; j--) nx += glyph(DIGITS_BIG, d[j].g)[2] + (j ? d[j - 1].x : x) - d[j].x - d[j].w;
    const u8* b = glyph(DIGITS_BIG, g);
    w[o + 1] = (u32)(u16)(s16)nx | (u32)(u16)(s16)ny << 16;
    w[o + 2] = (w[o + 2] & 0xFFFF0000u) | (u32)b[1] << 8 | b[0];
    w[o + 3] = (u32)b[3] << 16 | b[2];
}

// A quad (box b) at twice its size plus one, its top left corner at x, y: the 2-player size of a HUD picture.
void doubled(u32* w, const Box& b, int x, int y) {
    for (int k = 1; k < 9; k += 2) {
        const int vx = (s16)w[k], vy = (s16)(w[k] >> 16);
        w[k] = (u32)(u16)(s16)(x + 2 * (vx - b.x0) + (vx == b.x1)) |
               (u32)(u16)(s16)(y + 2 * (vy - b.y0) + (vy == b.y1)) << 16;
    }
}

// A part of the small HUD of this machine's view goes where the 2-player HUD has it (on a 640 wide screen).
void hud_2p(u32 addr, u32* w, u32 n) {
    Box b;
    if (n == 9 && ((w[0] >> 24) & ~3u) == 0x2C && quad_box(w, 1, 2, b)) {
        const u32 page = (w[4] >> 16) & 0x1F, uv = w[2] & 0xFFFF;
        const bool shadow = (w[0] >> 25) & 1; // the see-through copy under the picture
        const int cx = (int)rd16(SCREEN_W) - 125, wide = b.x1 - b.x0;
        if (wide == 15 && page == 0x0C && (uv == 96u << 8 || uv == (96u << 8 | 64))) { // health, ammo
            if (!shadow && s_icons < 4) s_icon[s_icons++] = b;
            doubled(w, b, b.x0 + (shadow ? 11 : 0), b.y0 - (shadow ? 4 : 6));
        } else if (wide == 15 && page == 0x0B && uv == (64u << 8 | 192)) { // the capsule
            s_cap = b, s_cap_on = true;
            doubled(w, b, cx, b.y0);
        } else if (wide <= 15 && b.y1 - b.y0 == 3 && page == 0x0B && uv == (127u << 8 | 234) && s_cap_on) {
            // the capsule's gauge, below it (its texture upside down)
            doubled(w, b, cx + 2 * (b.x0 - s_cap.x0), s_cap.y0 + 2 * (b.y0 - s_cap.y0));
        }
        return;
    }
    u32 o;
    const int g = small_digit(w, n, o);
    if (g < 0) return;
    const int x = (s16)w[o + 1], y = (s16)(w[o + 1] >> 16);
    Digit d[8];
    const int k = digits_left(addr, x, y, d, 8), lx = k ? d[k - 1].x : x;
    for (int i = 0; i < s_icons; i++) // a picture's number: from its left edge, 6 down
        if (lx == s_icon[i].x0 && y == s_icon[i].y0 + 6) return big_digit(w, o, g, x, d, k, lx + 8, y + 1);
}

// test harness: TB_STEP_LOG=1 logs, every 300 vblanks of a match, its steps (150 = full speed) and the longest build
// of each view in instructions
u64 s_cost_max[MAX_VIEWS];
bool step_log() {
    static const bool on = getenv("TB_STEP_LOG") != nullptr;
    return on;
}
void log_step() {
    static u64 from;
    static u32 steps;
    if (g_dbg_frames < from || g_dbg_frames - from > 400) from = g_dbg_frames, steps = 0; // another match
    if (g_dbg_frames - from >= 300) {
        plog("match: %u steps in %u vblanks, %u views, longest builds %u %u %u %u\n", steps, (u32)(g_dbg_frames - from),
             rd16(CFG), (u32)s_cost_max[0], (u32)s_cost_max[1], (u32)s_cost_max[2], (u32)s_cost_max[3]);
        memset(s_cost_max, 0, sizeof s_cost_max);
        from = g_dbg_frames, steps = 0;
    }
    steps++;
}

// The series of a session: who won each battle, from the game's RAM at the battle's last step (TEAMS: +84 the
// team's units in the battle, +16 lost). Every machine reads the same RAM there, so every machine counts the same
// without a packet. Only shown (notices), never written into the game, so runtimes without it can share the party.
// Only Death Match counts: its winner is the one players' team left (units, not lost); none left or more (the
// time ran out) is no winner. The other battle types end on their goal or the time with teams still in, which
// this RAM does not tell apart, so they are shown as not counted. The score starts again with the session and
// when a player leaves.
const u32 SERIES_TEAMS = 8, DEATH_MATCH = 1; // TEAMS, TEAM_SIZE: above; CFG + 18: the battle type
struct Series {
    bool battle = false;        // a battle of this session ran: its result is due when the menus come back
    u32 left = 0;               // as of its last step: the players' teams still in it (bits)
    u32 type = 0;               // and its battle type
    s8 player[SERIES_TEAMS] = {}; // and each team's player (-1: none, e.g. Capture's neutral groups)
    int wins[FLOW_PLAYERS] = {};
    int battles = 0;
    u32 gone = 0;               // the players gone when this score started
} s_series;

int session_players() {
    int n = 0;
    while (n < FLOW_PLAYERS && g_pads[n].connected) n++;
    return n;
}

void series_step() {
    const int n = session_players();
    u32 left = 0;
    for (u32 i = 0; i < SERIES_TEAMS; i++) {
        const int p = online_team_player((int)i, n);
        s_series.player[i] = (s8)p;
        const u32 t = TEAMS + i * TEAM_SIZE;
        if ((p >= 0 || online_team_cpu((int)i)) && rd32(t + 84) != 0 && rd32(t + 16) == 0) left |= 1u << i;
    }
    s_series.left = left;
    s_series.type = rd16(CFG + 18);
    s_series.battle = true;
}

} // namespace

void online_series_menus() {
    if (!s_series.battle) return;
    s_series.battle = false;
    const int n = session_players();
    u32 gone = 0;
    for (int i = 0; i < n; i++) if (netplay_player_gone(i)) gone |= 1u << i;
    if (gone != s_series.gone) { // the party changed: a new score from the next battle on
        s_series = Series{};
        s_series.gone = gone;
        plog("series: a player left, the score starts again\n");
        return;
    }
    int winner = -1, teams = 0;
    for (u32 i = 0; i < SERIES_TEAMS; i++)
        if (s_series.left >> i & 1) teams++, winner = s_series.player[i];
    s_series.battles++;
    char head[40], score[64];
    if (s_series.type != DEATH_MATCH) snprintf(head, sizeof head, "NOT COUNTED: DEATH MATCH ONLY");
    else if (teams == 1 && winner >= 0 && winner < n) {
        s_series.wins[winner]++;
        snprintf(head, sizeof head, "PLAYER %d WINS", winner + 1);
    } else if (teams == 1 && winner < 0) snprintf(head, sizeof head, "A COMPUTER TEAM WINS");
    else snprintf(head, sizeof head, "NO WINNER");
    int k = snprintf(score, sizeof score, "SCORE");
    for (int i = 0; i < n && k < (int)sizeof score - 8; i++)
        k += snprintf(score + k, sizeof score - k, "  P%d %d", i + 1, s_series.wins[i]);
    notice_show(head, 8);
    notice_show(score, 8);
    plog("series: battle %d: %s (teams left %02X), %s\n", s_series.battles, head, s_series.left, score);
}

void view_match_step() {
    if (step_log()) log_step();
    if (netplay_active()) series_step();
    // six players without a session (six.cpp's test harness): one view on screen as online
    const bool test = g_six && six_match_step() && !netplay_active();
    if (netplay_active() || netplay_ghosts() || test) {
        if (rd32(CFG + 8) != 0) { u32 zero = 0; memcpy(g_ram + ((CFG + 8) & 0x1FFFFC), &zero, 4); }
        g_view_filter = true;
    } else if (g_view_filter && (rd32(CFG + 8) != 0 || rd16(CFG) < 2)) {
        // a session that ended in mid-match keeps the full-screen picture until that match is over
        g_view_filter = false;
        s_ranges = 0;
    }
    // also after a session that ended in mid-match: this machine keeps its own team until the menus
    const u32 was = s_local;
    s_local = test ? six_view() : (u32)online_player_view(netplay_local_slot());
    if (s_local != was && netplay_active()) plog("online view: this machine's player has view %u\n", s_local);
}

void view_build_begin(u32 view) {
    s_open_lo = prim_pos();
    s_open_view = MAX_VIEWS;
    const u32 n = rd16(CFG);
    for (u32 i = 0; i < n && i < MAX_VIEWS; i++)
        if (rd32(links() + 12 * i) == view) s_open_view = i;
    s_open_at = g_cycles;
    s_open_next = g_next_event;
    s_free = s_open_view >= FREE_VIEWS && s_open_view < MAX_VIEWS;
    if (s_free) g_next_event = g_cycles + FREE_MAX;
}

void view_build_end() {
    const u64 cost = g_cycles - s_open_at;
    if (s_open_view < MAX_VIEWS) s_cost_max[s_open_view] = std::max(s_cost_max[s_open_view], cost);
    if (s_free && cost < FREE_MAX) {
        g_cycles = s_open_at;
        g_next_event = std::min(s_open_next, g_next_event); // what the build scheduled may come first
    } else if (s_free) {
        static bool told;
        if (!told) plog("view %u: a build took %llu instructions, its time counts\n", s_open_view, (unsigned long long)cost);
        told = true;
    }
    s_free = false;
    const u32 hi = prim_pos();
    if (s_open_view >= MAX_VIEWS || hi <= s_open_lo) return;
    if (s_ranges && s_range[s_ranges - 1].view == s_open_view && s_range[s_ranges - 1].hi == s_open_lo) {
        s_range[s_ranges - 1].hi = hi; // scene and HUD of one view, built back to back
        return;
    }
    if (s_ranges == (int)(sizeof s_range / sizeof s_range[0])) s_ranges = 0; // lists that never went out
    s_range[s_ranges++] = {s_open_lo, hi, s_open_view};
}

bool view_list_begin() {
    s_drawn = false;
    s_icons = 0;
    s_cap_on = false;
    s_radar_on = false;
    s_rect = false;
    s_menu_list = s_menus > 0;
    if (s_menu_list) return true; // a frame of the menus: no views in it
    if (!g_view_filter || !s_ranges) return false;
    // only when the views really lie on top of each other, and this machine's player has one
    const u32 n = rd16(CFG);
    bool same = n >= 2 && n <= MAX_VIEWS && s_local < n;
    const u32 v0 = rd32(links());
    for (u32 i = 1; same && i < n; i++) {
        const u32 v = rd32(links() + 12 * i);
        same = rd32(v) == rd32(v0) && rd32(v + 4) == rd32(v0 + 4);
    }
    if (!same) { s_ranges = 0; return false; }
    s_first = 0x200000;
    for (int i = 0; i < s_ranges; i++) s_first = s_range[i].lo < s_first ? s_range[i].lo : s_first;
    // the timer: top centre with one player, moved down to the split line with more
    const int h = (int)rd16(SCREEN_H), players = (int)rd16(CFG + 2);
    s_timer_from = players == 2 ? h / 2 - 9 : players >= 3 ? h / 2 - 47 : -1;
    s_timer_x = (int)rd16(SCREEN_W) / 2 - 16;
    s_hud2 = players >= 3 && digits_ok();
    return true;
}

bool view_packet(u32 addr, u32* w, u32 n) {
    if (s_menu_list) {
        for (int i = 0; i < s_menus; i++)
            if (addr >= s_menu[i].lo && addr < s_menu[i].hi) return true;
        return false;
    }
    for (int i = 0; i < s_ranges; i++)
        if (addr >= s_range[i].lo && addr < s_range[i].hi) {
            s_drawn = true;
            if (s_range[i].view != s_local || hidden(addr)) return true;
            if (!radar_move(addr, w, n) && s_hud2) hud_2p(addr, w, n);
            return false;
        }
    if (hidden(addr)) return true;
    if (radar_move(addr, w, n)) return false;
    // shared, built before the view: put the timer's digits (variable-size sprites) back at the top
    if (addr < s_first && s_timer_from >= 0 && n >= 4 && (w[0] >> 24) == 0x64) {
        const int x = (s16)w[1], y = (s16)(w[1] >> 16);
        if (y == s_timer_from && x >= s_timer_x && x < s_timer_x + 64) {
            w[1] = (w[1] & 0xFFFF) | 20u << 16;
            u32 o;
            Digit d[8];
            const int g = s_hud2 ? small_digit(w, n, o) : -1;
            if (g >= 0) {
                const int k = digits_left(addr, x, y, d, 8);
                big_digit(w, o, g, x, d, k, k ? d[k - 1].x : x, 20);
            }
        }
    }
    // the results' button prompt is on the split line too, where "you win" is now: put it below that
    if (addr < s_first && s_timer_from >= 0 && n >= 5 && (w[0] >> 24) == 0xE1 && (w[1] >> 26) == 0x19) {
        const int y = (int)rd16(SCREEN_H) / 2 - 6;
        if ((s16)(w[2] >> 16) == y && prompt_line(addr, y)) w[2] = (w[2] & 0xFFFF) | (u32)(y + 34) << 16;
    }
    return false;
}

void view_list_end() {
    if (s_menu_list) { s_menu_list = false; s_menus = 0; return; }
    if (s_drawn) s_ranges = 0, s_hides = 0;
}

// online_menu.cpp, the frame's list about to go out: another player's dialog lies there. Only what goes to the GPU
// changes, so the machines' memory stays the same.
void view_menu_hide(u32 lo, u32 hi) {
    if (hi > lo && s_menus < (int)(sizeof s_menu / sizeof s_menu[0])) s_menu[s_menus++] = {lo & 0x1FFFFF, hi & 0x1FFFFF};
}

// the team of the base at x, z, 0 for none
static u32 base_team_xz(u32 x, u32 z) {
    const u32 n = std::min<u32>(rd32(BASE_N), 64);
    for (u32 i = 0; i < n; i++) {
        const u32 b = BASES + i * BASE_SIZE;
        if (rd16(b + 184) == x && rd16(b + 186) == z) return rd32(b + 324);
    }
    return 0;
}

// the team of the base at pos (x, then z 4 bytes on, 16 bits each): a copy on the game's stack, in the
// scratchpad or in RAM
static u32 base_team(u32 pos) {
    const u32 p = pos & 0x1FFFFFFF, o = p & 0x3FE;
    if ((p & 0xFFFFFC00) == 0x1F800000 && o <= sizeof g_scratch - 6) {
        u16 x, z;
        memcpy(&x, g_scratch + o, 2);
        memcpy(&z, g_scratch + o + 4, 2);
        return base_team_xz(x, z);
    }
    return in_ram(pos) && in_ram(pos + 4) ? base_team_xz(rd16(pos), rd16(pos + 4)) : 0;
}

// online_menu.cpp, every DrawOTag of the flip before that frame's dialogs: spans of a list that never went out
// (its DrawOTag skipped) are not carried into the next one
void view_menu_clear() { s_menus = 0; }

// ENG 80088A28 (2 players) and 80088F78 (3 or more), a mark on the radar, at entry: ra = where the call returns to,
// pos = the position it marks (a unit's +8 for the unit loops', a copy of x and z for the base loops'). Only reads
// emulated memory.
void online_radar_mark(u32 ra, u32 pos) {
    s_mark_open = false;
    if (!g_view_filter) return;
    const bool base = ra == BASE_MARK_2P || ra == BASE_MARK_2P_B || ra == BASE_MARK_3P;
    if (!base && ((ra != UNIT_MARK_2P && ra != UNIT_MARK_3P) || !in_ram(pos - 8))) return;
    const u32 t = base ? base_team(pos) : rd32(pos - 8 + 792);
    if (t < TEAMS || t >= TEAMS + 8 * TEAM_SIZE || (t - TEAMS) % TEAM_SIZE) return;
    if (t == local_team()) return; // ours
    if (!base && (t - TEAMS) / TEAM_SIZE >= rd32(PLAYER_TEAMS)) return; // a unit of nobody's
    s_mark_lo = prim_pos();
    s_mark_open = true;
}

// the same functions just before they return: the mark's primitives are left out
void online_radar_mark_end() {
    if (!s_mark_open) return;
    s_mark_open = false;
    const u32 hi = prim_pos();
    if (hi <= s_mark_lo) return;
    if (s_hides && s_hide[s_hides - 1].hi == s_mark_lo) {
        s_hide[s_hides - 1].hi = hi; // the next unit's mark, right after
        return;
    }
    if (s_hides == (int)(sizeof s_hide / sizeof s_hide[0])) s_hides = 0; // lists that never went out
    s_hide[s_hides++] = {s_mark_lo, hi};
}

// soft reset (an online session starting or ending): the new run starts with nothing filtered
void online_view_reset() {
    s_series = Series{};
    g_view_filter = false;
    g_gpu_skip_draw = false;
    s_ranges = 0;
    s_open_lo = s_open_view = 0;
    s_free = false;
    s_drawn = false;
    s_local = s_first = 0;
    s_timer_from = s_timer_x = 0;
    s_hud2 = s_cap_on = false;
    s_icons = 0;
    s_radar = Box{};
    s_radar_on = false;
    s_rect = false;
    s_k = 1;
    s_hides = 0;
    s_mark_lo = 0;
    s_mark_open = false;
    s_menus = 0;
    s_menu_list = false;
}
