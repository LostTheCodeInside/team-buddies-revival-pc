// online_pause.cpp - the pause menu of an online battle.
//
// Offline, START pauses the battle: the game stops and shows its own menu (CONTINUE, CAMERA, OPTIONS, EXIT GAME).
// Online every machine runs the same game in lockstep on everyone's pad, so the game's pause stopped the battle for
// every player. Online the game no longer sees START in a battle: netplay.cpp drops it from every player's pad (the
// rule follows from the game's own state, so every machine applies it alike). This machine's START opens a menu of
// its own instead, over the picture, drawn by the presenters like the notices. Only this player sees it and the
// battle goes on: while it is open this machine sends a pad with nothing pressed (its buddies stand still). CONTINUE,
// or START, CIRCLE or TRIANGLE, closes it; LEAVE MATCH asks first, then leaves the session (netplay_leave): this
// game restarts offline and the others play on (when the host leaves the session ends for everyone: the question
// says so). Buttons still held when the menu closes reach the game only once
// they were let go (the CROSS that picked CONTINUE is no jump). The launcher's battle against the computer has the
// same menu, so its battle goes on under it too; LEAVE BATTLE goes back to the launcher.
#include "platform_common.h"
#include "font5x7.h"
#include "region.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>

namespace {

const u32 BATTLE_STATE = ra(0x800BDF8Cu); // the battle's state: 1 running, 2 paused (also CONTROLLER REMOVED)

// the menu, as the presenter's thread reads it: bit 0 open, bit 1 asking whether to leave, bit 2 this machine is
// the host (its leaving ends the session for everyone), bit 3 a solo battle, bits 4+ the row
std::atomic<int> s_state{0};
u16 s_prev;   // the local pad's buttons last frame
u16 s_held;   // buttons down when the menu closed: kept from the game until let go

enum { OPEN = 1, ASK = 2, HOST = 4, SOLO = 8 };
int row_of(int st) { return st >> 4; }

// layout in font pixels (the notices' chip, larger)
const int ADV = 6, GLYPH_H = 7, PAD_X = 10, PAD_Y = 8, ROW_H = 13, GAP = 6, RADIUS = 4;
std::vector<u32> s_pixels;
FpsOverlay s_overlay;
int s_drawn = -1, s_drawn_w, s_drawn_h;

u32 premul(int r, int g, int b, int a) {
    return (u32)(r * a / 255) | (u32)(g * a / 255) << 8 | (u32)(b * a / 255) << 16 | (u32)a << 24;
}
int text_w(const char* s) { return std::max(0, (int)strlen(s) * ADV - 1); }

void draw_text(const char* s, int x, int y, int unit, u32 color) {
    for (; *s; s++, x += ADV * unit)
        if (const u8* rows = glyph5x7(*s))
            for (int gy = 0; gy < GLYPH_H; gy++)
                for (int gx = 0; gx < 5; gx++) {
                    if (!(rows[gy] & (0x10 >> gx))) continue;
                    for (int py = 0; py < unit; py++) {
                        u32* row = &s_pixels[(size_t)(y + gy * unit + py) * s_overlay.w + x + gx * unit];
                        std::fill(row, row + unit, color);
                    }
                }
}

// a rounded box, `cover`-blended over what is there
void box(int x0, int y0, int w, int h, float r, u32 color) {
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const float cx = x + 0.5f, cy = y + 0.5f;
            const float dx = std::max({r - cx, cx - (w - r), 0.0f}), dy = std::max({r - cy, cy - (h - r), 0.0f});
            const float cover = std::clamp(r - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f);
            if (cover <= 0) continue;
            u32& p = s_pixels[(size_t)(y0 + y) * s_overlay.w + x0 + x];
            const u32 a = (u32)std::lround(cover * 255);
            u32 out = 0;
            for (int k = 0; k < 32; k += 8) {
                const u32 src = (color >> k & 255) * a / 255, dst = p >> k & 255;
                out |= std::min<u32>(255, src + dst * (255 - (color >> 24) * a / 255) / 255) << k;
            }
            p = out;
        }
}

// what the menu shows: a title, a line under it, the rows
struct Page { const char* title; const char* sub; const char* rows[2]; };
const Page k_menu = {"PAUSED", "THE MATCH GOES ON", {"CONTINUE", "LEAVE MATCH"}};
const Page k_ask = {"LEAVE THE MATCH?", "THE OTHERS PLAY ON", {"NO", "YES"}};
const Page k_ask_host = {"END THE MATCH?", "YOU HOST: IT ENDS FOR EVERYONE", {"NO", "YES"}};
const Page k_menu_solo = {"PAUSED", "THE BATTLE GOES ON", {"CONTINUE", "LEAVE BATTLE"}};
const Page k_ask_solo = {"LEAVE THE BATTLE?", "BACK TO THE LAUNCHER", {"NO", "YES"}};

} // namespace

// the battle runs online (from the game's own state: the same on every machine at the same frame)
bool online_battle_running() {
    return netplay_active() && !netplay_warping() && mem_read32(BATTLE_STATE) == 1 &&
           rec_loaded_overlays().find("GAME") != std::string::npos;
}

// the launcher's battle against the computer (launcher_link.cpp: --solo) runs: its pause is this menu too, so the
// battle goes on under it as online (one player: no lockstep, so START is only kept from the game here)
static bool solo_battle_running() {
    return !netplay_active() && launcher_solo_battle() && mem_read32(BATTLE_STATE) == 1 &&
           rec_loaded_overlays().find("GAME") != std::string::npos;
}

// every frame before netplay_sync: this machine's pad (g_pads[0]) goes through the menu
void online_pause_input() {
    PadState& p = g_pads[0];
    const u16 now = p.buttons, edge = now & ~s_prev;
    s_prev = now;
    int st = s_state.load();
    const bool solo = solo_battle_running();
    if (!online_battle_running() && !solo) {
        if (st) s_state = 0;
        s_held = 0;
        return;
    }
    s_held &= now;
    if (!(st & OPEN)) {
        if (edge & PAD_START) {
            s_state = OPEN | (solo ? SOLO : netplay_local_slot() == 0 ? HOST : 0);
            plog("online pause: menu open (the battle goes on)\n");
        } else {
            p.buttons &= ~(s_held | PAD_START);
            if (solo) for (PadState& o : g_pads) o.buttons &= (u16)~PAD_START;
            return;
        }
    } else {
        int row = row_of(st);
        const bool ask = st & ASK;
        if (edge & (PAD_UP | PAD_DOWN)) row ^= 1;
        if (edge & PAD_CROSS) {
            if (!ask && row == 0) st = 0;                     // CONTINUE
            else if (!ask) { st = OPEN | ASK; row = 0; }      // LEAVE MATCH: asked first (NO selected)
            else if (row == 0) { st = OPEN; row = 1; }        // NO
            else {                                            // YES
                s_state = 0;
                plog("online pause: leaving the %s\n", solo ? "battle" : "match");
                if (solo) {
                    platform_request_quit(); // as the launcher's own LEAVE: back to it
                    return;
                }
                notice_show("You left the match");
                netplay_leave();
                return;
            }
        } else if (edge & (PAD_START | PAD_CIRCLE | PAD_TRIANGLE)) {
            if (ask && !(edge & PAD_START)) { st = OPEN; row = 1; } // back to the menu
            else st = 0;
        }
        s_state = st ? (st & (OPEN | ASK)) | (solo ? SOLO : netplay_local_slot() == 0 ? HOST : 0) | row << 4 : 0;
        if (!st) {
            s_held = now;
            plog("online pause: menu closed\n");
        }
    }
    p.buttons = 0;
    p.lx = p.ly = p.rx = p.ry = 0x80;
}

const FpsOverlay* online_pause_overlay(int window_w, int window_h) {
    const int st = s_state.load();
    if (!(st & OPEN) || window_w <= 0 || window_h <= 0) return nullptr;
    if (st == s_drawn && window_w == s_drawn_w && window_h == s_drawn_h) return &s_overlay;
    s_drawn = st;
    s_drawn_w = window_w;
    s_drawn_h = window_h;
    const Page& pg = st & SOLO ? (st & ASK ? k_ask_solo : k_menu_solo) : !(st & ASK) ? k_menu : st & HOST ? k_ask_host : k_ask;
    int wide = std::max(text_w(pg.title), text_w(pg.sub));
    for (const char* r : pg.rows) wide = std::max(wide, text_w(r) + 2 * PAD_X);
    const int w = wide + 2 * PAD_X, h = 2 * PAD_Y + 2 * GLYPH_H + 3 + GAP + 2 * ROW_H;
    int unit = std::max(2, (window_h + 120) / 240); // 3 screen pixels a font pixel at 720 lines, 4 at 1080
    while (unit > 1 && (w * unit > window_w * 9 / 10 || h * unit > window_h * 9 / 10)) unit--;
    s_overlay.w = w * unit;
    s_overlay.h = h * unit;
    s_overlay.x = (window_w - s_overlay.w) / 2;
    s_overlay.y = (window_h - s_overlay.h) / 2;
    s_pixels.assign((size_t)s_overlay.w * s_overlay.h, 0);
    box(0, 0, s_overlay.w, s_overlay.h, (float)(RADIUS * unit), premul(16, 16, 16, 220));
    int y = PAD_Y * unit;
    draw_text(pg.title, (s_overlay.w - text_w(pg.title) * unit) / 2, y, unit, premul(255, 255, 255, 255));
    y += (GLYPH_H + 3) * unit;
    draw_text(pg.sub, (s_overlay.w - text_w(pg.sub) * unit) / 2, y, unit, premul(150, 150, 150, 255));
    y += (GLYPH_H + GAP) * unit;
    for (int i = 0; i < 2; i++, y += ROW_H * unit) {
        const bool sel = row_of(st) == i;
        if (sel) box(PAD_X * unit, y, (w - 2 * PAD_X) * unit, (ROW_H - 2) * unit, 2.0f * unit, premul(255, 210, 60, 230));
        const int c = sel ? 20 : 235;
        draw_text(pg.rows[i], (s_overlay.w - text_w(pg.rows[i]) * unit) / 2, y + (ROW_H - 2 - GLYPH_H) * unit / 2, unit,
                  premul(c, c, c, 255));
    }
    s_overlay.rgba = s_pixels.data();
    s_overlay.version++;
    return &s_overlay;
}
