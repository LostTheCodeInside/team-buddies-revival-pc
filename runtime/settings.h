// settings.h - teambuddies.ini, shared by the game and the launcher (no other runtime dependencies).
#pragma once
#include "keys.h"
#include <string>

enum DisplayMode { DISPLAY_WINDOW = 0, DISPLAY_BORDERLESS, DISPLAY_FULLSCREEN };
enum AspectMode { ASPECT_4_3 = 0, ASPECT_16_9, ASPECT_STRETCH, ASPECT_WIDE, ASPECT_PIXELS, ASPECT_COUNT };
const int FRAME_RATE_MONITOR = -1;
const int SCALE_SCREEN = 0; // resolution_scale = screen
// anti-aliasing (hardware renderer): FXAA filters the picture; MSAA smooths polygon edges; SSAA also shades
// every sample, so textures are smoothed too
enum AntiAlias { AA_OFF = 0, AA_FXAA, AA_MSAA2, AA_MSAA4, AA_MSAA8, AA_SSAA2, AA_SSAA4, AA_SSAA8, AA_COUNT };
extern const char* const k_aa_names[AA_COUNT]; // ini values
inline int aa_samples(int m) {
    return m == AA_MSAA2 || m == AA_SSAA2 ? 2 : m == AA_MSAA4 || m == AA_SSAA4 ? 4 : m == AA_MSAA8 || m == AA_SSAA8 ? 8 : 1;
}
inline bool aa_per_sample(int m) { return m >= AA_SSAA2 && m <= AA_SSAA8; }
// texture filtering (hardware renderer): the original's nearest texels, bilinear blending, xBR, which redraws
// the pixel art's edges smooth at any size (letters, sprites, textures), or AI: xBR, and 2D art (sprites, the
// menus' pictures) redrawn at 4x by a small neural network on the CPU (ai_upscale.cpp)
enum TexFilter { TEX_NEAREST = 0, TEX_BILINEAR, TEX_XBR, TEX_AI, TEX_COUNT };
extern const char* const k_tex_filter_names[TEX_COUNT]; // ini values

// the keys and the controller button of each PlayStation button and fast-forward (key_* / pad_* in the ini)
struct Bindings {
    int key[BA_COUNT][BIND_KEYS]; // key_info() index, -1 = none
    int pad[BA_COUNT];            // PadInput, -1 = none
    Bindings() { bind_defaults(key, pad); }
};

struct Settings {
    std::string disc;          // path to the .cue (or .bin)
    int renderer = 1;          // 0 = software, 1 = hardware (Direct3D 11)
    int scale = SCALE_SCREEN;  // internal resolution multiplier for the hardware renderer (1-8), or SCALE_SCREEN:
                               // the smallest that fills the picture on screen (sharp HUD at any window size)
    int window_w = 1600, window_h = 900; // 16:9; a window larger than the screen opens smaller, same shape
    int display = DISPLAY_WINDOW;
    int fullscreen_w = 0, fullscreen_h = 0; // display = fullscreen: the screen's mode; 0 = the desktop's own
    bool vsync = true;
    bool show_fps = false;     // FPS counter in the window's top-left corner (Shift+F10)
    bool show_ping = true;     // online: the other players' ping in the window's top-right corner
    int frame_rate = 0;        // 0 = the game's own (30 in gameplay); 60..500 = in-between frames drawn up to that rate;
                               // FRAME_RATE_MONITOR = the monitor's refresh rate (hardware renderer)
    bool frame_low_latency = false; // with in-between frames: one vblank less behind (interp.cpp pick); ini only
    int anti_aliasing = AA_OFF;
    bool widescreen = true;    // GTE widescreen hack (16:9 out of the box; the HUD stays in the corners: widescreen_2d)
    bool widescreen_2d = true; // with it: frames without 3D at 4:3, the HUD at its proper width (gpu.cpp)
    int hud_style = 0;         // 0 = original (the game's own HUD), 1 = modern: health, ammo and timer redrawn (hud_modern.cpp)
    int hud_scale = 100;       // the HUD's size in percent (50-100), each piece shrunk towards its corner (gpu.cpp)
    bool hud_asked = false;    // the launcher has asked once whether to turn the modern HUD on (its first start)
    bool pgxp = true;          // steadier 3D: sub-pixel vertices, perspective-correct textures (gte.cpp, gpu.cpp)
    int aspect = ASPECT_16_9;  // 16:9 stretches; wide fills the window's shape; pixels = whole-number scaling
    bool bilinear = false;     // smooth output when upscaling the final image
    int texture_filter = TEX_NEAREST;
    int font = 0;              // the game's letters: 0 = its own, 1 = Pixel Operator Bold (with hd_text; hd_text.cpp)
    bool hd_text = true;       // the game's letters drawn from smooth high-resolution reconstructions (hardware renderer)
    bool fmv_sharp = true;     // fmv_filter = sharp: movies deblocked and scaled with sharp edges (hardware renderer)
    int xbr_cache_mb = 64;     // video memory for textures xBR redrew, kept instead of redrawn every frame; 0 = off
    int ai_disk_cache_mb = -1;        // disk for pictures texture_filtering = ai redrew (aicache/): MB,
                                      // -1 = no limit, 0 = off
    bool ai_disk_cache_clear = false; // true: aicache/ emptied once at start (then saved as false)
    bool true_color = true;    // skip 15-bit dithering in the hardware renderer
    double cpu_cpi = 1.0;      // emulated CPU cycles per instruction (lower = faster CPU; 2.0 = the original)
    int volume = 100;          // percent, up to 200: above 100 is louder than the original (peaks softened)
    int music_volume = 100;    // online, percent, 0-100: the music (the disc's streamed sound) under volume (battle menu)
    int effects_volume = 100;  // online, percent, 0-100: the sound effects (the sound chip's voices) under volume
    bool smooth_sound = true;  // cubic instead of linear sample interpolation, for the speakers only (spu.cpp)
    bool multitap = false;     // emulate a multitap in port 1 (4 players)
    bool vibration = true;     // controller rumble
    bool analog_stick = true;  // the pad is a DualShock in analog mode: the left stick steers in any direction
    bool skip_intro = true;    // the logos and intro movies at boot run unseen: the game opens at the main menu
    int language = 0;          // the European disc's language, by its screen's order: 0 English, 1 Italian, 2 Spanish;
                               // -1 = that screen asks at every start
    bool fast_loading = true;  // while the game reads the disc it runs unpaced (the loading screens go by quickly)
    bool check_updates = true; // the launcher looks for a newer release on GitHub when it opens
    std::string update_skip;   // a release's tag the launcher's update pop-up was told to skip ("v0.3.0")
    bool discord = true;       // Discord Rich Presence: what you're playing shows on your Discord profile
    int log_level = 1;
    int button_icons = 0;      // 0 = follow the input device, 1 = PlayStation, 2 = Xbox, 3 = keyboard
    std::string online_address;  // last host joined (F9 dialog)
    int online_port = 7845;
    // the name the other players of an online session see (the HUD's player list); empty = "Player N". Up to
    // NICKNAME_MAX printable ASCII characters (settings_nickname cleans it)
    std::string nickname;
    // the rules of a room this machine hosts (netplay.cpp MatchRules, picked in the launcher's waiting room): the radar
    // (0 = none, 1 = the map and every team's base without the other players' units, 2 = everything) and whether the
    // player list shows the other players' health and buddies
    int online_radar = 1;
    bool online_stats = false;
    // a room this machine hosts through the match server: the server decides every frame's inputs (the input referee).
    // On by default, as before this setting; off: no frame waits for the server, for players far from it (about 300 ms
    // away they are dropped)
    bool online_referee = true;
    // matchmaking server for Quick Match and room codes (host[:port], port 7847 by default; empty = none):
    // the project's public tbmatch (server/)
    std::string match_server = "185.128.227.91";
    Bindings bind;
};
extern Settings g_settings;
const int NICKNAME_MAX = 15;
// a nickname as the settings and the online session keep it: printable ASCII (space to ~), spaces at either end
// and doubled inside dropped, at most NICKNAME_MAX characters
std::string settings_nickname(const std::string& in);
// The vsync in effect. macOS shows every window at the monitor's rate and MoltenVK has no mailbox: without vsync
// a present only runs out of drawables and stalls for a refresh or two (stutter), so there it is always on.
inline bool settings_vsync(const Settings& s) {
#ifdef __APPLE__
    (void)s;
    return true;
#else
    return s.vsync;
#endif
}
// unknown keys are ignored, missing keys keep their defaults, out-of-range values are clamped
void settings_load(const std::string& path);
bool settings_save(const std::string& path); // atomic: temp file + rename
// size of the picture inside a ww x wh window for the aspect settings; native_h = the game's own line count;
// online: "wide" stays 16:9 (the 3D view is fixed there)
void fit_picture(const Settings& s, int ww, int wh, int native_h, bool online, double& vw, double& vh);
// resolution_scale = screen: the smallest multiple of the original 320 x 240 that covers the picture in a ww x wh
// window (1920 x 1080 at 4:3: 1440 x 1080 -> 5x), 8x at most
int screen_scale(const Settings& s, int ww, int wh, bool online);
