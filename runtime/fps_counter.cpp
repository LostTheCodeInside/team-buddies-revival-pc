// fps_counter.cpp - the chips in the window's top corners, drawn with a 5x7 pixel font; the presenters put them
// over the picture (screenshots include them).
// Top left, the FPS counter (show_fps, Shift+F10), one line: what draws the window, the frames presented per
// second (in-between frames included) and the time one of them took, measured over half-second windows; then
// the GPU's time for a frame, this process's memory and the video memory in use, each only where the
// presenter can say (present_gpu_us, present_vram_mb).
// Top right, online, the ping chip (show_ping): this machine's round trip to each other player, a line a player.
#include "platform_common.h"
#include "font5x7.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// ---------------------------------------------------------------- measuring
// events per second between the first and the last event of a window, so a steady rate reads exactly
struct Rate {
    long long first = 0, last = 0;
    int n = -1; // intervals since `first` (-1: no event yet)
    void hit(long long t) {
        if (n < 0) { first = t; n = 0; }
        else { n++; last = t; }
    }
    // the rate (hundredths: the time of one event in 0.01 ms), then a new window from the last event;
    // -1 = too few events yet (keep the value shown)
    int take(long long now, long long hz, int& hundredths) {
        if (n >= 1 && last > first) {
            int r = (int)std::lround((double)n * (double)hz / (double)(last - first));
            hundredths = (int)std::lround((double)(last - first) * 100000.0 / ((double)n * (double)hz));
            first = last;
            n = 0;
            return r;
        }
        if (n < 0 || now - first > hz) { n = -1; hundredths = 0; return 0; } // nothing for a second: stopped
        return -1;
    }
};

static Rate s_presents;
static int s_fps = -1, s_hundredths = 0; // -1: not measured yet
static int s_gpu_us = -1, s_ram_mb = -1, s_vram_mb = -1; // read with the rate, twice a second; -1: not known
int platform_private_mb();

void fps_game_frame() {} // the game's own rate is no longer shown

void fps_frame_presented() {
    static const long long hz = plat_tick_hz();
    const long long now = plat_ticks();
    s_presents.hit(now);
    if (s_presents.n < 1 || now - s_presents.first < hz / 2) return;
    int hundredths = 0;
    const int r = s_presents.take(now, hz, hundredths);
    if (r >= 0) { s_fps = r; s_hundredths = hundredths; }
    if (!g_settings.show_fps) return;
    s_gpu_us = present_gpu_us();
    s_ram_mb = platform_private_mb();
    s_vram_mb = present_vram_mb();
}

// ---------------------------------------------------------------- drawing
// the glyphs: font5x7.h; sizes in font pixels
const int ADV = 6, GLYPH_H = 7, PAD_X = 4, PAD_Y = 3, LINE_GAP = 3, BORDER = 1, MARGIN = 4;
static int text_w(const std::string& s) { return std::max(0, (int)s.size() * ADV - 1); }

static u32 premul(int r, int g, int b, int a) {
    return (u32)(r * a / 255) | (u32)(g * a / 255) << 8 | (u32)(b * a / 255) << 16 | (u32)a << 24;
}

struct Chip {
    std::vector<u32> pixels;
    FpsOverlay overlay;
    std::vector<std::string> lines;
    std::vector<u32> colors;
    int unit = 0;

    void text(const std::string& s, int x, int y, u32 color) {
        for (const char ch : s) {
            if (const u8* rows = glyph5x7(ch)) {
                for (int gy = 0; gy < GLYPH_H; gy++)
                    for (int gx = 0; gx < 5; gx++) {
                        if (!(rows[gy] & (0x10 >> gx))) continue;
                        for (int py = 0; py < unit; py++) {
                            u32* row = &pixels[(size_t)(y + gy * unit + py) * overlay.w + x + gx * unit];
                            std::fill(row, row + unit, color);
                        }
                    }
            }
            x += ADV * unit;
        }
    }
    // the chip with these lines, drawn again only when they change; its size is set, its place is the caller's
    void set(const std::vector<std::string>& l, const std::vector<u32>& c, int u) {
        if (l == lines && c == colors && u == unit) return;
        lines = l;
        colors = c;
        unit = u;
        int wide = 0;
        for (const std::string& s : lines) wide = std::max(wide, text_w(s));
        const int n = (int)lines.size();
        overlay.w = (PAD_X + wide + PAD_X) * unit;
        overlay.h = (PAD_Y + n * GLYPH_H + (n - 1) * LINE_GAP + PAD_Y) * unit;
        pixels.assign((size_t)overlay.w * overlay.h, 0);
        // a black box, 90% opaque (white text stays readable over the brightest grass), a thin light border
        const int e = BORDER * unit;
        const u32 box = premul(0, 0, 0, 230), edge = premul(190, 190, 190, 255);
        for (int y = 0; y < overlay.h; y++)
            for (int x = 0; x < overlay.w; x++)
                pixels[(size_t)y * overlay.w + x] =
                    x < e || y < e || x >= overlay.w - e || y >= overlay.h - e ? edge : box;
        for (int i = 0; i < n; i++) text(lines[i], PAD_X * unit, (PAD_Y + i * (GLYPH_H + LINE_GAP)) * unit, colors[i]);
        overlay.rgba = pixels.data();
        overlay.version++;
    }
};

// small at every size: the font's own pixels up to 1619 lines (7 pixel letters at 1080), doubled from there
static int chip_unit(int window_h) { return std::max(1, (window_h + 540) / 1080); }
static const u32 WHITE = premul(255, 255, 255, 255), ORANGE = premul(255, 150, 40, 255);

const FpsOverlay* fps_overlay(int window_h) {
    if (!g_settings.show_fps || window_h <= 0) return nullptr;
    static Chip chip;
    char b[96];
    const char* backend = g_settings.renderer == 0 ? "SOFTWARE" : present_backend();
    int n;
    if (s_fps >= 0)
        n = snprintf(b, sizeof b, "%s %dFPS %d.%02dMS", backend, std::min(s_fps, 9999),
                     std::min(s_hundredths / 100, 9999), s_hundredths % 100);
    else n = snprintf(b, sizeof b, "%s --FPS", backend);
    const auto more = [&](const char* f, int v0, int v1) {   // a value the backend could not give is left out
        if (n > 0 && n < (int)sizeof b) n += snprintf(b + n, sizeof b - (size_t)n, f, v0, v1);
    };
    if (s_gpu_us >= 0) more(" GPU %d.%02dMS", std::min(s_gpu_us / 1000, 9999), s_gpu_us % 1000 / 10);
    if (s_ram_mb >= 0) more(" RAM %dMB", std::min(s_ram_mb, 999999), 0);
    if (s_vram_mb >= 0) more(" VRAM %dMB", std::min(s_vram_mb, 999999), 0);
    const int unit = chip_unit(window_h);
    chip.set(std::vector<std::string>(1, b), std::vector<u32>(1, WHITE), unit);
    chip.overlay.x = chip.overlay.y = MARGIN * unit;
    return &chip.overlay;
}

// "P2 PING  34MS", a line a player; H / S after it: through the host / through the server's relay; orange: this
// machine just waited for that player's input. Shown while the game plays, not in the party's menus.
const FpsOverlay* ping_overlay(int window_w, int window_h) {
    if (!g_settings.show_ping || window_w <= 0 || window_h <= 0 || !netplay_active()) return nullptr;
    if (online_flow_party()) return nullptr; // BATTLE SELECT / TEAM SELECT use that corner (six players: 5 lines)
    if (hud_modern_panel()) return nullptr;  // the modern HUD's player list shows the pings
    const PingInfo pi = netplay_pings();
    std::vector<std::string> lines;
    std::vector<u32> colors;
    for (int j = 0; j < pi.players && j < 6; j++) {
        if (j == pi.me || !pi.there[j]) continue;
        char b[32];
        const char* via = pi.via[j] == 1 ? " H" : pi.via[j] == 2 ? " S" : "";
        if (pi.ms[j] >= 0) snprintf(b, sizeof b, "P%d PING %3dMS%s", j + 1, std::min(pi.ms[j], 999), via);
        else snprintf(b, sizeof b, "P%d PING  --MS%s", j + 1, via);
        lines.push_back(b);
        colors.push_back(pi.stall[j] ? ORANGE : WHITE);
    }
    if (lines.empty()) return nullptr;
    static Chip chip;
    const int unit = chip_unit(window_h);
    chip.set(lines, colors, unit);
    chip.overlay.x = window_w - chip.overlay.w - MARGIN * unit;
    chip.overlay.y = MARGIN * unit;
    return &chip.overlay;
}
