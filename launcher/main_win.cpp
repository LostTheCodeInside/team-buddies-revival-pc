// main_win.cpp - TeamBuddiesLauncher.exe's window and system calls on Windows (plat.h): a Win32 window with its
// own title bar, drawn by ui_d2d.cpp; the launcher itself is app.cpp.
#include "plat.h"
#include "keys.h"
#include "ui.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <map>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static const wchar_t* kClass = L"TeamBuddiesLauncher";
static const float kWinW = 1040, kWinH = 680, kTitleH = 36; // DIPs
static const UINT WM_APP_MSG = WM_APP + 1;                 // wParam: AppMsg, lParam: its argument

static HWND s_hwnd;
static HANDLE s_mutex;
static HANDLE s_game;
static int s_show = SW_SHOWNORMAL; // how the launcher was asked to show (its restart after an update does the same)

// ---------------------------------------------------------------- plat.h
namespace plat {
const wchar_t kSep = L'\\';
const wchar_t* const kGameExe = L"TeamBuddies.exe";
const wchar_t* const kSystem = L"Windows";

static std::wstring widen(const std::string& s, UINT cp) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(cp, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(cp, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
std::wstring from_utf8(const std::string& s) { return widen(s, CP_UTF8); }
std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
std::wstring from_ini_path(const std::string& s) { return widen(s, CP_ACP); }
// the game opens files with the ANSI code page; a path it cannot represent is refused
bool to_ini_path(const std::wstring& w, std::string& out) {
    BOOL lossy = FALSE;
    int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), (int)w.size(), nullptr, 0, nullptr, &lossy);
    if (lossy || n <= 0) return false;
    out.assign(n, 0);
    WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), (int)w.size(), &out[0], n, nullptr, &lossy);
    return !lossy;
}

static long long unix_time(FILETIME ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
}
FileInfo file_info(const std::wstring& path) {
    FileInfo f;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return f;
    f.exists = true;
    f.dir = (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    f.size = ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    f.mtime = unix_time(fa.ftLastWriteTime);
    return f;
}
std::vector<std::wstring> list_files(const std::wstring& dir, const std::wstring& suffix) {
    std::vector<std::wstring> v;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*" + suffix).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return v;
    do {
        // the pattern also matches longer extensions through their 8.3 alias ("*.cue" finds "x.cuex")
        const std::wstring n = fd.cFileName;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n.size() > suffix.size() &&
            _wcsicmp(n.c_str() + n.size() - suffix.size(), suffix.c_str()) == 0)
            v.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return v;
}
FILE* open_file(const std::wstring& path, const char* mode) {
    std::wstring m(mode, mode + strlen(mode));
    return _wfopen(path.c_str(), m.c_str());
}
void make_dirs(const std::wstring& dir) {
    for (size_t i = 3; i <= dir.size(); i++)
        if (i == dir.size() || dir[i] == L'\\' || dir[i] == L'/') CreateDirectoryW(dir.substr(0, i).c_str(), nullptr);
}
long long now_seconds() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return unix_time(ft);
}
std::string changelog() {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(100), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    if (!g) return "";
    return std::string((const char*)LockResource(g), SizeofResource(nullptr, r));
}

unsigned long long ticks_ms() { return GetTickCount64(); }
void redraw() { if (s_hwnd) InvalidateRect(s_hwnd, nullptr, FALSE); }
void set_timer(int id, int ms) { if (s_hwnd) SetTimer(s_hwnd, (UINT_PTR)id, (UINT)ms, nullptr); }
void kill_timer(int id) { if (s_hwnd) KillTimer(s_hwnd, (UINT_PTR)id); }
void minimize() { ShowWindow(s_hwnd, SW_MINIMIZE); }
void close() { PostMessageW(s_hwnd, WM_CLOSE, 0, 0); }
void post(int msg, int arg) { PostMessageW(s_hwnd, WM_APP_MSG, (WPARAM)msg, (LPARAM)arg); }
static DWORD WINAPI thread_main(void* fn) {
    ((void (*)())fn)();
    return 0;
}
bool run_thread(void (*fn)()) {
    HANDLE t = CreateThread(nullptr, 0, thread_main, (void*)fn, 0, nullptr);
    if (!t) return false;
    CloseHandle(t);
    return true;
}
int monitor_hz() {
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof mi;
    DEVMODEW dm = {};
    dm.dmSize = sizeof dm;
    if (GetMonitorInfoW(MonitorFromWindow(s_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi) &&
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
        return (int)dm.dmDisplayFrequency;
    return 60;
}
void screen_modes(int& desk_w, int& desk_h, std::vector<std::pair<int, int>>& sizes) {
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    DEVMODEW dm = {};
    dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) { desk_w = (int)dm.dmPelsWidth; desk_h = (int)dm.dmPelsHeight; }
    for (DWORD i = 0; EnumDisplaySettingsW(mi.szDevice, i, &dm); i++) {
        std::pair<int, int> z = {(int)dm.dmPelsWidth, (int)dm.dmPelsHeight};
        if (dm.dmBitsPerPel != 32 || (dm.dmDisplayFlags & DM_INTERLACED) || z.first < 640 || z.second < 480 ||
            z == std::make_pair(desk_w, desk_h) || std::find(sizes.begin(), sizes.end(), z) != sizes.end())
            continue;
        sizes.push_back(z);
    }
    std::sort(sizes.begin(), sizes.end(), [](const auto& a, const auto& b) { return a > b; }); // widest first
}

void open_folder(const std::wstring& dir) { ShellExecuteW(s_hwnd, L"explore", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
void open_url(const std::wstring& url) { ShellExecuteW(s_hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
void choose_disc() {
    wchar_t buf[MAX_PATH] = L"";
    OPENFILENAMEW ofn = {sizeof ofn};
    ofn.hwndOwner = s_hwnd;
    ofn.lpstrFilter = L"Team Buddies disc image, the .cue file (*.cue)\0*.cue\0"; // the .cue lists the track files (.bin)
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"Choose the .cue file of your Team Buddies disc (USA or Europe)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) app_disc_chosen(buf); // the dialog is modal: the answer is there when it returns
}
void choose_map() {
    wchar_t buf[MAX_PATH] = L"";
    OPENFILENAMEW ofn = {sizeof ofn};
    ofn.hwndOwner = s_hwnd;
    ofn.lpstrFilter = L"Team Buddies custom level (*.tbmap)\0*.tbmap\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"Add a custom level (.tbmap)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) app_map_chosen(buf);
}
static DWORD WINAPI wait_game(void* h) {
    WaitForSingleObject((HANDLE)h, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess((HANDLE)h, &code);
    post(MSG_GAME_EXITED, (int)code);
    return 0;
}
// the command line: the program and each argument in quotes (the launcher's arguments hold no quotes)
static std::wstring command_line(const std::wstring& exe, const std::vector<std::string>& args) {
    std::wstring cmd = L"\"" + exe + L"\"";
    for (const std::string& a : args) cmd += L" \"" + from_utf8(a) + L"\"";
    return cmd;
}
bool start_game(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args, std::wstring& err,
                bool hide) {
    std::wstring cmd = command_line(exe, args);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        err = L"Windows error " + std::to_wstring(GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    s_game = pi.hProcess;
    if (hide) hide_window();
    if (HANDLE t = CreateThread(nullptr, 0, wait_game, s_game, 0, nullptr)) CloseHandle(t);
    return true;
}
void hide_window() { ShowWindow(s_hwnd, SW_HIDE); }
int run_wait(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args) {
    std::wstring cmd = command_line(exe, args);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi))
        return -1;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = (DWORD)-1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}
// bg_*: each in a job object, so stopping it ends what it started too
static std::map<long long, HANDLE> s_bg_jobs;
long long bg_start(const std::wstring& exe, const std::wstring& dir, const std::vector<std::string>& args,
                   const std::vector<std::string>& env, const std::wstring& log) {
    std::wstring block; // the launcher's environment, the names in env replaced
    if (wchar_t* all = GetEnvironmentStringsW()) {
        for (const wchar_t* p = all; *p; p += wcslen(p) + 1) {
            const std::wstring v = p;
            bool replaced = false;
            for (const std::string& x : env) {
                const std::wstring name = from_utf8(x.substr(0, x.find('=') + 1));
                replaced |= _wcsnicmp(v.c_str(), name.c_str(), name.size()) == 0;
            }
            if (!replaced) { block += v; block.push_back(0); }
        }
        FreeEnvironmentStringsW(all);
    }
    for (const std::string& x : env) { block += from_utf8(x); block.push_back(0); }
    block.push_back(0);
    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
    HANDLE out = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return 0;
    std::wstring cmd = command_line(exe, args);
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nullptr;
    si.hStdOutput = si.hStdError = out;
    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                   &block[0], dir.c_str(), &si, &pi);
    CloseHandle(out);
    if (!ok) return 0;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE; // and when the launcher goes
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    s_bg_jobs[(long long)(intptr_t)pi.hProcess] = job;
    return (long long)(intptr_t)pi.hProcess;
}
bool bg_running(long long h, int* code) {
    if (code) *code = -1;
    if (!h) return false;
    HANDLE p = (HANDLE)(intptr_t)h;
    if (WaitForSingleObject(p, 0) == WAIT_TIMEOUT) return true;
    DWORD c = (DWORD)-1;
    if (code && GetExitCodeProcess(p, &c)) *code = (int)c;
    return false;
}
void bg_stop(long long h) {
    if (!h) return;
    auto it = s_bg_jobs.find(h);
    HANDLE p = (HANDLE)(intptr_t)h;
    if (it != s_bg_jobs.end() && it->second) { TerminateJobObject(it->second, 1); CloseHandle(it->second); }
    else TerminateProcess(p, 1);
    WaitForSingleObject(p, 2000);
    CloseHandle(p);
    if (it != s_bg_jobs.end()) s_bg_jobs.erase(it);
}
static bool s_text_input; // WM_CHAR goes to app_char
void text_input(bool on) { s_text_input = on; }
void show_window() {
    ShowWindow(s_hwnd, SW_SHOW);
    SetForegroundWindow(s_hwnd);
}
void game_ended() {
    if (s_game) { CloseHandle(s_game); s_game = nullptr; }
    show_window();
}
bool restart_updated(const std::wstring& dir) {
    if (s_mutex) { CloseHandle(s_mutex); s_mutex = nullptr; } // or the new one would find this one still running
    std::wstring exe = dir + L"TeamBuddiesLauncher.exe", cmd = L"\"" + exe + L"\" --updated";
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = (WORD)s_show;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}
void quit() { DestroyWindow(s_hwnd); }
} // namespace plat

// ---------------------------------------------------------------- window
static void track_leave() {
    TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, s_hwnd, 0};
    TrackMouseEvent(&t);
}

static WPARAM s_taken; // the key the Buttons tab took last, until it is let go

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    float scale = 96.0f / (float)std::max<UINT>(96, GetDpiForWindow(h));
    switch (m) {
    case WM_NCCALCSIZE:
        if (w) return 0; // the whole window is client area; DWM keeps the shadow and rounded corners
        break;
    case WM_NCHITTEST: {
        POINT p = {(short)LOWORD(l), (short)HIWORD(l)};
        ScreenToClient(h, &p);
        float x = p.x * scale, y = p.y * scale;
        if (y < kTitleH && x < ui::W - 100) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        app_draw();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: ui::on_resize(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_DPICHANGED: {
        ui::set_dpi((float)HIWORD(w));
        RECT* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_MOUSEMOVE:
        ui::in.mx = (short)LOWORD(l) * scale;
        ui::in.my = (short)HIWORD(l) * scale;
        track_leave();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_MOUSELEAVE: ui::in.mx = ui::in.my = -1; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN:
        SetCapture(h);
        ui::in.mx = (short)LOWORD(l) * scale;
        ui::in.my = (short)HIWORD(l) * scale;
        ui::in.down = ui::in.pressed = true;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP:
        ReleaseCapture();
        ui::in.mx = (short)LOWORD(l) * scale;
        ui::in.my = (short)HIWORD(l) * scale;
        ui::in.down = false;
        ui::in.released = true;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_MOUSEWHEEL:
        if (!app_mouse_capture(6)) ui::in.wheel += GET_WHEEL_DELTA_WPARAM(w) / (float)WHEEL_DELTA;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_RBUTTONDOWN: // the Buttons tab waiting for a key: the other mouse buttons
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
        if (app_mouse_capture(m == WM_RBUTTONDOWN ? 3 : m == WM_MBUTTONDOWN ? 2 : GET_XBUTTON_WPARAM(w) == XBUTTON1 ? 4 : 5))
            InvalidateRect(h, nullptr, FALSE);
        return m == WM_XBUTTONDOWN ? TRUE : 0;
    case WM_SYSKEYUP: // a key the Buttons tab took: Alt or F10 let go would open the window menu, which eats the
    case WM_KEYUP:    // next key press, so that WM_SYSKEYUP is not the system's
        if (w == s_taken && s_taken) {
            s_taken = 0;
            if (m == WM_SYSKEYUP) return 0;
        }
        break;
    case WM_SYSKEYDOWN: // Alt, and keys with Alt held
    case WM_KEYDOWN: {
        // the Buttons tab waiting for a key: Shift, Ctrl and Alt as their left or right key
        UINT vk = (UINT)w;
        if (vk == VK_SHIFT) vk = MapVirtualKeyW((l >> 16) & 0xFF, MAPVK_VSC_TO_VK_EX);
        else if (vk == VK_CONTROL) vk = (l & (1 << 24)) ? VK_RCONTROL : VK_LCONTROL;
        else if (vk == VK_MENU) vk = (l & (1 << 24)) ? VK_RMENU : VK_LMENU;
        if (!(l & (1 << 30)) && app_key_capture(key_by_vk(vk), vk == VK_ESCAPE)) {
            s_taken = w;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (m == WM_SYSKEYDOWN) break; // Alt+F4 and the rest: the system's
    }
        if (w == VK_ESCAPE) ui::in.escape = true;
        if (w == VK_RETURN) app_key_enter();
        else if (w == VK_TAB) app_key_nav(GetKeyState(VK_SHIFT) < 0 ? NK_PREV : NK_NEXT);
        else if (w == VK_LEFT || w == VK_RIGHT || w == VK_UP || w == VK_DOWN || w == VK_PRIOR || w == VK_NEXT)
            app_key_nav(w == VK_LEFT ? NK_LEFT : w == VK_RIGHT ? NK_RIGHT : w == VK_UP ? NK_UP : w == VK_DOWN ? NK_DOWN
                : w == VK_PRIOR ? NK_PAGE_UP : NK_PAGE_DOWN);
        else if (w == VK_SPACE && !(l & (1 << 30))) app_key_nav(NK_CHOOSE);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_CHAR:
        if (plat::s_text_input && w < 128) { app_char((wchar_t)w); InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_TIMER: app_timer((int)w); return 0;
    case WM_ACTIVATE:
        if (LOWORD(w) != WA_INACTIVE) app_activated();
        break;
    case WM_APP_MSG: app_message((int)w, (int)l); return 0;
    case WM_CLOSE:
        if (app_can_close()) DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const wchar_t* shot_dir = _wgetenv(L"TB_LAUNCHER_SHOTS");
    // one launcher at a time: a second start brings the first one forward
    // (the updater's test harness runs its own, next to a launcher the player may have open)
    s_mutex = CreateMutexW(nullptr, TRUE, _wgetenv(L"TB_UPDATE_SERVER") ? L"Local\\TeamBuddiesLauncherTest" : L"Local\\TeamBuddiesLauncher");
    if (!shot_dir && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(kClass, nullptr)) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    AppStart st;
    st.dir = exe;
    st.dir.erase(st.dir.find_last_of(L"\\/") + 1);
    std::string dir_a;
    plat::to_ini_path(st.dir, dir_a);
    st.ini = getenv("TB_INI") ? getenv("TB_INI") : dir_a + "teambuddies.ini";
    if (const wchar_t* cd = _wgetenv(L"TB_CARD_DIR")) st.card_dir = cd;
    st.updated = wcsstr(GetCommandLineW(), L"--updated") != nullptr;
    s_show = show;
    app_init(st);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
    // centred on the primary monitor at its DPI
    HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoW(mon, &mi);
    UINT dpi = 96, dpiy = 96;
    typedef HRESULT(WINAPI * GetDpiForMonitor_t)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE sh = LoadLibraryW(L"shcore.dll"))
        if (auto f = (GetDpiForMonitor_t)GetProcAddress(sh, "GetDpiForMonitor")) f(mon, 0, &dpi, &dpiy);
    int ww = (int)(kWinW * dpi / 96), wh = (int)(kWinH * dpi / 96);
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ww) / 2, y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - wh) / 2;
    s_hwnd = CreateWindowExW(0, kClass, L"Team Buddies", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, x, y, ww, wh, nullptr, nullptr, inst, nullptr);
    if (!s_hwnd) return 1;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(s_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    int corners = 2; // DWMWCP_ROUND (Windows 11)
    DwmSetWindowAttribute(s_hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corners, sizeof corners);
    COLORREF border = RGB(0x45, 0x46, 0x4F);
    DwmSetWindowAttribute(s_hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof border);
    SetWindowPos(s_hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    if (!ui::init(s_hwnd)) {
        MessageBoxW(nullptr, L"Direct2D is not available on this PC.", L"Team Buddies", MB_ICONERROR);
        return 1;
    }
    if (shot_dir) {
        std::wstring d = shot_dir;
        if (!d.empty() && d.back() != L'\\' && d.back() != L'/') d += L'\\';
        app_shots(d);
        ui::shutdown();
        return 0;
    }
    ShowWindow(s_hwnd, show);
    app_start();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    ui::shutdown();
    app_shutdown();
    if (s_mutex) CloseHandle(s_mutex);
    return 0;
}
