// plat.h - what the launcher's shared code (app.cpp) needs from the system, and the calls the system makes into
// it. Windows: main_win.cpp (Win32 window, Direct2D through ui_d2d.cpp). Linux: linux/main_linux.cpp (SDL3 window,
// software drawing through linux/ui_soft.cpp). Paths are wide strings ending in the separator for folders.
#pragma once
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace plat {
extern const wchar_t kSep;              // L'\\' or L'/'
extern const wchar_t* const kGameExe;   // the game, next to the launcher
extern const wchar_t* const kSystem;    // "Windows" / "Linux", for the Play page

// text: UTF-8, and paths as the game's ini stores them (Windows: the ANSI code page the game opens files with)
std::wstring from_utf8(const std::string& s);
std::string to_utf8(const std::wstring& s);
std::wstring from_ini_path(const std::string& s);
bool to_ini_path(const std::wstring& w, std::string& out); // false: the game could not open this path

// files
struct FileInfo {
    bool exists = false, dir = false;
    long long size = 0;
    long long mtime = 0; // seconds since 1970 (UTC)
};
FileInfo file_info(const std::wstring& path);
std::vector<std::wstring> list_files(const std::wstring& dir, const std::wstring& suffix); // names, suffix any case
FILE* open_file(const std::wstring& path, const char* mode);
void make_dirs(const std::wstring& dir);
long long now_seconds();
std::string changelog(); // the CHANGELOG.md built into the launcher

// the window
unsigned long long ticks_ms();
void redraw();
void set_timer(int id, int ms); // repeats: app_timer(id) until kill_timer
void kill_timer(int id);
void minimize();
void close();                   // asks: app_can_close() decides
void post(int msg, int arg);    // from any thread: app_message(msg, arg) on the window's thread
bool run_thread(void (*fn)());  // detached worker
int monitor_hz();               // of the monitor the launcher is on
void screen_modes(int& desk_w, int& desk_h, std::vector<std::pair<int, int>>& sizes); // the main screen's

// the rest of the system
void open_folder(const std::wstring& dir);
void open_url(const std::wstring& url);
void choose_disc();             // a file dialog: app_disc_chosen(path) once one is picked
void choose_map();              // the same for a custom level (.tbmap): app_map_chosen(path)
// app_game_exited(code) once it ends. args: the game's command line after its name (the ONLINE page's --code ABCDE,
// --background ...). hide: the launcher hides at once (the ONLINE page's background game: when its match begins,
// hide_window)
bool start_game(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args, std::wstring& err,
                bool hide = true);
void hide_window();             // the launcher out of the way while the game shows (game_ended brings it back)
void show_window();             // and back in front while the game runs on unseen (between battles)
int run_wait(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args); // exit code, -1 not run
// a helper program in the background (the level editor's Python), no window: env adds "NAME=value" entries to the
// launcher's environment, its output (stdout and stderr) goes to log, made anew. 0 if it could not start.
long long bg_start(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args,
                   const std::vector<std::string>& env, const std::wstring& log);
bool bg_running(long long h, int* code = nullptr); // false once it has ended (code: its exit code, -1 unknown)
void bg_stop(long long h);                          // ends it and what it started, and forgets it
void text_input(bool on);       // typed characters go to app_char while on (the ONLINE page's room code)
void game_ended();              // shows the launcher again
bool restart_updated(const std::wstring& dir); // starts the newly installed launcher with --updated; false if it couldn't
void quit();                    // closes for good (after restart_updated)
} // namespace plat

// app.cpp, called by the platform layer
enum AppMsg { MSG_GAME_EXITED = 1, MSG_UPDATE_CHECKED, MSG_UPDATE_INSTALLED, MSG_ONLINE };
struct AppStart {
    std::wstring dir;   // the launcher's folder (ends in the separator)
    std::string ini;    // teambuddies.ini
    std::wstring card_dir; // TB_CARD_DIR, or empty
    bool updated = false;  // started by the launcher that installed this one
};
void app_init(const AppStart& s);
void app_start();          // the window is up: first update check, cleanup after an update
void app_draw();
void app_timer(int id);
void app_message(int msg, int arg);
void app_activated();      // the window came to the front
void app_key_enter();
// the update pop-up's keys: Tab / Shift+Tab, the arrows, Page Up / Down, Space (Enter is app_key_enter, Esc
// ui::in.escape); true when the pop-up is open and took it
enum NavKey { NK_NEXT, NK_PREV, NK_LEFT, NK_RIGHT, NK_UP, NK_DOWN, NK_PAGE_UP, NK_PAGE_DOWN, NK_CHOOSE, NK_BACK };
bool app_key_nav(int key);
// a key went down (key_info() index, -1 = not one keys.h knows; escape = Esc): true if the Buttons tab was waiting
// for it, and nothing else may take it (Esc is a key it takes too)
bool app_key_capture(int key, bool escape);
// a mouse button other than the left one went down, or the wheel turned (m as key_mouse gives it: 2-5, 6 = the
// wheel): true if the Buttons tab was waiting for a key and took it
bool app_mouse_capture(int m);
bool app_can_close();
void app_disc_chosen(const std::wstring& path);
void app_map_chosen(const std::wstring& path); // the Maps page's Add from file
void app_char(wchar_t c);  // a typed character while plat::text_input is on; L'\b' = Backspace
void app_shots(const std::wstring& dir); // test harness: every page to PNGs
void app_shutdown();
