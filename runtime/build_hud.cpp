// build_hud.cpp - the build boxes at the top right of the battle's HUD (hud_modern.cpp draws them), in place of the
// game's own build icon left of the team's pods.
//
// The game's build instructions are L2's: a tap tells the player's team what to build next, along a fixed chain
// (NONE, then items 1, 2, 3, 6, 7, 11, then NONE again: the u8 table next[] at 800B9B60, ENG 80077624), and a hold
// of about 0.8 s turns free build on (the team builds what it needs; ENG 8007772C), which any shorter press turns off.
// Both are the team's: u32 +4 the item, u32 +220 free build (TEAMS 800BAC58, 228 bytes a team).
// Two boxes: the item box shows the picture of what the team builds (the crate when nothing), and a click opens a row
// of all the pictures, where a click picks that item at once; the globe box shows the game's free build globe,
// dimmed under a "no" sign while free build is off, and a click turns it on or off. A pick is not a walk of L2 taps:
// it is a command that goes out as this machine's own pad input of one frame (player 1's offline), before
// netplay_sync, so online every machine has it in the same frame, from the same player, as any other input (the
// server referee passes inputs on as they are). It is written in the pad's bits as no pad can press them: all four
// directions at once, the command in the four shape buttons (1-7 an item of the row, 8 free build on, 9 off); a real
// press of all four directions is let through as none. build_hud_apply, after netplay_sync, takes such an input off
// every player's pad before the game reads it, and does for that player's team what the game's own team messages do
// (GAME 800D3274: 71-89 set +8 the unit that asked and +4 the item; 397 and 398 set +220 free build, through ENG
// 8007772C): the same item and free build as after L2, without the taps between, their sound or the picture of each
// item on the way. Free build on loses the globe the game floats over the stacking pad when L2 is held.
// The pictures are the game's own, read from VRAM where it keeps them for the battle: each item's record (a table of
// pointers at 80117E94, item - 1) names its sprite at +14 (u16), the sprite table at 80049964 (24 bytes a sprite:
// name, VRAM x, y in 16-bit words, width in words, height, texture page, CLUT index at +18) places it, and the CLUT
// table at 8004815C (12 bytes, the CLUT's id at +8) colours it (ENG 8008C9A8, 80040604). The globe is sprite 41
// (BUILDANY), the crate's face sprite 58 (UNICRATE); every map loads its own pictures for the items.
// Shown in a running battle when the player has a team, not while the battle's menu is open.
#include "platform_common.h"
#include "rec.h"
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
// a command in a pad's bits: all four directions, the command in the shape buttons
const u16 DPAD = PAD_UP | PAD_RIGHT | PAD_DOWN | PAD_LEFT, SHAPES = PAD_TRIANGLE | PAD_CIRCLE | PAD_CROSS | PAD_SQUARE;
enum { CMD_ITEM = 1, CMD_FREE_ON = 8, CMD_FREE_OFF = 9 }; // CMD_ITEM + row

inline bool in_ram(u32 a) { return a >= 0x80000000u && a < 0x80000000u + RAM_BYTES; }
u32 links() { return g_six ? 0x8000B000u : ra(0x800BB37Cu); } // per view 12 bytes: view, camera, player

// player p's view: online its view in the match, offline view p (player 1's is 0)
u32 view_of_player(int p) { return netplay_active() ? (u32)std::max(0, online_player_view(p)) : (u32)p; }

// the unit player p steers, 0 if none
u32 unit_of_player(int p) {
    const u32 pl = mem_read32(links() + 12 * view_of_player(p) + 8), u = in_ram(pl) ? mem_read32(pl) : 0;
    return in_ram(u) ? u : 0;
}

// player p's team, 0 if none
u32 team_of_player(int p) {
    const u32 u = unit_of_player(p), t = u ? mem_read32(u + UNIT_TEAM) : 0;
    return in_ram(t) && t >= TEAMS && (t - TEAMS) % 228 == 0 ? t : 0;
}

// a function of the game's, called as the game would (a0, a1), with the CPU as it was kept around it: from the frame's
// input (build_hud_apply), at the same point of every machine's game; false if it is not there
bool game_call(u32 fn, u32 a0, u32 a1) {
    const RecFn f = rec_lookup(fn);
    if (!f) return false;
    CPU* c = &g_cpu;
    const CPU keep = *c;
    c->r[4] = a0;
    c->r[5] = a1;
    c->r[29] -= 256; // below what the interrupted code keeps on its stack
    f(c);
    *c = keep;
    return true;
}

// this machine's player's team
u32 my_team() { return team_of_player(netplay_active() ? netplay_local_slot() : 0); }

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
int s_cmd = 0;        // a command to send with the next frame's input (CMD_*), 0: none
bool s_list, s_mouse_prev;
std::atomic<bool> s_boxes{false}; // shown: the game's build icon is left out (gpu.cpp)
int s_refresh;        // frames until the pictures are read again
std::atomic<int> s_anchor_age{1000}; // frames since gpu.cpp saw the game's icon

// shared with the presenter
std::mutex s_mx;
BuildBoxView s_view;
BuildIcons s_icons;
bool s_shown;
float s_anchor[3] = {-1, -1, -1}; // where the game's icon was (gpu.cpp), fractions of the picture
BuildBoxRects s_rects;            // as last drawn

void publish(bool shown, const BuildBoxView& v) {
    std::lock_guard<std::mutex> g(s_mx);
    s_shown = shown;
    s_view = v;
}

// the pictures, read again now and then (the game may load them late); published when they change
void read_icons() {
    Sprite s;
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
    // all four directions at once is how a command is written: a real one is no direction
    for (PadState& p : g_pads) if ((p.buttons & DPAD) == DPAD) p.buttons &= (u16)~DPAD;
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
        s_cmd = 0;
        s_list = false;
        s_refresh = 0;
        publish(false, {});
        return;
    }
    const int item = (int)mem_read32(team + TEAM_ITEM);
    const bool free = mem_read32(team + TEAM_FREE) != 0;
    read_icons();
    BuildBoxRects r;
    {
        std::lock_guard<std::mutex> g(s_mx);
        r = s_rects;
    }
    int hot = -1;
    for (int i = 0; i < r.n; i++)
        if (mx >= r.x[i] && my >= r.y[i] && mx < r.x[i] + r.w[i] && my < r.y[i] + r.h[i]) hot = i;
    if (click) {
        if (hot == 0) s_list = !s_list;
        else if (hot == 1) {
            s_list = false;
            s_cmd = free ? CMD_FREE_OFF : CMD_FREE_ON;
        } else if (hot >= 2) {
            s_list = false;
            s_cmd = CMD_ITEM + hot - 2;
        } else s_list = false;
    }
    // the command goes out as this frame's input of this machine's pad
    if (s_cmd) {
        g_pads[0].buttons = (u16)((g_pads[0].buttons & ~(DPAD | SHAPES)) | DPAD | (s_cmd << 12));
        plog("build hud: command %d sent (item now %d%s)\n", s_cmd, item, free ? ", free build" : "");
        s_cmd = 0;
    }
    BuildBoxView v;
    v.row = row_of(item);
    v.auto_on = free;
    v.list = s_list;
    v.hot = hot < (s_list ? r.n : 2) ? hot : -1;
    publish(true, v);
}

// after netplay_sync: a command in any player's input is taken off that pad and done for that player's team
void build_hud_apply() {
    const bool battle = mem_read32(BATTLE_STATE) == 1 && rec_loaded_overlays().find("GAME") != std::string::npos;
    for (int p = 0; p < 8; p++) {
        PadState& pad = g_pads[p];
        if ((pad.buttons & DPAD) != DPAD) continue;
        const int cmd = pad.buttons >> 12;
        pad.buttons &= (u16)~(DPAD | SHAPES);
        if (!battle) continue;
        const u32 team = team_of_player(p);
        if (!team) continue;
        const u32 unit = unit_of_player(p);
        if (cmd >= CMD_ITEM && cmd < CMD_ITEM + BUILD_ROWS) {
            // one L2 tap of the game's own (ENG 80077624: the next item, the unit that asked, the picture over the
            // stacking pad, the unit's nod), from the item before the one picked in the chain: straight to it
            const int to = ITEMS[cmd - CMD_ITEM];
            int from = -1;
            for (int i = 0; i < 32 && from < 0; i++) if ((s8)mem_read8(NEXT_ITEM + (u32)i) == to) from = i;
            mem_write32(team + TEAM_FREE, 0); // a pick ends free build, as an L2 tap does
            if (from >= 0 && unit) {
                mem_write32(team + TEAM_ITEM, (u32)from);
                game_call(ra(0x80077624u), team, unit);
            }
            if ((int)mem_read32(team + TEAM_ITEM) != to) { // not the game's way: as the team messages 71-89
                mem_write32(team + 8, unit);
                mem_write32(team + TEAM_ITEM, (u32)to);
            }
            plog("build hud: player %d's team builds item %d\n", p + 1, to);
        } else if (cmd == CMD_FREE_ON || cmd == CMD_FREE_OFF) {
            // as 397 / 398: ENG 8007772C sets +220 and, turning it on, floats the free build globe over the pad
            if (!game_call(ra(0x8007772Cu), team, cmd == CMD_FREE_ON ? 1u : 0u)) mem_write32(team + TEAM_FREE, cmd == CMD_FREE_ON ? 1 : 0);
            plog("build hud: player %d's team free build %s\n", p + 1, cmd == CMD_FREE_ON ? "on" : "off");
        }
    }
}

bool build_hud_boxes_shown() { return s_boxes; }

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
