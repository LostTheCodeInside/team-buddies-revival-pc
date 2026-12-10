// hud_modern.cpp - hud_style = modern: the battle HUD's health, ammo, timer and the team's pods redrawn as crisp pixel
// art at the window's own resolution (hardware renderer, with widescreen_2d).
//
// The game's routines that draw them are found at their source (hud_source.cpp): their primitives never reach the
// screen, and what they show comes from there: the text the game formatted for the health, the ammo and the timer
// (hud_modern_text), the sprite it drew as a counter's icon (hud_modern_icon), and the pods' own primitives
// (hud_modern_pods). They are drawn in overlays over the picture (platform_common.h), like the FPS counter: health above
// ammo in the bottom-left corner, the timer at the top, the pods at the top right. The icons are drawn here as 32 x 32
// pixel art (the heart, the default ammo shell); an icon not known (other weapons) is the game's own texels, at the
// same size. Digits: Pixel Operator Bold (pixel_font.inc, licenses/PixelOperator.txt), one font pixel two icon pixels,
// with a 1-pixel outline and a hard shadow like the icons'. Everything is drawn at a whole number of window pixels per
// icon pixel, so nothing is filtered. Presentation only: nothing emulated reads any of this.
#include "psx.h"
#include "region.h"
#include "rec.h"
#include "platform_common.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// ---------------------------------------------------------------- the game's HUD pieces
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

// a counter's icon, as the game drew it this list (hud_source.cpp: 8009200C's sprite): the heart and the default
// shell are drawn as the port's art, another weapon's as the game's own texels
struct Icon { int art = ART_NONE; std::vector<u32> game; bool on = false; };
static Icon s_icon[2];

void hud_modern_icon(int which, const GpuDrawState& ds, int u0, int v0) {
    if (which < 0 || which > 1) return;
    Icon& ic = s_icon[which];
    ic.on = true;
    ic.art = ART_NONE;
    const u64 h = icon_hash(ds, u0, v0);
    for (const auto& k : k_icons) if (k.hash == h) ic.art = k.art;
    if (ic.art != ART_NONE) return;
    ic.game.resize(32 * 32);
    for (int j = 0; j < 32; j++)
        for (int i = 0; i < 32; i++) {
            const u16 c = texel4(ds.texpage, ds.clut, u0 + i, v0 + j);
            ic.game[j * 32 + i] = c ? rgb555(c) : 0;
        }
}

// a counter's text or the timer's, as the game formatted it (hud_source.cpp): with the HUD's kind of counter, the
// battle HUD is there (hud_battle: hud_scale and the margins apply)
void hud_modern_text(int which, const char* text) {
    if (which < 0 || which > 2) return;
    if (which < 2) s_battle_next = true;
    Piece& pc = s_next[which == 0 ? P_HEALTH : which == 1 ? P_AMMO : P_TIMER];
    pc.on = true;
    pc.text = text;
    pc.icon = which < 2 && s_icon[which].on;
    pc.art = which < 2 ? s_icon[which].art : ART_NONE;
    if (pc.icon && pc.art == ART_NONE) pc.game = s_icon[which].game;
}

static bool same(const Piece& a, const Piece& b) {
    return a.on == b.on && a.text == b.text && a.art == b.art && a.icon == b.icon && (a.art != ART_NONE || a.game == b.game);
}

static void pods_frame();

void hud_modern_frame() {
    s_battle = s_battle_next;
    s_battle_next = false;
    pods_frame();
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
// the text's mask, 2 pixels of room on every side for the outline and the shadow (font pixels): the digits' rows
// (from the capitals' top to the baseline), or with full all of the font's rows (accents above, descenders below)
static void text_mask(const std::string& s, std::vector<u8>& m, int& w, int& h, bool full = false) {
    const int r0 = full ? 0 : PIXEL_TOP - PIXEL_CAP + 1, rows = full ? PIXEL_ROWS : PIXEL_CAP;
    w = text_w(s) + 4;
    h = rows + 4;
    m.assign((size_t)w * h, 0);
    int x = 2;
    for (char c : s) {
        const PixelGlyph* g = glyph(c);
        if (!g) continue;
        for (int r = 0; r < rows; r++)
            for (int i = 0; i < g->w; i++)
                if (g->rows[r0 + r] >> i & 1) m[(size_t)(r + 2) * w + x + i] = 1;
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
    void fill(int x0, int y0, int fw, int fh, u32 c) {
        for (int y = y0; y < y0 + fh; y++)
            for (int x = x0; x < x0 + fw; x++) blend(x, y, c);
    }
    // text (white unless told), a 1-pixel dark outline, a hard shadow one pixel down-right (font pixels of k window
    // pixels); full: all of the font's rows (names), else the digits'
    void text(const std::string& s, int x0, int y0, int k, u32 colour = 0xFFFFFF, bool full = false) {
        std::vector<u8> m;
        int w, h;
        text_mask(s, m, w, h, full);
        auto M = [&](int x, int y) { return x >= 0 && y >= 0 && x < w && y < h && m[(size_t)y * w + x]; };
        std::vector<u32> img((size_t)w * h, 0);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                bool ol = false, sh = false;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) { ol |= M(x + dx, y + dy); sh |= M(x - 1 + dx, y - 1 + dy); }
                u32 c = sh ? premul(0, 0, 0, 102) : 0;
                if (ol) c = opaque(0x14141A);
                if (M(x, y)) c = opaque(colour);
                img[(size_t)y * w + x] = c;
            }
        image(img.data(), w, h, x0, y0, k);
    }
};

static Canvas s_left, s_top, s_panel, s_pods;
static FpsOverlay s_ov[4];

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

// ---------------------------------------------------------------- online: the player list
// Bottom right, in the battle, drawn like the rest of the HUD (pixel art with the game's thick outline, on a backdrop
// that darkens the picture like the radar's): a row
// a player, from the top in player order: a pod in its team's colour, its nickname (this machine's own in yellow),
// a heart with the health of the buddy it steers and a pod with how many of its team's buddies are in the battle (for
// the other players only when the host's rules say so: netplay_rules().stats), and its ping (green, yellow, red as it grows; orange while this machine waits for its input; "OUT" once it left). Names and
// numbers in the pixel font at half the HUD numbers' size, icons 16 x 16 at the HUD icons' pixel. Every machine runs the whole
// match, so the teams and the units are in its own RAM: the view's player (links, +8) has the health the HUD shows as
// u16 +0x68 and steers a unit (+0) whose team is +792 (the unit's own +176 stays at its full health); a team has its colour at +0 and its buddies in the battle at +84. It takes
// the place of the ping chip (fps_counter.cpp). TB_HUD_PLAYERS (tests, offline): "Mattia*:34,Luca:118:8:60:3,
// Ada!:0:2:0:0" (name, * this machine, ! out; ping under 0 not known; team colour, health, buddies, else the match's
// player in that place) stands in.
static std::string s_panel_key;
static bool s_panel_on;

bool hud_modern_panel() { return s_panel_on; }

namespace {
struct Row {
    std::string name, ping;
    u32 ping_rgb = 0xFFFFFF;
    bool me = false, out = false, known = false;
    int colour = -1, health = -1, buddies = -1;
};

inline bool in_ram(u32 a) { return a >= 0x80000000u && a < 0x80000000u + RAM_BYTES; }
u32 links() { return g_six ? 0x8000B000u : ra(0x800BB37Cu); } // per view 12 bytes: view, camera, player (online_view.cpp)

// the team colours (team +0: 0 blue, 1 brown, 2 green, 3 grey, 4 orange, 5 pink, 6 purple, 7 red, 8 yellow), as the
// buddies wear them (the shades of the teams' palettes the game loads for a battle: dark, base, light)
struct TeamShades { u32 dark, base, light; };
TeamShades team_shades(int c) {
    static const TeamShades k[9] = {
        {0x0060D8, 0x0078F8, 0x70B0F0}, {0x804828, 0xB86840, 0xF88850}, {0x709040, 0x98C058, 0xC0F870},
        {0x505060, 0x707080, 0xB0B0C0}, {0xC86008, 0xF87810, 0xF8A858}, {0xC04040, 0xF85858, 0xF8A8A0},
        {0x8800A8, 0xB000E0, 0xD870F8}, {0x880000, 0xB80000, 0xF85048}, {0xD0B800, 0xE8F800, 0xF8F8A8}};
    return c >= 0 && c < 9 ? k[c] : TeamShades{0x606068, 0x9A9AA6, 0xC8C8D0};
}
} // namespace

// a nickname as the font's Latin-1 letters (the launcher writes UTF-8: two-byte letters up to U+00FF become one byte)
static std::string latin1(const char* s) {
    std::string r;
    for (const u8* p = (const u8*)s; *p; p++) {
        if ((p[0] == 0xC2 || p[0] == 0xC3) && (p[1] & 0xC0) == 0x80) { r += (char)(((p[0] & 3) << 6) | (p[1] & 0x3F)); p++; }
        else if (*p < 0x80) r += (char)*p;
    }
    return r;
}

static void ping_text(const NetPlayer& q, std::string& t, u32& c) {
    if (q.out) { t = "OUT"; c = 0x9A9AA6; return; }
    if (q.ms < 0) { t = "--"; c = 0xB8B8C4; return; }
    t = std::to_string(std::min(q.ms, 999)) + "MS";
    c = q.stall ? 0xFF9628 : q.ms < 80 ? 0x7CF06A : q.ms < 150 ? 0xFFD84A : 0xFF5A4A;
}

// player k's team and buddy, from the match in RAM
static void read_team(int k, Row& r) {
    static u32 last_team[6];
    const u32 pl = mem_read32(links() + 12 * k + 8), u = in_ram(pl) ? mem_read32(pl) : 0;
    u32 team = in_ram(u) ? mem_read32(u + 792) : 0;
    if (in_ram(team)) last_team[k] = team;
    else team = last_team[k]; // between two buddies: the team it had
    if (!in_ram(team)) return;
    r.known = true;
    r.colour = (int)(mem_read32(team) & 15);
    r.buddies = (int)mem_read32(team + 84);
    r.health = in_ram(pl) ? std::max(0, (int)(s16)mem_read16(pl + 0x68)) : 0; // the HUD's own number
}

static std::vector<Row> rows_now() {
    std::vector<Row> rows;
    NetPlayers np = netplay_players();
    const char* test = getenv("TB_HUD_PLAYERS");
    if (test) np = NetPlayers();
    for (int k = 0; k < np.count && k < 6; k++) {
        const NetPlayer& q = np.p[k];
        Row r;
        r.name = latin1(q.name);
        r.me = q.me;
        r.out = q.out;
        ping_text(q, r.ping, r.ping_rgb);
        read_team(k, r);
        rows.push_back(r);
    }
    if (test)
        for (const char* p = test; *p && rows.size() < 6;) {
            const char* end = strchr(p, ',');
            const std::string item = end ? std::string(p, end - p) : std::string(p);
            std::vector<std::string> f;
            for (size_t a = 0, b; a <= item.size(); a = b + 1) { b = item.find(':', a); if (b == std::string::npos) b = item.size(); f.push_back(item.substr(a, b - a)); }
            Row r;
            std::string name = latin1(f[0].c_str());
            if (!name.empty() && name.back() == '!') { r.out = true; name.pop_back(); }
            if (!name.empty() && name.back() == '*') { r.me = true; name.pop_back(); }
            r.name = name;
            NetPlayer q;
            q.out = r.out;
            q.ms = f.size() > 1 ? atoi(f[1].c_str()) : -1;
            ping_text(q, r.ping, r.ping_rgb);
            if (f.size() > 4) { r.known = true; r.colour = atoi(f[2].c_str()); r.health = atoi(f[3].c_str()); r.buddies = atoi(f[4].c_str()); }
            else read_team((int)rows.size(), r); // the match's own player in that place
            rows.push_back(r);
            if (!end) break;
            p = end + 1;
        }
    // the others' health and buddies only when the host's rules show them (netplay_rules; TB_HUD_PLAYERS: the
    // defaults, so only this machine's own row has them)
    if (!netplay_rules().stats)
        for (Row& r : rows)
            if (!r.me) r.health = r.buddies = -1;
    return rows;
}

// 16 x 16 pixel art like art()'s: a pod (the HUD's buddy capsule) in a colour, and a small heart
static void paint16(const std::vector<int>& reg, const std::vector<Part>& parts, u32* out) {
    auto R = [&](int x, int y) { return x < 0 || y < 0 || x >= 16 || y >= 16 ? 0 : reg[y * 16 + x]; };
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            const int r = R(x, y);
            u32& o = out[y * 16 + x];
            if (!r) { o = R(x - 1, y - 1) ? premul(0, 0, 0, 102) : 0; continue; }
            const bool edge = !R(x - 1, y) || !R(x + 1, y) || !R(x, y - 1) || !R(x, y + 1);
            if (edge) { o = opaque(OUTLINE); continue; }
            const Part& p = parts[r - 1];
            u32 c = p.base;
            if (R(x + 1, y) != r || R(x, y + 1) != r || R(x + 2, y) != r) c = p.dark;
            if (R(x - 1, y) != r || R(x, y - 1) != r) c = p.light;
            o = opaque(c);
        }
}
static void pod16(const TeamShades& t, u32* out) {
    std::vector<int> reg(256);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            const double cx = x + 0.5 - 7.5, cy = y + 0.5 - 7.5; // a capsule: 9 wide, 14 tall, round ends
            const double ey = std::max(0.0, std::fabs(cy) - 2.5);
            reg[y * 16 + x] = cx * cx / (4.6 * 4.6) + ey * ey / (4.6 * 4.6) <= 1 ? 1 : 0;
        }
    paint16(reg, {{t.base, t.light, t.dark}}, out);
    out[4 * 16 + 5] = out[5 * 16 + 5] = out[6 * 16 + 5] = opaque(0xFFF4E8); // a shine
}
static const u32* heart16() {
    static u32 px[256];
    static bool made = false;
    if (!made) {
        made = true;
        std::vector<int> reg(256);
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                const double fx = (x + 0.5 - 7.5) / 5.4, fy = -(y + 0.5 - 7.0) / 5.4, a = fx * fx + fy * fy - 1;
                reg[y * 16 + x] = a * a * a - fx * fx * fy * fy * fy <= 0 ? 1 : 0;
            }
        paint16(reg, {{0xE8401C, 0xFF7A4A, 0xA8240C}}, px);
        px[5 * 16 + 4] = px[4 * 16 + 5] = opaque(0xFFF4E8);
    }
    return px;
}
static void grey(u32* px, int n) { // an out player's icons
    for (int i = 0; i < n; i++) {
        const u32 c = px[i], a = c >> 24;
        const u32 l = (((c & 255) * 3 + ((c >> 8) & 255) * 6 + ((c >> 16) & 255)) / 10) * 2 / 3;
        px[i] = a ? (l | l << 8 | l << 16 | a << 24) : 0;
    }
}

// the rows' pixels at k window pixels an icon pixel (font pixels too): false = nothing to show
static bool build_panel(const std::vector<Row>& rows, int k) {
    std::string key = std::to_string(k);
    for (const Row& r : rows)
        key += "|" + r.name + (r.me ? "*" : "") + (r.out ? "!" : "") + r.ping + std::to_string(r.ping_rgb) + ":" +
               std::to_string(r.colour) + ":" + std::to_string(r.health) + ":" + std::to_string(r.buddies);
    if (key == s_panel_key) return s_panel.w > 0;
    s_panel_key = key;
    if (rows.empty()) { s_panel.w = 0; return false; }
    const int icon = 16 * k, row = 18 * k, gap = 3 * k, col = 8 * k;
    int name_w = 0, hp_w = 0, bud_w = 0, ping_w = 0;
    for (const Row& r : rows) {
        name_w = std::max(name_w, text_w(r.name));
        if (r.known && r.health >= 0) { hp_w = std::max(hp_w, text_w(std::to_string(r.health))); bud_w = std::max(bud_w, text_w(std::to_string(r.buddies))); }
        ping_w = std::max(ping_w, text_w(r.ping));
    }
    // columns: pod, name | heart, health | pod, buddies | ping (text widths in font pixels, + 4 of outline room)
    const int x_name = icon + gap, x_heart = x_name + name_w * k + col, x_hp = x_heart + icon + k,
              x_bud = x_hp + (hp_w + 2) * k + col, x_budn = x_bud + icon + k, x_ping = x_budn + (bud_w + 2) * k + col;
    const bool stats = hp_w > 0;
    // a backdrop like the radar's: the picture darkened, corners rounded; the rows sit pad in from its edges
    const int pad = 5 * k, radius = 6 * k;
    s_panel.w = (stats ? x_ping : x_name + name_w * k + col) + (ping_w + 4) * k + 2 * pad;
    s_panel.h = (int)rows.size() * row + 2 * k + 2 * pad - 2 * k;
    s_panel.px.assign((size_t)s_panel.w * s_panel.h, 0);
    for (int y = 0; y < s_panel.h; y++)
        for (int x = 0; x < s_panel.w; x++) {
            const int dx = std::max({0, radius - x, x - (s_panel.w - 1 - radius)}), dy = std::max({0, radius - y, y - (s_panel.h - 1 - radius)});
            if (dx * dx + dy * dy <= radius * radius) s_panel.px[(size_t)y * s_panel.w + x] = premul(0, 0, 0, 80);
        }
    u32 px[256];
    for (size_t i = 0; i < rows.size(); i++) {
        const Row& r = rows[i];
        const int y = pad + (int)i * row, ty = y + icon / 2 - PIXEL_CAP * k / 2; // the capitals' top: centred on the icons
        pod16(team_shades(r.known ? r.colour : -1), px);
        if (r.out) grey(px, 256);
        s_panel.image(px, 16, 16, pad, y, k);
        s_panel.text(r.name, pad + x_name - 2 * k, ty - (PIXEL_TOP - PIXEL_CAP + 3) * k, k, r.out ? 0x9A9AA6 : r.me ? 0xFFD84A : 0xFFFFFF, true);
        if (stats && r.known && r.health >= 0) {
            memcpy(px, heart16(), sizeof px);
            if (r.out) grey(px, 256);
            s_panel.image(px, 16, 16, pad + x_heart, y, k);
            s_panel.text(std::to_string(r.health), pad + x_hp - 2 * k, ty - 2 * k, k, r.out ? 0x9A9AA6 : 0xFFFFFF);
            pod16(team_shades(r.colour), px);
            if (r.out) grey(px, 256);
            s_panel.image(px, 16, 16, pad + x_bud, y, k);
            s_panel.text(std::to_string(r.buddies), pad + x_budn - 2 * k, ty - 2 * k, k, r.out ? 0x9A9AA6 : 0xFFFFFF);
        }
        s_panel.text(r.ping, pad + (stats ? x_ping : x_name + name_w * k + col) - 2 * k, ty - 2 * k, k, r.ping_rgb);
    }
    s_ov[2].rgba = s_panel.px.data();
    s_ov[2].w = s_panel.w;
    s_ov[2].h = s_panel.h;
    s_ov[2].version++;
    return true;
}


// ---------------------------------------------------------------- the buddies' pods, top right
// hud_source.cpp hands over the pods as the game built them for the list that went out (a capsule a buddy, filled as
// far as its health, the marker under the one steered, what is drawn in them): drawn again here from those primitives and
// texels, so every state the game shows is shown as it shows it, but at the texture's own pixels (the pod's picture is
// 42 x 64 texels the game squeezes into 31 x 31 pixels of the screen) and at a whole number of window pixels per
// texel, like the rest of the HUD, at the top right of the picture by the HUD's margin: they can never leave it,
// whatever the picture's shape, the HUD's size or how many pods there are. The game's build icon left of them is not
// drawn at all (hud_source.cpp). Drawing only: nothing emulated reads any of this.
namespace {
struct Pods {
    bool on = false;
    std::vector<u32> px; // premultiplied RGBA, w x h texels
    int w = 0, h = 0;
    float vram_h = 0;    // the pods' height on the game's screen, VRAM pixels, of an area area_h tall
    int area_h = 240;
};
Pods s_pods_next, s_pods_shown;
bool s_pods_changed = true;
float s_pod_fx = 0, s_pod_fy = 0; // texels a VRAM pixel, across and down (the pod's picture as the game squeezes it)

u16 texel(const GpuDrawState& ds, int u, int v) {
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
} // namespace

static void pods_frame() {
    const bool same = s_pods_next.on == s_pods_shown.on && s_pods_next.w == s_pods_shown.w && s_pods_next.h == s_pods_shown.h &&
                      s_pods_next.px == s_pods_shown.px && s_pods_next.vram_h == s_pods_shown.vram_h;
    if (!same) { s_pods_shown = s_pods_next; s_pods_changed = true; }
    s_pods_next.on = false;
}

void hud_modern_pods(const PodPrim* p, int n) {
    if (!hud_modern_on() || n <= 0) return;
    const int area_h = p[0].ds.clip_y2 - p[0].ds.clip_y1 + 1;
    float gx0 = 1e9f, gy0 = 1e9f, gx1 = -1e9f, gy1 = -1e9f;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < p[i].n; k++) {
            gx0 = std::min(gx0, (float)p[i].x[k]); gx1 = std::max(gx1, (float)p[i].x[k]);
            gy0 = std::min(gy0, (float)p[i].y[k]); gy1 = std::max(gy1, (float)p[i].y[k]);
        }
    if (gx1 - gx0 < 4 || gy1 - gy0 < 4 || gx1 - gx0 > 400 || gy1 - gy0 > 200) return;
    // the texels a pixel: from a pod's picture (the tallest textured piece)
    int best = 0;
    for (int i = 0; i < n; i++) {
        if (!(p[i].flags & PF_TEXTURED) || p[i].n < 3) continue;
        int x0 = 1 << 20, x1 = -(1 << 20), y0 = 1 << 20, y1 = -(1 << 20), u0 = 1 << 20, u1 = -(1 << 20), v0 = 1 << 20, v1 = -(1 << 20);
        for (int k = 0; k < p[i].n; k++) {
            x0 = std::min(x0, (int)p[i].x[k]); x1 = std::max(x1, (int)p[i].x[k]);
            y0 = std::min(y0, (int)p[i].y[k]); y1 = std::max(y1, (int)p[i].y[k]);
            u0 = std::min(u0, p[i].u[k]); u1 = std::max(u1, p[i].u[k]);
            v0 = std::min(v0, p[i].v[k]); v1 = std::max(v1, p[i].v[k]);
        }
        if (y1 - y0 >= 24 && y1 - y0 > best && x1 > x0) {
            best = y1 - y0;
            s_pod_fx = std::clamp((u1 - u0 + 1) / (float)(x1 - x0), 1.f, 4.f);
            s_pod_fy = std::clamp((v1 - v0 + 1) / (float)(y1 - y0), 1.f, 4.f);
        }
    }
    if (s_pod_fx <= 0) return;
    const float fx = s_pod_fx, fy = s_pod_fy;
    Pods& o = s_pods_next;
    o.w = (int)std::ceil((gx1 - gx0) * fx);
    o.h = (int)std::ceil((gy1 - gy0) * fy);
    o.px.assign((size_t)o.w * o.h, 0);
    o.vram_h = gy1 - gy0;
    o.area_h = area_h;
    // each piece in order, a triangle at a time (a quad: 0 1 2 and 1 2 3), sampled at the texels' centres
    for (int i = 0; i < n; i++) {
        const PodPrim& q = p[i];
        for (int t = 0; t + 2 < q.n && t < 2; t++) {
            const int a = t, b = t + 1, c = t + 2;
            const float ax = q.x[a], ay = q.y[a], bx = q.x[b], by = q.y[b], cx = q.x[c], cy = q.y[c];
            const float den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy);
            if (std::fabs(den) < 1e-6f) continue;
            const int X0 = std::max(0, (int)std::floor((std::min({ax, bx, cx}) - gx0) * fx));
            const int X1 = std::min(o.w, (int)std::ceil((std::max({ax, bx, cx}) - gx0) * fx));
            const int Y0 = std::max(0, (int)std::floor((std::min({ay, by, cy}) - gy0) * fy));
            const int Y1 = std::min(o.h, (int)std::ceil((std::max({ay, by, cy}) - gy0) * fy));
            for (int y = Y0; y < Y1; y++)
                for (int x = X0; x < X1; x++) {
                    const float X = gx0 + (x + 0.5f) / fx, Y = gy0 + (y + 0.5f) / fy;
                    const float l0 = ((by - cy) * (X - cx) + (cx - bx) * (Y - cy)) / den;
                    const float l1 = ((cy - ay) * (X - cx) + (ax - cx) * (Y - cy)) / den;
                    const float l2 = 1 - l0 - l1;
                    if (l0 < -1e-4f || l1 < -1e-4f || l2 < -1e-4f) continue;
                    int r = q.r, g = q.g, bl = q.b;
                    bool semi = (q.flags & PF_SEMI) != 0;
                    if (q.flags & PF_TEXTURED) {
                        const float u = l0 * q.u[a] + l1 * q.u[b] + l2 * q.u[c], v = l0 * q.v[a] + l1 * q.v[b] + l2 * q.v[c];
                        const u16 tc = texel(q.ds, (int)std::floor(u), (int)std::floor(v));
                        if (!tc) continue; // see-through
                        semi = semi && (tc & 0x8000);
                        const int tr = (tc & 31) * 255 / 31, tg = ((tc >> 5) & 31) * 255 / 31, tb = ((tc >> 10) & 31) * 255 / 31;
                        if (q.flags & PF_RAW) { r = tr; g = tg; bl = tb; }
                        else { r = std::min(255, tr * r / 128); g = std::min(255, tg * g / 128); bl = std::min(255, tb * bl / 128); }
                    }
                    u32& d = o.px[(size_t)y * o.w + x];
                    const u32 c = semi ? premul(r, g, bl, 128) : premul(r, g, bl, 255);
                    if (!semi) { d = c; continue; }
                    const u32 ia = 255 - (c >> 24);
                    u32 m = 0;
                    for (int s8 = 0; s8 < 32; s8 += 8) m |= std::min<u32>(255, ((c >> s8) & 255) + ((d >> s8) & 255) * ia / 255) << s8;
                    d = m;
                }
        }
    }
    o.on = true;
}

// the pods' overlay, top right; the build boxes hear where it is (build_hud_anchor)
static const FpsOverlay* pods_overlay(double px0, double py0, double vw, double vh, int margin) {
    const Pods& pd = s_pods_shown;
    if (!pd.on || pd.w <= 0 || pd.h <= 0) return nullptr;
    // whole window pixels a texel: about the game's own pods at hud_scale
    const double game_h = pd.vram_h * vh / std::max(1, pd.area_h) * std::clamp(g_settings.hud_scale, 50, 100) / 100.0;
    const int t = std::max(1, (int)std::lround(game_h / pd.h));
    static int last_t = -1;
    if (s_pods_changed || t != last_t) {
        s_pods_changed = false;
        last_t = t;
        s_pods.w = pd.w * t;
        s_pods.h = pd.h * t;
        s_pods.px.assign((size_t)s_pods.w * s_pods.h, 0);
        s_pods.image(pd.px.data(), pd.w, pd.h, 0, 0, t);
        s_ov[3].rgba = s_pods.px.data();
        s_ov[3].w = s_pods.w;
        s_ov[3].h = s_pods.h;
        s_ov[3].version++;
    }
    s_ov[3].x = (int)(px0 + vw) - margin - s_pods.w;
    s_ov[3].y = (int)py0 + margin;
    // the boxes: left of the pods, centred on the pods' upper part (where the game's icon was)
    build_hud_anchor((float)((s_ov[3].x - px0) / vw), (float)((s_ov[3].y - py0) / vh), (float)((s_ov[3].y + s_pods.h * 0.45 - py0) / vh));
    return &s_ov[3];
}

int hud_modern_overlays(int ww, int wh, const FpsOverlay** out) {
    int n = 0;
    s_panel_on = false;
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
    if (const FpsOverlay* pods = pods_overlay(px0, py0, vw, vh, margin)) out[n++] = pods;
    // online, in the battle: the player list, bottom right
    s_panel_on = false;
    if (s_shown[P_HEALTH].on || s_shown[P_AMMO].on) {
        const std::vector<Row> rows = rows_now();
        if (!rows.empty() && build_panel(rows, k)) {
            s_ov[2].x = px0 + (int)vw - margin - s_panel.w;
            s_ov[2].y = py0 + (int)vh - margin - s_panel.h;
            out[n++] = &s_ov[2];
            s_panel_on = true;
        }
    }
    return n;
}

// ---------------------------------------------------------------- the battle's MENU button (online_pause.cpp)
// "MENU" in the HUD's letters and outline, on a backdrop like the player list's, just above the health and ammo
// (bottom left; where the modern HUD puts them, also with hud_style = original). Yellow while the pointer is on it.
static Canvas s_menu_btn;
static FpsOverlay s_menu_ov;
static int s_menu_k = -1, s_menu_hot = -1;

const FpsOverlay* hud_modern_menu_button(int ww, int wh, bool hot) {
    if (ww <= 0 || wh <= 0) return nullptr;
    double vw, vh;
    picture_size(ww, wh, 240, vw, vh);
    const int px0 = (int)std::floor((ww - vw) / 2), py0 = (int)std::floor((wh - vh) / 2);
    const int k = unit(vh), f = k, margin = 12 * k, pad = 3 * k; // letters of k: half the digits' size
    if (k != s_menu_k || (int)hot != s_menu_hot) {
        s_menu_k = k;
        s_menu_hot = hot;
        const int tw = (text_w("MENU") + 4) * f, th = (PIXEL_CAP + 4) * f;
        s_menu_btn.w = tw + 2 * pad;
        s_menu_btn.h = th + 2 * pad - 2 * f;
        s_menu_btn.px.assign((size_t)s_menu_btn.w * s_menu_btn.h, 0);
        const int radius = 6 * k;
        for (int y = 0; y < s_menu_btn.h; y++)
            for (int x = 0; x < s_menu_btn.w; x++) {
                const int dx = std::max({0, radius - x, x - (s_menu_btn.w - 1 - radius)}),
                          dy = std::max({0, radius - y, y - (s_menu_btn.h - 1 - radius)});
                if (dx * dx + dy * dy <= radius * radius) s_menu_btn.px[(size_t)y * s_menu_btn.w + x] = premul(0, 0, 0, hot ? 140 : 80);
            }
        s_menu_btn.text("MENU", pad, pad - f, f, hot ? 0xFFD84A : 0xFFFFFF);
        s_menu_ov.rgba = s_menu_btn.px.data();
        s_menu_ov.w = s_menu_btn.w;
        s_menu_ov.h = s_menu_btn.h;
        s_menu_ov.version++;
    }
    // above the health and ammo: their block's top (two rows of 32-pixel icons) as hud_modern_overlays puts it
    const int icon = 32 * k, gap = 2 * k, left_h = 2 * icon + gap * 2 + 2 * k;
    s_menu_ov.x = px0 + margin - 2 * k;
    s_menu_ov.y = py0 + (int)vh - margin - left_h + 3 * k - 3 * k - s_menu_btn.h;
    return &s_menu_ov;
}

// ---------------------------------------------------------------- the build boxes (build_hud.cpp)
// At the top right, where the game drew its build icon left of the pods (gpu.cpp leaves that out): two boxes on the
// MENU button's backdrop, the globe (free build: dimmed under a red "no" sign while off) and, at the icon's own place,
// the picture of what the team builds (the crate when nothing). A click on the picture opens a row of all of them
// below, the crate first, then the game's chain; the current one is lit. Yellow frame under the pointer. The pictures
// are the game's own texels (build_hud.cpp), drawn at whole multiples of window pixels: a 64-texel picture is halved
// (2 x 2 texels averaged) when the box is 32 pixels.
static Canvas s_build;
static FpsOverlay s_build_ov;
static BuildBoxView s_build_drawn;
static unsigned s_build_icons = ~0u;
static int s_build_k = -1;

// inside a w x h box with rounded corners of radius r
static bool rounded(int x, int y, int w, int h, int r) {
    const int dx = std::max({0, r - x, x - (w - 1 - r)}), dy = std::max({0, r - y, y - (h - 1 - r)});
    return x >= 0 && y >= 0 && x < w && y < h && dx * dx + dy * dy <= r * r;
}
static void backdrop(Canvas& c, int x0, int y0, int w, int h, int radius, int alpha, u32 frame = 0, int fk = 0, u32 rgb = 0) {
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (!rounded(x, y, w, h, radius)) continue;
            const bool edge = fk > 0 && !rounded(x - fk, y - fk, w - 2 * fk, h - 2 * fk, std::max(0, radius - fk));
            c.blend(x0 + x, y0 + y, edge ? opaque(frame) : premul((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, alpha));
        }
}

// a picture (premultiplied RGBA, sw x sh) in a C x C square at x0, y0, at a whole scale or halved; dim: grey, darker
// and see-through
static void picture(Canvas& c, const u32* src, int sw, int sh, int x0, int y0, int C, bool dim = false) {
    const int s = std::max(sw, sh), n = s > C ? s / C : 1, m = s > C ? 1 : C / s; // n texels a pixel, or m pixels a texel
    const int ox = x0 + (C - sw * m / n) / 2, oy = y0 + (C - sh * m / n) / 2;
    for (int y = 0; y < sh * m / n; y++)
        for (int x = 0; x < sw * m / n; x++) {
            u32 acc[4] = {0, 0, 0, 0};
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++) {
                    const u32 t = src[(size_t)((y * n) / m + j) * sw + (x * n) / m + i];
                    for (int b = 0; b < 4; b++) acc[b] += (t >> (8 * b)) & 255;
                }
            u32 r = acc[0] / (n * n), g = acc[1] / (n * n), b = acc[2] / (n * n), a = acc[3] / (n * n);
            if (dim) { const u32 l = (r * 3 + g * 6 + b) / 10; r = g = b = l * 3 / 5; a = a * 3 / 4; }
            c.blend(ox + x, oy + y, r | g << 8 | b << 16 | a << 24);
        }
}

// 32 x 32 pixel art like art()'s: the "no" sign (a red ring with a slash), and the crate (a cube whose faces are the
// game's own crate face when there is one, else a red face with a yellow middle), in the same outline and shadow
static const u32* no_sign() {
    static u32 px[32 * 32];
    static bool made = false;
    if (!made) {
        made = true;
        std::vector<int> reg(32 * 32);
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) {
                const double dx = x + 0.5 - 15, dy = y + 0.5 - 15, d = std::sqrt(dx * dx + dy * dy);
                reg[y * 32 + x] = (d >= 10.5 && d <= 14.5) || (d < 11 && std::fabs(dx - dy) <= 2.6) ? 1 : 0;
            }
        paint(reg, {{0xE02424, 0xFF6A5A, 0xA01212}}, px);
    }
    return px;
}

static void crate(const BuildIcon& face, u32* px) {
    // the cube: the front square, the top above it and the right side, sheared by 7 pixels
    const int F = 21, D = 7, X0 = 2, Y0 = 2 + D;
    auto sample = [&](double u, double v) -> u32 { // the face at u, v in [0, 1)
        if (face.w > 0 && face.h > 0) {
            const u32 t = face.px[(size_t)std::min(face.h - 1, (int)(v * face.h)) * face.w + std::min(face.w - 1, (int)(u * face.w))];
            if (t >> 24) return t & 0xFFFFFF;
        }
        const bool mid = u > 0.22 && u < 0.78 && v > 0.22 && v < 0.78;
        return mid ? 0x18F0F8 : 0x1010E8; // as RGBA's low bytes: yellow, red
    };
    auto shade = [](u32 c, int pct) {
        u32 o = 0;
        for (int b = 0; b < 24; b += 8) o |= std::min<u32>(255, ((c >> b) & 255) * pct / 100) << b;
        return o;
    };
    std::vector<u32> col(32 * 32, 0);
    std::vector<u8> in(32 * 32, 0);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            u32 c = 0;
            bool on = false;
            if (x >= X0 && x < X0 + F && y >= Y0 && y < Y0 + F) { c = sample((x - X0 + 0.5) / F, (y - Y0 + 0.5) / F); on = true; }
            else if (y >= Y0 - D && y < Y0) { // the top: each row starts further right, towards the back
                const int back = Y0 - y, xs = X0 + back;
                if (x >= xs && x < xs + F) { c = shade(sample((x - xs + 0.5) / F, 1 - (back - 0.5) / D), 125); on = true; }
            }
            if (!on && x >= X0 + F && x < X0 + F + D) { // the right side: each column starts higher, towards the back
                const int back = x - (X0 + F) + 1, ys = Y0 - back;
                if (y >= ys && y < ys + F) { c = shade(sample((back - 0.5) / D, (y - ys + 0.5) / F), 70); on = true; }
            }
            if (on) { col[y * 32 + x] = c; in[y * 32 + x] = 1; }
        }
    auto I = [&](int x, int y) { return x >= 0 && y >= 0 && x < 32 && y < 32 && in[y * 32 + x]; };
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            u32& o = px[y * 32 + x];
            if (!I(x, y)) { o = I(x - 2, y - 2) ? premul(0, 0, 0, 102) : 0; continue; }
            const bool edge = !I(x - 1, y) || !I(x + 1, y) || !I(x, y - 1) || !I(x, y + 1);
            const u32 c = col[y * 32 + x];
            o = edge ? opaque(OUTLINE) : (c | 0xFF000000u);
        }
}

const FpsOverlay* hud_modern_build_box(int ww, int wh, const BuildBoxView& v, const BuildIcons& icons, const float anchor[3],
                                       BuildBoxRects& r) {
    if (ww <= 0 || wh <= 0) return nullptr;
    double vw, vh;
    picture_size(ww, wh, 240, vw, vh);
    const int px0 = (int)std::floor((ww - vw) / 2), py0 = (int)std::floor((wh - vh) / 2);
    // a picture is C window pixels square: about the game's own icon at hud_scale, at a whole scale
    const int k = unit(vh), C = 32 * std::max(1, (k + 1) / 2), pad = 2 * k, cell = C + 2 * pad, gap = 2 * k, radius = 4 * k;
    const int boxes_w = 2 * cell + gap, row_w = BUILD_ROWS * cell + 2 * k, row_h = cell + 2 * k;
    const int W = std::max(boxes_w, row_w), H = cell + (v.list ? gap + row_h : 0);
    const int bx = W - boxes_w, rx = W - row_w, ry = cell + gap;
    // the boxes' right edge a gap left of the pods, centred on the game's icon (or as near the top as the margin)
    const int ax = px0 + (int)std::lround(anchor[0] * vw), ay = py0 + (int)std::lround((anchor[1] + anchor[2]) / 2 * vh);
    const int ox = ax - gap - W, oy = std::max(py0 + k, ay - cell / 2);
    r.n = 2 + (v.list ? BUILD_ROWS : 0);
    auto set = [&](int i, int x, int y, int w, int h) { r.x[i] = ox + x; r.y[i] = oy + y; r.w[i] = w; r.h[i] = h; };
    set(0, bx + cell + gap, 0, cell, cell);
    set(1, bx, 0, cell, cell);
    for (int i = 0; v.list && i < BUILD_ROWS; i++) set(2 + i, rx + k + i * cell, ry + k, cell, cell);
    if (!(k == s_build_k && v == s_build_drawn && icons.version == s_build_icons && s_build.w == W && s_build.h == H)) {
        s_build_k = k;
        s_build_drawn = v;
        s_build_icons = icons.version;
        s_build.w = W;
        s_build.h = H;
        s_build.px.assign((size_t)W * H, 0);
        const u32 YELLOW = 0xFFD84A;
        static u32 crate_px[32 * 32];
        crate(icons.icon[0], crate_px);
        // the picture of row i (0: the crate)
        auto pic = [&](int i, int x, int y, bool dim = false) {
            const BuildIcon& b = icons.icon[i];
            if (i == 0) picture(s_build, crate_px, 32, 32, x, y, C, dim);
            else if (b.w > 0) picture(s_build, b.px.data(), b.w, b.h, x, y, C, dim);
            else s_build.text(std::to_string(i), x + C / 2 - 4 * k, y + C / 2 - 6 * k, k); // not found: its number
        };
        // the globe box
        backdrop(s_build, bx, 0, cell, cell, radius, v.hot == 1 ? 140 : 80, YELLOW, v.hot == 1 ? k : 0);
        const BuildIcon& g = icons.icon[BUILD_ICONS - 1];
        if (g.w > 0) picture(s_build, g.px.data(), g.w, g.h, bx + pad, pad, C, !v.auto_on);
        if (!v.auto_on) picture(s_build, no_sign(), 32, 32, bx + pad, pad, C);
        // the item box
        backdrop(s_build, bx + cell + gap, 0, cell, cell, radius, v.hot == 0 || v.list ? 140 : 80, YELLOW, v.hot == 0 ? k : 0);
        pic(std::max(0, v.row), bx + cell + gap + pad, pad);
        if (v.list) {
            backdrop(s_build, rx, ry, row_w, row_h, radius, 140);
            for (int i = 0; i < BUILD_ROWS; i++) {
                const int x = rx + k + i * cell, y = ry + k;
                if (i == v.row || v.hot == 2 + i) // lit: the current one; a yellow frame: under the pointer
                    backdrop(s_build, x, y, cell, cell, radius, i == v.row ? 60 : 0, YELLOW, v.hot == 2 + i ? k : 0, 0xFFFFFF);
                pic(i, x + pad, y + pad);
            }
        }
        s_build_ov.rgba = s_build.px.data();
        s_build_ov.w = W;
        s_build_ov.h = H;
        s_build_ov.version++;
    }
    s_build_ov.x = ox;
    s_build_ov.y = oy;
    return &s_build_ov;
}

// ---------------------------------------------------------------- online: the nicknames over the buddies
// Over the buddy each player steers, everyone sees that player's nickname (this machine's own in yellow, as in the
// player list), whatever the HUD style. Every machine runs the whole match, so where those buddies are is in its own
// RAM: the player of view k (links, +8) steers a unit (+0) standing at s16 +8, +10, +12 (x, y down, z). This
// machine's camera (links, +4) has its eye at s16 +0, +2, +4 and looks at s16 +64, +66, +68; the game turns that into
// the GTE's rotation (right, up, ahead, the up row scaled to the screen's shape: the camera matrix it keeps in the
// scratchpad) and projects with the GTE's H and centre (OFX, OFY), as here, the widescreen hack's squeeze included.
// Drawing only: nothing of the match is written. A name is left out when its buddy is behind the camera or off the
// picture. TB_NAMETAGS (tests, offline too): "Ann,Bob" names the views' players in order.
namespace {
const int TAG_MAX = 6;
const int HEAD = 330; // world units from a buddy's feet to just over its head
const u32 SCRATCH_CAMERA = 0x1F800384u; // the camera matrix of the last view built (GTE layout)
Canvas s_tag[TAG_MAX];
FpsOverlay s_tag_ov[TAG_MAX];
std::string s_tag_key[TAG_MAX];
int s_tag_k[TAG_MAX];

struct Cam { float px, py, pz, r[3][3]; bool ok; };

// this machine's camera as the GTE sees it (rows of the rotation, already scaled)
Cam camera_of(u32 cam) {
    Cam c{};
    if (!in_ram(cam)) return c;
    c.px = (s16)mem_read16(cam + 0); c.py = (s16)mem_read16(cam + 2); c.pz = (s16)mem_read16(cam + 4);
    float f[3] = {(float)(s16)mem_read16(cam + 64) - c.px, (float)(s16)mem_read16(cam + 66) - c.py, (float)(s16)mem_read16(cam + 68) - c.pz};
    const float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    const float rl = std::sqrt(f[0] * f[0] + f[2] * f[2]);
    if (fl < 1 || rl < 1e-3f * fl) return c;
    for (float& v : f) v /= fl;
    const float r[3] = {f[2] * fl / rl, 0, -f[0] * fl / rl}; // level, to the right of where it looks
    const float u[3] = {f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]};
    // the up row's scale: the second row's length in the game's own camera matrix (0.46 in every battle seen)
    float ys = 0;
    for (int i = 0; i < 3; i++) {
        const float m = (s16)mem_read16(SCRATCH_CAMERA + 6 + 2 * i) / 4096.f;
        ys += m * m;
    }
    ys = std::sqrt(ys);
    if (!(ys > 0.2f && ys < 1.5f)) ys = 0.4608f;
    for (int i = 0; i < 3; i++) { c.r[0][i] = r[i]; c.r[1][i] = u[i] * ys; c.r[2][i] = f[i]; }
    c.ok = true;
    return c;
}

// a world point on the screen (the display's pixels); false behind the camera
bool project(const Cam& c, float x, float y, float z, float& sx, float& sy) {
    const float d[3] = {x - c.px, y - c.py, z - c.pz};
    float v[3];
    for (int i = 0; i < 3; i++) v[i] = c.r[i][0] * d[0] + c.r[i][1] * d[1] + c.r[i][2] * d[2];
    if (v[2] < 64) return false;
    const float h = (float)(gte_read_ctrl(26) & 0xFFFF);
    float px = v[0] * h / v[2];
    if (g_gpu_widescreen_hack) px = px * g_gpu_widescreen_q16 / 65536.f;
    sx = px + (s32)gte_read_ctrl(24) / 65536.f;
    sy = v[1] * h / v[2] + (s32)gte_read_ctrl(25) / 65536.f;
    return true;
}
} // namespace

int nametag_overlays(int ww, int wh, const FpsOverlay** out) {
    const char* test = getenv("TB_NAMETAGS");
    const NetPlayers np = test ? NetPlayers() : netplay_players();
    std::vector<std::pair<std::string, bool>> names; // nickname, this machine's
    for (int k = 0; k < np.count && k < TAG_MAX; k++) names.push_back({latin1(np.p[k].name), np.p[k].me});
    if (test)
        for (const char* p = test; *p && names.size() < TAG_MAX;) {
            const char* end = strchr(p, ',');
            names.push_back({latin1(std::string(p, end ? end - p : strlen(p)).c_str()), names.empty()});
            if (!end) break;
            p = end + 1;
        }
    if (names.empty() || ww <= 0 || wh <= 0 || rec_loaded_overlays().find("GAME") == std::string::npos) return 0;
    if (!test && !netplay_active()) return 0;
    const DisplayInfo d = gpu_display();
    if (d.w <= 0 || d.h <= 0) return 0;
    const int me = test ? 0 : std::max(0, netplay_local_slot());
    const Cam cam = camera_of(mem_read32(links() + 12 * me + 4));
    if (!cam.ok) return 0;
    double vw, vh;
    picture_size(ww, wh, 240, vw, vh);
    const double px0 = (ww - vw) / 2, py0 = (wh - vh) / 2, lines = d.interlaced ? d.h / 2.0 : d.h;
    const int k = std::max(1, unit(vh));
    int n = 0;
    for (int i = 0; i < (int)names.size(); i++) {
        const u32 pl = mem_read32(links() + 12 * i + 8), u = in_ram(pl) ? mem_read32(pl) : 0;
        if (!in_ram(u) || names[i].first.empty()) continue;
        float sx, sy;
        if (!project(cam, (s16)mem_read16(u + 8), (float)(s16)mem_read16(u + 10) - HEAD, (s16)mem_read16(u + 12), sx, sy)) continue;
        const double wx = px0 + sx * vw / d.w, wy = py0 + sy * vh / std::max(1.0, lines);
        const std::string key = names[i].first + (names[i].second ? "*" : "");
        Canvas& cv = s_tag[i];
        if (key != s_tag_key[i] || k != s_tag_k[i]) {
            s_tag_key[i] = key;
            s_tag_k[i] = k;
            std::vector<u8> m;
            int tw, th;
            text_mask(names[i].first, m, tw, th, true);
            cv.w = tw * k;
            cv.h = th * k;
            cv.px.assign((size_t)cv.w * cv.h, 0);
            cv.text(names[i].first, 0, 0, k, names[i].second ? 0xFFD84A : 0xFFFFFF, true);
            s_tag_ov[i].rgba = cv.px.data();
            s_tag_ov[i].w = cv.w;
            s_tag_ov[i].h = cv.h;
            s_tag_ov[i].version++;
        }
        s_tag_ov[i].x = (int)std::lround(wx - cv.w / 2.0);
        s_tag_ov[i].y = (int)std::lround(wy - cv.h);
        if (s_tag_ov[i].x + cv.w <= px0 || s_tag_ov[i].x >= px0 + vw || s_tag_ov[i].y + cv.h <= py0 || s_tag_ov[i].y >= py0 + vh) continue;
        out[n++] = &s_tag_ov[i];
    }
    return n;
}
