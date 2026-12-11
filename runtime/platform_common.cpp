// platform_common.cpp - the part of the platform layer that is the same on Windows and Linux (platform_common.h):
// logging, screenshots, the picture's aspect, frame pacing, input and the hotkeys.
#include "platform_common.h"
#include "files.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <unordered_set>

std::string g_base_dir;
std::string g_ini_path;
int g_sync_interval = 1;
int g_sync_interval_max = 4;
long long g_present_wait;
long long g_present_block; // the last present: all the time it waited for the screen (0: the platform does not say)

// ---------------------------------------------------------------- logging
static FILE* s_log;
std::string g_log_path;

void plog(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    static size_t written = 0;
    const size_t limit = 32u << 20; // keep the log file bounded
    if (!s_log) { // a fresh log, always written at its end: the SDL hang watchdog's stack dump adds to it through its own fd
        const std::string path = getenv("TB_LOG") ? getenv("TB_LOG") // TB_LOG: test harness
                                 : !g_log_path.empty() ? g_log_path : g_base_dir + "teambuddies.log";
        if (FILE* f = fopen(path.c_str(), "w")) fclose(f);
        s_log = fopen(path.c_str(), "a");
    }
    // TB_LOG_TIME (test harness): netplay and watchdog lines start with the clock time (UTC), so the logs of
    // several instances on one PC can be put in order
    static const bool timed = getenv("TB_LOG_TIME") != nullptr;
    if (timed && (!strncmp(buf, "netplay:", 8) || !strncmp(buf, "watchdog:", 9))) {
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count() % 86400000;
        char t[4096 + 16];
        snprintf(t, sizeof t, "%02d:%02d:%02d.%03d %s", (int)(ms / 3600000), (int)(ms / 60000 % 60), (int)(ms / 1000 % 60),
                 (int)(ms % 1000), buf);
        memcpy(buf, t, sizeof buf);
        buf[sizeof buf - 1] = 0;
    }
    if (s_log && written < limit) {
        written += strlen(buf);
        fputs(written < limit ? buf : "log size limit reached, further output dropped\n", s_log);
        fflush(s_log);
    }
    plat_debug_out(buf);
    fputs(buf, stdout);
}
void log_once(const char* key, const char* fmt, ...) {
    static std::unordered_set<std::string> seen;
    if (!seen.insert(key).second) return;
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    plog("%s", buf);
}
// test harness: TB_HIDDEN runs show nothing on screen, not even an error box (the log has it)
bool hidden_run() {
    static const bool h = getenv("TB_HIDDEN") != nullptr;
    return h;
}

void fatal(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    plog("FATAL: %s\n", buf);
    if (!hidden_run()) plat_error_box(buf);
    plat_exit(1);
}

// ---------------------------------------------------------------- screenshots (uncompressed PNG)
static u32 crc32_png(const u8* d, size_t n, u32 c = 0xFFFFFFFF) {
    static u32 t[256];
    if (!t[1]) for (u32 i = 0; i < 256; i++) { u32 x = i; for (int k = 0; k < 8; k++) x = (x >> 1) ^ (0xEDB88320 & (0 - (x & 1))); t[i] = x; }
    for (size_t i = 0; i < n; i++) c = t[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return c;
}

void write_png(const std::string& path, const u8* rgba, int w, int h, int pitch) {
    std::vector<u8> raw;
    raw.reserve((size_t)(w * 3 + 1) * h);
    for (int y = 0; y < h; y++) {
        raw.push_back(0);
        const u8* row = rgba + (size_t)y * pitch;
        for (int x = 0; x < w; x++) { raw.push_back(row[x * 4]); raw.push_back(row[x * 4 + 1]); raw.push_back(row[x * 4 + 2]); }
    }
    // zlib stream made of stored blocks
    std::vector<u8> z = {0x78, 0x01};
    u32 a = 1, b = 0;
    for (u8 v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    for (size_t p = 0; p < raw.size(); p += 65535) {
        size_t n = std::min<size_t>(65535, raw.size() - p);
        z.push_back(p + n >= raw.size() ? 1 : 0);
        z.push_back((u8)n); z.push_back((u8)(n >> 8)); z.push_back((u8)~n); z.push_back((u8)(~n >> 8));
        z.insert(z.end(), raw.begin() + p, raw.begin() + p + n);
    }
    u32 ad = (b << 16) | a;
    for (int s = 24; s >= 0; s -= 8) z.push_back((u8)(ad >> s));
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    auto be32 = [&](u32 v) { u8 x[4] = {(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v}; fwrite(x, 1, 4, f); };
    auto chunk = [&](const char* type, const std::vector<u8>& data) {
        be32((u32)data.size());
        std::vector<u8> td(type, type + 4);
        td.insert(td.end(), data.begin(), data.end());
        fwrite(td.data(), 1, td.size(), f);
        be32(~crc32_png(td.data(), td.size()));
    };
    const u8 sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    fwrite(sig, 1, 8, f);
    std::vector<u8> ihdr = {(u8)(w >> 24), (u8)(w >> 16), (u8)(w >> 8), (u8)w, (u8)(h >> 24), (u8)(h >> 16), (u8)(h >> 8), (u8)h, 8, 2, 0, 0, 0};
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", {});
    fclose(f);
}

static bool s_shot_request;
static int s_shot_counter;
// counted from boot (the soft reset that starts or ends an online session counts from 0 again, so test scripts
// and the intro skip line up with a fresh boot)
static int s_shot_frame = 0, s_input_frame = 0;
static int s_intro_phase = -1, s_intro_quiet = 0, s_intro_tick = 0; // -1 = not set up yet
void platform_common_reset() {
    s_shot_frame = s_input_frame = 0;
    s_intro_phase = -1;
    s_intro_quiet = s_intro_tick = 0;
}

// test harness: TB_SHOT_VBLANK="7000:16" saves the first 16 presents from vblank 7000 on (in-between frames
// included); "7000:16,8000:16" several such bursts, in order
struct ShotBurst { long long from, left; };
static std::vector<ShotBurst>& shot_bursts() {
    static std::vector<ShotBurst> b;
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        if (const char* e = getenv("TB_SHOT_VBLANK"))
            for (const char* p = e; *p;) {
                long long from, n;
                int used = 0;
                if (sscanf(p, "%lld:%lld%n", &from, &n, &used) == 2 && used > 0) { b.push_back({from, n}); p += used; }
                else p++;
            }
    }
    return b;
}

// a burst is due within two vblanks or running (TB_UNLOCKED_STEPS only draws its extra frames then)
static bool shot_burst_near() {
    extern u64 g_dbg_frames;
    for (const ShotBurst& b : shot_bursts())
        if (b.left > 0) return (long long)g_dbg_frames + 2 >= b.from;
    return false;
}

bool shot_due() {
    // F12, or every N frames when TB_SHOT_EVERY is set (debugging aid)
    static int every = getenv("TB_SHOT_EVERY") ? atoi(getenv("TB_SHOT_EVERY")) : 0;
    int& frame = s_shot_frame;
    static std::vector<int> at; // TB_SHOT_AT="1650,2000,4250": screenshots at those frames
    static bool at_parsed = false;
    if (!at_parsed) {
        at_parsed = true;
        if (const char* s = getenv("TB_SHOT_AT"))
            for (const char* p = s; *p;) {
                char* end;
                long v = strtol(p, &end, 10);
                if (end == p) { p++; continue; } // a separator (or anything else): skip it
                at.push_back((int)v);
                p = end;
            }
    }
    ++frame;
    bool shot_at = std::find(at.begin(), at.end(), frame) != at.end();
    extern u64 g_dbg_frames;
    for (ShotBurst& b : shot_bursts())
        if (b.left > 0) {
            if ((long long)g_dbg_frames >= b.from) { shot_at = true; b.left--; }
            break; // in order: one burst at a time
        }
    if (!(s_shot_request || shot_at || (every > 0 && frame % every == 0))) return false;
    s_shot_request = false;
    return true;
}

void shot_save(const u8* rgba, int w, int h, int pitch) {
    // TB_SHOT_DIR redirects screenshots (test harness)
    std::string dir = getenv("TB_SHOT_DIR") ? std::string(getenv("TB_SHOT_DIR")) : g_base_dir + "screenshots";
    make_dirs(dir);
    char name[64];
    snprintf(name, sizeof name, PATH_SEP "shot_%04d.png", s_shot_counter++);
    write_png(dir + name, rgba, w, h, pitch);
    plog("saved %s%s\n", dir.c_str(), name);
}

// ---------------------------------------------------------------- the picture inside the window
// size of the picture inside a ww x wh window for the aspect setting; native_h = the game's own line count
void picture_size(int ww, int wh, int native_h, double& vw, double& vh) {
    fit_picture(g_settings, ww, wh, native_h, netplay_active(), vw, vh);
    // widescreen 2D: a frame without 3D (menus, loading screens, movies) at 4:3 in the middle
    if (gpu_frame_flat() && g_settings.aspect != ASPECT_STRETCH) vw *= g_gpu_widescreen_q16 / 65536.0;
}

// widescreen hack strength: 3/4 for 16:9; "wide" follows the window's shape (offline only, it changes the 3D maths)
void update_widescreen_factor(int ww, int wh) {
    int q = 49152;
    if (g_settings.aspect == ASPECT_WIDE && !netplay_active() && wh > 0)
        q = std::clamp((int)(65536.0 * (4.0 / 3.0) / ((double)ww / wh)), 16384, 65536);
    g_gpu_widescreen_q16 = q;
}

// resolution_scale = screen: the multiple for the picture in the window, as of the last frame drawn
static int s_screen_scale;

void update_screen_scale(int ww, int wh) {
    if (g_settings.scale != SCALE_SCREEN || ww <= 0 || wh <= 0) return;
    int k = screen_scale(g_settings, ww, wh, netplay_active());
    if (k != s_screen_scale) plog("internal resolution x%d, filling %dx%d\n", k, ww, wh);
    s_screen_scale = k;
}

int render_scale() {
    if (g_settings.scale != SCALE_SCREEN) return g_settings.scale;
    if (!s_screen_scale) { // before the first frame: the window as it is now (the default while it has no size)
        int ww, wh;
        platform_get_window_size(ww, wh);
        update_screen_scale(ww, wh);
        if (!s_screen_scale) s_screen_scale = Settings().scale;
    }
    return s_screen_scale;
}

// ---------------------------------------------------------------- pacing
static long long s_freq, s_next;
static bool s_fast;

bool platform_fast() { return s_fast; }

// ---------------------------------------------------------------- fast loading
// While the game reads the disc it runs unpaced, so a loading screen goes by in a second or two. Both of its loaders
// (the file loader at 8001A39C and the level loader's CD wait at 8003C330) wait on bit 0 of 0x80010218: a file read
// is under way. A level load is many reads with up to ~20 frames of unpacking between them, so the boost lasts until
// the flag has been clear for LOAD_HOLD frames, or until the game shows a new frame with the flag clear (it does not
// during a load, and does at once when the match or menu starts, so the first frame after a load is at normal pace).
// Pacing, picture and sound only: the game itself runs exactly as at normal speed. Nothing audible is lost: a frame
// with sound in it (music still playing over a short read, the first sound of a match) ends the boost until it is silent.
// Online too: there the frames of a load (platform_loading_frame) are part of the protocol, see netplay_sync. They
// follow from the game's own state alone, so they are the same frames on every machine; this machine's setting and
// its sound only decide how fast it goes through them.
// Offline a load also keeps its long quiet stretches: a battle of one player against the computer works up to ~460
// frames at a time between reads, showing nothing (about 13 seconds at normal pace). There the boost lasts until the
// game shows a frame, LOAD_SOLO_MOST frames at most after the last read.
static const int LOAD_HOLD = 24;
static int s_load_quiet = LOAD_HOLD;
static const int LOAD_SOLO_MOST = 1800;
static int s_load_solo = LOAD_SOLO_MOST; // the same count for offline: frames since the last read, while nothing is shown
static u64 s_load_flips;
static bool s_loading;
static bool s_load_sound; // the game made an audible sound since the last frame
static const int LOAD_SILENT = 32; // a peak (of 32768) that counts as silence: about -60 dB, the end of a reverb tail
static long long s_load_shown; // when the last frame of a fast load was shown

static void loading_tick() {
    const u64 flips = gpu_flips();
    if (g_ram[0x10218] & 1) s_load_quiet = s_load_solo = 0;
    else {
        if (s_load_quiet < LOAD_HOLD) s_load_quiet = flips != s_load_flips ? LOAD_HOLD : s_load_quiet + 1;
        if (s_load_solo < LOAD_SOLO_MOST) s_load_solo = flips != s_load_flips ? LOAD_SOLO_MOST : s_load_solo + 1;
    }
    s_load_flips = flips;
    const bool was = s_loading;
    const bool load = netplay_active() ? s_load_quiet < LOAD_HOLD : s_load_solo < LOAD_SOLO_MOST;
    s_loading = g_settings.fast_loading && load && !s_load_sound;
    s_load_sound = false;
    extern u64 g_dbg_frames;
    if (s_loading != was && g_settings.log_level >= 2)
        plog("fast loading %s at vblank %llu (%lld ms)\n", s_loading ? "on" : "off", (unsigned long long)g_dbg_frames,
             s_freq ? plat_ticks() * 1000 / s_freq : 0LL);
}

// Is the frame that begins now part of a load? The rule above without the setting and the sound: online every
// machine must say the same of every frame. Changing it (or LOAD_HOLD) changes the online protocol (netplay.cpp PROTO).
bool platform_loading_frame() { return s_load_quiet < LOAD_HOLD; }

// an online session begins (the machine was just reset, on every player's side): no load is under way
void platform_loading_reset() {
    s_load_quiet = LOAD_HOLD;
    s_load_solo = LOAD_SOLO_MOST;
    s_load_flips = gpu_flips();
}

// the sound of this frame, as the game made it (spu.cpp)
void platform_loading_sound(const s16* stereo, int frames) {
    for (int i = 0; i < frames * 2 && !s_load_sound; i++) s_load_sound = stereo[i] > LOAD_SILENT || stereo[i] < -LOAD_SILENT;
}

// may a block of sound go to the device that has `queued` of at most `most` waiting? Not in fast-forward. A fast load
// keeps a third of it (the target below) full of its silence, so the first sound after it does not meet an empty
// queue (a crackle).
bool platform_audio_take(int queued, int most) {
    if (launcher_background()) return false; // the launcher's waiting room: the game is not heard until the match
    if (!s_fast) return queued < most;
    return s_loading && queued < (s_load_sound ? most : most / 3);
}

// The sound goes to the device in blocks of AUDIO_CHUNK frames. The game's sound clock and the device's never quite
// agree (and offline with vsync the game follows the screen, platform_pace_ratio), so the device's queue would
// slowly fill up (lag, then dropped blocks) or run empty (crackles). It is held near AUDIO_TARGET (40 ms): the
// device plays up to 0.5% faster or slower (not audible), by how far the queue is off (smoothed over ~0.4 s)
// plus a slow part that learns the clocks' lasting difference (~12 s), so the queue ends up at the target
// itself. A block is dropped only past AUDIO_MOST (a stall). A queue that ran dry (the start, after
// fast-forward or a stall; less than a block left: a resampler keeps a few frames back) first gets silence up
// to the target, so the sound starts there instead of at the edge of running dry; both parts start over.
AudioStep platform_audio_step(int queued) {
    static double err, slow; // how far the queue is off the target, -1..1, smoothed; its slow sum
    AudioStep s{platform_audio_take(queued, AUDIO_MOST), 0, 1.0};
    if (s.take && queued < AUDIO_CHUNK && !s_fast) {
        s.silence = AUDIO_TARGET - AUDIO_CHUNK - queued; // whole blocks where queued counts blocks (XAudio2)
        err = slow = 0;
    } else {
        err += (std::clamp((double)(queued - AUDIO_TARGET) / AUDIO_TARGET, -1.0, 1.0) - err) / 64;
        if (!s_fast) slow = std::clamp(slow + err / 2048, -1.0, 1.0);
    }
    const double off = std::clamp(err + slow, -1.0, 1.0);
    s.ratio = platform_pace_ratio() * (1.0 + std::round(off * 50) / 10000); // in steps of 0.01%
    if (g_settings.log_level >= 2) { // about once a second: how full the queue was, blocks dropped, silences
        static int lo = 1 << 30, hi, dropped, filled, n;
        lo = std::min(lo, queued);
        hi = std::max(hi, queued);
        dropped += !s.take && !s_fast;
        filled += s.silence > 0;
        if (++n >= 44100 / AUDIO_CHUNK) {
            plog("    audio queue %d..%d frames, %d blocks dropped, %d silences, speed %.4f\n", lo, hi, dropped,
                 filled, s.ratio);
            lo = 1 << 30;
            hi = dropped = filled = n = 0;
        }
    }
    return s;
}

bool platform_loading_hold() {
    if (!s_loading || !s_freq) return false;
    // the loading screen is shown 30 times a second: a present never waits for the monitor (vsync), the rest of
    // the time goes to the game
    const long long now = plat_ticks();
    if (now - s_load_shown < s_freq / 30) return true;
    s_load_shown = now;
    return false;
}

// ---------------------------------------------------------------- the way to the main menu, unseen
// Leaving a session restarts the game (its memory, settings and cards were the session's) and HOME then opens the
// ONLINE screen by itself (online_menu_reopen). The way there (boot and title, about 1400 frames) runs like a
// session's first frames: unpaced, silent and unseen. The window keeps its last picture for a moment and then shows
// the ONLINE screen, so leaving looks like going back a screen. Meanwhile the pads are let go and the intro is
// skipped (taps of Start, whatever the setting). RESTART_MOST frames at most: past them the game shows as it is.
// With skip_intro the start of the program runs the same way (main.cpp), up to HOME: no logo or movie is seen, the
// window is black for a moment and then shows the main menu. The European disc asks for the language on the way
// (the LNG overlay) unless language picks one (rt_language): that screen waits for the player, so it is shown, at
// the game's pace and with the pads.
static const int RESTART_MOST = 3000;
static int s_restart_left;     // frames still to run unseen (0: not hiding)
static bool s_restart_wait;    // a screen that waits for the player is up: shown, the count stands still
static long long s_restart_t0; // when it began
void platform_restart_hide() {
    s_restart_left = RESTART_MOST;
    s_restart_wait = false;
    s_restart_t0 = plat_ticks();
}
void platform_restart_shown() {
    if (!s_restart_left) return;
    plog("restart: the main menu after %d frames, %lld ms\n", RESTART_MOST - s_restart_left,
         s_freq ? (plat_ticks() - s_restart_t0) * 1000 / s_freq : 0LL);
    s_restart_left = 0;
    s_restart_wait = false;
}
bool platform_restart_hidden() { return s_restart_left > 0 && !s_restart_wait; }

// language (settings.h); a session's games all take English, so they compute the same
int rt_language() { return netplay_active() ? 0 : g_settings.language; }

// netplay, a machine ahead of the others: the frames to come are due this much later
void platform_pace_shift(int us) { if (s_freq) s_next += s_freq * us / 1000000; }

// netplay's link line: the ticks this machine waited, in wait_until (the pacing) and in the presents (for the monitor)
static long long s_paced;
long long g_present_waited;
u64 platform_idle_us() {
    const long long t = s_paced + g_present_waited;
    s_paced = g_present_waited = 0;
    return s_freq && t > 0 ? (u64)(t * 1000000 / s_freq) : 0;
}

// Wait until tick t: sleep, then spin only for the last part (it used to spin for the last 1-2 ms: on Windows ~8 % of a
// core at 30 fps, ~20 % at 144). That part follows how late the sleeps wake here (about the 90th percentile of their
// oversleep, rising fast and falling slowly), at least plat_sleep_slack_us() and at most 2 ms (the old spin): an idle
// machine spins far less, a busy one about as before. Test aids: TB_PACE_SLACK_US=n always spins for the last n us; TB_PACE_STATS=n logs how
// late the waits ended, every n waits.
static void wait_until(long long t) {
    long long now = plat_ticks();
    if (now >= t) return;
    const long long from = now;
    static const char* fixed = getenv("TB_PACE_SLACK_US");
    static const long long floor_ = s_freq * (fixed ? std::clamp(atoi(fixed), 0, 5000) : plat_sleep_slack_us()) / 1000000;
    static const long long most = fixed ? floor_ : std::max(floor_, s_freq / 500);
    static long long est = 0, slack = floor_;
    while (now < t) {
        if (t - now > slack) {
            const long long want = t - slack; // wake here, spin the rest
            plat_sleep_us((want - now) * 1000000 / s_freq);
            now = plat_ticks();
            const long long over = now - want;
            est += over > est ? (over - est) / 8 : -((est - over) / 72);
            slack = std::clamp(est + est / 4, floor_, most);
        } else {
            plat_yield();
            now = plat_ticks();
        }
    }
    s_paced += now - from;
    static const int stats = getenv("TB_PACE_STATS") ? std::max(1, atoi(getenv("TB_PACE_STATS"))) : 0;
    if (stats) {
        static long long n, sum, most, over;
        const long long late = (now - t) * 1000000 / s_freq;
        n++;
        sum += late;
        most = std::max(most, late);
        over += late > 500;
        if (n == stats) {
            plog("pace stats: %lld waits, late %lld us on average, at most %lld us, %lld over 0.5 ms\n", n, sum / n, most, over);
            n = sum = most = over = 0;
        }
    }
}

// The game's vblank rate (59.84 Hz) is a little off a 60 Hz screen's (or 120, 240): by its own clock one frame in
// about 380 stays up for two refreshes. With vsync, offline, the game follows the screen instead (0.27% faster
// on a 60.00 Hz screen) and the sound is played that much faster with it (platform_pace_ratio). Online every
// machine runs at the same rate: the input referee's clock (59.94 Hz, its tick) when the session has one, so
// that no machine falls a frame behind it every ~600 (a frame caught up: a picture not shown), else the game's
// own rate. TB_PACE_LOCK=0 (test harness): the screen is never followed.
static bool s_follow; // pace_hz follows the screen
static double pace_hz() {
    const double game = (double)CPU_HZ / (double)cycles_per_frame();
    static const bool off = getenv("TB_PACE_LOCK") && !atoi(getenv("TB_PACE_LOCK"));
    double hz = game;
    const double ref = netplay_ref_hz();
    s_follow = false;
    if (ref > 0) hz = ref;
    else if (!off && !netplay_active() && settings_vsync(g_settings)) {
        const double screen = platform_refresh_exact(); // 0: no window on a screen
        const double n = std::round(screen / game);     // refreshes per vblank
        if (n >= 1 && std::fabs(screen / n / game - 1.0) < 0.005) hz = screen / n, s_follow = true;
    }
    static double last = 0; // the emulation thread only: the pacing and the sound push (platform_pace_ratio)
    if (hz != last) {
        last = hz;
        plog("pace: %.4f Hz (%s)\n", hz,
             s_follow ? "following the screen" : ref > 0 ? "the input referee's clock" : "the game's own rate");
    }
    return hz;
}
double platform_pace_ratio() { return pace_hz() / ((double)CPU_HZ / (double)cycles_per_frame()); }
bool platform_follows_screen() {
    pace_hz();
    return s_follow;
}

// Following the screen, nothing drifts any more: the game stays wherever it happens to be between two refreshes
// (and the two clocks still differ by some parts per million). So the phase is held by hand, from `block`, the
// last present's wait for the screen: that wait is lag when long, and no margin when short (a frame a few ms
// late misses its refresh, which shows the one before twice). It is kept between 2 and 4 ms by moving the
// deadline, 0.1 ms a frame later or 0.05 ms earlier. Gameplay alternates a heavy and a light frame: the shorter
// wait of the last two counts. Returns the new deadline.
//   Not more than that: with 6 ms Apple's GPU finds every picture early and stays at its lowest clock, even when
// a heavy scene then needs two refreshes a picture (338 MHz measured; the game fell to 40 fps and stayed there).
//   A refresh lost on the screen's side leaves the queue one picture fuller: the wait grows by a whole refresh,
// and late for the timer as well the game cannot make it up. The timer starts again from now and the wait is
// taken out at 1 ms a frame, so the GPU has its deadline back at once. At most one refresh of slipping per wait
// that does not go away (a present that is slow for another reason).
static long long pace_phase(long long next, long long block, long long period) {
    static long long prev = 0, left = -1;
    if (!block) return next; // a vblank without a present (a 30 fps frame is held for two)
    const long long b = std::min(block, prev), hi = s_freq * 4 / 1000, lo = hi / 2;
    prev = block;
    if (left < 0 || b <= hi) left = period;
    if (b < lo) return next - s_freq / 20000;
    if (b <= hi) return next;
    const long long now = plat_ticks();
    if (now > next) { next = now; left = period; }
    const long long step = std::min({b - hi, b > period / 2 ? s_freq / 1000 : s_freq / 10000, left});
    left -= step;
    return next + step;
}

void platform_frame_pace() {
    if (!s_freq) { s_freq = plat_tick_hz(); s_next = plat_ticks(); }
    const long long block = g_present_block;
    g_present_block = 0;
    if (s_fast) { s_next = plat_ticks(); return; }
    double hz = pace_hz();
    s_next += (long long)(s_freq / hz);
    if (s_follow) s_next = pace_phase(s_next, block, (long long)(s_freq / hz));
    long long now = plat_ticks();
    if (now > s_next + s_freq / 10) { s_next = now; return; } // fell behind
    wait_until(s_next);
}

// Unlocked frame rate: between this vblank and its deadline, show as many frames as the cap (fps, or the
// monitor's rate when fps < 0) allows. draw(frac) draws and presents the picture for the moment `frac` (0..1]
// of the way from the previous vblank to this one; it returns false if it could not. With vsync the monitor
// paces the presents (every Nth refresh for a cap that divides its rate); any other cap is kept by spacing the
// presents in time, across vblanks, so 144 or 165 average out right although they don't divide 60.
void platform_present_unlocked(int fps, bool (*draw)(double frac)) {
    if (!s_freq) { s_freq = plat_tick_hz(); s_next = plat_ticks(); }
    if (s_fast) {
        // fast-forward and the test harness: no waiting; TB_UNLOCKED_STEPS=n shows n evenly spaced moments
        // (with TB_SHOT_VBLANK only around its bursts, so the way there runs faster)
        static int steps = getenv("TB_UNLOCKED_STEPS") ? std::clamp(atoi(getenv("TB_UNLOCKED_STEPS")), 1, 16) : 1;
        static const bool bursts = getenv("TB_SHOT_VBLANK") != nullptr;
        const int n = bursts && !shot_burst_near() ? 1 : steps;
        for (int i = 1; i <= n; i++) if (!draw((double)i / n)) break;
        s_next = plat_ticks();
        platform_pump();
        return;
    }
    const double vhz = pace_hz();
    const long long period = (long long)(s_freq / vhz);
    long long start = s_next; // the previous deadline: frac 0
    s_next += period;
    long long now = plat_ticks();
    if (now > s_next + s_freq / 10) { s_next = now; start = now - period; } // fell behind
    const int hz = platform_refresh_hz();
    const bool vs = settings_vsync(g_settings);
    const int cap = fps > 0 ? fps : hz;
    const double per = (double)hz / cap; // refreshes per frame
    const int whole = std::clamp((int)std::lround(per), 1, g_sync_interval_max);
    g_sync_interval = vs && std::fabs(per - whole) < 0.05 ? whole : 1;
    const bool timed = !vs || g_sync_interval * cap < hz * 0.95; // vsync alone would show more than the cap
    const long long refresh = s_freq * g_sync_interval / hz; // between shown frames, with vsync
    const long long gap = s_freq / cap;
    static long long next_free = 0;  // earliest time for the next present (timed); carries over between vblanks
    static long long prev_shown = 0; // with vsync: the refresh that puts up the previous frame
    // Online the game keeps the referee's rate (59.94 Hz), a little under a 60 Hz screen's. Pictures at the screen's
    // rate keep its queue full: every present then waits for a refresh, a frame that ends up behind stays
    // behind, and the input referee catches it up (a frame not shown). At most as many pictures a vblank as
    // the screen has whole refreshes in one leaves it a free refresh now and then. Only for screens at about a
    // whole multiple of that rate (60, 120, 240 Hz); at others (144 Hz) it did not help and costs smoothness.
    const double per_vbl = hz / vhz; // refreshes per vblank
    const int most = vs && netplay_active() && per_vbl - std::floor(per_vbl) < 0.1 ? std::max(1, (int)per_vbl) : 0;
    for (int shown_n = 0;;) {
        if (most && shown_n >= most) break;
        now = plat_ticks();
        const long long at = timed ? std::max(next_free, now) : now;
        // with vsync a present waits until the frame before it is up. One that would still be waiting (or not yet
        // due) at the next vblank belongs to that vblank, but every vblank shows at least one.
        const bool late = (vs ? std::max(at, prev_shown) : at) >= s_next;
        if (late && shown_n) break;
        if (!late && at > now) {
            wait_until(at);
            continue;
        }
        // the moment it reaches the screen: right away without vsync; with it, the first refresh after both now
        // and the previous frame's (counting refreshes from that one)
        long long shown = now;
        if (vs && prev_shown > 0) shown = prev_shown + std::max<long long>(1, (now - prev_shown + refresh - 1) / refresh) * refresh;
        // with vsync the picture runs a refresh behind: one put up as late as a refresh after the next vblank
        // still has its frame (frac can then go below 0, into the previous vblank)
        double frac = std::clamp((double)(shown - (vs ? refresh : 0) - start) / (double)period, -1.0, 1.0);
        const long long t_draw = now;
        if (!draw(frac)) break;
        shown_n++;
        now = plat_ticks();
        // a present that had to wait returned as the previous frame went up: anchor on that refresh
        const bool waited = g_present_wait > s_freq / 1000;
        if (vs) prev_shown = waited ? now + refresh : shown;
        static int pace_log = getenv("TB_PACE_LOG") ? atoi(getenv("TB_PACE_LOG")) : 0; // debug: the first n presents
        if (pace_log > 0) {
            pace_log--;
            auto ms = [&](long long t) { return (double)t * 1000.0 / (double)s_freq; };
            plog("pace: at %.2f ms, +%.2f ms in vblank, draw %.2f + present %.2f ms, %.2f ms left, shown at %.2f -> %.2f, frac %.3f, interval %d\n",
                 ms(now), ms(t_draw - start), ms(now - t_draw - g_present_wait), ms(g_present_wait),
                 ms(s_next - now), ms(shown), ms(vs ? prev_shown : shown), frac, g_sync_interval);
        }
        next_free = std::max(next_free + gap, now);
    }
    wait_until(s_next);
    platform_pump();
}

// ---------------------------------------------------------------- input
static bool s_quit;
void platform_request_quit() { s_quit = true; }
bool platform_quit_requested() { return s_quit; }

void platform_quit_if_requested() {
    if (!s_quit) return;
    netplay_shutdown();
    settings_save(g_ini_path);
    gamepad_shutdown(); // stops rumble
    card_quit(); // a save the game finished in its last half second is on disk too (not one it is still writing)
    plog("quit\n");
    plat_exit(0);
}

// the pad button of each BindAction up to BA_FAST
u16 bind_bit(int a) {
    static const u16 b[BA_FAST] = {PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_CROSS, PAD_CIRCLE, PAD_SQUARE,
                                   PAD_TRIANGLE, PAD_L1, PAD_R1, PAD_L2, PAD_R2, PAD_START, PAD_SELECT, PAD_L3, PAD_R3};
    return a >= 0 && a < BA_FAST ? b[a] : 0;
}
// the wheel: each notch holds its key down for a few frames, then lets it go as long, so the game sees one press
// per notch; a quick spin queues at most WHEEL_QUEUE of them. [0] up, [1] down.
static const int WHEEL_DOWN_FRAMES = 4, WHEEL_QUEUE = 2;
static int s_wheel_queued[2], s_wheel_left[2];
void platform_mouse_wheel(int notches) {
    if (notches == 0 || !plat_focused()) return;
    int& q = s_wheel_queued[notches > 0 ? 0 : 1];
    q = std::min(WHEEL_QUEUE, q + (notches > 0 ? notches : -notches));
}
static void wheel_tick() {
    for (int d = 0; d < 2; d++) {
        if (s_wheel_left[d] > 0) s_wheel_left[d]--;
        else if (s_wheel_queued[d] > 0) { s_wheel_queued[d]--; s_wheel_left[d] = 2 * WHEEL_DOWN_FRAMES; }
    }
}
static bool wheel_held(int d) { return s_wheel_left[d] > WHEEL_DOWN_FRAMES; }

// A mouse button pressed while the pointer is on the HUD's own buttons (MENU, the build boxes) is a click on them,
// not a pad button: it presses nothing until it is let go, wherever the pointer goes meanwhile. The wheel is not
// affected. Read once a frame (poll_input), before the bindings.
static bool s_mouse_on_hud[6], s_mouse_held_prev[6]; // mouse button 1-5 went down over the HUD's buttons
static void mouse_hud_tick() {
    int x = -1, y = -1;
    bool left = false;
    const bool over = hud_mouse(x, y, left) && (menu_button_under(x, y) || build_hud_under(x, y));
    for (int m = 1; m <= 5; m++) {
        const int k = key_by_mouse(m);
        const bool held = k >= 0 && plat_key(k);
        if (!held) s_mouse_on_hud[m] = false;
        else if (!s_mouse_held_prev[m]) s_mouse_on_hud[m] = over;
        s_mouse_held_prev[m] = held;
    }
}

bool bind_key_held(int a) {
    for (int k : g_settings.bind.key[a]) {
        const int m = key_mouse(k);
        if (m >= 1 && m <= 5 && s_mouse_on_hud[m]) continue;
        if (m == 6 ? wheel_held(0) || wheel_held(1) : m == 7 ? wheel_held(0) : m == 8 ? wheel_held(1) : k >= 0 && plat_key(k))
            return true;
    }
    return false;
}

int platform_input_frame() { return s_input_frame; }

void poll_input() {
    for (int p = 0; p < 8; p++) { g_pads[p].buttons = 0; g_pads[p].connected = false; g_pads[p].lx = g_pads[p].ly = g_pads[p].rx = g_pads[p].ry = 0x80; }
    g_pads[0].connected = true; // keyboard is always player 1
    const bool focus = plat_focused();
    wheel_tick();
    mouse_hud_tick();
    if (focus && !online_menu_typing()) { // typing a host address: the letters are not buttons
        for (int a = 0; a < BA_FAST; a++) if (bind_key_held(a)) g_pads[0].buttons |= bind_bit(a);
    }
    // button prompts follow whichever device was used last (or the ini choice)
    static u16 prev_kb = 0;
    const u16 kb = g_pads[0].buttons; // keyboard only, controllers are added below
    bool kb_used = (kb & ~prev_kb) != 0;
    prev_kb = kb;
    // controllers (SDL3); the first one shares player 1 with the keyboard
    int pad_family = gamepad_poll(0);
    switch (g_settings.button_icons) {
    case 1: g_input_device = DEV_PLAYSTATION; break;
    case 2: g_input_device = DEV_XBOX; break;
    case 3: g_input_device = DEV_KEYBOARD; break;
    default: {
        static bool first = true; // before any input: the controller if one is plugged in, else the keyboard
        if (first) { first = false; int f = gamepad_first_family(); g_input_device = f >= 0 ? (InputDevice)f : DEV_KEYBOARD; }
        if (kb_used) g_input_device = DEV_KEYBOARD;
        else if (pad_family >= 0) g_input_device = (InputDevice)pad_family;
    }
    }
    // test harness: run unthrottled; TB_TURBO=n (n > 1) only until vblank n, then at real speed
    static long long turbo_until = getenv("TB_TURBO") ? std::max(1LL, atoll(getenv("TB_TURBO"))) : 0;
    extern u64 g_dbg_frames;
    const bool turbo = turbo_until == 1 || (long long)g_dbg_frames < turbo_until;
    // online: everyone runs at real speed, but for a session's unseen first frames and its loads
    loading_tick();
    if (s_restart_left > 0 && netplay_active()) s_restart_left = 0; // a session began on the way: its start is its own
    if (s_restart_left > 0) {
        s_restart_wait = rt_language() < 0 && rec_loaded_overlays() == "LNG";
        if (!s_restart_wait && --s_restart_left == 0) plog("restart: shown before the main menu came\n");
    }
    s_fast = netplay_warping() || netplay_rushing() || platform_restart_hidden() || s_loading ||
             (!netplay_active() && (turbo || (focus && (bind_key_held(BA_FAST) || g_pad_fast))));

    // scripted input for automated testing: TB_INPUT="600=start;640=;900=cross" (pad 1), TB_INPUT2..4 (pads 2-4);
    // stick bytes too, 0-255 (128 = centre, the default): "700=lx:255,ly:128" or "700=cross+lx:0"
    struct Step { int frame; u16 b; u8 st[4]; }; // st: lx, ly, rx, ry
    static std::vector<Step> script[4];
    static bool parsed = false;
    int& frame = s_input_frame;
    if (!parsed) {
        parsed = true;
        static const struct { const char* n; u16 b; } bn[] = {
            {"up", PAD_UP}, {"down", PAD_DOWN}, {"left", PAD_LEFT}, {"right", PAD_RIGHT}, {"cross", PAD_CROSS},
            {"circle", PAD_CIRCLE}, {"square", PAD_SQUARE}, {"triangle", PAD_TRIANGLE}, {"start", PAD_START},
            {"select", PAD_SELECT}, {"l1", PAD_L1}, {"r1", PAD_R1}, {"l2", PAD_L2}, {"r2", PAD_R2}};
        const char* vars[4] = {"TB_INPUT", "TB_INPUT2", "TB_INPUT3", "TB_INPUT4"};
        for (int pad = 0; pad < 4; pad++) {
            const char* s = getenv(vars[pad]);
            if (!s) continue;
            std::string all = s;
            size_t p = 0;
            while (p < all.size()) {
                size_t e = all.find(';', p);
                std::string item = all.substr(p, e == std::string::npos ? std::string::npos : e - p);
                p = e == std::string::npos ? all.size() : e + 1;
                size_t eq = item.find('=');
                if (eq == std::string::npos) continue;
                Step st = {atoi(item.c_str()), 0, {0x80, 0x80, 0x80, 0x80}};
                std::string names = item.substr(eq + 1) + "+";
                for (size_t q = 0, r; (r = names.find_first_of("+,", q)) != std::string::npos; q = r + 1) {
                    const std::string t = names.substr(q, r - q);
                    static const char* const axes[4] = {"lx:", "ly:", "rx:", "ry:"};
                    for (int a = 0; a < 4; a++)
                        if (t.compare(0, 3, axes[a]) == 0) st.st[a] = (u8)std::min(255, std::max(0, atoi(t.c_str() + 3)));
                    for (auto& x : bn) if (t == x.n) st.b |= x.b;
                }
                script[pad].push_back(st);
            }
        }
    }
    // a waiting room opened from the command line (--host, --join ...) holds the test scripts below at frame 0: they
    // are the session's, which starts with the game at power-on again
    // so do a session's unseen first frames (no picture, so no screenshot count either): frame 0 is BATTLE SELECT
    if (!netplay_lobby_held() && !netplay_warping()) frame++;
    static int quit_at = getenv("TB_FRAMES") ? atoi(getenv("TB_FRAMES")) : 0;
    if (quit_at > 0 && frame >= quit_at) s_quit = true;
    // TB_RESET_AT=n: one soft reset at frame n (test harness: the game must then run exactly as from a fresh boot)
    static int reset_at = getenv("TB_RESET_AT") ? atoi(getenv("TB_RESET_AT")) : 0;
    if (reset_at > 0 && frame == reset_at) { reset_at = 0; plog("test: soft reset\n"); machine_request_reset(); }
    // TB_KEYS="6400=F1;6500=Shift+F10": function keys pressed at those frames (test harness)
    struct Key { int frame, f; bool shift; };
    static std::vector<Key> keys;
    static bool keys_parsed = false;
    if (!keys_parsed) {
        keys_parsed = true;
        if (const char* e = getenv("TB_KEYS"))
            for (const char* p = e; *p;) {
                int f = 0, n = 0;
                bool shift = false, ok = sscanf(p, "%d=F%d", &f, &n) == 2;
                if (!ok) ok = shift = sscanf(p, "%d=Shift+F%d", &f, &n) == 2;
                if (ok && n >= 1 && n <= 12) keys.push_back({f, n, shift});
                p = strchr(p, ';');
                if (!p) break;
                p++;
            }
    }
    for (auto& k : keys) if (k.frame == frame) hotkey(k.f, k.shift);
    online_menu_test_input(frame); // TB_TEXT
    for (int pad = 0; pad < 4; pad++) {
        if (script[pad].empty()) continue;
        const Step* cur = nullptr;
        for (auto& e : script[pad]) if (frame >= e.frame) cur = &e;
        // the script replaces the real devices: a plugged-in controller (stick drift) must not change a test run
        g_pads[pad].connected = true;
        g_pads[pad].buttons = cur ? cur->b : 0;
        g_pads[pad].lx = cur ? cur->st[0] : 0x80;
        g_pads[pad].ly = cur ? cur->st[1] : 0x80;
        g_pads[pad].rx = cur ? cur->st[2] : 0x80;
        g_pads[pad].ry = cur ? cur->st[3] : 0x80;
    }
    if (platform_restart_hidden()) // the way to the main menu, unseen: nothing pressed
        for (PadState& p : g_pads) { p.buttons = 0; p.lx = p.ly = p.rx = p.ry = 0x80; }
    // skip_intro: tap Start while the boot logos and intro movies (24-bit MDEC frames) play. Ends once a
    // non-movie screen has stayed up for 7 s after a movie (the title), or 60 s after boot. Online the taps
    // are this player's own input, so both games see them.
    int &intro_phase = s_intro_phase, &intro_quiet = s_intro_quiet, &intro_tick = s_intro_tick; // 0 before, 1 in movies, 2 done
    if (intro_phase < 0) intro_phase = g_settings.skip_intro || s_restart_left > 0 ? 0 : 2;
    if (intro_phase < 2) {
        DisplayInfo d = gpu_display();
        if (d.depth24 && d.enabled) {
            intro_phase = 1;
            intro_quiet = 0;
            if (intro_tick++ % 16 < 6) g_pads[0].buttons |= PAD_START;
        } else if (s_restart_left > 0) { // on the unseen way to the main menu: its movies are all tapped through
        } else if ((intro_phase == 1 && ++intro_quiet > 420) || frame > 3600) {
            intro_phase = 2;
        }
    }
    online_pause_input(); // online battle: START opens this machine's own menu, the game never pauses
    build_hud_input(); // the build boxes: a pick goes out as this machine's pad input
    launcher_link_input(); // between battles: the host's next battle goes out as this frame's input
    netplay_sync(); // online: replaces the pads with both players' input for this frame
    build_hud_apply(); // a pick in the build boxes, of any player: done for its team, taken off its pad
    launcher_link_tick();
    discord_tick();
}

void hotkey(int f, bool shift) {
    if (shift && f >= 1 && f <= 4 && netplay_emote(f)) return; // online: Shift+F1-F4 quick chat
    if (shift && f == 10) { // Shift+F10: the FPS counter (F10 is the frame rate)
        g_settings.show_fps = !g_settings.show_fps;
        plog("fps counter %s\n", g_settings.show_fps ? "on" : "off");
        return;
    }
    switch (f) {
    case 11: platform_toggle_fullscreen(); break;
    case 12: s_shot_request = true; break;
    case 9: netplay_dialog(); break;
    case 2: case 3: // a fixed multiple from here on (from "screen": one either side of what it picked)
        g_settings.scale = std::clamp(render_scale() + (f == 3 ? 1 : -1), 1, 8);
        plog("internal resolution x%d\n", g_settings.scale);
        break;
    case 4: if (netplay_active()) break; // changes the 3D maths: both players must match
        g_settings.widescreen = !g_settings.widescreen; g_gpu_widescreen_hack = g_settings.widescreen; break;
    case 5: g_settings.bilinear = !g_settings.bilinear; break;
    case 6: {
        static const char* names[ASPECT_COUNT] = {"4:3", "16:9", "stretch", "wide", "pixels"};
        g_settings.aspect = (g_settings.aspect + 1) % ASPECT_COUNT;
        plog("aspect %s\n", names[g_settings.aspect]);
        break;
    }
    case 1:
        g_settings.anti_aliasing = (g_settings.anti_aliasing + 1) % AA_COUNT;
        plog("anti-aliasing %s\n", k_aa_names[g_settings.anti_aliasing]);
        break;
    case 7:
        g_settings.texture_filter = (g_settings.texture_filter + 1) % TEX_COUNT;
        plog("texture filtering %s\n", k_tex_filter_names[g_settings.texture_filter]);
        break;
    case 8: g_settings.true_color = !g_settings.true_color; break;
    case 10: { // original <-> the rate chosen in the ini (60 if none)
        static int last_on = 60;
        if (g_settings.frame_rate != 0) { last_on = g_settings.frame_rate; g_settings.frame_rate = 0; }
        else g_settings.frame_rate = last_on;
        plog("frame rate: %d (0 original, -1 monitor)\n", g_settings.frame_rate);
        break;
    }
    }
}
