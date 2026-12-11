// platform.cpp - Win32 window, Direct3D 11 presentation, keyboard (+ SDL3 controllers, gamepad.cpp), XAudio2.
// What the Linux (SDL3) platform layer shares with this one is in platform_common.cpp: logging, screenshots,
// frame pacing, input and the hotkeys.
#include "platform_d3d.h"
#include <bcrypt.h>
#include <dxgi1_6.h>
#include <xaudio2.h>
#include <mmdeviceapi.h>
#include <algorithm>
#include <atomic>
#include <timeapi.h>
#include "platform_common.h"
#include <cmath>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "xaudio2.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "bcrypt.lib")

// ---------------------------------------------------------------- window
static HWND s_hwnd;
static bool s_fullscreen;
static RECT s_saved_rect;
static bool s_focus = true;

void* platform_hwnd() { return s_hwnd; }

// ---------------------------------------------------------------- hooks for platform_common.cpp
long long plat_ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
long long plat_tick_hz() { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }
void plat_sleep_ms(int ms) { Sleep((DWORD)ms); }
// frame waits: a high-resolution waitable timer (Windows 10 1803 and later); without one, Sleep in whole ms
// (timeBeginPeriod(1)) and a longer spin
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
static HANDLE s_wait_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
void plat_sleep_us(long long us) {
    if (us < 0) us = 0;
    LARGE_INTEGER due;
    due.QuadPart = -us * 10; // relative, in 100 ns units
    if (s_wait_timer && SetWaitableTimer(s_wait_timer, &due, 0, nullptr, nullptr, FALSE))
        WaitForSingleObject(s_wait_timer, (DWORD)(us / 1000 + 50));
    else
        Sleep((DWORD)(us / 1000));
}
int plat_sleep_slack_us() { return s_wait_timer ? 500 : 2000; }
void plat_yield() { YieldProcessor(); }
// only for a debugger: with another program listening for debug output (seen while Valorant ran) each call
// can block for seconds
void plat_debug_out(const char* s) { if (IsDebuggerPresent()) OutputDebugStringA(s); }
void plat_error_box(const char* s) { MessageBoxA(nullptr, s, "Team Buddies", MB_OK | MB_ICONERROR); }
void plat_exit(int code) { ExitProcess(code); }
bool plat_focused() { return s_focus; }
bool plat_key(int k) {
    if (const int m = key_mouse(k)) { // a button: only while the pointer is over the picture (not the title bar)
        POINT p;
        RECT r;
        if (m > 5 || !GetCursorPos(&p) || WindowFromPoint(p) != s_hwnd || !ScreenToClient(s_hwnd, &p) ||
            !GetClientRect(s_hwnd, &r) || !PtInRect(&r, p))
            return false;
        int vk = key_info(k).vk; // the left and right buttons as the system has them (swapped for left-handed use)
        if (GetSystemMetrics(SM_SWAPBUTTON) && (vk == VK_LBUTTON || vk == VK_RBUTTON)) vk = vk == VK_LBUTTON ? VK_RBUTTON : VK_LBUTTON;
        return (GetAsyncKeyState(vk) & 0x8000) != 0;
    }
    return k >= 0 && k < KEY_COUNT && (GetAsyncKeyState(key_info(k).vk) & 0x8000) != 0;
}

bool plat_mouse(int& x, int& y, bool& left) {
    POINT pt;
    RECT r;
    // only while the pointer is over this window's picture: a hidden or covered window must not see another
    // window's clicks (as plat_key's mouse buttons)
    if (!s_focus || !s_hwnd || !GetCursorPos(&pt) || WindowFromPoint(pt) != s_hwnd || !ScreenToClient(s_hwnd, &pt) ||
        !GetClientRect(s_hwnd, &r))
        return false;
    if (pt.x < 0 || pt.y < 0 || pt.x >= r.right || pt.y >= r.bottom) return false; // not over the picture
    x = pt.x;
    y = pt.y;
    left = (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0;
    return true;
}

static void resize_swapchain();
static void set_exclusive(bool on);
static bool s_exclusive;          // DXGI exclusive fullscreen requested (display = fullscreen)
static bool s_reenter_exclusive;  // regained focus: DXGI left exclusive mode on alt-tab
static int s_full_mode = DISPLAY_BORDERLESS; // what F11 switches to: borderless or exclusive

static void set_fullscreen(bool on) {
    if (on == s_fullscreen) return;
    if (!on && s_exclusive) set_exclusive(false);
    s_fullscreen = on;
    if (on) {
        GetWindowRect(s_hwnd, &s_saved_rect);
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfo(MonitorFromWindow(s_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtr(s_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(s_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        if (s_full_mode == DISPLAY_FULLSCREEN) set_exclusive(true);
    } else {
        SetWindowLongPtr(s_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(s_hwnd, nullptr, s_saved_rect.left, s_saved_rect.top, s_saved_rect.right - s_saved_rect.left,
                     s_saved_rect.bottom - s_saved_rect.top, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_SHOWWINDOW);
    }
}

void platform_toggle_fullscreen() {
    set_fullscreen(!s_fullscreen);
    g_settings.display = s_fullscreen ? s_full_mode : DISPLAY_WINDOW;
}

void platform_get_window_size(int& w, int& h) {
    RECT r;
    GetClientRect(s_hwnd, &r);
    w = r.right - r.left;
    h = r.bottom - r.top;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CLOSE: platform_request_quit(); return 0;
    case WM_SIZE: resize_swapchain(); return 0;
    case WM_DPICHANGED: // moved to a screen with other scaling (game.manifest: per monitor): the size Windows gives
        if (!s_fullscreen) {
            const RECT* r = (const RECT*)l;
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_ACTIVATE:
        s_focus = LOWORD(w) != WA_INACTIVE;
        if (s_focus && s_exclusive) s_reenter_exclusive = true; // handled on the next present, outside the message
        return 0;
    case WM_SYSKEYDOWN:
        if (w == VK_RETURN && (l & (1 << 29))) { platform_toggle_fullscreen(); return 0; }
        if (w == VK_F10) { // F10 arrives as a system key (it would open the window menu)
            if (!(l & (1 << 30))) hotkey(10, GetKeyState(VK_SHIFT) < 0);
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (!(l & (1 << 30)) && w >= VK_F1 && w <= VK_F12) hotkey((int)(w - VK_F1) + 1, GetKeyState(VK_SHIFT) < 0);
        return 0;
    case WM_CHAR: online_menu_char((u32)w, (l & (1 << 30)) != 0); return 0; // the host address (online_menu.cpp)
    case WM_MOUSEWHEEL: { // whole notches; a precise touchpad's small steps add up to them
        static int acc = 0;
        acc += GET_WHEEL_DELTA_WPARAM(w);
        const int n = acc / WHEEL_DELTA;
        acc -= n * WHEEL_DELTA;
        platform_mouse_wheel(n);
        return 0;
    }
    }
    return DefWindowProc(h, m, w, l);
}

// ---------------------------------------------------------------- d3d11
static ID3D11Device* s_dev;
static ID3D11DeviceContext* s_ctx;
static IDXGISwapChain1* s_swap;
static UINT s_swap_flags;   // DXGI_SWAP_CHAIN_FLAG_*: the same at creation and in every ResizeBuffers
static bool s_tearing;      // vsync off may tear (DXGI 1.5 and the driver allow it; VRR in a window)
static HANDLE s_frame_wait; // the swap chain's frame latency object: waited for once after each Present
static ID3D11RenderTargetView* s_rtv;
static ID3D11VertexShader* s_vs;
static ID3D11PixelShader* s_ps;
static ID3D11SamplerState* s_point, * s_linear;
static ID3D11Buffer* s_cb;
static ID3D11Texture2D* s_sw_tex;
static ID3D11ShaderResourceView* s_sw_srv;
static int s_sw_w, s_sw_h;
// movies with fmv_filter = sharp (present.hlsl ps_fmv_*): the frame deblocked at its own size (0), scaled to the
// size it takes in the window (1), sharpened (2)
static ID3D11PixelShader* s_ps_fmv[3];
static ID3D11Texture2D* s_fmv_tex[3];
static ID3D11ShaderResourceView* s_fmv_srv[3];
static ID3D11RenderTargetView* s_fmv_rtv[3];
static int s_fmv_w[3], s_fmv_h[3];
static bool s_show_exact; // the picture is already at its size in the window: sampled 1:1 with the point sampler
static ID3D11PixelShader* s_ps_overlay;   // the chips over the picture
static ID3D11BlendState* s_blend_premul;
struct OverlayTex { ID3D11Texture2D* tex; ID3D11ShaderResourceView* srv; int w, h; unsigned version; };
static OverlayTex s_ov[15];               // the modern HUD (3), the FPS counter, the notices, the ping, the pause menu, the nicknames (6), the build boxes, the pods
const char* present_backend() { return "DX11"; }
// The FPS counter's GPU time: two timestamp queries around everything drawn between two presents, read back a
// few frames later without waiting for the GPU. -1 until a frame was read (or the driver has no such queries).
struct GpuTimer { ID3D11Query* disjoint, * t0, * t1; int state; }; // state 0 free, 1 open (this frame), 2 waiting
static GpuTimer s_gpu_timer[4];
static int s_gpu_open = -1;        // the slot this frame runs in
static bool s_gpu_timer_off;       // the queries could not be made
static long long s_gpu_sum_us;     // frames read since the counter last asked
static int s_gpu_n, s_gpu_last_us = -1;

static void gpu_timer_read() {
    for (GpuTimer& q : s_gpu_timer) {
        if (q.state != 2) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        UINT64 a, b;
        if (s_ctx->GetData(q.disjoint, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (s_ctx->GetData(q.t0, &a, sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (s_ctx->GetData(q.t1, &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        q.state = 0;
        if (dj.Disjoint || !dj.Frequency || b < a) continue;
        const double us = (double)(b - a) * 1e6 / (double)dj.Frequency;
        if (us > 1e6) continue; // spans a pause (minimized, a load): not a frame
        s_gpu_sum_us += (long long)us;
        s_gpu_n++;
    }
}

// right before Present: this frame's drawing ends here
static void gpu_timer_end() {
    if (s_gpu_open < 0) return;
    GpuTimer& q = s_gpu_timer[s_gpu_open];
    s_ctx->End(q.t1);
    s_ctx->End(q.disjoint);
    q.state = 2;
    s_gpu_open = -1;
}

// right after Present: the next frame's drawing starts here (skipped while every slot still waits for the GPU)
static void gpu_timer_begin() {
    if (s_gpu_timer_off || !g_settings.show_fps) return;
    gpu_timer_read();
    for (int i = 0; i < 4; i++) {
        GpuTimer& q = s_gpu_timer[i];
        if (q.state) continue;
        if (!q.disjoint) {
            D3D11_QUERY_DESC dj = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, ts = {D3D11_QUERY_TIMESTAMP, 0};
            if (FAILED(s_dev->CreateQuery(&dj, &q.disjoint)) || FAILED(s_dev->CreateQuery(&ts, &q.t0)) ||
                FAILED(s_dev->CreateQuery(&ts, &q.t1))) {
                s_gpu_timer_off = true;
                return;
            }
        }
        s_ctx->Begin(q.disjoint);
        s_ctx->End(q.t0);
        q.state = 1;
        s_gpu_open = i;
        return;
    }
}

int present_gpu_us() {
    if (s_gpu_n) { s_gpu_last_us = (int)(s_gpu_sum_us / s_gpu_n); s_gpu_sum_us = 0; s_gpu_n = 0; }
    return s_gpu_last_us;
}

// video memory this process holds on the adapter the game draws with (dedicated memory); -1: DXGI cannot say
static IDXGIAdapter3* s_adapter3;
int present_vram_mb() {
    DXGI_QUERY_VIDEO_MEMORY_INFO info;
    if (!s_adapter3 || FAILED(s_adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return -1;
    return (int)(info.CurrentUsage >> 20);
}

ID3D11Device* d3d_device() { return s_dev; }
ID3D11DeviceContext* d3d_context() { return s_ctx; }

// tools/build_shaders.py precompiles the shaders with the same flags (fxc /O3): change both together
ID3DBlob* d3d_compile(const char* src, const char* entry, const char* target) {
    ID3DBlob* code = nullptr, * err = nullptr;
    HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) fatal("shader compile failed (%s): %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
    if (err) err->Release();
    return code;
}

static bool sha256_hex(const void* data, size_t len, char out[65]) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    unsigned char d[32];
    bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
              BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0)) &&
              BCRYPT_SUCCESS(BCryptHashData(h, (PUCHAR)data, (ULONG)len, 0)) &&
              BCRYPT_SUCCESS(BCryptFinishHash(h, d, sizeof d, 0));
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    for (int i = 0; ok && i < 32; i++) snprintf(out + i * 2, 3, "%02x", d[i]);
    return ok;
}

const DxbcSet* d3d_dxbc(const DxbcSet* set, const char* hlsl, const char* what) {
    const char* force = getenv("TB_SHADER_SOURCE");
    char sha[65] = "";
    const char* why = !set ? "none in this build"
                    : force && *force == '1' ? "TB_SHADER_SOURCE=1"
                    : !sha256_hex(hlsl, strlen(hlsl), sha) ? "no SHA-256"
                    : strcmp(sha, set->hlsl_sha256) ? "made from other HLSL" : nullptr;
    if (why) plog("shaders: compiling the %s shaders (precompiled ones: %s)\n", what, why);
    else plog("shaders: %s shaders precompiled\n", what);
    return why ? nullptr : set;
}

ID3DBlob* d3d_shader(const DxbcSet* set, const char* hlsl, const char* entry, const char* target, const char* prefix) {
    for (size_t i = 0; set && i < set->count; i++) {
        const DxbcBlob& d = set->blobs[i];
        if (strcmp(d.entry, entry) || strcmp(d.target, target) || strcmp(d.prefix, prefix)) continue;
        ID3DBlob* b = nullptr;
        if (FAILED(D3DCreateBlob(d.size, &b))) break;
        memcpy(b->GetBufferPointer(), d.code, d.size);
        return b;
    }
    if (set) plog("shaders: %s (%s) not precompiled, compiling it\n", entry, target);
    return d3d_compile((std::string(prefix) + hlsl).c_str(), entry, target);
}

static const char* k_present_hlsl =
#include "shaders/present_hlsl.inc"
    ;
// the same shaders precompiled (tools/build_shaders.py, with the Windows SDK's fxc); without them, or when they were
// made from other HLSL, they are compiled at start
#if __has_include("shaders/present_dxbc.inc")
#include "shaders/present_dxbc.inc"
static const DxbcSet* const k_present_dxbc = &k_dxbc_present;
#else
static const DxbcSet* const k_present_dxbc = nullptr;
#endif

// the driver was reset or updated, or the GPU went away: the player is told instead of a freeze or a crash
[[noreturn]] static void device_lost() {
    fatal("The graphics device was lost (driver reset or GPU removed, reason %08lX).\nPlease restart the game.",
          (unsigned long)s_dev->GetDeviceRemovedReason());
}
// a swap chain call that failed: a lost device ends the game, anything else is logged (once per call)
static void d3d_failed(HRESULT hr, const char* what) {
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || FAILED(s_dev->GetDeviceRemovedReason()))
        device_lost();
    log_once(what, "display: %s failed (%08lX)\n", what, (unsigned long)hr);
}

// false: no back buffer to draw into (d3d_show tries again each frame)
static bool create_rtv() {
    ID3D11Texture2D* bb = nullptr;
    HRESULT hr = s_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
    if (SUCCEEDED(hr)) {
        hr = s_dev->CreateRenderTargetView(bb, nullptr, &s_rtv);
        bb->Release();
    }
    if (FAILED(hr)) {
        s_rtv = nullptr;
        d3d_failed(hr, "the back buffer");
        return false;
    }
    return true;
}

static void resize_swapchain() {
    if (!s_swap) return;
    if (s_rtv) { s_rtv->Release(); s_rtv = nullptr; }
    s_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    const HRESULT hr = s_swap->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, s_swap_flags);
    if (FAILED(hr)) d3d_failed(hr, "resizing the swap chain"); // the buffers keep their size
    create_rtv();
}

// fullscreen_resolution: that mode of the window's monitor, at the desktop's refresh rate when the monitor
// has it at that size, else the highest; false = no choice made or no such mode (the desktop's mode stays)
static bool chosen_mode(DXGI_MODE_DESC& out) {
    const int w = g_settings.fullscreen_w, h = g_settings.fullscreen_h;
    if (w <= 0 || h <= 0) return false;
    IDXGIOutput* o = nullptr;
    if (FAILED(s_swap->GetContainingOutput(&o))) return false;
    std::vector<DXGI_MODE_DESC> modes;
    UINT n = 0;
    if (SUCCEEDED(o->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &n, nullptr)) && n) {
        modes.resize(n);
        if (FAILED(o->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &n, modes.data()))) n = 0;
        modes.resize(n);
    }
    o->Release();
    const long desk = platform_refresh_hz();
    double best = -1;
    for (const DXGI_MODE_DESC& m : modes) {
        if ((int)m.Width != w || (int)m.Height != h || !m.RefreshRate.Denominator) continue;
        double hz = (double)m.RefreshRate.Numerator / m.RefreshRate.Denominator;
        double score = std::lround(hz) == desk ? 1e6 + hz : hz;
        if (score > best) { best = score; out = m; }
    }
    if (best < 0) plog("display: the monitor has no %dx%d mode, fullscreen keeps the desktop's\n", w, h);
    return best >= 0;
}

// exclusive fullscreen at the desktop's own mode or fullscreen_resolution; falls back to borderless if DXGI refuses
static void set_exclusive(bool on) {
    if (!s_swap) return;
    HRESULT hr = s_swap->SetFullscreenState(on ? TRUE : FALSE, nullptr);
    if (FAILED(hr) && on) { plog("display: exclusive fullscreen refused (%08lX), staying borderless\n", (unsigned long)hr); on = false; }
    s_exclusive = on;
    DXGI_MODE_DESC m;
    if (on && chosen_mode(m)) {
        // in exclusive mode ResizeTarget switches the screen to that mode; WM_SIZE then resizes the buffers
        hr = s_swap->ResizeTarget(&m);
        if (FAILED(hr)) plog("display: %ux%u refused (%08lX), fullscreen keeps the desktop's mode\n", m.Width, m.Height, (unsigned long)hr);
        else plog("display: fullscreen %ux%u at %.2f Hz\n", m.Width, m.Height, (double)m.RefreshRate.Numerator / m.RefreshRate.Denominator);
    }
    resize_swapchain();
}

static bool d3d_init() {
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    UINT flags = 0;
    // laptops with two GPUs: ask for the high-performance one (falls back to the default adapter)
    IDXGIAdapter1* pick = nullptr;
    IDXGIFactory6* f6 = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory6), (void**)&f6))) {
        f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1), (void**)&pick);
        f6->Release();
    }
    HRESULT hr = D3D11CreateDevice(pick, pick ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, &fl, 1,
                                   D3D11_SDK_VERSION, &s_dev, nullptr, &s_ctx);
    if (FAILED(hr) && pick) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, &fl, 1, D3D11_SDK_VERSION, &s_dev, nullptr, &s_ctx);
    if (pick) pick->Release();
    if (FAILED(hr)) return false;
    IDXGIDevice* dxdev;
    IDXGIAdapter* adapter;
    IDXGIFactory2* factory;
    s_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxdev);
    // one frame in flight: a present shows up at the next refresh, so in-between frames land when they were meant to
    IDXGIDevice1* dxdev1 = nullptr;
    if (SUCCEEDED(dxdev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dxdev1))) { dxdev1->SetMaximumFrameLatency(1); dxdev1->Release(); }
    dxdev->GetAdapter(&adapter);
    DXGI_ADAPTER_DESC ad;
    if (SUCCEEDED(adapter->GetDesc(&ad))) plog("gpu: %ls\n", ad.Description);
    adapter->QueryInterface(__uuidof(IDXGIAdapter3), (void**)&s_adapter3); // the FPS counter's video memory
    adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    // three: with one frame waiting for the next refresh (vsync), the GPU can still draw the next one; with two
    // it would wait for the flip, and the emulator's own GPU work behind it (unlocked frame rate)
    sd.BufferCount = 3;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGIFactory5* f5 = nullptr;
    BOOL tear = FALSE;
    if (SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory5), (void**)&f5))) {
        if (FAILED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof tear))) tear = FALSE;
        f5->Release();
    }
    s_tearing = tear != FALSE;
    s_swap_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (s_tearing) s_swap_flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    sd.Flags = s_swap_flags;
    hr = factory->CreateSwapChainForHwnd(s_dev, s_hwnd, &sd, nullptr, nullptr, &s_swap);
    if (FAILED(hr)) { // as before: no flags
        s_swap_flags = sd.Flags = 0;
        s_tearing = false;
        hr = factory->CreateSwapChainForHwnd(s_dev, s_hwnd, &sd, nullptr, nullptr, &s_swap);
    }
    factory->MakeWindowAssociation(s_hwnd, DXGI_MWA_NO_ALT_ENTER);
    factory->Release();
    adapter->Release();
    dxdev->Release();
    if (FAILED(hr)) return false;
    // one frame in flight: the next frame's work starts when the frame before is shown (waited for after Present)
    IDXGISwapChain2* sc2 = nullptr;
    if ((s_swap_flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) &&
        SUCCEEDED(s_swap->QueryInterface(__uuidof(IDXGISwapChain2), (void**)&sc2))) {
        sc2->SetMaximumFrameLatency(1);
        s_frame_wait = sc2->GetFrameLatencyWaitableObject();
        sc2->Release();
    }
    if (s_frame_wait) WaitForSingleObjectEx(s_frame_wait, 100, TRUE); // its first signal: the first frame may start
    plog("display: tearing with vsync off %s, frame latency %s\n", s_tearing ? "allowed" : "not available",
         s_frame_wait ? "waitable" : "device");
    if (!create_rtv()) return false;
    const DxbcSet* pre = d3d_dxbc(k_present_dxbc, k_present_hlsl, "present");
    ID3DBlob* vs = d3d_shader(pre, k_present_hlsl, "vs_main", "vs_5_0");
    ID3DBlob* ps = d3d_shader(pre, k_present_hlsl, "ps_main", "ps_5_0");
    ID3DBlob* po = d3d_shader(pre, k_present_hlsl, "ps_overlay", "ps_5_0");
    s_dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &s_vs);
    s_dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &s_ps);
    s_dev->CreatePixelShader(po->GetBufferPointer(), po->GetBufferSize(), nullptr, &s_ps_overlay);
    vs->Release();
    ps->Release();
    po->Release();
    static const char* const fmv_entry[3] = {"ps_fmv_deblock", "ps_fmv_scale", "ps_fmv_sharpen"};
    for (int i = 0; i < 3; i++) { // without them movies are shown as with fmv_filter = off
        ID3DBlob* b = d3d_shader(pre, k_present_hlsl, fmv_entry[i], "ps_5_0");
        if (FAILED(s_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_ps_fmv[i])))
            s_ps_fmv[i] = nullptr;
        b->Release();
    }
    D3D11_BLEND_DESC bl = {};
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlend = bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    s_dev->CreateBlendState(&bl, &s_blend_premul);
    D3D11_SAMPLER_DESC smp = {};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    s_dev->CreateSamplerState(&smp, &s_point);
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s_dev->CreateSamplerState(&smp, &s_linear);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    s_dev->CreateBuffer(&bd, nullptr, &s_cb);
    return true;
}

static void capture_backbuffer() {
    ID3D11Texture2D* bb = nullptr;
    const HRESULT hr = s_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
    if (FAILED(hr)) { d3d_failed(hr, "the screenshot's back buffer"); return; }
    D3D11_TEXTURE2D_DESC td;
    bb->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    if (SUCCEEDED(s_dev->CreateTexture2D(&td, nullptr, &st))) {
        s_ctx->CopyResource(st, bb);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(s_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            shot_save((const u8*)m.pData, td.Width, td.Height, m.RowPitch);
            s_ctx->Unmap(st, 0);
        }
        st->Release();
    }
    bb->Release();
}

// a chip over the window: the FPS counter in the top-left corner (show_fps), the notices at the top
static void draw_overlay(const FpsOverlay* o, OverlayTex& t) {
    if (!o || !s_ps_overlay || !s_blend_premul) return;
    if (!t.tex || t.w != o->w || t.h != o->h) {
        if (t.srv) t.srv->Release();
        if (t.tex) t.tex->Release();
        t.srv = nullptr;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = o->w;
        td.Height = o->h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init = {o->rgba, (UINT)o->w * 4, 0};
        if (FAILED(s_dev->CreateTexture2D(&td, &init, &t.tex))) { t.tex = nullptr; return; }
        s_dev->CreateShaderResourceView(t.tex, nullptr, &t.srv);
        t.w = o->w;
        t.h = o->h;
        t.version = o->version;
    }
    if (!t.srv) return;
    if (t.version != o->version) {
        s_ctx->UpdateSubresource(t.tex, 0, nullptr, o->rgba, o->w * 4, 0);
        t.version = o->version;
    }
    D3D11_VIEWPORT vp = {(float)o->x, (float)o->y, (float)o->w, (float)o->h, 0, 1};
    s_ctx->RSSetViewports(1, &vp);
    float rect[4] = {0, 0, 1, 1};
    s_ctx->UpdateSubresource(s_cb, 0, nullptr, rect, 0, 0);
    s_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    s_ctx->IASetInputLayout(nullptr);
    s_ctx->VSSetShader(s_vs, nullptr, 0);
    s_ctx->VSSetConstantBuffers(0, 1, &s_cb);
    s_ctx->PSSetShader(s_ps_overlay, nullptr, 0);
    s_ctx->PSSetShaderResources(0, 1, &t.srv);
    s_ctx->PSSetSamplers(0, 1, &s_point);
    s_ctx->OMSetBlendState(s_blend_premul, nullptr, 0xFFFFFFFF);
    s_ctx->OMSetDepthStencilState(nullptr, 0);
    s_ctx->RSSetState(nullptr);
    s_ctx->Draw(4, 0);
    ID3D11ShaderResourceView* none = nullptr;
    s_ctx->PSSetShaderResources(0, 1, &none);
    s_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
}

void d3d_present_texture(ID3D11ShaderResourceView* srv, float u0, float v0, float u1, float v1, int src_w, int src_h, int native_h, bool enabled) {
    g_sync_interval = 1;
    d3d_show(srv, u0, v0, u1, v1, src_w, src_h, native_h, enabled);
    platform_frame_pace();
    platform_pump();
}

// the last picture shown, for platform_reshow (the texture keeps it while no frame runs)
static struct { ID3D11ShaderResourceView* srv; float u0, v0, u1, v1; int w, h, native_h; bool enabled, exact, set; } s_last;
static bool s_reshow, s_reshow_shot;

bool d3d_show(ID3D11ShaderResourceView* srv, float u0, float v0, float u1, float v1, int src_w, int src_h, int native_h, bool enabled) {
    if (!s_reshow) s_last = {srv, u0, v0, u1, v1, src_w, src_h, native_h, enabled, s_show_exact, true};
    if (s_reenter_exclusive && s_focus) {
        s_reenter_exclusive = false;
        BOOL fs = FALSE;
        if (SUCCEEDED(s_swap->GetFullscreenState(&fs, nullptr)) && !fs) set_exclusive(true);
    }
    int ww, wh;
    platform_get_window_size(ww, wh);
    if (ww <= 0 || wh <= 0) return false; // minimized: nothing to draw
    if (!s_rtv && !create_rtv()) return false;
    update_widescreen_factor(ww, wh);
    update_screen_scale(ww, wh);
    float black[4] = {0, 0, 0, 1};
    s_ctx->OMSetRenderTargets(1, &s_rtv, nullptr);
    s_ctx->ClearRenderTargetView(s_rtv, black);
    if (enabled && srv && src_w > 0 && src_h > 0) {
        double vw, vh;
        picture_size(ww, wh, native_h, vw, vh);
        D3D11_VIEWPORT vp = {(float)std::floor((ww - vw) / 2), (float)std::floor((wh - vh) / 2), (float)vw, (float)vh, 0, 1};
        s_ctx->RSSetViewports(1, &vp);
        float rect[4] = {u0, v0, u1, v1};
        s_ctx->UpdateSubresource(s_cb, 0, nullptr, rect, 0, 0);
        s_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        s_ctx->IASetInputLayout(nullptr);
        s_ctx->VSSetShader(s_vs, nullptr, 0);
        s_ctx->VSSetConstantBuffers(0, 1, &s_cb);
        s_ctx->PSSetShader(s_ps, nullptr, 0);
        s_ctx->PSSetShaderResources(0, 1, &srv);
        ID3D11SamplerState* smp = g_settings.bilinear && !s_show_exact ? s_linear : s_point;
        s_ctx->PSSetSamplers(0, 1, &smp);
        s_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        s_ctx->OMSetDepthStencilState(nullptr, 0);
        s_ctx->RSSetState(nullptr);
        s_ctx->Draw(4, 0);
        ID3D11ShaderResourceView* none = nullptr;
        s_ctx->PSSetShaderResources(0, 1, &none);
    }
    const FpsOverlay* hud[4] = {};
    hud_modern_overlays(ww, wh, hud);
    const FpsOverlay* tags[6] = {};
    nametag_overlays(ww, wh, tags);
    for (int i = 0; i < 6; i++) draw_overlay(tags[i], s_ov[7 + i]); // under the HUD
    for (int i = 0; i < 3; i++) draw_overlay(hud[i], s_ov[i]);
    draw_overlay(hud[3], s_ov[14]);
    draw_overlay(fps_overlay(wh), s_ov[3]);
    draw_overlay(notice_overlay(ww, wh), s_ov[4]);
    draw_overlay(ping_overlay(ww, wh), s_ov[5]);
    draw_overlay(online_pause_overlay(ww, wh), s_ov[6]);
    draw_overlay(build_hud_overlay(ww, wh), s_ov[13]);
    if (s_reshow ? s_reshow_shot : shot_due()) capture_backbuffer();
    gpu_timer_end();
    LARGE_INTEGER p0, p1;
    QueryPerformanceCounter(&p0);
    const bool tear = !g_settings.vsync && s_tearing && !s_exclusive; // invalid in exclusive fullscreen
    HRESULT pr = s_swap->Present(g_settings.vsync ? g_sync_interval : 0, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (pr == DXGI_ERROR_INVALID_CALL && tear) {
        plog("display: present with tearing refused, vsync off no longer tears\n");
        s_tearing = false;
    }
    if (s_frame_wait) WaitForSingleObjectEx(s_frame_wait, 100, TRUE); // once per Present, or latency creeps up
    QueryPerformanceCounter(&p1);
    g_present_wait = p1.QuadPart - p0.QuadPart;
    g_present_waited += g_present_wait;
    if (pr == DXGI_ERROR_DEVICE_REMOVED || pr == DXGI_ERROR_DEVICE_RESET) device_lost(); // driver crash or update
    gpu_timer_begin();
    if (!s_reshow) fps_frame_presented();
    return true;
}

void platform_reshow(bool shot) {
    if (!s_last.set) return;
    const long long wait = g_present_wait; // the pacing reads the real presents' only
    s_reshow = true;
    s_reshow_shot = shot;
    s_show_exact = s_last.exact;
    d3d_show(s_last.srv, s_last.u0, s_last.v0, s_last.u1, s_last.v1, s_last.w, s_last.h, s_last.native_h,
             s_last.enabled);
    s_show_exact = false;
    s_reshow = false;
    g_present_wait = wait;
}

// a CPU-made picture into s_sw_tex
static void sw_upload(const u32* rgba, int w, int h, int stride) {
    if (w != s_sw_w || h != s_sw_h || !s_sw_tex) {
        if (s_sw_srv) s_sw_srv->Release();
        if (s_sw_tex) s_sw_tex->Release();
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        s_dev->CreateTexture2D(&td, nullptr, &s_sw_tex);
        s_dev->CreateShaderResourceView(s_sw_tex, nullptr, &s_sw_srv);
        s_sw_w = w;
        s_sw_h = h;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(s_ctx->Map(s_sw_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        for (int y = 0; y < h; y++) memcpy((u8*)m.pData + y * m.RowPitch, rgba + y * stride, w * 4);
        s_ctx->Unmap(s_sw_tex, 0);
    }
}

void platform_present_image(const u32* rgba, int w, int h, int stride, bool enabled) {
    sw_upload(rgba, w, h, stride);
    d3d_present_texture(s_sw_srv, 0, 0, 1, 1, w, h, h, enabled);
}

static bool fmv_target(int i, int w, int h) {
    if (s_fmv_tex[i] && s_fmv_w[i] == w && s_fmv_h[i] == h) return true;
    if (s_fmv_rtv[i]) s_fmv_rtv[i]->Release();
    if (s_fmv_srv[i]) s_fmv_srv[i]->Release();
    if (s_fmv_tex[i]) s_fmv_tex[i]->Release();
    s_fmv_rtv[i] = nullptr;
    s_fmv_srv[i] = nullptr;
    s_fmv_tex[i] = nullptr;
    s_fmv_w[i] = s_fmv_h[i] = 0;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    HRESULT hr = s_dev->CreateTexture2D(&td, nullptr, &s_fmv_tex[i]);
    if (SUCCEEDED(hr)) hr = s_dev->CreateShaderResourceView(s_fmv_tex[i], nullptr, &s_fmv_srv[i]);
    if (SUCCEEDED(hr)) hr = s_dev->CreateRenderTargetView(s_fmv_tex[i], nullptr, &s_fmv_rtv[i]);
    if (FAILED(hr)) {
        if (s_fmv_srv[i]) s_fmv_srv[i]->Release();
        if (s_fmv_tex[i]) s_fmv_tex[i]->Release();
        s_fmv_srv[i] = nullptr;
        s_fmv_tex[i] = nullptr;
        s_fmv_rtv[i] = nullptr;
        log_once("gpu fmv", "gpu: no movie filter texture %dx%d (%08lX)\n", w, h, (unsigned long)hr);
        return false;
    }
    s_fmv_w[i] = w;
    s_fmv_h[i] = h;
    return true;
}

static void fmv_pass(int i, ID3D11ShaderResourceView* src) {
    s_ctx->OMSetRenderTargets(1, &s_fmv_rtv[i], nullptr);
    D3D11_VIEWPORT vp = {0, 0, (float)s_fmv_w[i], (float)s_fmv_h[i], 0, 1};
    s_ctx->RSSetViewports(1, &vp);
    s_ctx->PSSetShader(s_ps_fmv[i], nullptr, 0);
    s_ctx->PSSetShaderResources(0, 1, &src);
    s_ctx->Draw(4, 0);
    ID3D11ShaderResourceView* none = nullptr;
    s_ctx->PSSetShaderResources(0, 1, &none);
}

// fmv_filter = sharp: the movie frame in s_sw_tex (w x h) through the three passes at the size the picture takes
// in the window; nullptr (shown as it is) when the filter is off, missing, or the picture is not drawn larger
static ID3D11ShaderResourceView* fmv_filter(int w, int h, int& ow, int& oh) {
    if (!g_settings.fmv_sharp || !s_ps_fmv[0] || !s_ps_fmv[1] || !s_ps_fmv[2] || !s_sw_srv) return nullptr;
    int ww, wh;
    platform_get_window_size(ww, wh);
    if (ww <= 0 || wh <= 0) return nullptr;
    double vw, vh;
    picture_size(ww, wh, h, vw, vh);
    ow = std::min((int)std::lround(vw), 16384);
    oh = std::min((int)std::lround(vh), 16384);
    if (ow <= w && oh <= h) return nullptr;
    if (!fmv_target(0, w, h) || !fmv_target(1, ow, oh) || !fmv_target(2, ow, oh)) return nullptr;
    float rect[4] = {0, 0, 1, 1};
    s_ctx->UpdateSubresource(s_cb, 0, nullptr, rect, 0, 0);
    s_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    s_ctx->IASetInputLayout(nullptr);
    s_ctx->VSSetShader(s_vs, nullptr, 0);
    s_ctx->VSSetConstantBuffers(0, 1, &s_cb);
    s_ctx->PSSetSamplers(0, 1, &s_point);
    s_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    s_ctx->OMSetDepthStencilState(nullptr, 0);
    s_ctx->RSSetState(nullptr);
    fmv_pass(0, s_sw_srv);
    fmv_pass(1, s_fmv_srv[0]);
    fmv_pass(2, s_fmv_srv[1]);
    return s_fmv_srv[2];
}

void platform_present_movie(const u32* rgba, int w, int h, int stride, bool enabled) {
    sw_upload(rgba, w, h, stride);
    int ow = 0, oh = 0;
    ID3D11ShaderResourceView* f = enabled ? fmv_filter(w, h, ow, oh) : nullptr;
    if (!f) {
        d3d_present_texture(s_sw_srv, 0, 0, 1, 1, w, h, h, enabled);
        return;
    }
    s_show_exact = true;
    d3d_present_texture(f, 0, 0, 1, 1, ow, oh, h, enabled);
    s_show_exact = false;
}

void platform_show_window() {
    if (!s_hwnd) return;
    ShowWindow(s_hwnd, SW_SHOW);
    SetForegroundWindow(s_hwnd);
    if (g_settings.display != DISPLAY_WINDOW) { // fullscreen waited for the window to show
        s_full_mode = g_settings.display;
        set_fullscreen(true);
    }
}

void platform_hide_window() {
    if (!s_hwnd) return;
    if (g_settings.display != DISPLAY_WINDOW) set_fullscreen(false); // it comes back as it was (platform_show_window)
    ShowWindow(s_hwnd, SW_HIDE);
}

void platform_hold_frame() {
    s_ctx->Flush(); // the frame's drawing goes to the GPU as a present would send it
    platform_frame_pace();
    platform_pump();
}

// the exact refresh rate of the screen GDI calls `device` (\\.\DISPLAY1): its display path's rational rate
// (59.94 Hz is 60000/1001, which the mode's whole number calls 59); 0 when Windows does not say
static double exact_rate(const wchar_t* device) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np) return 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS)
        return 0; // a screen came or went meanwhile: the next check
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name = {};
        name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        name.header.size = sizeof name;
        name.header.adapterId = paths[i].sourceInfo.adapterId;
        name.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS) continue;
        if (std::wstring(name.viewGdiDeviceName) != device) continue;
        const DISPLAYCONFIG_RATIONAL r = paths[i].targetInfo.refreshRate;
        if (r.Numerator && r.Denominator) return (double)r.Numerator / r.Denominator;
    }
    return 0;
}

// refresh rate of the monitor the window is on (checked at most once a second)
static std::atomic<double> s_hz_exact{0}; // the same, not rounded (exact_rate)
int platform_refresh_hz() {
    static int hz = 60;
    static ULONGLONG last = 0;
    ULONGLONG now = GetTickCount64();
    if (last && now - last < 1000) return hz;
    last = now;
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof mi;
    DEVMODEW dm = {};
    dm.dmSize = sizeof dm;
    static std::wstring asked; // the screen and mode exact_rate was last asked for (slow on some drivers)
    if (GetMonitorInfoW(MonitorFromWindow(s_hwnd, MONITOR_DEFAULTTONEAREST), &mi) &&
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
        hz = (int)dm.dmDisplayFrequency;
        const std::wstring now_on = std::wstring(mi.szDevice) + L" " + std::to_wstring(dm.dmPelsWidth) + L"x" +
                                    std::to_wstring(dm.dmPelsHeight) + L"@" + std::to_wstring(dm.dmDisplayFrequency);
        if (now_on != asked) {
            asked = now_on;
            s_hz_exact = exact_rate(mi.szDevice);
            plog("display: %d Hz (exactly %.4f)\n", hz, s_hz_exact.load());
        }
    }
    return hz;
}

// the exact rate, for the game to follow the screen (platform_common.cpp pace_hz); 0 = not known or a hidden test
// run: the game keeps its own rate (a rounded rate is never used: 60 for a 59.94 Hz screen drifts a frame a minute)
double platform_refresh_exact() {
    if (!s_hwnd || hidden_run()) return 0;
    platform_refresh_hz();
    return s_hz_exact;
}

// the clipboard's text, for pasting a room code or an address (online_menu.cpp, WM_CHAR 22); "" when there is none
std::string platform_clipboard_text() {
    std::string out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_TEXT)) {
        if (const char* p = (const char*)GlobalLock(h)) {
            for (; *p && out.size() < 256; p++) out += *p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

bool platform_pump_messages() {
    MSG msg;
    while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return !platform_quit_requested();
}

void platform_set_title(const char* text) { if (s_hwnd) SetWindowTextA(s_hwnd, text); }

bool platform_pump() {
    MSG msg;
    while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    poll_input();
    platform_quit_if_requested();
    return true;
}

// ---------------------------------------------------------------- audio
static IXAudio2* s_xa;
static IXAudio2MasteringVoice* s_master;
static IXAudio2SourceVoice* s_src;
static const int AUDIO_BUFS = 32; // a ring of AUDIO_CHUNK blocks: at most AUDIO_MOST (21 blocks) + 1 are queued
static s16 s_abuf[AUDIO_BUFS][AUDIO_CHUNK * 2];
static int s_abuf_i, s_afill;
static double s_aratio = 1.0; // the voice plays this much faster (platform_audio_step)

// Audio survives device loss and default-device switches (headset plugged/unplugged): XAudio2 reports
// a critical error, the MMDevice notifier reports a new default device; both just flag a rebuild that
// platform_audio_push() performs on the emulation thread.
static std::atomic<bool> s_audio_reset{false};

struct AudioEngineCallback : IXAudio2EngineCallback {
    // declared as the SDK declares them (STDMETHOD_ adds __declspec(nothrow), which clang wants on overrides too)
    STDMETHOD_(void, OnProcessingPassStart)() override {}
    STDMETHOD_(void, OnProcessingPassEnd)() override {}
    STDMETHOD_(void, OnCriticalError)(HRESULT) override { s_audio_reset = true; } // XAudio2 thread: flag only
};
static AudioEngineCallback s_audio_cb;

struct DeviceNotifier : IMMNotificationClient {
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) { *out = this; return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole) s_audio_reset = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};
static DeviceNotifier s_dev_notifier;

static void audio_shutdown() {
    if (s_src) { s_src->DestroyVoice(); s_src = nullptr; }
    if (s_master) { s_master->DestroyVoice(); s_master = nullptr; }
    if (s_xa) { s_xa->UnregisterForCallbacks(&s_audio_cb); s_xa->Release(); s_xa = nullptr; }
}

static bool audio_init() {
    if (hidden_run()) return false; // silent
    static bool notifier = false;
    if (!notifier) {
        notifier = true;
        IMMDeviceEnumerator* en = nullptr;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))))
            en->RegisterEndpointNotificationCallback(&s_dev_notifier); // kept for the process lifetime
    }
    if (FAILED(XAudio2Create(&s_xa, 0, XAUDIO2_DEFAULT_PROCESSOR))) { s_xa = nullptr; return false; }
    s_xa->RegisterForCallbacks(&s_audio_cb);
    if (FAILED(s_xa->CreateMasteringVoice(&s_master))) { s_master = nullptr; audio_shutdown(); return false; }
    WAVEFORMATEX wf = {};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 44100;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = 44100 * 4;
    if (FAILED(s_xa->CreateSourceVoice(&s_src, &wf))) { s_src = nullptr; audio_shutdown(); return false; }
    s_aratio = 1.0;
    s_src->Start(0);
    return true;
}

// rebuild after a device change; with no device, retry every ~2 s so plugging one in works
static void audio_recover() {
    static ULONGLONG next_try = 0;
    if (s_audio_reset.exchange(false)) { plog("audio: device changed or lost, reopening\n"); audio_shutdown(); next_try = 0; }
    ULONGLONG now = GetTickCount64();
    if (s_src || now < next_try) return;
    next_try = now + 2000;
    if (audio_init()) plog("audio: output opened\n");
}

int platform_audio_queued() {
    if (!s_src) return 0;
    XAUDIO2_VOICE_STATE vs;
    s_src->GetState(&vs, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return (int)vs.BuffersQueued * AUDIO_CHUNK;
}

int g_dbg_audio_peak;
void platform_audio_push(const s16* stereo, int frames) {
    for (int i = 0; i < frames * 2; i++) { int a = stereo[i] < 0 ? -stereo[i] : stereo[i]; if (a > g_dbg_audio_peak) g_dbg_audio_peak = a; }
    if (!s_src || s_audio_reset) audio_recover();
    if (!s_src) return;
    for (int i = 0; i < frames; i++) {
        s_abuf[s_abuf_i][s_afill * 2] = stereo[i * 2];
        s_abuf[s_abuf_i][s_afill * 2 + 1] = stereo[i * 2 + 1];
        if (++s_afill == AUDIO_CHUNK) {
            s_afill = 0;
            const AudioStep st = platform_audio_step(platform_audio_queued());
            if (st.ratio != s_aratio && SUCCEEDED(s_src->SetFrequencyRatio((float)st.ratio))) s_aratio = st.ratio;
            static const s16 zero[AUDIO_CHUNK * 2] = {}; // silence: the same block queued as often as needed
            XAUDIO2_BUFFER b = {};
            b.AudioBytes = AUDIO_CHUNK * 4;
            for (int k = 0; k < st.silence / AUDIO_CHUNK; k++) {
                b.pAudioData = (const BYTE*)zero;
                s_src->SubmitSourceBuffer(&b);
            }
            if (st.take) {
                b.pAudioData = (const BYTE*)s_abuf[s_abuf_i];
                s_src->SubmitSourceBuffer(&b);
                s_abuf_i = (s_abuf_i + 1) % AUDIO_BUFS;
            }
        }
    }
}

// ---------------------------------------------------------------- hang watchdog (debugging aid)
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#include <psapi.h>
#pragma comment(lib, "psapi.lib")

int platform_private_mb() {
    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof pmc);
    return (int)(pmc.PrivateUsage >> 20);
}
extern u64 g_dbg_frames, g_dbg_exceptions;
static HANDLE s_main_thread;

// symbolized stack of a thread (from its context) into the log
static void log_stack(HANDLE thread, CONTEXT ctx) {
    static bool sym = false;
    HANDLE proc = GetCurrentProcess();
    if (!sym) { SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS); SymInitialize(proc, nullptr, TRUE); sym = true; }
    STACKFRAME64 sf = {};
    sf.AddrPC.Offset = ctx.Rip; sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Offset = ctx.Rbp; sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Offset = ctx.Rsp; sf.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 40; i++) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &sf, &ctx, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) break;
        char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
        si->SizeOfStruct = sizeof(SYMBOL_INFO);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        if (SymFromAddr(proc, sf.AddrPC.Offset, &disp, si)) plog("  %s+0x%llX\n", si->Name, disp);
        else plog("  %016llX\n", sf.AddrPC.Offset);
    }
    plog("  cpu: ra=%08X sp=%08X v0=%08X a0=%08X a1=%08X sr=%08X istat=%03X imask=%03X frame=%llu\n", g_cpu.r[31], g_cpu.r[29],
         g_cpu.r[2], g_cpu.r[4], g_cpu.r[5], g_cpu.cop0[12], g_istat, g_imask, g_dbg_frames);
}

// debugging aid: where the emulation thread is right now (native frames name the recompiled functions)
void platform_log_stack_here() {
    CONTEXT ctx = {};
    RtlCaptureContext(&ctx);
    log_stack(GetCurrentThread(), ctx);
}

static LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    plog("CRASH: exception %08lX at %p\n", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
    log_stack(GetCurrentThread(), *ep->ContextRecord);
    if (!hidden_run()) MessageBoxA(nullptr, "Team Buddies crashed. Details were written to teambuddies.log.", "Team Buddies", MB_OK | MB_ICONERROR);
    return EXCEPTION_EXECUTE_HANDLER;
}

static std::atomic<u32> s_alive; // platform_watchdog_alive
void platform_watchdog_alive() { s_alive.fetch_add(1, std::memory_order_relaxed); }

static DWORD WINAPI watchdog(void*) {
    u64 last = 0;
    u32 last_alive = 0;
    int stuck = 0;
    bool dumped = false;
    for (;;) {
        Sleep(1000);
        // progress = frames advance and interrupts keep being taken, or a wait on purpose goes round (netplay waiting
        // for a player logs that itself; a wait that hangs stops going round, and then this still fires)
        static u64 last_frames;
        const u32 alive = s_alive.load(std::memory_order_relaxed);
        bool moving = (g_dbg_frames != last_frames && g_dbg_exceptions != last) || alive != last_alive;
        last_frames = g_dbg_frames;
        last = g_dbg_exceptions;
        last_alive = alive;
        if (moving) { stuck = 0; dumped = false; continue; }
        if (++stuck < 3 || dumped) continue;
        dumped = true;
        SuspendThread(s_main_thread);
        CONTEXT ctx = {};
        ctx.ContextFlags = CONTEXT_FULL;
        GetThreadContext(s_main_thread, &ctx);
        plog("watchdog: no frame for 3 s, main thread stack:\n");
        log_stack(s_main_thread, ctx);
        ResumeThread(s_main_thread);
    }
}

u32 g_watch_lo, g_watch_len;

void watch_hit(u32 a, u32 v, int size) {
    static const long long from = getenv("TB_WATCH_FROM") ? atoll(getenv("TB_WATCH_FROM")) : 0; // from that vblank on
    if ((long long)g_dbg_frames < from) return;
    static int hits = 0;
    if (++hits > 20) return;
    static bool sym = false;
    HANDLE proc = GetCurrentProcess();
    if (!sym) { SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS); SymInitialize(proc, nullptr, TRUE); sym = true; }
    plog("watch: write%d %08X = %08X (frame %llu, ra=%08X sp=%08X)\n", size * 8, a, v, g_dbg_frames, g_cpu.r[31], g_cpu.r[29]);
    void* frames[24];
    USHORT n = RtlCaptureStackBackTrace(0, 24, frames, nullptr);
    for (USHORT i = 1; i < n; i++) {
        char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* si = (SYMBOL_INFO*)buf;
        si->SizeOfStruct = sizeof(SYMBOL_INFO);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        if (SymFromAddr(proc, (DWORD64)frames[i], &disp, si)) plog("    %s+0x%llX\n", si->Name, disp);
    }
}

void platform_start_watchdog() {
    if (const char* w = getenv("TB_WATCH")) {
        unsigned lo = 0, len = 4;
        sscanf(w, "%x:%x", &lo, &len);
        g_watch_lo = lo & RAM_MASK;
        g_watch_len = len;
        plog("watching writes to %06X..%06X\n", g_watch_lo, g_watch_lo + g_watch_len);
    }
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    SetUnhandledExceptionFilter(crash_filter);
}

// ---------------------------------------------------------------- init
// the window as large as Windows showed it before the game was DPI aware (window_width x window_height at 100 %,
// 1.5x at 150 %), but sharp: sized in the pixels of its screen
static void size_for_dpi() {
    using DpiFn = UINT(WINAPI*)(HWND);
    using AdjustFn = BOOL(WINAPI*)(RECT*, DWORD, BOOL, DWORD, UINT);
    const HMODULE u = GetModuleHandleA("user32.dll");
    const auto dpi_of = reinterpret_cast<DpiFn>(reinterpret_cast<void*>(GetProcAddress(u, "GetDpiForWindow")));
    const auto adjust =
        reinterpret_cast<AdjustFn>(reinterpret_cast<void*>(GetProcAddress(u, "AdjustWindowRectExForDpi")));
    const UINT dpi = dpi_of ? dpi_of(s_hwnd) : 96; // Windows 10 1607 and later
    if (dpi <= 96 || !adjust) return;
    RECT r = {0, 0, MulDiv(g_settings.window_w, (int)dpi, 96), MulDiv(g_settings.window_h, (int)dpi, 96)};
    adjust(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    const int w = r.right - r.left, h = r.bottom - r.top;
    SetWindowPos(s_hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    plog("display: screen scaling %u %%, window %dx%d\n", dpi * 100 / 96, w, h);
}

bool platform_init() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1); // 1 ms Sleep for the frame pacing
    gamepad_init();
    WNDCLASSA wc = {};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(1));
    wc.lpszClassName = "TeamBuddiesWnd";
    RegisterClassA(&wc);
    RECT r = {0, 0, g_settings.window_w, g_settings.window_h};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    s_hwnd = CreateWindowA("TeamBuddiesWnd", "Team Buddies", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (!s_hwnd) return false;
    // test harness: TB_HIDDEN runs without showing the window (no focus taken), without sound and at low CPU
    // and GPU priority, so a test doesn't disturb whoever is using the PC
    const bool hidden = hidden_run();
    if (!hidden) size_for_dpi(); // hidden test runs keep window_width x window_height pixels
    if (hidden) SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    else if (!launcher_background()) ShowWindow(s_hwnd, SW_SHOW); // --background: shown when the match begins
    if (!d3d_init()) fatal("Direct3D 11 is not available");
    if (hidden) {
        IDXGIDevice* dx = nullptr;
        if (SUCCEEDED(s_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx))) { dx->SetGPUThreadPriority(-7); dx->Release(); }
        plog("hidden test run: no window, no sound, low priority\n");
    } else if (g_settings.display != DISPLAY_WINDOW && !launcher_background()) { // --background: at the match
        s_full_mode = g_settings.display;
        set_fullscreen(true);
    }
    if (!hidden && !audio_init()) plog("audio: XAudio2 unavailable, running without sound\n");
    g_gpu_widescreen_hack = g_settings.widescreen;
    return true;
}

void platform_shutdown() {
    if (s_exclusive && s_swap) s_swap->SetFullscreenState(FALSE, nullptr); // DXGI requires leaving exclusive mode first
    if (s_frame_wait) { CloseHandle(s_frame_wait); s_frame_wait = nullptr; }
    if (s_src) s_src->DestroyVoice();
    if (s_master) s_master->DestroyVoice();
    if (s_xa) s_xa->Release();
}
