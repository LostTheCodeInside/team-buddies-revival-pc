// ui_d2d.cpp - the launcher's drawing on Direct2D/DirectWrite (Windows); the widgets are in ui.cpp.
#include "ui_backend.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace ui {
static HWND s_hwnd;
static ID2D1Factory* s_d2d;
static IDWriteFactory* s_dw;
static ID2D1HwndRenderTarget* s_hwnd_rt;
static ID2D1RenderTarget* s_rt;   // the window's target, or a WIC bitmap while taking a snapshot
static bool s_snap;
static ID2D1SolidColorBrush* s_brush;
static IDWriteTextFormat* s_fmt[F_COUNT];
static IDWriteInlineObject* s_ellipsis[F_COUNT];
static float s_dpi = 96;
static double s_last_t;

template <class T> static void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

static D2D1_COLOR_F c2d(u32 c) {
    return D2D1::ColorF(((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, ((c >> 24) & 255) / 255.0f);
}
static D2D1_RECT_F r2d(Rc r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); }

static std::wstring pick_family(IDWriteFontCollection* fc, std::initializer_list<const wchar_t*> names) {
    for (const wchar_t* n : names) {
        UINT32 idx;
        BOOL found = FALSE;
        if (SUCCEEDED(fc->FindFamilyName(n, &idx, &found)) && found) return n;
    }
    return L"Segoe UI";
}

static bool create_target() {
    RECT rc;
    GetClientRect(s_hwnd, &rc);
    D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties();
    p.dpiX = p.dpiY = s_dpi;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(s_hwnd, D2D1::SizeU(rc.right, rc.bottom));
    if (FAILED(s_d2d->CreateHwndRenderTarget(p, hp, &s_hwnd_rt))) return false;
    s_rt = s_hwnd_rt;
    s_rt->CreateSolidColorBrush(D2D1::ColorF(0), &s_brush);
    s_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return true;
}

bool init(void* window) {
    HWND hwnd = (HWND)window;
    s_hwnd = hwnd;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &s_d2d))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&s_dw))) return false;
    IDWriteFontCollection* fc = nullptr;
    s_dw->GetSystemFontCollection(&fc);
    std::wstring textf = pick_family(fc, {L"Segoe UI Variable Text", L"Segoe UI"});
    std::wstring dispf = pick_family(fc, {L"Segoe UI Variable Display", L"Segoe UI"});
    std::wstring markf = pick_family(fc, {L"Segoe UI Black", L"Segoe UI"});
    std::wstring iconf = pick_family(fc, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"});
    fc->Release();
    struct Spec { const std::wstring* fam; float size; DWRITE_FONT_WEIGHT w; };
    const Spec spec[F_COUNT] = {
        {&textf, 15, DWRITE_FONT_WEIGHT_NORMAL},    // F_BODY
        {&textf, 13, DWRITE_FONT_WEIGHT_NORMAL},    // F_BODY_SMALL
        {&textf, 14, DWRITE_FONT_WEIGHT_SEMI_BOLD}, // F_LABEL
        {&textf, 12, DWRITE_FONT_WEIGHT_SEMI_BOLD}, // F_LABEL_SMALL
        {&textf, 16, DWRITE_FONT_WEIGHT_SEMI_BOLD}, // F_TITLE
        {&dispf, 22, DWRITE_FONT_WEIGHT_SEMI_BOLD}, // F_TITLE_LARGE
        {&dispf, 30, DWRITE_FONT_WEIGHT_SEMI_BOLD}, // F_HEADLINE
        {&dispf, 42, DWRITE_FONT_WEIGHT_BOLD},      // F_DISPLAY
        {&markf, 27, DWRITE_FONT_WEIGHT_BLACK},     // F_WORDMARK
        {&iconf, 16, DWRITE_FONT_WEIGHT_NORMAL},    // F_ICON
        {&iconf, 20, DWRITE_FONT_WEIGHT_NORMAL},    // F_ICON_LARGE
    };
    for (int i = 0; i < F_COUNT; i++) {
        if (FAILED(s_dw->CreateTextFormat(spec[i].fam->c_str(), nullptr, spec[i].w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                          spec[i].size, L"en-us", &s_fmt[i])))
            return false;
        s_dw->CreateEllipsisTrimmingSign(s_fmt[i], &s_ellipsis[i]);
    }
    UINT dpi = GetDpiForWindow(hwnd);
    s_dpi = dpi ? (float)dpi : 96.0f;
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    s_last_t = (double)t.QuadPart / f.QuadPart;
    return create_target();
}

void shutdown() {
    for (int i = 0; i < F_COUNT; i++) { release(s_ellipsis[i]); release(s_fmt[i]); }
    release(s_brush);
    release(s_hwnd_rt);
    s_rt = nullptr;
    release(s_dw);
    release(s_d2d);
}

void on_resize() {
    if (!s_hwnd_rt) return;
    RECT rc;
    GetClientRect(s_hwnd, &rc);
    s_hwnd_rt->Resize(D2D1::SizeU(rc.right, rc.bottom));
}

void set_dpi(float dpi) {
    s_dpi = dpi;
    if (s_hwnd_rt) s_hwnd_rt->SetDpi(dpi, dpi);
    on_resize();
}

bool begin_frame() {
    if (!s_rt && !create_target()) return false;
    if (s_snap) { // fixed size, no window involved
        detail::frame_start(1.0, true);
        s_rt->BeginDraw();
        s_rt->SetTransform(D2D1::Matrix3x2F::Identity());
        s_rt->Clear(c2d(col::surface));
        return true;
    }
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    double now = (double)t.QuadPart / f.QuadPart;
    detail::frame_start(std::clamp(now - s_last_t, 0.0, 0.1), false);
    s_last_t = now;
    RECT rc;
    GetClientRect(s_hwnd, &rc);
    W = rc.right * 96.0f / s_dpi;
    H = rc.bottom * 96.0f / s_dpi;
    s_rt->BeginDraw();
    s_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    s_rt->Clear(c2d(col::surface));
    return true;
}

void end_frame() {
    HRESULT hr = s_rt->EndDraw();
    bool lost = false;
    if (hr == D2DERR_RECREATE_TARGET && !s_snap) { release(s_brush); release(s_hwnd_rt); s_rt = nullptr; lost = true; }
    const bool again = detail::frame_finish();
    if (!s_snap && (again || lost)) InvalidateRect(s_hwnd, nullptr, FALSE);
}

bool snapshot(const std::wstring& png, void (*frame)(), int frames) {
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    const float dpi = 144; // 1.5x, crisp enough to read and still small
    UINT pw = (UINT)std::lround(W * dpi / 96), ph = (UINT)std::lround(H * dpi / 96);
    IWICBitmap* bmp = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    bool ok = SUCCEEDED(wic->CreateBitmap(pw, ph, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp));
    D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
    ok = ok && SUCCEEDED(s_d2d->CreateWicBitmapRenderTarget(bmp, p, &rt));
    ok = ok && SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0), &brush));
    if (ok) {
        ID2D1RenderTarget* saved_rt = s_rt;
        ID2D1SolidColorBrush* saved_brush = s_brush;
        s_rt = rt;
        s_brush = brush;
        s_snap = true;
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        for (int i = 0; i < frames; i++) frame();
        s_snap = false;
        s_rt = saved_rt;
        s_brush = saved_brush;
        IWICStream* st = nullptr;
        IWICBitmapEncoder* enc = nullptr;
        IWICBitmapFrameEncode* fr = nullptr;
        ok = SUCCEEDED(wic->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(png.c_str(), GENERIC_WRITE)) &&
             SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) &&
             SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->WriteSource(bmp, nullptr)) &&
             SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
        release(fr);
        release(enc);
        release(st);
    }
    release(brush);
    release(rt);
    release(bmp);
    release(wic);
    return ok;
}

// ---------------------------------------------------------------- drawing
void fill(Rc r, u32 c, float radius) {
    s_brush->SetColor(c2d(c));
    if (radius > 0) s_rt->FillRoundedRectangle(D2D1::RoundedRect(r2d(r), radius, radius), s_brush);
    else s_rt->FillRectangle(r2d(r), s_brush);
}

void stroke(Rc r, u32 c, float radius, float width) {
    s_brush->SetColor(c2d(c));
    Rc q = r.inset(width / 2, width / 2);
    if (radius > 0) s_rt->DrawRoundedRectangle(D2D1::RoundedRect(r2d(q), radius - width / 2, radius - width / 2), s_brush, width);
    else s_rt->DrawRectangle(r2d(q), s_brush, width);
}

void circle(float cx, float cy, float rad, u32 c) {
    s_brush->SetColor(c2d(c));
    s_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), s_brush);
}

void line(float x0, float y0, float x1, float y1, u32 c, float width) {
    s_brush->SetColor(c2d(c));
    s_rt->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), s_brush, width);
}

void text(const std::wstring& s, Rc r, Font f, u32 c, Align a, bool wrap) {
    IDWriteTextFormat* fmt = s_fmt[f];
    fmt->SetTextAlignment(a == A_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER : a == A_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TRIMMING trim = {wrap ? DWRITE_TRIMMING_GRANULARITY_NONE : DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    fmt->SetTrimming(&trim, wrap ? nullptr : s_ellipsis[f]);
    s_brush->SetColor(c2d(c));
    s_rt->DrawText(s.c_str(), (UINT32)s.size(), fmt, r2d(r), s_brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void icon(wchar_t g, Rc r, u32 c, Font f) {
    wchar_t s[2] = {g, 0};
    text(s, r, f, c, A_CENTER);
}

// the pictures as Direct2D bitmaps of the target at hand, made again when the target or the pixels change
struct Pic { ID2D1RenderTarget* rt = nullptr; ID2D1Bitmap* bmp = nullptr; u32 serial = 0; };
static std::unordered_map<const Picture*, Pic> s_pics;

void image(const Picture& p, Rc r, float radius) {
    if (p.w <= 0 || p.h <= 0 || p.rgba.size() < (size_t)p.w * p.h) return;
    Pic& c = s_pics[&p];
    if (c.bmp && (c.rt != s_rt || c.serial != p.serial)) release(c.bmp);
    if (!c.bmp) {
        std::vector<u32> bgra(p.rgba.size());
        for (size_t i = 0; i < bgra.size(); i++) { // premultiplied BGRA
            const u32 v = p.rgba[i], a = v >> 24;
            const u32 rr = (v & 255) * a / 255, gg = (v >> 8 & 255) * a / 255, bb = (v >> 16 & 255) * a / 255;
            bgra[i] = bb | gg << 8 | rr << 16 | a << 24;
        }
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(s_rt->CreateBitmap(D2D1::SizeU(p.w, p.h), bgra.data(), p.w * 4, bp, &c.bmp))) return;
        c.rt = s_rt;
        c.serial = p.serial;
    }
    if (radius > 0) {
        ID2D1RoundedRectangleGeometry* g = nullptr;
        ID2D1Layer* layer = nullptr;
        if (SUCCEEDED(s_d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r2d(r), radius, radius), &g)) &&
            SUCCEEDED(s_rt->CreateLayer(&layer))) {
            s_rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), g), layer);
            s_rt->DrawBitmap(c.bmp, r2d(r), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            s_rt->PopLayer();
        } else {
            s_rt->DrawBitmap(c.bmp, r2d(r), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        release(layer);
        release(g);
    } else {
        s_rt->DrawBitmap(c.bmp, r2d(r), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
}

static IDWriteTextLayout* layout(const std::wstring& s, Font f, float width, bool wrap) {
    IDWriteTextFormat* fmt = s_fmt[f];
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
    fmt->SetTrimming(&trim, nullptr);
    IDWriteTextLayout* l = nullptr;
    s_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt, width, 10000, &l);
    return l;
}

float text_width(const std::wstring& s, Font f) {
    IDWriteTextLayout* l = layout(s, f, 10000, false);
    if (!l) return 0;
    DWRITE_TEXT_METRICS m;
    l->GetMetrics(&m);
    l->Release();
    return m.widthIncludingTrailingWhitespace;
}

float text_height(const std::wstring& s, Font f, float width) {
    IDWriteTextLayout* l = layout(s, f, width, true);
    if (!l) return 0;
    DWRITE_TEXT_METRICS m;
    l->GetMetrics(&m);
    l->Release();
    return m.height;
}

void push_clip(Rc r) { s_rt->PushAxisAlignedClip(r2d(r), D2D1_ANTIALIAS_MODE_ALIASED); }
void pop_clip() { s_rt->PopAxisAlignedClip(); }
} // namespace ui
