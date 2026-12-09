// build_hud.cpp - the build boxes at the top right of the battle's HUD (hud_modern.cpp draws them), in place of the
// game's own build icon left of the team's pods.
//
// The game's build instructions are L2's: a tap tells the player's team what to build next, along a fixed chain
// (NONE, then items 1, 2, 3, 6, 7, 11, then NONE again: the u8 table next[] at 800B9B60, ENG 80077624), and a hold
// of about 0.8 s turns free build on (the team builds what it needs; ENG 8007772C), which any shorter press turns off.
// Both are the team's: u32 +4 the item, u32 +220 free build (TEAMS 800BAC58, 228 bytes a team).
// Two boxes: the item box shows the picture of what the team builds (the crate when nothing), and a click opens a row
// of all the pictures, where a click walks the chain to that item; the globe box shows the game's free build globe,
// dimmed under a "no" sign while free build is off, and a click turns it on or off. Neither writes the game's RAM:
// they press L2 on this machine's own pad (player 1's offline), before netplay_sync, so online every machine sees a
// player's own input, as from the pad. The game takes a tap held 2 vblanks or more, steps about 12 vblanks after the
// press, misses a press less than about 22 vblanks after the one before, and turns free build on after 46 vblanks
// held (40 on the European disc, at 50 Hz): taps here are 4 vblanks, 28 apart, and a hold is 60. After each one the
// item and free build are read again from RAM, so a step the game did not take is simply taken again. The player's
// own L2 cancels what is queued.
// The pictures are the game's own, read from VRAM where it keeps them for the battle: each item's record (a table of
// pointers at 80117E94, item - 1) names its sprite at +14 (u16), the sprite table at 80049964 (24 bytes a sprite:
// name, VRAM x, y in 16-bit words, width in words, height, texture page, CLUT index at +18) places it, and the CLUT
// table at 8004815C (12 bytes, the CLUT's id at +8) colours it (ENG 8008C9A8, 80040604). The globe is sprite 41
// (BUILDANY), the crate's face sprite 58 (UNICRATE); every map loads its own pictures for the items.
// Shown in a running battle when the player has a team, not while the battle's menu is open.
#include "platform_common.h"
#include "region.h"
#include <algorithm>
#include <atomic>
#include <mutex>

namespace {

const u32 TEAMS = ra(0x800BAC58u), NEXT_ITEM = ra(0x800B9B60u), BATTLE_STATE = ra(0x800BDF8Cu);
const u32 ITEM_PICS = ra(0x80117E94u), SPRITES = ra(0x80049964u), CLUTS = ra(0x8004815Cu);
const u32 TEAM_ITEM = 4, TEAM_FREE = 220, UNIT_TEAM = 792;
const int ITEMS[BUILD_ROWS] = {0, 1, 2, 3, 6, 7, 11}; // the chain's order from NONE
const int SPRITE_GLOBE = 41, SPRITE_CRATE = 58;
const int TAP = 4, HOLD = 60, GAP = 28, AFTER_HOLD = 30, MAX_PRESSES = 12;

inline bool in_ram(u32 a) { return a >= 0x80000000u && a < 0x80000000u + RAM_BYTES; }
u32 links() { return g_six ? 0x8000B000u : ra(0x800BB37Cu); } // per view 12 bytes: view, camera, player

// this machine's player's team (online: its view; offline: player 1's, view 0), 0 if none
u32 my_team() {
    const u32 view = netplay_active() ? (u32)std::max(0, online_player_view(netplay_local_slot())) : 0;
    const u32 p = mem_read32(links() + 12 * view + 8), u = in_ram(p) ? mem_read32(p) : 0;
    const u32 t = in_ram(u) ? mem_read32(u + UNIT_TEAM) : 0;
    return in_ram(t) && t >= TEAMS && (t - TEAMS) % 228 == 0 ? t : 0;
}

// taps from item `from` to item `to` along the game's chain (next[]), -1 when it never gets there (the log's)
int taps_to(int from, int to) {
    for (int n = 0, i = from; n <= BUILD_ROWS + 1; n++, i = (s8)mem_read8(NEXT_ITEM + (u32)i))
        if (i == to) return n;
        else if (i < 0 || i > 31) return -1;
    return -1;
}

int row_of(int item) {
    for (int i = 0; i < BUILD_ROWS; i++) if (ITEMS[i] == item) return i;
    return -1;
}

// ---------------------------------------------------------------- the game's pictures
struct Sprite { int x = 0, y = 0, w = 0, h = 0; u16 clut = 0; }; // VRAM words; w, h in texels (4-bit)

// sprite i of the game's table, if it is a 4-bit picture with a CLUT inside VRAM
bool sprite(int i, Sprite& s) {
    if (i < 0 || i > 1023) return false;
    const u32 e = SPRITES + 24u * (u32)i;
    const int x = mem_read16(e + 8), y = mem_read16(e + 10), w = mem_read16(e + 12), h = mem_read16(e + 14);
    if ((mem_read32(e + 20) & 3) != 0 || w <= 0 || w > 16 || h <= 0 || h > 64 || x + w > 1024 || y + h > 512) return false;
    const int ci = (s16)mem_read16(e + 18);
    if (ci < 0 || ci > 1023) return false;
    s = {x, y, w * 4, h, mem_read16(CLUTS + 12u * (u32)ci + 8)};
    return true;
}

// the sprite of an item's picture (items 1-11), -1 if none
int item_sprite(int item) {
    if (item < 1 || item > 11) return -1;
    const u32 rec = mem_read32(ITEM_PICS + 4u * (u32)(item - 1));
    if (!rec || (rec & 0x1FFFFFu) >= RAM_BYTES) return -1;
    return mem_read16((0x80000000u | (rec & 0x1FFFFFu)) + 14);
}

bool sprite_name_is(int i, const char* name) {
    for (int c = 0; c < 8; c++) {
        const char ch = (char)mem_read8(SPRITES + 24u * (u32)i + (u32)c);
        if (ch != name[c]) return false;
        if (!ch) return true;
    }
    return true;
}

// a sprite's texels as premultiplied RGBA, its own size
void decode(const Sprite& s, BuildIcon& out) {
    const u16* vram = gpu_vram();
    const int cx = (s.clut & 0x3F) * 16, cy = (s.clut >> 6) & 0x1FF;
    out.w = s.w;
    out.h = s.h;
    out.px.assign((size_t)s.w * s.h, 0);
    for (int j = 0; j < s.h; j++)
        for (int i = 0; i < s.w; i++) {
            const int k = (vram[(s.y + j) * 1024 + s.x + i / 4] >> ((i & 3) * 4)) & 0xF;
            const u16 c = vram[cy * 1024 + ((cx + k) & 1023)];
            if (!c) continue;
            const u32 r = (c & 31) * 255 / 31, g = ((c >> 5) & 31) * 255 / 31, b = ((c >> 10) & 31) * 255 / 31;
            out.px[(size_t)j * s.w + i] = r | g << 8 | b << 16 | 0xFF000000u;
        }
}

// the game thread's state
int s_target = -1;    // the item wanted, -1: none
int s_auto = -1;      // free build wanted: 1 on, 0 off, -1 nothing
int s_down = 0;       // vblanks L2 stays pressed by us
int s_wait = 0;       // vblanks before the next press
int s_presses = 0;    // presses for what is wanted now (a limit, should the game not follow)
bool s_list, s_mouse_prev, s_boxes;
Sprite s_game_icon[2]; // what the game draws left of the pods: the item's picture, the globe
bool s_game_icon_ok[2];
int s_refresh;        // frames until the pictures are read again
std::atomic<int> s_anchor_age{1000}; // frames since gpu.cpp saw the game's icon

// shared with the presenter
std::mutex s_mx;
BuildBoxView s_view;
BuildIcons s_icons;
bool s_shown;
float s_anchor[3] = {-1, -1, -1}; // where the game's icon was (gpu.cpp), fractions of the picture
BuildBoxRects s_rects;            // as last drawn

void cancel() { s_target = s_auto = -1; s_down = 0; s_presses = 0; }

void press(int vblanks) {
    s_down = vblanks;
    s_wait = std::max(GAP, vblanks + (vblanks >= HOLD ? AFTER_HOLD : 0));
    s_presses++;
}

void publish(bool shown, const BuildBoxView& v) {
    std::lock_guard<std::mutex> g(s_mx);
    s_shown = shown;
    s_view = v;
}

// the pictures, read again now and then (the game may load them late); published when they change
void read_icons(int item) {
    Sprite s;
    const int si = item_sprite(item);
    s_game_icon_ok[0] = si >= 0 && sprite(si, s_game_icon[0]);
    s_game_icon_ok[1] = sprite_name_is(SPRITE_GLOBE, "BUILDANY") && sprite(SPRITE_GLOBE, s_game_icon[1]);
    if (--s_refresh > 0) return;
    s_refresh = 30;
    BuildIcons ic;
    for (int i = 0; i < BUILD_ICONS; i++) {
        const int sp = i == 0 ? (sprite_name_is(SPRITE_CRATE, "UNICRATE") ? SPRITE_CRATE : -1)
                       : i < BUILD_ROWS ? item_sprite(ITEMS[i]) : SPRITE_GLOBE;
        if (sp >= 0 && sprite(sp, s)) decode(s, ic.icon[i]);
    }
    std::lock_guard<std::mutex> g(s_mx);
    bool same = true;
    for (int i = 0; i < BUILD_ICONS; i++) same &= ic.icon[i].px == s_icons.icon[i].px;
    if (same) return;
    ic.version = s_icons.version + 1;
    s_icons = std::move(ic);
}

} // namespace

void build_hud_input() {
    const bool battle = mem_read32(BATTLE_STATE) == 1 && rec_loaded_overlays().find("GAME") != std::string::npos &&
                        !netplay_warping();
    const u32 team = battle && !online_pause_open() ? my_team() : 0;
    int mx = -1, my = -1;
    bool down = false;
    const bool mouse = hud_mouse(mx, my, down) && down;
    const bool click = mouse && !s_mouse_prev;
    s_mouse_prev = mouse;
    s_anchor_age++;
    s_boxes = team != 0;
    if (!team) {
        if (s_target >= 0 || s_auto >= 0 || s_down) plog("build hud: cancelled (no battle or the menu is open)\n");
        cancel();
        s_list = false;
        s_refresh = 0;
        publish(false, {});
        return;
    }
    PadState& pad = g_pads[0];
    if (pad.buttons & PAD_L2) { // the player's own L2: it goes on as theirs, what was queued is dropped
        if (s_target >= 0 || s_auto >= 0 || s_down) plog("build hud: the player's L2, queue dropped\n");
        cancel();
        s_wait = GAP;
    }
    const int item = (int)mem_read32(team + TEAM_ITEM);
    const bool free = mem_read32(team + TEAM_FREE) != 0;
    read_icons(item);
    BuildBoxRects r;
    {
        std::lock_guard<std::mutex> g(s_mx);
        r = s_rects;
    }
    int hot = -1;
    for (int i = 0; i < r.n; i++)
        if (mx >= r.x[i] && my >= r.y[i] && mx < r.x[i] + r.w[i] && my < r.y[i] + r.h[i]) hot = i;
    // (a click on a box could also be kept from the game here, should the left button ever press a pad button)
    if (click) {
        if (hot == 0) s_list = !s_list;
        else if (hot == 1) {
            s_list = false;
            cancel();
            s_auto = free ? 0 : 1;
            plog("build hud: free build %s\n", s_auto ? "on" : "off");
        } else if (hot >= 2) {
            s_list = false;
            cancel();
            const int to = ITEMS[hot - 2], n = taps_to(item, to);
            s_target = to; // walked tap by tap in any case (MAX_PRESSES): n is for the log
            plog("build hud: build item %d (now %d%s): %d taps\n", to, item, free ? ", free build" : "", n);
        } else s_list = false;
    }
    // what is queued, one press at a time, each from the state the game is in now
    if (s_wait > 0) s_wait--;
    if (s_down == 0 && s_wait == 0) {
        if (s_presses >= MAX_PRESSES) {
            plog("build hud: the game did not follow, given up\n");
            cancel();
        } else if (s_auto >= 0) {
            if (free == (s_auto == 1)) cancel();
            else press(s_auto ? HOLD : TAP);
        } else if (s_target >= 0) {
            if (item == s_target && !free) cancel();
            else press(TAP);
        }
    }
    if (s_down > 0) {
        pad.buttons |= PAD_L2;
        s_down--;
    }
    BuildBoxView v;
    v.row = row_of(item);
    v.auto_on = free;
    v.list = s_list;
    v.hot = hot < (s_list ? r.n : 2) ? hot : -1;
    publish(true, v);
}

bool build_hud_game_icon(u16 texpage, u16 clut, int u0, int v0) {
    if (!s_boxes) return false;
    for (int i = 0; i < 2; i++) {
        const Sprite& s = s_game_icon[i];
        if (s_game_icon_ok[i] && (texpage & 0x1F) == ((s.x / 64) | (s.y / 256) << 4) && clut == s.clut &&
            u0 == (s.x & 63) * 4 && v0 == (s.y & 255))
            return true;
    }
    return false;
}

bool build_hud_under(int x, int y) {
    std::lock_guard<std::mutex> g(s_mx);
    for (int i = 0; i < s_rects.n; i++)
        if (x >= s_rects.x[i] && y >= s_rects.y[i] && x < s_rects.x[i] + s_rects.w[i] && y < s_rects.y[i] + s_rects.h[i]) return true;
    return false;
}

void build_hud_anchor(float x0, float y0, float y1) {
    std::lock_guard<std::mutex> g(s_mx);
    s_anchor[0] = x0;
    s_anchor[1] = y0;
    s_anchor[2] = y1;
    s_anchor_age = 0;
}

const FpsOverlay* build_hud_overlay(int window_w, int window_h) {
    if (window_w <= 0 || window_h <= 0) return nullptr;
    std::lock_guard<std::mutex> g(s_mx);
    // the game's icon, where gpu.cpp saw it lately; else where the game puts it (left of the pods, at the top right)
    const bool seen = s_anchor_age < 30;
    const float a[3] = {seen ? s_anchor[0] : 513.f / 640, seen ? s_anchor[1] : 17.f / 240, seen ? s_anchor[2] : 33.f / 240};
    const FpsOverlay* o = s_shown ? hud_modern_build_box(window_w, window_h, s_view, s_icons, a, s_rects) : nullptr;
    if (!o) s_rects = BuildBoxRects{};
    return o;
}
