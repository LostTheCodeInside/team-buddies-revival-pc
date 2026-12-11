// platform_sdl.cpp - SDL3 platform layer (Linux; it builds on Windows too, for testing): window, keyboard
// (controllers: gamepad.cpp), audio, presentation through the SDL GPU API (sdl_present.cpp), crash and hang
// reports. What it shares with the Win32 layer is in platform_common.cpp.
#include "../platform_common.h"
#include "../rec.h"
#include "../files.h"
#include "sdl_platform.h"
#include "app_icon.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <thread>
#if defined(__linux__) || defined(__APPLE__)
#include <csignal>
#include <execinfo.h>
#include <pthread.h>
#include <fcntl.h>
#endif
#ifdef __APPLE__
#include <mach/mach.h>
#endif

void gamepad_event(const SDL_Event& e); // gamepad.cpp
extern bool g_gamepad_events_external;

// ---------------------------------------------------------------- window
static SDL_Window* s_window;
static bool s_fullscreen;
static bool s_focus = true;
static SDL_Scancode s_scan[KEY_COUNT]; // keys.h's keys, where the keyboard layout has them

SDL_Window* sdl_window() { return s_window; }
void* platform_hwnd() { return s_window; }

static void map_keys() {
    for (int i = 0; i < KEY_COUNT; i++) s_scan[i] = SDL_GetScancodeFromKey((SDL_Keycode)key_info(i).sdl, nullptr);
}

// ---------------------------------------------------------------- hooks for platform_common.cpp
long long plat_ticks() { return (long long)SDL_GetPerformanceCounter(); }
long long plat_tick_hz() { return (long long)SDL_GetPerformanceFrequency(); }
void plat_sleep_ms(int ms) { SDL_Delay((Uint32)ms); }
void plat_sleep_us(long long us) { SDL_DelayNS(us > 0 ? (Uint64)us * 1000 : 0); }
int plat_sleep_slack_us() { return 250; } // nanosleep / mach_wait_until: usually well under 0.1 ms late
void plat_yield() { SDL_CPUPauseInstruction(); }
void plat_debug_out(const char*) {}
void plat_error_box(const char* s) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Team Buddies", s, s_window); }
void plat_exit(int code) {
    fflush(stdout);
    _Exit(code); // no static destructors: the audio and watchdog threads are still running
}
bool plat_focused() { return s_window && s_focus; }
bool plat_key(int k) {
    if (const int m = key_mouse(k)) // a button: only while the pointer is over the game's window
        return m <= 5 && s_window && SDL_GetMouseFocus() == s_window && (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_MASK(m));
    const bool* st = SDL_GetKeyboardState(nullptr);
    return st && k >= 0 && k < KEY_COUNT && s_scan[k] != SDL_SCANCODE_UNKNOWN && st[s_scan[k]];
}

bool plat_mouse(int& x, int& y, bool& left) {
    if (!s_window || !s_focus || SDL_GetMouseFocus() != s_window) return false;
    float fx = 0, fy = 0;
    const SDL_MouseButtonFlags b = SDL_GetMouseState(&fx, &fy); // in the window's points
    const float d = SDL_GetWindowPixelDensity(s_window);
    x = (int)(fx * d);
    y = (int)(fy * d);
    left = (b & SDL_BUTTON_LMASK) != 0;
    return true;
}

static int s_full_mode = DISPLAY_BORDERLESS; // what F11 switches to: borderless or exclusive (the ini's choice)

static void set_fullscreen(bool on) {
    if (!s_window || on == s_fullscreen) return;
    s_fullscreen = on;
    // exclusive: fullscreen_resolution (at the desktop's refresh rate or the closest) or the desktop's own mode,
    // set explicitly; borderless: no mode (Wayland only has that one)
    const SDL_DisplayMode* m = nullptr;
    SDL_DisplayMode chosen;
    if (on && s_full_mode == DISPLAY_FULLSCREEN) {
        const SDL_DisplayID d = SDL_GetDisplayForWindow(s_window);
        m = SDL_GetDesktopDisplayMode(d);
        const int w = g_settings.fullscreen_w, h = g_settings.fullscreen_h;
        if (w > 0 && h > 0) {
            if (SDL_GetClosestFullscreenDisplayMode(d, w, h, m ? m->refresh_rate : 0.0f, false, &chosen) && chosen.w == w && chosen.h == h) {
                m = &chosen;
                plog("display: fullscreen %dx%d at %.2f Hz\n", w, h, chosen.refresh_rate);
            } else plog("display: the monitor has no %dx%d mode, fullscreen keeps the desktop's\n", w, h);
        }
    }
    SDL_SetWindowFullscreenMode(s_window, m);
    SDL_SetWindowFullscreen(s_window, on);
}

void platform_toggle_fullscreen() {
    set_fullscreen(!s_fullscreen);
    g_settings.display = s_fullscreen ? s_full_mode : DISPLAY_WINDOW;
}

void platform_get_window_size(int& w, int& h) {
    w = h = 0;
    if (s_window) SDL_GetWindowSizeInPixels(s_window, &w, &h);
    else { w = g_settings.window_w; h = g_settings.window_h; } // hidden runs draw at the window size from the ini
}

void platform_set_title(const char* text) { if (s_window) SDL_SetWindowTitle(s_window, text); }

// refresh rate of the display the window is on (checked at most once a second)
static double s_hz_exact = 0; // 0: the screen does not say
int platform_refresh_hz() {
    static int hz = 60;
    static Uint64 last = 0;
    Uint64 now = SDL_GetTicks();
    if (last && now - last < 1000) return hz;
    last = now;
    SDL_DisplayID d = s_window ? SDL_GetDisplayForWindow(s_window) : SDL_GetPrimaryDisplay();
    if (const SDL_DisplayMode* m = d ? SDL_GetCurrentDisplayMode(d) : nullptr)
        if (m->refresh_rate > 1) {
            hz = (int)std::lround(m->refresh_rate);
            s_hz_exact = m->refresh_rate_denominator > 0 ? (double)m->refresh_rate_numerator / m->refresh_rate_denominator : (double)m->refresh_rate;
        }
    return hz;
}

// the same, not rounded; 0 when the game has no window on a screen (hidden test runs)
double platform_refresh_exact() {
    if (!s_window || hidden_run()) return 0;
    platform_refresh_hz();
    return s_hz_exact;
}

// the clipboard's text, for pasting a room code or an address (online_menu.cpp); "" when there is none
std::string platform_clipboard_text() {
    std::string out;
    if (char* t = SDL_GetClipboardText()) {
        for (const char* p = t; *p && out.size() < 256; p++) out += *p;
        SDL_free(t);
    }
    return out;
}

// ---------------------------------------------------------------- events
static void handle_event(const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: platform_request_quit(); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: s_focus = true; break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: s_focus = false; break;
    // full screen entered or left some other way (the title bar's button on macOS, a window manager's key)
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: // also when the system switched it (macOS: the green button, the menu)
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        s_fullscreen = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
        g_settings.display = s_fullscreen ? s_full_mode : DISPLAY_WINDOW; // saved at exit, like the game's own switch
        break;
    case SDL_EVENT_KEYMAP_CHANGED: map_keys(); break;
    case SDL_EVENT_MOUSE_WHEEL: { // whole notches; a touchpad's small steps add up to them
        static float acc = 0;
        acc += e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
        const int n = (int)acc;
        acc -= (float)n;
        platform_mouse_wheel(n);
        break;
    }
    case SDL_EVENT_TEXT_INPUT: // the host address (online_menu.cpp); the letters themselves
        for (const char* p = e.text.text; p && *p; p++)
            if ((u8)*p >= 32 && (u8)*p < 128) online_menu_char((u8)*p, false);
        break;
    case SDL_EVENT_KEY_DOWN:
        if (online_menu_typing()) { // and the keys that edit it
            if (e.key.key == SDLK_BACKSPACE) online_menu_char(8, e.key.repeat);
            else if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) { if (!(e.key.mod & SDL_KMOD_ALT)) online_menu_char(13, e.key.repeat); }
            else if (e.key.key == SDLK_ESCAPE) online_menu_char(27, e.key.repeat);
            else if (e.key.key == SDLK_V && (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)))
                online_menu_char(22, e.key.repeat); // paste
        }
        if (e.key.repeat) break;
        if (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)) { platform_toggle_fullscreen(); break; }
        if (e.key.key >= SDLK_F1 && e.key.key <= SDLK_F12) hotkey((int)(e.key.key - SDLK_F1) + 1, (e.key.mod & SDL_KMOD_SHIFT) != 0);
        break;
    default: gamepad_event(e); break;
    }
}

bool platform_pump_messages() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) handle_event(e);
    static bool text_input = false; // SDL sends typed text only while asked to
    if (s_window && online_menu_typing() != text_input) {
        text_input = !text_input;
        if (text_input) SDL_StartTextInput(s_window);
        else SDL_StopTextInput(s_window);
    }
    return !platform_quit_requested();
}

bool platform_pump() {
    platform_pump_messages();
    poll_input();
    platform_quit_if_requested();
    return true;
}

// ---------------------------------------------------------------- presentation
// software renderer frames and the 24-bit movies; with the GPU presenter (sdl_present.cpp) they go to the
// window like the hardware renderer's, otherwise (no GPU) only screenshots are taken
static void present_image(const u32* rgba, int w, int h, int stride, bool enabled, bool movie) {
    if (!sdl_present_image(rgba, w, h, stride, enabled, movie)) {
        if (shot_due()) shot_save((const u8*)rgba, w, h, stride * 4);
        g_present_wait = 0;
    }
    platform_frame_pace();
    platform_pump();
}
void platform_present_image(const u32* rgba, int w, int h, int stride, bool enabled) { present_image(rgba, w, h, stride, enabled, false); }
void platform_present_movie(const u32* rgba, int w, int h, int stride, bool enabled) { present_image(rgba, w, h, stride, enabled, true); }

void platform_reshow(bool shot) { sdl_reshow(shot); }

void platform_show_window() {
    if (!s_window) return;
    SDL_ShowWindow(s_window);
    SDL_RaiseWindow(s_window);
    if (g_settings.display != DISPLAY_WINDOW) { // fullscreen waited for the window to show
        s_full_mode = g_settings.display;
        set_fullscreen(true);
    }
}

void platform_hide_window() {
    if (!s_window) return;
    if (g_settings.display != DISPLAY_WINDOW) set_fullscreen(false); // it comes back as it was (platform_show_window)
    SDL_HideWindow(s_window);
}

void platform_hold_frame() {
    sdl_submit(false); // the frame's drawing goes to the GPU as a present would send it
    platform_frame_pace();
    platform_pump();
}

// ---------------------------------------------------------------- audio
static SDL_AudioStream* s_audio;
static s16 s_abuf[AUDIO_CHUNK * 2];
static int s_afill;
static double s_aratio = 1.0; // the stream plays this much faster (platform_audio_step)

static bool audio_init() {
    if (hidden_run()) return false; // silent
    // the device's own buffer: 512 frames (12 ms) instead of SDL's 1024 at 44.1 kHz (the environment's
    // SDL_AUDIO_DEVICE_SAMPLE_FRAMES still wins)
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
    const SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, 44100};
    s_audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!s_audio) return false;
    s_aratio = 1.0;
    SDL_ResumeAudioStreamDevice(s_audio);
    return true;
}

// with no device, retry every ~2 s so plugging one in works (SDL follows default-device changes itself)
static void audio_recover() {
    static Uint64 next_try = 0;
    Uint64 now = SDL_GetTicks();
    if (s_audio || now < next_try || hidden_run()) return;
    next_try = now + 2000;
    if (audio_init()) plog("audio: output opened\n");
}

int platform_audio_queued() { return s_audio ? SDL_GetAudioStreamQueued(s_audio) / 4 : 0; }

int g_dbg_audio_peak;
void platform_audio_push(const s16* stereo, int frames) {
    for (int i = 0; i < frames * 2; i++) { int a = stereo[i] < 0 ? -stereo[i] : stereo[i]; if (a > g_dbg_audio_peak) g_dbg_audio_peak = a; }
    if (!s_audio) audio_recover();
    if (!s_audio) return;
    for (int i = 0; i < frames; i++) {
        s_abuf[s_afill * 2] = stereo[i * 2];
        s_abuf[s_afill * 2 + 1] = stereo[i * 2 + 1];
        if (++s_afill == AUDIO_CHUNK) {
            s_afill = 0;
            const AudioStep st = platform_audio_step(platform_audio_queued());
            if (st.ratio != s_aratio && SDL_SetAudioStreamFrequencyRatio(s_audio, (float)st.ratio)) s_aratio = st.ratio;
            if (st.silence) {
                static const s16 zero[AUDIO_TARGET * 2] = {};
                SDL_PutAudioStreamData(s_audio, zero, st.silence * 4);
            }
            if (st.take) SDL_PutAudioStreamData(s_audio, s_abuf, sizeof s_abuf);
        }
    }
}

// ---------------------------------------------------------------- crash and hang reports (debugging aids)
u32 g_watch_lo, g_watch_len;
extern u64 g_dbg_frames, g_dbg_exceptions;

int platform_private_mb() {
#ifdef __linux__
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    long kb = 0;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "RssAnon: %ld kB", &kb) == 1) break;
    fclose(f);
    return (int)(kb >> 10);
#elif defined(__APPLE__)
    task_vm_info_data_t vi;
    mach_msg_type_number_t cnt = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &cnt) != KERN_SUCCESS) return 0;
    return (int)(vi.phys_footprint >> 20);
#else
    return 0;
#endif
}

#if defined(__linux__) || defined(__APPLE__)
// opened before the handlers are installed: a signal handler must not allocate or build a path
static int s_log_fd = -1;
static int log_fd() { return s_log_fd >= 0 ? s_log_fd : 2; }
// the native frames name the recompiled functions (linked with -rdynamic)
static void write_stack(int fd) {
    void* f[48];
    int n = backtrace(f, 48);
    backtrace_symbols_fd(f, n, fd);
    char buf[200];
    int len = snprintf(buf, sizeof buf, "  cpu: ra=%08X sp=%08X v0=%08X a0=%08X a1=%08X sr=%08X frame=%llu\n", g_cpu.r[31], g_cpu.r[29],
                       g_cpu.r[2], g_cpu.r[4], g_cpu.r[5], g_cpu.cop0[12], (unsigned long long)g_dbg_frames);
    if (len > 0 && write(fd, buf, (size_t)len) < 0) {}
}
static pthread_t s_main_thread;
static void on_stack_request(int) { write_stack(log_fd()); }
static void on_crash(int sig) {
    char buf[64];
    int len = snprintf(buf, sizeof buf, "CRASH: signal %d\n", sig);
    int fd = log_fd();
    if (len > 0 && write(fd, buf, (size_t)len) < 0) {}
    write_stack(fd);
    _Exit(1);
}
#endif

void platform_log_stack_here() {
#if defined(__linux__) || defined(__APPLE__)
    write_stack(log_fd());
#endif
}

void watch_hit(u32 a, u32 v, int size) {
    static const long long from = getenv("TB_WATCH_FROM") ? atoll(getenv("TB_WATCH_FROM")) : 0; // from that vblank on
    if ((long long)g_dbg_frames < from) return;
    static int hits = 0;
    if (++hits > 20) return;
    plog("watch: write%d %08X = %08X (frame %llu, ra=%08X sp=%08X)\n", size * 8, a, v, (unsigned long long)g_dbg_frames, g_cpu.r[31], g_cpu.r[29]);
    platform_log_stack_here();
}

static std::atomic<u32> s_alive; // platform_watchdog_alive
void platform_watchdog_alive() { s_alive.fetch_add(1, std::memory_order_relaxed); }

static void watchdog() {
    u64 last = 0, last_frames = 0;
    u32 last_alive = 0;
    int stuck = 0;
    bool dumped = false;
    for (;;) {
        SDL_Delay(1000);
        // progress = frames advance and interrupts keep being taken, or a wait on purpose goes round (netplay waiting
        // for a player logs that itself; a wait that hangs stops going round, and then this still fires)
        const u32 alive = s_alive.load(std::memory_order_relaxed);
        bool moving = (g_dbg_frames != last_frames && g_dbg_exceptions != last) || alive != last_alive;
        last_frames = g_dbg_frames;
        last = g_dbg_exceptions;
        last_alive = alive;
        if (moving) { stuck = 0; dumped = false; continue; }
        if (++stuck < 3 || dumped) continue;
        dumped = true;
        plog("watchdog: no frame for 3 s, main thread stack:\n");
#if defined(__linux__) || defined(__APPLE__)
        pthread_kill(s_main_thread, SIGUSR1);
#endif
    }
}

void platform_start_watchdog() {
    if (const char* w = getenv("TB_WATCH")) {
        unsigned lo = 0, len = 4;
        sscanf(w, "%x:%x", &lo, &len);
        g_watch_lo = lo & RAM_MASK;
        g_watch_len = len;
        plog("watching writes to %06X..%06X\n", g_watch_lo, g_watch_len + g_watch_lo);
    }
#if defined(__linux__) || defined(__APPLE__)
    s_main_thread = pthread_self();
    {
        const std::string p = getenv("TB_LOG") ? getenv("TB_LOG") : g_base_dir + "teambuddies.log";
        s_log_fd = open(p.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    }
    signal(SIGUSR1, on_stack_request);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) signal(sig, on_crash);
#endif
    std::thread(watchdog).detach();
}

// ---------------------------------------------------------------- disc choice (no disc next to the game)
std::string platform_ask_disc() {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return "";
    struct Pick { std::atomic<bool> done{false}; std::string path; } pick;
    static const SDL_DialogFileFilter filters[] = {{"PlayStation disc image (*.cue)", "cue"}, {"All files", "*"}};
    SDL_ShowOpenFileDialog(
        [](void* ud, const char* const* list, int) {
            Pick* p = (Pick*)ud;
            if (list && list[0]) p->path = list[0];
            else if (!list) plog("disc: no file chooser (%s)\n", SDL_GetError());
            p->done = true;
        },
        &pick, nullptr, filters, 2, nullptr, false);
    while (!pick.done) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {}
        SDL_Delay(10);
    }
    if (pick.path.empty()) {
        char msg[256];
        snprintf(msg, sizeof msg, "No disc image was chosen.\nStart the game with the path of your Team Buddies (%s, %s) "
                 ".cue file, or put the disc image next to the game.", game_region(), game_code());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Team Buddies", msg, nullptr);
    }
    return pick.path;
}

// ---------------------------------------------------------------- init
bool platform_init() {
    const bool hidden = hidden_run();
    // test harness: hidden runs never open a window (the offscreen driver needs no display) and have no sound
    if (hidden) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    g_gamepad_events_external = true;
    gamepad_init();
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        plog("sdl: %s\n", SDL_GetError());
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return false;
    }
    plog("sdl: %d.%d.%d, video %s, audio %s\n", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
         SDL_VERSIONNUM_MICRO(SDL_GetVersion()), SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?",
         SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "none");
    map_keys();
    if (!hidden) {
        s_window = SDL_CreateWindow("Team Buddies", g_settings.window_w, g_settings.window_h,
                                    SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (launcher_background() ? SDL_WINDOW_HIDDEN : 0));
        if (!s_window) { plog("sdl: no window (%s)\n", SDL_GetError()); return false; }
        if (!tb_set_app_icon(s_window)) plog("sdl: no window icon (%s)\n", SDL_GetError());
        // a window larger than the screen's free area (a 1600 x 900 window on a 1440 x 900 laptop) gets smaller,
        // in the same shape, with room for its title bar; the ini keeps the size asked for
        SDL_Rect area;
        if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(s_window), &area) && area.w > 0 && area.h > 64) {
            const int w = g_settings.window_w, h = g_settings.window_h;
            const double k = std::min({1.0, (double)area.w / w, (double)(area.h - 48) / h});
            if (k < 1.0) {
                const int fw = std::max(320, (int)(w * k)), fh = std::max(240, (int)(h * k));
                SDL_SetWindowSize(s_window, fw, fh);
                SDL_SetWindowPosition(s_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
                plog("sdl: window %dx%d does not fit the screen (%dx%d free): %dx%d\n", w, h, area.w, area.h, fw, fh);
            }
        }
    } else {
        plog("hidden test run: no window, no sound\n");
    }
    sdl_present_init(); // the GPU device and the window's swapchain; without one, frames are only screenshots
    if (!hidden && g_settings.display != DISPLAY_WINDOW && !launcher_background()) {
        s_full_mode = g_settings.display;
        set_fullscreen(true);
    }
    if (!hidden && !audio_init()) plog("audio: unavailable (%s), running without sound\n", SDL_GetError());
    g_gpu_widescreen_hack = g_settings.widescreen;
    return true;
}

void platform_shutdown() {
    if (s_audio) { SDL_DestroyAudioStream(s_audio); s_audio = nullptr; }
    sdl_present_shutdown();
    if (s_window) { SDL_DestroyWindow(s_window); s_window = nullptr; }
}
