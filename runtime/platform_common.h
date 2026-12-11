// platform_common.h - what the two platform layers (Win32: platform.cpp, SDL3: sdl/platform_sdl.cpp) share.
// The shared part is platform_common.cpp: logging, screenshots, the picture's aspect, frame pacing, input
// (keyboard map, controllers, scripted test input) and the hotkeys.
#pragma once
#include "psx.h"

// ---------------------------------------------------------------- provided by each platform layer
long long plat_ticks();               // monotonic clock
long long plat_tick_hz();
void plat_sleep_ms(int ms);           // about ms (with a 1 ms timer resolution)
void plat_sleep_us(long long us);     // about us, as precise as the OS's timer allows (Windows: a high-resolution timer)
int plat_sleep_slack_us();            // how late plat_sleep_us may wake: the frame waits spin only for that last part
void plat_yield();                    // a spin-wait hint
void plat_debug_out(const char* s);   // to an attached debugger, if any
void plat_error_box(const char* s);   // a message box (never in hidden test runs)
[[noreturn]] void plat_exit(int code);
bool plat_focused();                  // the game window has the keyboard
bool plat_key(int k);                 // key k (key_info(), keys.h) held right now; a mouse button only over the picture
bool plat_mouse(int& x, int& y, bool& left); // the pointer over the focused window, in its pixels (the overlays'), and
                                      // the primary button; false when it is elsewhere
u16 bind_bit(int a);                  // the pad button of BindAction a (0 for fast-forward)
bool bind_key_held(int a);            // one of BindAction a's keys is held
extern bool g_pad_fast;               // a controller holds the fast-forward button (gamepad_poll)

// ---------------------------------------------------------------- shared (platform_common.cpp)
bool hidden_run();                    // TB_HIDDEN: no window, sound or message boxes (test harness)
void hotkey(int f, bool shift = false); // F1..F12 pressed (f = 1..12), with Shift held or not
void platform_mouse_wheel(int notches); // the wheel turned: > 0 up (away from the player), < 0 down
void poll_input();                    // keyboard, controllers and scripted input -> g_pads, at every pump
void platform_request_quit();
bool platform_quit_requested();
void platform_quit_if_requested();    // after a pump: saves and exits once the window was closed (or TB_FRAMES)
bool platform_fast();                 // fast-forward (Tab) or a turbo test run: no pacing
bool platform_audio_take(int queued, int most); // may a block of sound be queued to the device
// the sound output (both platforms): blocks of AUDIO_CHUNK frames, the device's queue held near AUDIO_TARGET
const int AUDIO_CHUNK = 256, AUDIO_TARGET = 7 * AUDIO_CHUNK, AUDIO_MOST = 3 * AUDIO_TARGET; // 6, 41, 122 ms
struct AudioStep { bool take; int silence; double ratio; }; // queue the block? silence first (frames); speed
AudioStep platform_audio_step(int queued); // once per block; queued = frames waiting at the device
bool shot_due();                      // a screenshot of the frame being presented is wanted (F12, TB_SHOT_*)
void shot_save(const u8* rgba, int w, int h, int pitch); // RGBA rows, to screenshots/ (or TB_SHOT_DIR)
void picture_size(int ww, int wh, int native_h, double& vw, double& vh); // size inside the window (aspect)
void update_widescreen_factor(int ww, int wh);
void update_screen_scale(int ww, int wh);     // resolution_scale = screen: every frame, with the window's size
void write_png(const std::string& path, const u8* rgba, int w, int h, int pitch);
extern int g_sync_interval;           // refreshes per present with vsync, chosen by the pacing
extern int g_sync_interval_max;       // what the swapchain can do (DXGI 4, SDL GPU 1)
extern long long g_present_wait;      // ticks the last present call took (it waits while the frame before is queued)
extern long long g_present_block;     // all the time the last present waited for the screen (0: the platform does not say)
extern long long g_present_waited;    // the same, summed (platform_idle_us reads and clears it)
// the FPS counter (fps_counter.cpp, show_fps): the presenters count every frame they show and draw its chip
struct FpsOverlay { const u32* rgba = nullptr; int x = 0, y = 0, w = 0, h = 0; unsigned version = 0; }; // premultiplied RGBA, 1:1
void fps_frame_presented();
const FpsOverlay* fps_overlay(int window_h); // nullptr while the counter is off
const FpsOverlay* ping_overlay(int window_w, int window_h); // the ping chip (show_ping): nullptr outside a session
int hud_modern_overlays(int ww, int wh, const FpsOverlay** out); // hud_style = modern: up to 4 (hud_modern.cpp)
int nametag_overlays(int ww, int wh, const FpsOverlay** out); // online: the nicknames over the buddies, up to 6
const FpsOverlay* hud_modern_menu_button(int ww, int wh, bool hot); // the battle's MENU button, above health and ammo
bool hud_modern_panel(); // the modern HUD's player list is shown (online): the ping chip is not
const char* present_backend();               // what draws the window, for the FPS counter: "DX11", "VULKAN"
int present_gpu_us();                        // the GPU's time for the last frames, microseconds; -1: cannot say
int present_vram_mb();                       // video memory this process uses, MB; -1: cannot say

// --- notice.cpp: short messages over the picture (a chip at the top of the window, a few seconds) ---
// The text before the first '\n' is the message, the rest its explanation. Any thread.
void notice_show(const char* text, int seconds = 6);
// one chip that changes in place (a wait's countdown), text as in notice_show: shown while it is set again (it goes
// by itself 2 s after the last time); nullptr or "" takes it away (it fades out)
void notice_status(const char* text);
const FpsOverlay* notice_overlay(int window_w, int window_h); // nullptr while there is none

// --- online_pause.cpp: the battle's pause menu (START or the menu button over the picture, keys, pad or mouse) ---
// Online and in the launcher's battle against the computer it is this player's alone and the battle goes on; in the
// other battles the game waits while it is open.
void online_pause_input();                                       // every frame, before netplay_sync: the local pad
const FpsOverlay* online_pause_overlay(int window_w, int window_h); // the menu, or the menu button; nullptr: neither
bool online_pause_open();                                        // the menu is open
bool hud_mouse(int& x, int& y, bool& left);                      // plat_mouse, or the test harness's TB_MOUSE
bool menu_button_under(int x, int y);                            // the MENU button is under window pixel x, y

// --- build_hud.cpp: the build boxes at the top right of the battle's HUD (the L2 build instructions, by mouse) ---
void build_hud_input();                                          // every frame, after online_pause_input: the local pad
void build_hud_apply();                                          // every frame, after netplay_sync: the commands in it
const FpsOverlay* build_hud_overlay(int window_w, int window_h); // nullptr: not shown
bool build_hud_under(int x, int y);                              // a build box (or the open row) is under x, y
// what hud_modern_build_box draws: the item's row (-1 not known; 0 NONE, then the chain's items), free build on, the
// row of pictures open, the part under the pointer (-1 none, 0 the item box, 1 the globe box, 2 + i the row's item i)
struct BuildBoxView {
    int row = -1, hot = -1;
    bool auto_on = false, list = false;
    bool operator==(const BuildBoxView& o) const { return row == o.row && hot == o.hot && auto_on == o.auto_on && list == o.list; }
};
const int BUILD_ROWS = 7;
// the game's pictures as read from VRAM (premultiplied RGBA, w x h texels; empty: not found): 0 the crate's face,
// 1-6 the items of rows 1-6, 7 the free build globe
struct BuildIcon { int w = 0, h = 0; std::vector<u32> px; };
const int BUILD_ICONS = 8;
struct BuildIcons { BuildIcon icon[BUILD_ICONS]; unsigned version = 0; };
struct BuildBoxRects { int x[2 + BUILD_ROWS], y[2 + BUILD_ROWS], w[2 + BUILD_ROWS], h[2 + BUILD_ROWS]; int n = 0; }; // window pixels
// hud_modern.cpp: the boxes ending at anchor[0] (x), centred on anchor[1]..anchor[2] (y), fractions of the picture
const FpsOverlay* hud_modern_build_box(int ww, int wh, const BuildBoxView& v, const BuildIcons& icons, const float anchor[3],
                                       BuildBoxRects& r);
int platform_input_frame();           // frames counted by the scripted test input (TB_INPUT)
