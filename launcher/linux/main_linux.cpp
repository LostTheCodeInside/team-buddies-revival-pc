// main_linux.cpp - TeamBuddiesLauncher on Linux and macOS: an SDL3 window with the launcher's own title bar (drawn by
// ui_soft.cpp), and the system calls of plat.h on POSIX; the launcher itself is app.cpp, shared with Windows.
#include "../plat.h"
#include "keys.h"
#include "../ui.h"
#include "platform_compat.h"
#include "sdl/app_icon.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

// CHANGELOG.md, in .rodata (build.sh / build_mac.sh pass TB_CHANGELOG)
#ifdef __APPLE__ // Mach-O: read-only data is __TEXT,__const and C names carry a leading underscore
__asm__(".section __TEXT,__const\n.p2align 4\n.globl _tb_changelog\n.private_extern _tb_changelog\n_tb_changelog:\n.incbin \"" TB_CHANGELOG
        "\"\n.globl _tb_changelog_end\n.private_extern _tb_changelog_end\n_tb_changelog_end:\n.byte 0\n.previous\n");
#else
__asm__(".section .rodata\n.balign 16\n.globl tb_changelog\n.hidden tb_changelog\ntb_changelog:\n.incbin \"" TB_CHANGELOG
        "\"\n.globl tb_changelog_end\n.hidden tb_changelog_end\ntb_changelog_end:\n.byte 0\n.previous\n");
#endif
extern "C" const char tb_changelog[], tb_changelog_end[];

static const float kWinW = 1040, kWinH = 680, kTitleH = 36; // DIPs

static SDL_Window* s_window;
static float s_scale = 1, s_density = 1; // DIPs to pixels; window coordinates to pixels
static bool s_running = true, s_dirty = true, s_hidden;
static unsigned long long s_last_frame;
static Uint32 s_ev_app, s_ev_disc; // posted app messages; a file dialog's answer
static std::mutex s_chosen_mutex;
static std::string s_chosen;       // the file picked (s_ev_disc), "" if the dialog failed (then s_dialog_error)
static std::string s_dialog_error;
static std::atomic<bool> s_dialog_open{false};
static std::atomic<int> s_dialog_kind{0};   // what the dialog picks: 0 the disc, 1 a custom level (.tbmap)
static int s_lock = -1;            // single instance: a flock held while running
struct Timer { int ms; unsigned long long next; };
static std::map<int, Timer> s_timers;

// ---------------------------------------------------------------- plat.h
namespace plat {
const wchar_t kSep = L'/';
const wchar_t* const kGameExe = L"TeamBuddies";
#ifdef __APPLE__
const wchar_t* const kSystem = L"macOS";
#else
const wchar_t* const kSystem = L"Linux";
#endif

std::wstring from_utf8(const std::string& s) {
    std::wstring w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        unsigned cp = 0xFFFD;
        int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (n == 1) cp = c;
        else if (n && i + n <= s.size()) {
            cp = c & (0x7F >> n);
            for (int k = 1; k < n; k++) {
                const unsigned char d = (unsigned char)s[i + k];
                if ((d >> 6) != 2) { n = k; cp = 0xFFFD; break; }
                cp = cp << 6 | (d & 0x3F);
            }
            // overlong forms, surrogates and what is past Unicode are not text
            if (cp != 0xFFFD && ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)))
                cp = 0xFFFD;
        } else n = 1;
        w += (wchar_t)cp;
        i += n;
    }
    return w;
}

std::string to_utf8(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t wc : w) {
        unsigned c = (unsigned)wc;
        if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { s += (char)(0xE0 | c >> 12); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
        else { s += (char)(0xF0 | c >> 18); s += (char)(0x80 | ((c >> 12) & 0x3F)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    }
    return s;
}

// the game opens the ini's paths as they are (UTF-8 on any current system)
std::wstring from_ini_path(const std::string& s) { return from_utf8(s); }
bool to_ini_path(const std::wstring& w, std::string& out) {
    for (wchar_t c : w)
        if (c < 0x20 || c == 0x7F || c == 0xFFFD) return false; // a line break can't be in the ini; U+FFFD: not a real name
    out = to_utf8(w);
    return !out.empty();
}

FileInfo file_info(const std::wstring& path) {
    FileInfo f;
    struct stat st;
    if (stat(to_utf8(path).c_str(), &st) != 0) return f;
    f.exists = true;
    f.dir = S_ISDIR(st.st_mode);
    f.size = (long long)st.st_size;
    f.mtime = (long long)st.st_mtime;
    return f;
}

std::vector<std::wstring> list_files(const std::wstring& dir, const std::wstring& suffix) {
    std::vector<std::wstring> v;
    const std::string d = to_utf8(dir), suf = to_utf8(suffix);
    DIR* dp = opendir(d.c_str());
    if (!dp) return v;
    while (struct dirent* e = readdir(dp)) {
        const std::string n = e->d_name;
        if (n.size() <= suf.size() || strcasecmp(n.c_str() + n.size() - suf.size(), suf.c_str()) != 0) continue;
        struct stat st;
        if (stat((d + n).c_str(), &st) == 0 && S_ISREG(st.st_mode)) v.push_back(from_utf8(n));
        if (v.size() > 4096) break; // bounded
    }
    closedir(dp);
    return v;
}

FILE* open_file(const std::wstring& path, const char* mode) {
    return fopen(to_utf8(path).c_str(), (std::string(mode) + "e").c_str()); // e: not inherited by the game
}

void make_dirs(const std::wstring& dir) {
    const std::string d = to_utf8(dir);
    for (size_t i = 1; i <= d.size(); i++)
        if (i == d.size() || d[i] == '/') mkdir(d.substr(0, i).c_str(), 0755);
}

long long now_seconds() { return (long long)time(nullptr); }

std::string changelog() { return std::string(tb_changelog, tb_changelog_end); }

unsigned long long ticks_ms() { return SDL_GetTicks(); }
void redraw() { s_dirty = true; }
void set_timer(int id, int ms) { s_timers[id] = {std::max(ms, 1), SDL_GetTicks() + (unsigned)std::max(ms, 1)}; }
void kill_timer(int id) { s_timers.erase(id); }
void minimize() { if (s_window) SDL_MinimizeWindow(s_window); }
void close() {
    if (app_can_close()) s_running = false;
}
void post(int msg, int arg) {
    SDL_Event e = {};
    e.type = s_ev_app;
    e.user.code = msg;
    e.user.data1 = (void*)(intptr_t)arg;
    SDL_PushEvent(&e);
}
bool run_thread(void (*fn)()) {
    try {
        std::thread(fn).detach();
        return true;
    } catch (...) {
        return false;
    }
}
int monitor_hz() {
    const SDL_DisplayMode* m = s_window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(s_window)) : nullptr;
    const int hz = m ? (int)std::lround(m->refresh_rate) : 0;
    return hz > 1 ? hz : 60;
}
void screen_modes(int& desk_w, int& desk_h, std::vector<std::pair<int, int>>& sizes) {
    const SDL_DisplayID d = SDL_GetPrimaryDisplay();
    if (!d) return;
    if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(d)) {
        desk_w = (int)std::lround(m->w * m->pixel_density);
        desk_h = (int)std::lround(m->h * m->pixel_density);
    }
    int n = 0;
    if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(d, &n)) {
        for (int i = 0; i < n; i++) {
            std::pair<int, int> z = {(int)std::lround(modes[i]->w * modes[i]->pixel_density), (int)std::lround(modes[i]->h * modes[i]->pixel_density)};
            if (z.first < 640 || z.second < 480 || z == std::make_pair(desk_w, desk_h) || std::find(sizes.begin(), sizes.end(), z) != sizes.end())
                continue;
            sizes.push_back(z);
        }
        SDL_free(modes);
    }
    std::sort(sizes.begin(), sizes.end(), [](const auto& a, const auto& b) { return a > b; }); // widest first
}

static std::string file_url(const std::wstring& path) {
    static const char hexd[] = "0123456789ABCDEF";
    std::string u = "file://";
    for (unsigned char c : to_utf8(path)) {
        if (isalnum(c) || strchr("/-._~", c)) u += (char)c;
        else { u += '%'; u += hexd[c >> 4]; u += hexd[c & 15]; }
    }
    return u;
}
void open_folder(const std::wstring& dir) { SDL_OpenURL(file_url(dir).c_str()); }
void open_url(const std::wstring& url) { SDL_OpenURL(to_utf8(url).c_str()); }

static void SDLCALL dialog_done(void*, const char* const* files, int) {
    {
        std::lock_guard<std::mutex> g(s_chosen_mutex);
        s_chosen = files && files[0] ? files[0] : "";
        s_dialog_error = files ? "" : SDL_GetError();
    }
    s_dialog_open = false;
    if (files && (!files[0] || !files[0][0])) return; // cancelled (SDL's zenity path reports it as one empty name)
    SDL_Event e = {};
    e.type = s_ev_disc;
    SDL_PushEvent(&e);
}
void choose_disc() {
    // only .cue files can be picked: the game opens the .cue, which lists the disc's track files (.bin)
    static const SDL_DialogFileFilter filters[] = {{"Team Buddies disc image, the .cue file (*.cue)", "cue"}};
    if (s_dialog_open.exchange(true)) return; // one at a time
    s_dialog_kind = 0;
    static SDL_PropertiesID props;
    if (!props) {
        props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, (void*)filters);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, "Choose the .cue file of your Team Buddies disc (USA or Europe)");
    }
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, s_window);
    SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFILE, dialog_done, nullptr, props);
}
void choose_map() {
    static const SDL_DialogFileFilter filters[] = {{"Team Buddies custom level (*.tbmap)", "tbmap"}};
    if (s_dialog_open.exchange(true)) return;
    s_dialog_kind = 1;
    static SDL_PropertiesID props;
    if (!props) {
        props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, (void*)filters);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, "Add a custom level (.tbmap)");
    }
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, s_window);
    SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFILE, dialog_done, nullptr, props);
}

static bool spawn(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args, pid_t& pid, int& err) {
    const std::string e = to_utf8(exe), d = to_utf8(dir);
    std::vector<char*> argv = {const_cast<char*>(e.c_str())};
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addchdir_np(&fa, d.c_str());
    err = posix_spawn(&pid, e.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    return err == 0;
}
bool start_game(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args, std::wstring& err,
                bool hide) {
    pid_t pid = 0;
    int e = 0;
    if (!spawn(exe, dir, args, pid, e)) {
        err = from_utf8(strerror(e));
        return false;
    }
    if (hide) hide_window();
    std::thread([pid] {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        post(MSG_GAME_EXITED, WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : 1);
    }).detach();
    return true;
}
void hide_window() {
    if (s_window) SDL_HideWindow(s_window);
    s_hidden = true;
}
int run_wait(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args) {
    pid_t pid = 0;
    int e = 0, st = 0;
    if (!spawn(exe, dir, args, pid, e)) return -1;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
// bg_*: the process is the leader of its own group, so stopping it ends what it started too (prepare.py's renders)
static std::map<pid_t, int> s_bg_ended;   // exit codes of the ones reaped and not yet forgotten
long long bg_start(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args,
                   const std::vector<std::string>& env, const std::wstring& log) {
    const std::string e = to_utf8(exe), d = to_utf8(dir), l = to_utf8(log);
    std::vector<char*> argv = {const_cast<char*>(e.c_str())};
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    std::vector<std::string> keep;
    for (char** p = environ; *p; p++) {
        const std::string v = *p;
        bool replaced = false;
        for (const std::string& x : env) replaced |= v.compare(0, x.find('=') + 1, x, 0, x.find('=') + 1) == 0;
        if (!replaced) keep.push_back(v);
    }
    keep.insert(keep.end(), env.begin(), env.end());
    std::vector<char*> envp;
    for (std::string& v : keep) envp.push_back(&v[0]);
    envp.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addchdir_np(&fa, d.c_str());
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, l.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid = 0;
    const int err = posix_spawn(&pid, e.c_str(), &fa, &at, argv.data(), envp.data());
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    return err == 0 ? (long long)pid : 0;
}
bool bg_running(long long h, int* code) {
    if (code) *code = -1;
    if (h <= 0) return false;
    const pid_t pid = (pid_t)h;
    auto it = s_bg_ended.find(pid);
    if (it == s_bg_ended.end()) {
        int st = 0;
        const pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == 0) return true;
        it = s_bg_ended.emplace(pid, r == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1).first;
    }
    if (code) *code = it->second;
    return false;
}
void bg_stop(long long h) {
    if (h <= 0) return;
    const pid_t pid = (pid_t)h;
    if (bg_running(h)) {
        kill(-pid, SIGTERM);
        for (int i = 0; i < 50 && bg_running(h); i++) usleep(20000);
        if (bg_running(h)) { kill(-pid, SIGKILL); bg_running(h); }
    }
    kill(-pid, SIGTERM); // what it started and left behind
    s_bg_ended.erase(pid);
}
void text_input(bool on) {
    if (!s_window || on == SDL_TextInputActive(s_window)) return;
    if (on) SDL_StartTextInput(s_window);
    else SDL_StopTextInput(s_window);
}
void show_window() {
    s_hidden = false;
    if (s_window) { SDL_ShowWindow(s_window); SDL_RaiseWindow(s_window); }
    s_dirty = true;
}
void game_ended() { show_window(); }
bool restart_updated(const std::wstring& dir) {
    if (s_lock >= 0) { ::close(s_lock); s_lock = -1; } // or the new one would find this one still running
    pid_t pid = 0;
    int e = 0;
    return spawn(dir + L"TeamBuddiesLauncher", dir, {"--updated"}, pid, e);
}
void quit() { s_running = false; }
} // namespace plat

// ---------------------------------------------------------------- window
static float dip(float window_coord) { return window_coord * s_density / s_scale; }

static SDL_HitTestResult SDLCALL hit_test(SDL_Window*, const SDL_Point* p, void*) {
    const float x = dip((float)p->x), y = dip((float)p->y);
    return y < kTitleH && x < ui::W - 100 ? SDL_HITTEST_DRAGGABLE : SDL_HITTEST_NORMAL;
}

// the window at kWinW x kWinH DIPs for the screen it is on
static void fit_window(bool center) {
    float sc = SDL_GetWindowDisplayScale(s_window), dn = SDL_GetWindowPixelDensity(s_window);
    s_scale = sc > 0 ? sc : 1;
    s_density = dn > 0 ? dn : 1;
    ui::set_dpi(96 * s_scale);
    SDL_SetWindowSize(s_window, (int)std::lround(kWinW * s_scale / s_density), (int)std::lround(kWinH * s_scale / s_density));
    if (center) SDL_SetWindowPosition(s_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    s_dirty = true;
}

static void handle(const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: plat::close(); break;
    case SDL_EVENT_DROP_FILE: // a file dragged onto the window: a custom level (.tbmap) or the disc
        if (e.drop.data) {
            const std::string f = e.drop.data;
            const bool map = f.size() > 6 && SDL_strcasecmp(f.c_str() + f.size() - 6, ".tbmap") == 0;
            if (map) app_map_chosen(plat::from_utf8(f));
            else app_disc_chosen(plat::from_utf8(f));
        }
        s_dirty = true;
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: s_dirty = true; break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: fit_window(false); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: app_activated(); break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: ui::in.mx = ui::in.my = -1; s_dirty = true; break;
    case SDL_EVENT_MOUSE_MOTION:
        ui::in.mx = dip(e.motion.x);
        ui::in.my = dip(e.motion.y);
        s_dirty = true;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button != SDL_BUTTON_LEFT) { // the Buttons tab waiting for a key: the other mouse buttons
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button <= 5 && app_mouse_capture(e.button.button)) s_dirty = true;
            break;
        }
        ui::in.mx = dip(e.button.x);
        ui::in.my = dip(e.button.y);
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) ui::in.down = ui::in.pressed = true;
        else { ui::in.down = false; ui::in.released = true; }
        s_dirty = true;
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (app_mouse_capture(6)) { s_dirty = true; break; }
        ui::in.wheel += e.wheel.y; // as it comes: the system has applied the user's scroll direction already
        s_dirty = true;
        break;
    case SDL_EVENT_KEY_DOWN:
        if (!e.key.repeat && app_key_capture(key_by_sdl(e.key.key), e.key.key == SDLK_ESCAPE)) { s_dirty = true; break; }
        if (e.key.key == SDLK_ESCAPE) ui::in.escape = true;
        if (e.key.key == SDLK_BACKSPACE && SDL_TextInputActive(s_window)) app_char(L'\b');
        if ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && !e.key.repeat) app_key_enter();
        else {
            const SDL_Keycode k = e.key.key;
            const int nk = k == SDLK_TAB ? ((e.key.mod & SDL_KMOD_SHIFT) ? NK_PREV : NK_NEXT) : k == SDLK_LEFT ? NK_LEFT
                : k == SDLK_RIGHT ? NK_RIGHT : k == SDLK_UP ? NK_UP : k == SDLK_DOWN ? NK_DOWN : k == SDLK_PAGEUP ? NK_PAGE_UP
                : k == SDLK_PAGEDOWN ? NK_PAGE_DOWN : k == SDLK_SPACE && !e.key.repeat ? NK_CHOOSE : -1;
            if (nk >= 0) app_key_nav(nk);
        }
        s_dirty = true;
        break;
    case SDL_EVENT_TEXT_INPUT: // UTF-8: the room code takes plain letters and digits only
        for (const char* p = e.text.text; p && *p; p++)
            if ((unsigned char)*p < 128) app_char((wchar_t)*p);
        s_dirty = true;
        break;
    default:
        if (e.type == s_ev_app) app_message(e.user.code, (int)(intptr_t)e.user.data1);
        else if (e.type == s_ev_disc) {
            std::string path, error;
            {
                std::lock_guard<std::mutex> g(s_chosen_mutex);
                path = s_chosen;
                error = s_dialog_error;
            }
            if (!path.empty() && s_dialog_kind == 1) app_map_chosen(plat::from_utf8(path));
            else if (!path.empty()) app_disc_chosen(plat::from_utf8(path));
            else if (s_dialog_kind == 1)
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Team Buddies",
                                         ("No file chooser could be opened (" + error + "). Put the .tbmap file in the "
                                          "maps folder next to the game instead (Open folder).").c_str(), s_window);
            else
#ifdef __APPLE__
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Team Buddies",
                                         ("No file chooser could be opened (" + error + "). Put the disc image's path in "
                                          "teambuddies.ini instead: disc = /path/to/Team Buddies.cue").c_str(),
                                         s_window);
#else
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Team Buddies",
                                         ("No file chooser could be opened (" + error + "). Install zenity or a desktop portal, "
                                          "or put the disc image's path in teambuddies.ini: disc = /path/to/Team Buddies.cue").c_str(),
                                         s_window);
#endif
            s_dirty = true;
        }
        break;
    }
}

static void run_timers() {
    const unsigned long long now = SDL_GetTicks();
    std::vector<int> due;
    for (auto& t : s_timers)
        if (now >= t.second.next) due.push_back(t.first);
    for (int id : due) {
        auto it = s_timers.find(id);
        if (it == s_timers.end()) continue; // killed by an earlier one
        it->second.next = std::max(it->second.next + it->second.ms, now + 1);
        app_timer(id);
    }
}

// one launcher at a time (the updater's test harness has its own, next to one the player may have open)
static bool lock_instance() {
    const char* rt = getenv("XDG_RUNTIME_DIR");
    std::string path = rt && *rt ? std::string(rt) : std::string("/tmp");
    path += getenv("TB_UPDATE_SERVER") ? "/TeamBuddiesLauncherTest" : "/TeamBuddiesLauncher";
    if (!(rt && *rt)) path += "-" + std::to_string(getuid());
    const int fd = open((path + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return true; // can't tell: run
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) { ::close(fd); return false; }
    s_lock = fd;
    return true;
}

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    const char* shot_dir = getenv("TB_LAUNCHER_SHOTS");
    if (!shot_dir && !lock_instance()) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Team Buddies", "The Team Buddies launcher is already open.", nullptr);
        return 0;
    }
    char exe[PATH_MAX];
    const long n = tb_exe_path(exe, sizeof exe - 1); // /proc/self/exe on Linux, the real path on macOS
    std::string dir = n > 0 ? std::string(exe, (size_t)n) : std::string(argv[0]);
    dir.erase(dir.find_last_of('/') + 1);
    if (dir.empty()) dir = "./";
    AppStart st;
    st.dir = plat::from_utf8(dir);
    st.ini = getenv("TB_INI") ? getenv("TB_INI") : dir + "teambuddies.ini";
    if (const char* cd = getenv("TB_CARD_DIR")) st.card_dir = plat::from_utf8(cd);
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--updated")) st.updated = true;

    SDL_SetHint(SDL_HINT_APP_NAME, "Team Buddies");
    SDL_SetAppMetadata("Team Buddies", nullptr, "io.github.lostthecodeinside.TeamBuddies");
#ifdef __APPLE__ // the window is not key again after the disc sheet closes; without this the next click only focuses it
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
#endif
    if (shot_dir) { // test harness: every page to PNGs, no window
        SDL_Init(0);
        app_init(st);
        if (!ui::init(nullptr)) return 1;
        std::string d = shot_dir;
        if (d.empty() || d.back() != '/') d += '/';
        app_shots(plat::from_utf8(d));
        ui::shutdown();
        app_shutdown();
        return 0;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "TeamBuddiesLauncher: no display (%s)\n", SDL_GetError());
        return 1;
    }
    s_ev_app = SDL_RegisterEvents(2);
    s_ev_disc = s_ev_app + 1;
    app_init(st);
    s_window = SDL_CreateWindow("Team Buddies", (int)kWinW, (int)kWinH, SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!s_window || !ui::init(s_window)) {
        fprintf(stderr, "TeamBuddiesLauncher: couldn't open the window (%s)\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    tb_set_app_icon(s_window); // cosmetic: the window opens with the default icon if it fails
    fit_window(true);
    SDL_SetWindowHitTest(s_window, hit_test, nullptr);
    SDL_ShowWindow(s_window);
    app_start();
    while (s_running) {
        unsigned long long now = SDL_GetTicks();
        long long wait = -1;
        for (auto& t : s_timers) wait = wait < 0 ? (long long)(t.second.next - std::min(t.second.next, now)) : std::min(wait, (long long)(t.second.next - std::min(t.second.next, now)));
        const unsigned long long frame_ms = 1000 / (unsigned long long)std::clamp(plat::monitor_hz(), 30, 240);
        if (s_dirty && !s_hidden) {
            const long long left = (long long)(s_last_frame + frame_ms) - (long long)now;
            wait = wait < 0 ? std::max(0LL, left) : std::min(wait, std::max(0LL, left));
        }
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, (Sint32)std::min(wait, 1000000LL))) {
            handle(e);
            while (s_running && SDL_PollEvent(&e)) handle(e);
        }
        run_timers();
        now = SDL_GetTicks();
        if (s_running && s_dirty && !s_hidden && now >= s_last_frame + frame_ms) {
            s_dirty = false;
            s_last_frame = now;
            app_draw(); // ui::end_frame marks the next frame while something animates
        }
    }
    ui::shutdown(); // the renderer before its window
    SDL_DestroyWindow(s_window);
    app_shutdown();
    if (s_lock >= 0) ::close(s_lock);
    return 0;
}
