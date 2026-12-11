// settings.cpp - teambuddies.ini reader/writer, shared by the game and the launcher.
#include "files.h"
#include "settings.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>

Settings g_settings;

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string settings_nickname(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c < ' ' || c > '~') continue;
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        if ((int)out.size() >= NICKNAME_MAX) break;
        out += c;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

static const char* const k_aspect_names[ASPECT_COUNT] = {"4:3", "16:9", "stretch", "wide", "pixels"};
const char* const k_aa_names[AA_COUNT] = {"off", "fxaa", "msaa2x", "msaa4x", "msaa8x", "ssaa2x", "ssaa4x", "ssaa8x"};
const char* const k_tex_filter_names[TEX_COUNT] = {"off", "bilinear", "xbr", "ai"};

// key_<action> = up to two key names, comma-separated, or none; a value with no known key keeps the default
static void parse_keys(const std::string& v, int (&out)[BIND_KEYS]) {
    if (v == "none" || v.empty()) {
        for (int& k : out) k = -1;
        return;
    }
    int got[BIND_KEYS], n = 0;
    size_t a = 0;
    while (a <= v.size() && n < BIND_KEYS) {
        size_t b = v.find(',', a);
        if (b == std::string::npos) b = v.size();
        const int k = key_by_name(trim(v.substr(a, b - a)).c_str());
        if (k >= 0 && (n == 0 || got[0] != k)) got[n++] = k;
        a = b + 1;
    }
    if (!n) return;
    for (int i = 0; i < BIND_KEYS; i++) out[i] = i < n ? got[i] : -1;
}

// the ini's format: an older ini gets a changed default once when it is read (2: smooth_sound on)
static const int INI_VERSION = 4;

void settings_load(const std::string& path) {
    std::ifstream f(path);
    std::string line;
    std::map<std::string, std::string> kv;
    for (bool first = true; std::getline(f, line); first = false) {
        if (first && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3); // a UTF-8 BOM (some editors write one)
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    Settings& s = g_settings;
    auto I = [&](const char* k, int& v) { if (kv.count(k)) v = atoi(kv[k].c_str()); };
    auto B = [&](const char* k, bool& v) { if (kv.count(k)) v = kv[k] == "1" || kv[k] == "true" || kv[k] == "yes"; };
    if (kv.count("disc")) s.disc = kv["disc"];
    if (kv.count("renderer")) s.renderer = kv["renderer"] == "software" ? 0 : 1;
    if (kv.count("resolution_scale")) s.scale = kv["resolution_scale"] == "screen" ? SCALE_SCREEN : std::clamp(atoi(kv["resolution_scale"].c_str()), 1, 8);
    I("window_width", s.window_w);
    I("window_height", s.window_h);
    if (kv.count("display")) {
        const std::string& v = kv["display"];
        s.display = v == "borderless" ? DISPLAY_BORDERLESS : v == "fullscreen" ? DISPLAY_FULLSCREEN : DISPLAY_WINDOW;
    } else if (kv.count("fullscreen")) { // ini from before the display setting
        bool fs = false;
        B("fullscreen", fs);
        s.display = fs ? DISPLAY_BORDERLESS : DISPLAY_WINDOW;
    }
    if (kv.count("fullscreen_resolution")) { // "desktop" or WIDTHxHEIGHT
        int w = 0, h = 0;
        bool ok = sscanf(kv["fullscreen_resolution"].c_str(), "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240 && w <= 16384 && h <= 16384;
        s.fullscreen_w = ok ? w : 0;
        s.fullscreen_h = ok ? h : 0;
    }
    B("vsync", s.vsync);
    B("show_fps", s.show_fps);
    B("show_ping", s.show_ping);
    if (kv.count("frame_rate")) {
        const std::string& v = kv["frame_rate"];
        int n = atoi(v.c_str());
        s.frame_rate = v == "monitor" ? FRAME_RATE_MONITOR : n >= 60 ? std::min(n, 500) : 0; // "original" -> 0
    }
    B("frame_rate_low_latency", s.frame_low_latency);
    if (kv.count("anti_aliasing"))
        for (int i = 0; i < AA_COUNT; i++) if (kv["anti_aliasing"] == k_aa_names[i]) s.anti_aliasing = i;
    B("widescreen_hack", s.widescreen);
    B("widescreen_2d", s.widescreen_2d);
    I("hud_scale", s.hud_scale);
    if (kv.count("hud_style")) s.hud_style = kv["hud_style"] == "modern" ? 1 : 0;
    B("hud_asked", s.hud_asked);
    B("pgxp", s.pgxp);
    if (kv.count("aspect"))
        for (int i = 0; i < ASPECT_COUNT; i++) if (kv["aspect"] == k_aspect_names[i]) s.aspect = i;
    B("smooth_output", s.bilinear);
    if (kv.count("texture_filtering")) { // also the true/false of older versions
        const std::string& v = kv["texture_filtering"];
        s.texture_filter = v == "ai" ? TEX_AI : v == "xbr" ? TEX_XBR : v == "bilinear" || v == "true" || v == "1" || v == "yes" ? TEX_BILINEAR : TEX_NEAREST;
    }
    B("hd_text", s.hd_text);
    if (kv.count("font")) s.font = kv["font"] == "pixel" ? 1 : 0;
    if (kv.count("fmv_filter")) { // off or sharp; anything else keeps the default
        if (kv["fmv_filter"] == "off") s.fmv_sharp = false;
        else if (kv["fmv_filter"] == "sharp") s.fmv_sharp = true;
    }
    I("xbr_cache_mb", s.xbr_cache_mb);
    I("ai_disk_cache_mb", s.ai_disk_cache_mb);
    B("ai_disk_cache_clear", s.ai_disk_cache_clear);
    B("true_color", s.true_color);
    if (kv.count("cpu_cycles_per_instruction")) s.cpu_cpi = atof(kv["cpu_cycles_per_instruction"].c_str());
    I("volume", s.volume);
    I("music_volume", s.music_volume);
    I("effects_volume", s.effects_volume);
    B("smooth_sound", s.smooth_sound);
    int ini_version = 1; // no ini_version: from before 2
    I("ini_version", ini_version);
    if (ini_version < 2) s.smooth_sound = true; // on for everyone once; the launcher has no row for it
    // 3: the picture cache has no limit by default; an ini that holds the old default gets the new one once
    if (ini_version < 3 && s.ai_disk_cache_mb == 256) s.ai_disk_cache_mb = -1;
    // 4: the CPU is twice as fast by default (less slowdown); the 2 every older version wrote gets it once
    if (ini_version < 4 && s.cpu_cpi == 2.0) s.cpu_cpi = 1.0;
    B("multitap", s.multitap);
    B("vibration", s.vibration);
    B("analog_stick", s.analog_stick);
    B("skip_intro", s.skip_intro);
    if (kv.count("language")) { // anything else keeps the default
        const std::string& v = kv["language"];
        if (v == "english") s.language = 0;
        else if (v == "italian") s.language = 1;
        else if (v == "spanish") s.language = 2;
        else if (v == "ask") s.language = -1;
    }
    B("fast_loading", s.fast_loading);
    B("check_updates", s.check_updates);
    if (kv.count("update_skip")) s.update_skip = kv["update_skip"];
    B("discord_presence", s.discord);
    if (kv.count("button_icons")) {
        const std::string& v = kv["button_icons"];
        s.button_icons = v == "playstation" ? 1 : v == "xbox" ? 2 : v == "keyboard" ? 3 : 0;
    }
    if (kv.count("online_address")) s.online_address = kv["online_address"];
    I("online_port", s.online_port);
    if (kv.count("nickname")) s.nickname = settings_nickname(kv["nickname"]);
    if (kv.count("online_radar")) { const std::string& v = kv["online_radar"]; s.online_radar = v == "off" ? 0 : v == "all" ? 2 : 1; }
    B("online_stats", s.online_stats);
    B("online_referee", s.online_referee);
    if (kv.count("match_server")) s.match_server = kv["match_server"];
    I("log_level", s.log_level);
    for (int a = 0; a < BA_COUNT; a++) {
        const std::string n = bind_action(a).ini;
        if (kv.count("key_" + n)) parse_keys(kv["key_" + n], s.bind.key[a]);
        if (kv.count("pad_" + n)) {
            const std::string& v = kv["pad_" + n];
            if (v == "none") s.bind.pad[a] = -1;
            for (int p = 0; p < PI_COUNT; p++) if (v == pad_info(p).ini) s.bind.pad[a] = p;
        }
    }
    s.window_w = std::clamp(s.window_w, 320, 16384);
    s.window_h = std::clamp(s.window_h, 240, 16384);
    s.volume = std::clamp(s.volume, 0, 200);
    s.music_volume = std::clamp(s.music_volume, 0, 100);
    s.effects_volume = std::clamp(s.effects_volume, 0, 100);
    s.hud_scale = std::clamp(s.hud_scale, 50, 100);
    s.xbr_cache_mb = std::clamp(s.xbr_cache_mb, 0, 1024);
    s.ai_disk_cache_mb = std::clamp(s.ai_disk_cache_mb, -1, 1 << 20);   // -1: no limit
    if (!(s.cpu_cpi >= 0.25 && s.cpu_cpi <= 8.0)) s.cpu_cpi = 1.0;
    if (s.online_port < 1 || s.online_port > 65535) s.online_port = 7845;
    // a host name or IP, optionally with :port (it ends up on a command line)
    if (s.match_server.size() > 255 ||
        s.match_server.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:") != std::string::npos)
        s.match_server.clear();
}

bool settings_save(const std::string& path) {
    // write a temp file and swap it in, so a crash mid-write never leaves a broken ini
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp);
        const Settings& s = g_settings;
        auto b = [](bool v) { return v ? "true" : "false"; };
        f << "; Team Buddies native port settings (also edited by TeamBuddiesLauncher.exe)\n";
        f << "; ini_version: the format of this file (an older one gets a changed default once)\n";
        f << "ini_version = " << INI_VERSION << "\n";
        f << "disc = " << s.disc << "\n\n";
        f << "; renderer: hardware (upscaled: Direct3D 11 on Windows, Vulkan on Linux) or software (original 1x)\n";
        f << "renderer = " << (s.renderer ? "hardware" : "software") << "\n";
        f << "; internal resolution multiplier for the hardware renderer (1-8), or screen: the smallest that fills the\n";
        f << "; picture on your screen (or in the window, as it resizes); F2/F3 in game\n";
        f << "resolution_scale = " << (s.scale == SCALE_SCREEN ? std::string("screen") : std::to_string(s.scale)) << "\n";
        f << "; display: window, borderless or fullscreen (exclusive); F11 (Option+Return on macOS) switches window <-> full screen\n";
        f << "display = " << (s.display == DISPLAY_BORDERLESS ? "borderless" : s.display == DISPLAY_FULLSCREEN ? "fullscreen" : "window") << "\n";
        f << "window_width = " << s.window_w << "\nwindow_height = " << s.window_h << "\n";
        f << "; fullscreen_resolution: desktop (the screen's own) or WIDTHxHEIGHT, e.g. 1920x1080: the screen's mode while\n";
        f << "; display = fullscreen (borderless always uses the desktop's)\n";
        f << "fullscreen_resolution = " << (s.fullscreen_w > 0 ? std::to_string(s.fullscreen_w) + "x" + std::to_string(s.fullscreen_h) : std::string("desktop")) << "\n";
        f << "; vsync: waits for the monitor, so the picture never tears (always on under macOS)\n";
        f << "vsync = " << b(s.vsync) << "\n";
        f << "; FPS counter in the top-left corner: renderer, frames shown per second, frame time, memory\n";
        f << "; (Shift+F10)\n";
        f << "show_fps = " << b(s.show_fps) << "\n";
        f << "; online: the other players' ping in the top-right corner\n";
        f << "show_ping = " << b(s.show_ping) << "\n";
        f << "; frame_rate: original (gameplay runs at 30), 60, 120, 144, 165, 240... or monitor: in-between frames are\n";
        f << "; drawn up to that rate, the game keeps its speed (hardware renderer; F10 switches it off and on)\n";
        f << "frame_rate = " << (s.frame_rate == FRAME_RATE_MONITOR ? "monitor" : s.frame_rate >= 60 ? std::to_string(s.frame_rate) : "original") << "\n";
        f << "; frame_rate_low_latency: with in-between frames, each frame of the game shows up a refresh (16 ms)\n";
        f << "; sooner, and the frames between are drawn a little ahead of it, guessed from its motion\n";
        f << "frame_rate_low_latency = " << b(s.frame_low_latency) << "\n";
        f << "; anti_aliasing (hardware renderer, F1): off, fxaa, msaa2x/4x/8x (polygon edges), ssaa2x/4x/8x (edges and textures)\n";
        f << "anti_aliasing = " << k_aa_names[std::clamp(s.anti_aliasing, 0, AA_COUNT - 1)] << "\n";
        f << "; aspect: 4:3, 16:9, wide (fills the window's shape), stretch or pixels (whole-number scaling) (F6)\n";
        f << "aspect = " << k_aspect_names[std::clamp(s.aspect, 0, ASPECT_COUNT - 1)] << "\n";
        f << "; widen the 3D view for wide screens (F4)\n";
        f << "widescreen_hack = " << b(s.widescreen) << "\n";
        f << "; with the widescreen hack: menus, loading screens and movies at 4:3, the HUD at its proper width\n";
        f << "; near the screen's edges (hardware renderer)\n";
        f << "widescreen_2d = " << b(s.widescreen_2d) << "\n";
        f << "; hud_scale: the battle HUD's size in percent (50-100), each piece towards its own corner (hardware\n";
        f << "; renderer, with widescreen_2d)\n";
        f << "hud_scale = " << s.hud_scale << "\n";
        f << "; hud_style: modern (health and ammo bottom left, crisp pixel art) or original (the game's own HUD)\n";
        f << "hud_style = " << (s.hud_style ? "modern" : "original") << "\n";
        f << "; true once the launcher has asked whether to turn the modern HUD on (false: it asks at its next start)\n";
        f << "hud_asked = " << b(s.hud_asked) << "\n";
        f << "; steadier 3D models: vertices placed between pixels, textures drawn with perspective (hardware renderer)\n";
        f << "pgxp = " << b(s.pgxp) << "\n";
        f << "; bilinear filtering of the final image (F5)\n";
        f << "smooth_output = " << b(s.bilinear) << "\n";
        f << "; texture_filtering (F7): off (the original's sharp texels), bilinear (blended; small sprites such as\n";
        f << "; text stay sharp), xbr (pixel art redrawn with smooth edges at any size) or ai (xbr, and menus,\n";
        f << "; pictures and sprites redrawn by a small neural network on the CPU; xbr until each one is ready)\n";
        f << "texture_filtering = " << k_tex_filter_names[std::clamp(s.texture_filter, 0, TEX_COUNT - 1)] << "\n";
        f << "; MB of video memory for textures xbr (or ai) has redrawn, kept instead of redrawn every frame\n";
        f << "; (hardware renderer); 0 = off (ai then works as xbr)\n";
        f << "xbr_cache_mb = " << s.xbr_cache_mb << "\n";
        f << "; MB of disk for pictures ai has redrawn (folder aicache next to this file), shown at once in later\n";
        f << "; sessions; -1 = no limit (it stops growing when the disk has under 1 GB free), 0 = off\n";
        f << "ai_disk_cache_mb = " << s.ai_disk_cache_mb << "\n";
        f << "; true: the game empties aicache once when it starts, then sets this back to false\n";
        f << "ai_disk_cache_clear = " << b(s.ai_disk_cache_clear) << "\n";
        f << "; draw the game's letters from smooth high-resolution reconstructions (hardware renderer)\n";
        f << "hd_text = " << b(s.hd_text) << "\n";
        f << "; font (with hd_text): game (the game's own letters) or pixel (Pixel Operator Bold, pixel art)\n";
        f << "font = " << (s.font ? "pixel" : "game") << "\n";
        f << "; movies (hardware renderer): sharp (block edges smoothed, scaled to the screen with sharp edges) or\n";
        f << "; off (as the original: scaled as they are)\n";
        f << "fmv_filter = " << (s.fmv_sharp ? "sharp" : "off") << "\n";
        f << "; render without the PS1's 15-bit dithering\n";
        f << "true_color = " << b(s.true_color) << "\n";
        f << "; emulated CPU speed: 1.0 = default (less slowdown), 2.0 = the original, lower = faster CPU\n";
        f << "cpu_cycles_per_instruction = " << s.cpu_cpi << "\n";
        f << "; volume in percent, 0-200: above 100 is louder than the original\n";
        f << "volume = " << s.volume << "\n";
        f << "; online: the music and the sound effects, in percent of volume, 0-100 (also in the battle's menu)\n";
        f << "music_volume = " << s.music_volume << "\n";
        f << "effects_volume = " << s.effects_volume << "\n";
        f << "; smoother sound: cubic interpolation of the game's samples (what you hear only; the game runs the same)\n";
        f << "smooth_sound = " << b(s.smooth_sound) << "\n";
        f << "; emulate a multitap on port 1 for 4 players\n";
        f << "multitap = " << b(s.multitap) << "\n";
        f << "; controller rumble\n";
        f << "vibration = " << b(s.vibration) << "\n";
        f << "; the controller's left stick steers in any direction (off: like the d-pad, 8 directions)\n";
        f << "analog_stick = " << b(s.analog_stick) << "\n";
        f << "; open at the main menu: the logos and intro movies at start are not shown\n";
        f << "skip_intro = " << b(s.skip_intro) << "\n";
        f << "; the European disc's language: english, italian or spanish (its language screen is not shown), or ask\n";
        f << "language = " << (s.language == 1 ? "italian" : s.language == 2 ? "spanish" : s.language < 0 ? "ask" : "english") << "\n";
        f << "; loading screens go by as fast as the PC can run the game (it still reads the whole disc file)\n";
        f << "fast_loading = " << b(s.fast_loading) << "\n";
        f << "; the launcher looks for a newer release on GitHub when it opens\n";
        f << "check_updates = " << b(s.check_updates) << "\n";
        f << "; a version the launcher's update pop-up was told to skip (a newer one asks again)\n";
        f << "update_skip = " << s.update_skip << "\n";
        f << "; Discord Rich Presence: what you're playing shows on your Discord profile (needs the Discord app)\n";
        f << "discord_presence = " << b(s.discord) << "\n";
        f << "; button prompts: auto (follow the device in use), playstation, xbox or keyboard\n";
        f << "button_icons = " << (s.button_icons == 1 ? "playstation" : s.button_icons == 2 ? "xbox" : s.button_icons == 3 ? "keyboard" : "auto") << "\n";
        f << "; online play (F9): last address joined and the UDP port\n";
        f << "online_address = " << s.online_address << "\n";
        f << "online_port = " << s.online_port << "\n";
        f << "; online play: the name the other players see (up to 15 letters, digits or signs; empty = Player N)\n";
        f << "nickname = " << s.nickname << "\n";
        f << "; a room you host: the radar (bases: the map and every base, not the others' units; all: everything; off:\n";
        f << "; none) and whether the player list shows the others' health and buddies\n";
        f << "online_radar = " << (s.online_radar == 0 ? "off" : s.online_radar == 2 ? "all" : "bases") << "\n";
        f << "online_stats = " << b(s.online_stats) << "\n";
        f << "; a room you host through the match server: the server decides every frame's inputs (off: the players'\n";
        f << "; games agree among themselves; on: every frame waits for the server, players far from it are dropped)\n";
        f << "online_referee = " << b(s.online_referee) << "\n";
        f << "; matchmaking server for Quick Match and room codes (host name or IP, optionally :port)\n";
        f << "match_server = " << s.match_server << "\n";
        f << "log_level = " << s.log_level << "\n\n";
        f << "; buttons (the launcher's Buttons tab): key_* = up to two keys, comma-separated (A-Z, 0-9, Up, Down, Left,\n";
        f << "; Right, Enter, Space, Escape, Backspace, Tab, Left Shift, Right Ctrl, Num 0, Comma, Page Up..., the mouse:\n";
        f << "; Mouse Left, Mouse Right, Mouse Middle, Mouse 4, Mouse 5, Wheel, Wheel Up, Wheel Down) or none; pad_* = the\n";
        f << "; controller button: south, east, west, north, back, start, left_shoulder, right_shoulder, left_trigger,\n";
        f << "; right_trigger, left_stick, right_stick, dpad_up, dpad_down, dpad_left, dpad_right or none\n";
        for (int a = 0; a < BA_COUNT; a++) {
            std::string k;
            for (int i = 0; i < BIND_KEYS; i++)
                if (s.bind.key[a][i] >= 0 && s.bind.key[a][i] < KEY_COUNT) k += (k.empty() ? "" : ", ") + std::string(key_info(s.bind.key[a][i]).name);
            const int p = s.bind.pad[a];
            f << "key_" << bind_action(a).ini << " = " << (k.empty() ? "none" : k) << "\n";
            f << "pad_" << bind_action(a).ini << " = " << (p >= 0 && p < PI_COUNT ? pad_info(p).ini : "none") << "\n";
        }
        f.flush();
        if (!f) { f.close(); file_delete(tmp); return false; }
    }
    return file_move(tmp, path, MOVE_DURABLE);
}

// ---------------------------------------------------------------- the picture inside the window
void fit_picture(const Settings& s, int ww, int wh, int native_h, bool online, double& vw, double& vh) {
    vw = ww;
    vh = wh;
    const double base = s.widescreen ? 16.0 / 9.0 : 4.0 / 3.0;
    double a = base;
    switch (s.aspect) {
    case ASPECT_STRETCH: return;
    case ASPECT_WIDE: if (!online) return; a = 16.0 / 9.0; break; // online the 3D view is fixed at 16:9
    case ASPECT_16_9: a = 16.0 / 9.0; break;
    case ASPECT_PIXELS: {
        // whole-number multiples of the game's own lines: every source pixel the same size
        double bh = native_h > 0 ? native_h : 240, bw = bh * base;
        int k = (int)std::min(ww / bw, wh / bh);
        if (k >= 1) { vw = bw * k; vh = bh * k; return; }
        break;
    }
    }
    if (vw / vh > a) vw = vh * a;
    else vh = vw / a;
}

int screen_scale(const Settings& s, int ww, int wh, bool online) {
    double vw, vh;
    fit_picture(s, ww, wh, 240, online, vw, vh);
    // a little slack: a picture exactly 960 lines tall stays at 4x
    return std::clamp((int)std::ceil(std::max(vw / 320, vh / 240) - 0.01), 1, 8);
}
