// ai_upscale.cpp - texture_filtering = ai (see ai_upscale.h): Real-ESRGAN's realesr-animevideov3 on the CPU.
//
// The network (SRVGGNetCompact): a 3x3 convolution from RGB to 64 channels, then 16 of 64 to 64, each followed by a
// PReLU, then one of 64 to 48 = 3 colours x 4 x 4 sub-pixels, plus the input repeated 4x4. All in float32, the
// weights stored as half floats (third_party/realesrgan). Pictures are laid out pixel by pixel with their channels
// together and a zero border of one pixel, so a convolution is a run of multiply-adds over 9 x 64 inputs for 16
// outputs at a time (x86: AVX2 + FMA on CPUs that have them, else SSE2; NEON on ARM; 2-6 pixels in registers at once).
//
// About 0.62 million multiply-adds per texel: a 192x80 picture is ~23 billion operations, so it takes a while; the
// xBR cache shows its cell meanwhile. Transparent texels take their nearest opaque texel's colour (so no dark
// fringes); a picture with both kinds goes through the network a second time for its outline (alpha).
//
// Finished pictures are also kept on disk (aicache/ next to the ini), so a later session shows them at once.
#include "ai_upscale.h"
#include "files.h"
#include "psx.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define AI_NEON 1
#elif defined(__SSE2__) || defined(__x86_64__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define AI_SSE2 1
#if defined(__x86_64__) || defined(_M_X64) // AVX2 + FMA too, used when the CPU has them (cpu_avx2)
#include <immintrin.h>
#if defined(_MSC_VER) // MSVC and clang-cl
#include <intrin.h>
#endif
#define AI_AVX2 1
#endif
#endif

#include "../third_party/realesrgan/realesr_animevideov3.inc"

namespace ai_up {
namespace {

// ------------------------------------------------------------ 4 floats
#if AI_NEON
struct Vec {
    typedef float32x4_t T;
    enum { PX = 4 }; // pixels in registers at once (32 registers)
    static T load(const float* p) { return vld1q_f32(p); }
    static void store(float* p, T v) { vst1q_f32(p, v); }
    static T set1(float x) { return vdupq_n_f32(x); }
    static T madd(T a, T b, T c) { return vfmaq_f32(c, a, b); }
    static T prelu(T x, T s) {
        const T z = vdupq_n_f32(0.0f);
        return vaddq_f32(vmaxq_f32(x, z), vmulq_f32(s, vminq_f32(x, z)));
    }
};
#elif AI_SSE2
struct Vec {
    typedef __m128 T;
    enum { PX = 3 }; // 16 registers: 12 sums, 4 weights
    static T load(const float* p) { return _mm_loadu_ps(p); }
    static void store(float* p, T v) { _mm_storeu_ps(p, v); }
    static T set1(float x) { return _mm_set1_ps(x); }
    static T madd(T a, T b, T c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
    static T prelu(T x, T s) {
        const T z = _mm_setzero_ps();
        return _mm_add_ps(_mm_max_ps(x, z), _mm_mul_ps(s, _mm_min_ps(x, z)));
    }
};
#else
struct Vec {
    struct T { float v[4]; };
    enum { PX = 2 };
    static T load(const float* p) { T r; for (int i = 0; i < 4; i++) r.v[i] = p[i]; return r; }
    static void store(float* p, T v) { for (int i = 0; i < 4; i++) p[i] = v.v[i]; }
    static T set1(float x) { T r; for (int i = 0; i < 4; i++) r.v[i] = x; return r; }
    static T madd(T a, T b, T c) { for (int i = 0; i < 4; i++) c.v[i] += a.v[i] * b.v[i]; return c; }
    static T prelu(T x, T s) { for (int i = 0; i < 4; i++) if (x.v[i] < 0) x.v[i] *= s.v[i]; return x; }
};
#endif

// ------------------------------------------------------------ the network
constexpr int CH = 64, NCONV = 18, BLK = 16; // channels, convolutions, outputs per pass
struct Layer {
    int cin = 0, cout = 0;   // cout: a multiple of BLK
    std::vector<float> w;    // [9][cin][cout]: tap ky * 3 + kx, input channel, output channel
    std::vector<float> b;    // [cout]
    std::vector<float> a;    // [cout] PReLU slopes; empty for the last
};
struct Net { Layer l[NCONV]; };

float half_float(uint16_t h) {
    const uint32_t s = (uint32_t)(h & 0x8000) << 16, m = h & 0x3FF;
    const int e = (h >> 10) & 31;
    uint32_t f;
    if (e == 31) f = s | 0x7F800000u | m << 13;
    else if (e) f = s | (uint32_t)(e + 112) << 23 | m << 13;
    else if (!m) f = s;
    else { // subnormal: normalise
        int k = 1;
        uint32_t mm = m;
        while (!(mm & 0x400)) { mm <<= 1; k--; }
        f = s | (uint32_t)(k + 112) << 23 | (mm & 0x3FF) << 13;
    }
    float r;
    memcpy(&r, &f, 4);
    return r;
}

const Net& net() {
    static Net n;
    static std::once_flag once;
    std::call_once(once, [] {
        size_t at = 0;
        auto next = [&] { return at < ESR_WEIGHT_COUNT ? half_float(k_esr_weights[at++]) : 0.0f; };
        for (int c = 0; c < NCONV; c++) {
            Layer& L = n.l[c];
            L.cin = c == 0 ? 3 : CH;
            const int out = c == NCONV - 1 ? 48 : CH;
            L.cout = out;
            L.w.assign((size_t)9 * L.cin * L.cout, 0.0f);
            for (int o = 0; o < out; o++) // stored (out, in, 3, 3)
                for (int i = 0; i < L.cin; i++)
                    for (int k = 0; k < 9; k++) L.w[((size_t)k * L.cin + i) * L.cout + o] = next();
            L.b.resize(L.cout);
            for (int o = 0; o < out; o++) L.b[o] = next();
            if (c < NCONV - 1) {
                L.a.resize(L.cout);
                for (int o = 0; o < out; o++) L.a[o] = next();
            }
        }
        if (at != ESR_WEIGHT_COUNT) plog("ai upscale: the weights do not fit the network (%zu of %d)\n", at, ESR_WEIGHT_COUNT);
    });
    return n;
}

// BLK outputs of one convolution for PX pixels in a row. src: the input at the first pixel's top left neighbour
// (cin floats per pixel, row floats per row); w, b, a: at the first output; dst: the first pixel's outputs
template <int PX>
inline void conv_px(const float* src, size_t row, int cin, const float* w, int cout, const float* b, const float* a,
                    float* dst, int dstride) {
    typedef Vec::T T;
    const T b0 = Vec::load(b), b1 = Vec::load(b + 4), b2 = Vec::load(b + 8), b3 = Vec::load(b + 12);
    T s00 = b0, s01 = b1, s02 = b2, s03 = b3, s10 = b0, s11 = b1, s12 = b2, s13 = b3;
    T s20 = b0, s21 = b1, s22 = b2, s23 = b3, s30 = b0, s31 = b1, s32 = b2, s33 = b3;
    for (int k = 0; k < 9; k++) {
        const float* s = src + (size_t)(k / 3) * row + (size_t)(k % 3) * cin;
        const float* wk = w + (size_t)k * cin * cout;
        for (int i = 0; i < cin; i++, wk += cout) {
            const T w0 = Vec::load(wk), w1 = Vec::load(wk + 4), w2 = Vec::load(wk + 8), w3 = Vec::load(wk + 12);
#define AI_MADD(p)                                                                                                  \
    if (PX > p) {                                                                                                   \
        const T x = Vec::set1(s[(size_t)p * cin + i]);                                                              \
        s##p##0 = Vec::madd(x, w0, s##p##0); s##p##1 = Vec::madd(x, w1, s##p##1);                                   \
        s##p##2 = Vec::madd(x, w2, s##p##2); s##p##3 = Vec::madd(x, w3, s##p##3);                                   \
    }
            AI_MADD(0) AI_MADD(1) AI_MADD(2) AI_MADD(3)
#undef AI_MADD
        }
    }
#define AI_STORE(p)                                                                                                 \
    if (PX > p) {                                                                                                   \
        float* d = dst + (size_t)p * dstride;                                                                       \
        if (a) {                                                                                                    \
            s##p##0 = Vec::prelu(s##p##0, Vec::load(a)); s##p##1 = Vec::prelu(s##p##1, Vec::load(a + 4));           \
            s##p##2 = Vec::prelu(s##p##2, Vec::load(a + 8)); s##p##3 = Vec::prelu(s##p##3, Vec::load(a + 12));      \
        }                                                                                                           \
        Vec::store(d, s##p##0); Vec::store(d + 4, s##p##1); Vec::store(d + 8, s##p##2); Vec::store(d + 12, s##p##3); \
    }
    AI_STORE(0) AI_STORE(1) AI_STORE(2) AI_STORE(3)
#undef AI_STORE
}

// ------------------------------------------------------------ 8 floats (AVX2 + FMA)
#if AI_AVX2
#if defined(__GNUC__) || defined(__clang__)
#define AI_AVX2_FN __attribute__((target("avx2,fma"))) // only these functions; the rest stays SSE2
#else
#define AI_AVX2_FN // MSVC takes AVX2 intrinsics without /arch:AVX2
#endif

// the CPU and the OS (YMM registers saved) can run AVX2 and FMA
bool cpu_avx2() {
#if defined(_MSC_VER) // also clang-cl: __builtin_cpu_supports needs compiler-rt, not in the MSVC runtime
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const bool fma = (r[2] >> 12 & 1) != 0, osxsave = (r[2] >> 27 & 1) != 0, avx = (r[2] >> 28 & 1) != 0;
    if (!fma || !osxsave || !avx || (_xgetbv(0) & 6) != 6) return false;
    __cpuidex(r, 7, 0);
    return (r[1] >> 5 & 1) != 0;
#else
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#endif
}

// conv_px with 8 outputs per register: BLK outputs = 2 registers per pixel; 6 pixels = 12 sums + 2 weights + 1 input
// of the 16 registers. Fused multiply-adds: within a level or so of the SSE2 path's results
template <int PX>
AI_AVX2_FN inline void conv_px8(const float* src, size_t row, int cin, const float* w, int cout, const float* b,
                                const float* a, float* dst, int dstride) {
    const __m256 b0 = _mm256_loadu_ps(b), b1 = _mm256_loadu_ps(b + 8);
    __m256 s00 = b0, s01 = b1, s10 = b0, s11 = b1, s20 = b0, s21 = b1, s30 = b0, s31 = b1, s40 = b0, s41 = b1;
    __m256 s50 = b0, s51 = b1;
    for (int k = 0; k < 9; k++) {
        const float* s = src + (size_t)(k / 3) * row + (size_t)(k % 3) * cin;
        const float* wk = w + (size_t)k * cin * cout;
        for (int i = 0; i < cin; i++, wk += cout) {
            const __m256 w0 = _mm256_loadu_ps(wk), w1 = _mm256_loadu_ps(wk + 8);
#define AI_FMA(p)                                                                                                   \
    if (PX > p) {                                                                                                   \
        const __m256 x = _mm256_broadcast_ss(s + (size_t)p * cin + i);                                              \
        s##p##0 = _mm256_fmadd_ps(x, w0, s##p##0); s##p##1 = _mm256_fmadd_ps(x, w1, s##p##1);                       \
    }
            AI_FMA(0) AI_FMA(1) AI_FMA(2) AI_FMA(3) AI_FMA(4) AI_FMA(5)
#undef AI_FMA
        }
    }
    const __m256 z = _mm256_setzero_ps();
    const __m256 a0 = a ? _mm256_loadu_ps(a) : z, a1 = a ? _mm256_loadu_ps(a + 8) : z;
#define AI_STORE8(p)                                                                                                \
    if (PX > p) {                                                                                                   \
        float* d = dst + (size_t)p * dstride;                                                                       \
        if (a) {                                                                                                    \
            s##p##0 = _mm256_add_ps(_mm256_max_ps(s##p##0, z), _mm256_mul_ps(a0, _mm256_min_ps(s##p##0, z)));       \
            s##p##1 = _mm256_add_ps(_mm256_max_ps(s##p##1, z), _mm256_mul_ps(a1, _mm256_min_ps(s##p##1, z)));       \
        }                                                                                                           \
        _mm256_storeu_ps(d, s##p##0); _mm256_storeu_ps(d + 8, s##p##1);                                             \
    }
    AI_STORE8(0) AI_STORE8(1) AI_STORE8(2) AI_STORE8(3) AI_STORE8(4) AI_STORE8(5)
#undef AI_STORE8
}

// conv_rows (below) on AVX2
AI_AVX2_FN bool conv_rows8(const Layer& L, const float* in, float* out, int W, int y0, int y1,
                           const std::atomic<unsigned>* gen, unsigned g) {
    const int cin = L.cin, co = L.cout;
    const size_t rin = (size_t)(W + 2) * cin, rout = (size_t)(W + 2) * co;
    bool ok = true;
    for (int y = y0; y < y1 && ok; y++) {
        if (gen && gen->load(std::memory_order_relaxed) != g) { ok = false; break; }
        const float* s = in + (size_t)y * rin;
        float* d = out + (size_t)(y + 1) * rout + co;
        for (int ob = 0; ob < co; ob += BLK) {
            const float* w = L.w.data() + ob;
            const float* b = L.b.data() + ob;
            const float* a = L.a.empty() ? nullptr : L.a.data() + ob;
            int x = 0;
            for (; x + 6 <= W; x += 6) conv_px8<6>(s + (size_t)x * cin, rin, cin, w, co, b, a, d + (size_t)x * co + ob, co);
            if (x + 3 <= W) { conv_px8<3>(s + (size_t)x * cin, rin, cin, w, co, b, a, d + (size_t)x * co + ob, co); x += 3; }
            for (; x < W; x++) conv_px8<1>(s + (size_t)x * cin, rin, cin, w, co, b, a, d + (size_t)x * co + ob, co);
        }
    }
    _mm256_zeroupper(); // back to SSE code without the transition penalty
    return ok;
}
#endif

#if AI_SSE2
// AVX2 + FMA in use (x86-64 CPUs since about 2013-2015); TB_AI_SIMD=sse2 in the environment keeps SSE2 (tests)
bool use_avx2() {
#if AI_AVX2
    static const bool v = [] {
        const char* e = getenv("TB_AI_SIMD");
        return !(e && strcmp(e, "sse2") == 0) && cpu_avx2();
    }();
    return v;
#else
    return false;
#endif
}
#endif

// rows y0..y1-1 of one layer over a W-wide picture; in / out: (W + 2) x (H + 2) pixels with a zero border.
// false: cancelled (gen moved on)
bool conv_rows(const Layer& L, const float* in, float* out, int W, int y0, int y1, const std::atomic<unsigned>* gen,
               unsigned g) {
#if AI_AVX2
    if (use_avx2()) return conv_rows8(L, in, out, W, y0, y1, gen, g);
#endif
    const int cin = L.cin, co = L.cout;
    const size_t rin = (size_t)(W + 2) * cin, rout = (size_t)(W + 2) * co;
    for (int y = y0; y < y1; y++) {
        if (gen && gen->load(std::memory_order_relaxed) != g) return false;
        const float* s = in + (size_t)y * rin;      // the row above, from the left border
        float* d = out + (size_t)(y + 1) * rout + co; // this row, first pixel
        for (int ob = 0; ob < co; ob += BLK) {
            const float* w = L.w.data() + ob;
            const float* b = L.b.data() + ob;
            const float* a = L.a.empty() ? nullptr : L.a.data() + ob;
            int x = 0;
            for (; x + Vec::PX <= W; x += Vec::PX) conv_px<Vec::PX>(s + (size_t)x * cin, rin, cin, w, co, b, a, d + (size_t)x * co + ob, co);
            for (; x < W; x++) conv_px<1>(s + (size_t)x * cin, rin, cin, w, co, b, a, d + (size_t)x * co + ob, co);
        }
    }
    return true;
}

void low_priority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10); // per thread on Linux
#endif
}

// one layer, split in two halves of rows when threads = 2 (the second on a helper thread)
bool layer(const Layer& L, const float* in, float* out, int W, int H, int threads, const std::atomic<unsigned>* gen,
           unsigned g) {
    if (threads >= 2 && H >= 8) {
        const int mid = H / 2;
        bool ok2 = true;
        try {
            std::thread t([&] { low_priority(); ok2 = conv_rows(L, in, out, W, mid, H, gen, g); });
            const bool ok1 = conv_rows(L, in, out, W, 0, mid, gen, g);
            t.join();
            return ok1 && ok2;
        } catch (const std::system_error&) { // no thread to be had: all here
        }
    }
    return conv_rows(L, in, out, W, 0, H, gen, g);
}

// the network on img ((W + 2) x (H + 2) x 3, zero border): its 48 outputs per pixel in one of a / b (returned)
const float* forward(const float* img, int W, int H, std::vector<float>& a, std::vector<float>& b, int threads,
                     const std::atomic<unsigned>* gen, unsigned g) {
    const Net& n = net();
    const float* in = img;
    std::vector<float>* bufs[2] = {&a, &b};
    for (int c = 0; c < NCONV; c++) {
        float* out = bufs[c & 1]->data();
        if (!layer(n.l[c], in, out, W, H, threads, gen, g)) return nullptr;
        in = out;
    }
    return in;
}

// 4x RGB of the picture's inner part (without PAD) from the network's outputs f and its input img
void shuffle(const float* f, const float* img, int W, int H, std::vector<float>& rgb) {
    const int ow = (W - 2 * PAD) * 4, oh = (H - 2 * PAD) * 4;
    rgb.resize((size_t)ow * oh * 3);
    for (int y = PAD; y < H - PAD; y++)
        for (int x = PAD; x < W - PAD; x++) {
            const size_t p = (size_t)(y + 1) * (W + 2) + x + 1;
            const float* o = f + p * 48;
            for (int dy = 0; dy < 4; dy++)
                for (int dx = 0; dx < 4; dx++) {
                    float* d = &rgb[((size_t)((y - PAD) * 4 + dy) * ow + (x - PAD) * 4 + dx) * 3];
                    for (int c = 0; c < 3; c++) d[c] = std::min(1.0f, std::max(0.0f, o[c * 16 + dy * 4 + dx] + img[p * 3 + c]));
                }
        }
}

bool run_g(const uint32_t* rgba, int w, int h, Result& out, int threads, const std::atomic<unsigned>* gen, unsigned g) {
    if (w <= 2 * PAD || h <= 2 * PAD) return false;
    const size_t n = (size_t)w * h;
    // transparent texels: the colour of their nearest opaque texel (breadth first)
    std::vector<int> from(n, -1), queue;
    queue.reserve(n);
    for (size_t i = 0; i < n; i++)
        if (rgba[i] >> 24) { from[i] = (int)i; queue.push_back((int)i); }
    if (queue.empty()) return false;
    const bool mixed = queue.size() != n;
    for (size_t q = 0; q < queue.size(); q++) {
        const int i = queue[q], x = i % w, y = i / w;
        const int nb[4] = {x > 0 ? i - 1 : -1, x < w - 1 ? i + 1 : -1, y > 0 ? i - w : -1, y < h - 1 ? i + w : -1};
        for (int j : nb)
            if (j >= 0 && from[j] < 0) { from[j] = from[i]; queue.push_back(j); }
    }
    const size_t plane = (size_t)(w + 2) * (h + 2);
    std::vector<float> img(plane * 3, 0.0f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint32_t c = rgba[from[(size_t)y * w + x]];
            float* d = &img[((size_t)(y + 1) * (w + 2) + x + 1) * 3];
            d[0] = (c & 255) / 255.0f;
            d[1] = ((c >> 8) & 255) / 255.0f;
            d[2] = ((c >> 16) & 255) / 255.0f;
        }
    std::vector<float> a(plane * CH, 0.0f), b(plane * CH, 0.0f), rgb, mask;
    const float* f = forward(img.data(), w, h, a, b, threads, gen, g);
    if (!f) return false;
    shuffle(f, img.data(), w, h, rgb);
    if (mixed) { // the outline: the alpha mask through the network, as grey
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                float* d = &img[((size_t)(y + 1) * (w + 2) + x + 1) * 3];
                d[0] = d[1] = d[2] = (rgba[(size_t)y * w + x] >> 24) ? 1.0f : 0.0f;
            }
        std::fill(a.begin(), a.end(), 0.0f); // the borders
        std::fill(b.begin(), b.end(), 0.0f);
        if (!(f = forward(img.data(), w, h, a, b, threads, gen, g))) return false;
        shuffle(f, img.data(), w, h, mask);
    }
    out.w = (w - 2 * PAD) * 4;
    out.h = (h - 2 * PAD) * 4;
    out.px.resize((size_t)out.w * out.h);
    for (size_t i = 0; i < out.px.size(); i++) {
        const float al = mixed ? (mask[i * 3] + mask[i * 3 + 1] + mask[i * 3 + 2]) / 3.0f : 1.0f;
        auto q = [&](float v) { return (uint32_t)(v * al * 255.0f + 0.5f); };
        out.px[i] = q(rgb[i * 3]) | q(rgb[i * 3 + 1]) << 8 | q(rgb[i * 3 + 2]) << 16 | (uint32_t)(al * 255.0f + 0.5f) << 24;
    }
    return true;
}

// ------------------------------------------------------------ the queue, the background thread, the cache
struct Job { uint64_t hash; std::vector<uint32_t> rgba; int w, h, s, frame; };
struct Done { uint64_t hash; Result r; int w, h; double ms; bool disk; }; // disk: read from aicache/ (empty: bad)
struct Cached { Result r; uint64_t tick; };
struct State {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> queue;
    std::unordered_set<uint64_t> busy; // queued, being worked on, or done and not yet in the cache
    std::vector<Done> done;
    std::atomic<unsigned> gen{0};      // moved on by release(): the picture being worked on is dropped
    std::atomic<int> frame{0};
    bool started = false, broken = false;
    int threads = std::thread::hardware_concurrency() >= 4 ? 2 : 1;
    // main thread only
    std::unordered_map<uint64_t, Cached> cache;
    size_t bytes = 0;
    uint64_t tick = 0;
};
// never destroyed: the background thread may still be working when the game exits
State& st() {
    static State* s = new State;
    return *s;
}

bool sync_mode() {
    static const bool v = [] { const char* e = getenv("TB_AI_SYNC"); return e && *e == '1'; }();
    return v;
}

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// the network, then the picture at s pixels per texel (the main thread then only uploads it): false = nothing to show
bool work(const Job& j, Result& r, int threads, const std::atomic<unsigned>* gen, unsigned g) {
    try {
        if (!run_g(j.rgba.data(), j.w, j.h, r, threads, gen, g)) return false;
    } catch (const std::bad_alloc&) {
        return false;
    }
    if (j.s != 4 && j.s >= 1) {
        try {
            resample(r, j.s, r.at);
            r.s = j.s;
        } catch (const std::bad_alloc&) {
            std::vector<uint32_t>().swap(r.at); // the main thread scales it
        }
    }
    return true;
}

size_t cost(const Result& r) { return (r.px.size() + r.at.size()) * 4 + 64; }

// ------------------------------------------------------------ the disk cache
// aicache/<hash, 16 hex digits>.bin per finished picture: a header (magic, format, model, w, h, crc32 of the pixels),
// then the 4x pixels (Result::px). format.txt names the format and the model; any other drops every picture there.
// Least recently used files (file times, touched on use) go past ai_disk_cache_mb; -1 = no limit: then nothing
// goes, and a picture is not written when that would leave the disk less than DISK_SPARE. Files are read and
// written on a
// thread of their own; a bad or short file is deleted and its picture redrawn. No index file: the names are the index.
namespace fs = std::filesystem;
constexpr uint32_t DISK_MAGIC = 0x49414254; // "TBAI"
constexpr uint32_t DISK_FORMAT = 1;
constexpr int DISK_HEAD = 6;                // u32s in the header
constexpr int DISK_SIDE = 1024;             // pixels a side at most (256 texels at 4x)
constexpr size_t DISK_WRITES = 32;          // pictures waiting to be written; past this the oldest is dropped

struct DiskFile { uint64_t bytes; int64_t used; }; // used: file time ticks
struct DiskJob { uint64_t hash; int s; unsigned gen; std::vector<uint32_t> px; int w, h; }; // px empty: a read
const uint64_t DISK_SPARE = 1ull << 30;   // no limit: the free space the cache leaves on its disk
struct Disk {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<DiskJob> reads, writes;
    std::unordered_map<uint64_t, DiskFile> files; // on disk
    std::unordered_set<uint64_t> reading;          // read queued, or read and not yet in the cache
    uint64_t bytes = 0, cap = 0;
    bool spare = false, full = false;              // no limit: keep DISK_SPARE free; said once when it is reached
    std::string dir;                               // with the separator at its end
    std::atomic<bool> on{false};
    bool inited = false;                           // main thread
};
Disk& dk() {
    static Disk* d = new Disk; // never destroyed, as State
    return *d;
}

uint32_t crc32(const void* p, size_t n) {
    static uint32_t t[256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t x = i;
            for (int k = 0; k < 8; k++) x = x & 1 ? 0xEDB88320u ^ (x >> 1) : x >> 1;
            t[i] = x;
        }
    });
    const uint8_t* b = (const uint8_t*)p;
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = t[(c ^ *b++) & 255] ^ (c >> 8);
    return ~c;
}

// the network and its input that made the pictures: another version means other pixels
std::string disk_model() { return "realesr-animevideov3 pad " + std::to_string(PAD) + " x4"; }
uint32_t disk_model_id() {
    static const uint32_t v = [] { const std::string m = disk_model(); return crc32(m.data(), m.size()); }();
    return v;
}
std::string disk_format_line() {
    return "teambuddies aicache " + std::to_string(DISK_FORMAT) + " " + disk_model() + "\n";
}

std::string disk_path(uint64_t hash) {
    char n[24];
    snprintf(n, sizeof n, "%016llx.bin", (unsigned long long)hash);
    return dk().dir + n;
}

bool parse_name(const std::string& n, uint64_t& hash) { // "<16 hex digits>.bin", as disk_path writes it
    if (n.size() != 20 || n.compare(16, 4, ".bin") != 0) return false;
    hash = 0;
    for (int i = 0; i < 16; i++) {
        const char c = n[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return false;
        hash = hash << 4 | (uint64_t)v;
    }
    return true;
}

int64_t file_now() { return (int64_t)fs::file_time_type::clock::now().time_since_epoch().count(); }

// format.txt, as a temp file swapped in
bool disk_mark() {
    const std::string p = dk().dir + "format.txt", tmp = p + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const std::string l = disk_format_line();
    bool ok = fwrite(l.data(), 1, l.size(), f) == l.size();
    ok = fclose(f) == 0 && ok;
    if (ok) ok = file_move(tmp, p);
    if (!ok) file_delete(tmp);
    return ok;
}

// one file into r: false = missing, short, of another format or model, sizes out of range, or its pixels' crc wrong
bool disk_read(uint64_t hash, Result& r) {
    FILE* f = fopen(disk_path(hash).c_str(), "rb");
    if (!f) return false;
    uint32_t hd[DISK_HEAD];
    bool ok = fread(hd, 4, DISK_HEAD, f) == (size_t)DISK_HEAD && hd[0] == DISK_MAGIC && hd[1] == DISK_FORMAT &&
              hd[2] == disk_model_id();
    const uint32_t w = ok ? hd[3] : 0, h = ok ? hd[4] : 0;
    ok = ok && w && h && w <= (uint32_t)DISK_SIDE && h <= (uint32_t)DISK_SIDE && w % 4 == 0 && h % 4 == 0 &&
         (w / 4) * (h / 4) <= (uint32_t)MAX_TEXELS;
    if (ok) {
        r.px.resize((size_t)w * h);
        ok = fread(r.px.data(), 4, r.px.size(), f) == r.px.size() && fgetc(f) == EOF &&
             crc32(r.px.data(), r.px.size() * 4) == hd[5];
    }
    fclose(f);
    if (!ok) { r = Result{}; return false; }
    r.w = (int)w;
    r.h = (int)h;
    return true;
}

// one file, written as a temp file and renamed (never half a file under its name); the folder made when missing
bool disk_write(const DiskJob& j) {
    static std::atomic<unsigned> serial{0};
    static const unsigned long long run =
        (unsigned long long)std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string p = disk_path(j.hash);
    const std::string tmp = p + "." + std::to_string((run + serial.fetch_add(1)) & 0xFFFFFFFFull) + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) { // no folder (first use, or deleted meanwhile)
        const std::string d = dk().dir.substr(0, dk().dir.size() - 1);
        make_dirs(d);
        disk_mark();
        if (!(f = fopen(tmp.c_str(), "wb"))) return false;
    }
    const uint32_t hd[DISK_HEAD] = {DISK_MAGIC, DISK_FORMAT, disk_model_id(), (uint32_t)j.w, (uint32_t)j.h,
                                    crc32(j.px.data(), j.px.size() * 4)};
    bool ok = fwrite(hd, 4, DISK_HEAD, f) == (size_t)DISK_HEAD && fwrite(j.px.data(), 4, j.px.size(), f) == j.px.size();
    ok = fclose(f) == 0 && ok;
    if (ok) ok = file_move(tmp, p);
    if (!ok) file_delete(tmp);
    return ok;
}

// past the cap: the least recently used files go (taken from the list under the lock, deleted after)
void disk_evict() {
    Disk& d = dk();
    std::vector<uint64_t> gone;
    {
        std::lock_guard<std::mutex> lk(d.mu);
        if (d.bytes <= d.cap) return;
        std::vector<std::pair<int64_t, uint64_t>> v;
        v.reserve(d.files.size());
        for (const auto& f : d.files)
            if (!d.reading.count(f.first)) v.push_back({f.second.used, f.first});
        std::sort(v.begin(), v.end());
        for (const auto& x : v) {
            if (d.bytes <= d.cap) break;
            d.bytes -= std::min(d.bytes, d.files[x.second].bytes);
            d.files.erase(x.second);
            gone.push_back(x.second);
        }
    }
    for (uint64_t h : gone) file_delete(disk_path(h));
}

// the folder's pictures into the list; files of another format or model, and temp files left by a crash, deleted
void disk_scan() {
    Disk& d = dk();
    std::error_code ec;
    const fs::path dir(d.dir);
    if (!fs::is_directory(dir, ec)) return; // made at the first write
    std::string line;
    if (FILE* f = fopen((d.dir + "format.txt").c_str(), "rb")) {
        char b[128];
        const size_t n = fread(b, 1, sizeof b, f);
        line.assign(b, n);
        fclose(f);
    }
    const bool same = line == disk_format_line();
    std::vector<fs::path> junk;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        uint64_t h = 0;
        if (same && parse_name(n, h)) {
            std::error_code e1, e2;
            const uint64_t sz = it->file_size(e1);
            const fs::file_time_type t = it->last_write_time(e2);
            if (!e1 && !e2 && sz > 4 * DISK_HEAD && sz <= 4 * (DISK_HEAD + (uint64_t)DISK_SIDE * DISK_SIDE)) {
                d.files[h] = {sz, (int64_t)t.time_since_epoch().count()};
                d.bytes += sz;
                continue;
            }
        }
        const size_t k = n.size();
        if (k > 4 && (n.compare(k - 4, 4, ".bin") == 0 || n.compare(k - 4, 4, ".tmp") == 0)) junk.push_back(it->path());
    }
    for (const fs::path& p : junk) fs::remove(p, ec);
    if (!same) disk_mark();
    disk_evict();
}

// main thread, at the first use of ai: the folder read, the disk thread started (ai_disk_cache_mb = 0: nothing)
void disk_thread();
void disk_init() {
    Disk& d = dk();
    if (d.inited) return;
    d.inited = true;
    if (g_settings.ai_disk_cache_mb == 0) return;
    d.spare = g_settings.ai_disk_cache_mb < 0;
    d.cap = d.spare ? UINT64_MAX : (uint64_t)g_settings.ai_disk_cache_mb << 20;
    d.dir = g_base_dir + "aicache" + PATH_SEP;
    try {
        disk_scan();
    } catch (...) { // a name the file system cannot give back, no memory: the folder's pictures not used
        std::lock_guard<std::mutex> lk(d.mu);
        d.files.clear();
        d.bytes = 0;
    }
    try {
        std::thread(disk_thread).detach();
    } catch (const std::system_error&) {
        plog("ai cache: no disk thread; pictures are not kept\n");
        return;
    }
    d.on = true;
    if (g_settings.log_level >= 1)
        plog("ai cache: %zu pictures, %.1f MB\n", d.files.size(), (double)d.bytes / (1 << 20));
}

// a finished picture to be written (copied: the cache keeps its own)
void disk_put(uint64_t hash, const Result& r) {
    Disk& d = dk();
    if (!d.on || r.px.empty()) return;
    try {
        DiskJob j{hash, 4, 0, r.px, r.w, r.h};
        std::lock_guard<std::mutex> lk(d.mu);
        if (d.writes.size() >= DISK_WRITES) d.writes.pop_front();
        d.writes.push_back(std::move(j));
    } catch (const std::bad_alloc&) {
        return;
    }
    d.cv.notify_one();
}

// main thread: the picture is on disk: its read queued (or already), to come back through next_frame
bool disk_ask(uint64_t hash, int sc) {
    Disk& d = dk();
    if (!d.on) return false;
    {
        std::lock_guard<std::mutex> lk(d.mu);
        if (d.reading.count(hash)) return true;
        if (!d.files.count(hash)) return false;
        d.reading.insert(hash);
        d.reads.push_back({hash, sc, st().gen.load(), {}, 0, 0});
    }
    d.cv.notify_one();
    return true;
}

// a read went wrong: the file deleted, the picture redrawn when asked for again
void disk_drop(uint64_t hash) {
    Disk& d = dk();
    {
        std::lock_guard<std::mutex> lk(d.mu);
        auto it = d.files.find(hash);
        if (it != d.files.end()) {
            d.bytes -= std::min(d.bytes, it->second.bytes);
            d.files.erase(it);
        }
    }
    file_delete(disk_path(hash));
}

// a read that worked: the file's time is its last use
void disk_used(uint64_t hash) {
    Disk& d = dk();
    std::error_code ec;
    fs::last_write_time(fs::path(disk_path(hash)), fs::file_time_type::clock::now(), ec);
    std::lock_guard<std::mutex> lk(d.mu);
    auto it = d.files.find(hash);
    if (it != d.files.end()) it->second.used = file_now();
}

// reads first (a picture waits on them), then writes
void disk_thread() {
    low_priority();
    Disk& d = dk();
    State& s = st();
    for (;;) {
        DiskJob j;
        bool rd;
        {
            std::unique_lock<std::mutex> lk(d.mu);
            d.cv.wait(lk, [&] { return !d.reads.empty() || !d.writes.empty(); });
            rd = !d.reads.empty();
            std::deque<DiskJob>& q = rd ? d.reads : d.writes;
            j = std::move(q.front());
            q.pop_front();
        }
        if (!rd) {
            const uint64_t n = 4 * (DISK_HEAD + (uint64_t)j.px.size());
            bool ok = false;
            bool room = true;
            if (d.spare) {   // the disk is the limit (an unknown free space counts as room)
                std::error_code ec;
                const fs::space_info sp = fs::space(fs::path(d.dir), ec);
                room = ec || sp.available >= n + DISK_SPARE;
                if (!room && !d.full) plog("ai cache: under 1 GB free on its disk, no more pictures are kept\n");
                d.full = !room;
            }
            if (n <= d.cap && room) {
                try { ok = disk_write(j); } catch (...) { ok = false; }
            }
            if (!ok) continue; // not kept: drawn again in a later session
            {
                std::lock_guard<std::mutex> lk(d.mu);
                DiskFile& f = d.files[j.hash];
                d.bytes -= std::min(d.bytes, f.bytes);
                f = {n, file_now()};
                d.bytes += n;
            }
            disk_evict();
            continue;
        }
        Result r;
        const double t0 = now_ms();
        bool ok = false;
        try { ok = disk_read(j.hash, r); } catch (...) { ok = false; }
        if (ok && j.s != 4 && j.s >= 1) { // at s pixels per texel here, as work() does
            try {
                resample(r, j.s, r.at);
                r.s = j.s;
            } catch (...) {
                std::vector<uint32_t>().swap(r.at);
                r.s = 4;
            }
        }
        if (ok) disk_used(j.hash);
        else { r = Result{}; disk_drop(j.hash); }
        const int w = r.w / 4, h = r.h / 4;
        bool stale;
        {
            std::lock_guard<std::mutex> lk(s.mu);
            stale = s.gen.load() != j.gen; // released meanwhile
            if (!stale) s.done.push_back({j.hash, std::move(r), w, h, now_ms() - t0, true});
        }
        if (stale) {
            std::lock_guard<std::mutex> lk(d.mu);
            d.reading.erase(j.hash);
        }
    }
}

void worker() {
    low_priority();
    State& s = st();
    for (;;) {
        Job j;
        unsigned g;
        {
            std::unique_lock<std::mutex> lk(s.mu);
            s.cv.wait(lk, [&] { return !s.queue.empty(); });
            j = std::move(s.queue.front());
            s.queue.pop_front();
            if (s.frame.load() - j.frame > STALE_FRAMES) { s.busy.erase(j.hash); continue; } // gone from the screen
            g = s.gen.load();
        }
        Result r;
        const double t0 = now_ms();
        const bool ok = work(j, r, s.threads, &s.gen, g);
        const double ms = now_ms() - t0;
        if (ok) disk_put(j.hash, r); // kept for later sessions, even when released meanwhile
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.gen.load() != g) continue; // released meanwhile
        if (!ok) r = Result{};
        s.done.push_back({j.hash, std::move(r), j.w - 2 * PAD, j.h - 2 * PAD, ms, false});
    }
}

const Result* insert(uint64_t hash, Result&& r) {
    State& s = st();
    const size_t sz = cost(r);
    Cached& c = s.cache[hash];
    s.bytes -= std::min(s.bytes, c.tick ? cost(c.r) : 0);
    c.r = std::move(r);
    c.tick = ++s.tick;
    s.bytes += sz;
    while (s.bytes > CACHE_BYTES && s.cache.size() > 1) { // the least recently used goes
        auto old = s.cache.end();
        for (auto it = s.cache.begin(); it != s.cache.end(); ++it)
            if (it->first != hash && (old == s.cache.end() || it->second.tick < old->second.tick)) old = it;
        if (old == s.cache.end()) break;
        s.bytes -= std::min(s.bytes, cost(old->second.r));
        s.cache.erase(old);
    }
    auto it = s.cache.find(hash);
    return it->second.r.px.empty() ? nullptr : &it->second.r;
}

} // namespace

uint64_t hash(const uint32_t* rgba, int w, int h) {
    uint64_t x = 0x9E3779B97F4A7C15ull ^ ((uint64_t)(uint32_t)w << 32 | (uint32_t)h);
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
        x = (x ^ rgba[i]) * 0x100000001B3ull;
        x ^= x >> 29;
    }
    return x ? x : 1;
}

int find(uint64_t hash, const Result*& r, int sc) {
    State& s = st();
    r = nullptr;
    auto it = s.cache.find(hash);
    if (it != s.cache.end()) {
        it->second.tick = ++s.tick;
        if (it->second.r.px.empty()) return -1;
        r = &it->second.r;
        return 2;
    }
    if (s.broken) return -1;
    disk_init();
    if (s.started) {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.busy.count(hash)) {
            for (Job& j : s.queue)
                if (j.hash == hash) j.frame = s.frame.load();
            return 1;
        }
    }
    // on disk: read on the disk thread. TB_AI_SYNC: read by ask(), so the picture shows on the frame it does when drawn
    return !sync_mode() && disk_ask(hash, sc) ? 1 : 0;
}

const Result* ask(uint64_t hash, std::vector<uint32_t>&& rgba, int w, int h, int sc) {
    State& s = st();
    if (s.broken || w * h <= 0 || (w - 2 * PAD) * (h - 2 * PAD) > MAX_TEXELS) return nullptr;
    disk_init();
    if (sync_mode()) {
        Result r;
        bool on_disk = false;
        if (dk().on) {
            std::lock_guard<std::mutex> lk(dk().mu);
            on_disk = dk().files.count(hash) != 0;
        }
        if (on_disk) {
            const double t0 = now_ms();
            bool ok = false;
            try {
                ok = disk_read(hash, r);
                if (ok && sc != 4 && sc >= 1) {
                    resample(r, sc, r.at);
                    r.s = sc;
                }
            } catch (...) {
                ok = false;
            }
            if (ok) {
                disk_used(hash);
                if (g_settings.log_level >= 1)
                    plog("ai cache: %dx%d texels from disk in %.0f ms (here)\n", r.w / 4, r.h / 4, now_ms() - t0);
                return insert(hash, std::move(r));
            }
            r = Result{};
            disk_drop(hash);
            if (g_settings.log_level >= 1) plog("ai cache: a bad file dropped, drawn again\n");
        }
        const double t0 = now_ms();
        const bool ok = work(Job{hash, std::move(rgba), w, h, sc, 0}, r, s.threads, nullptr, 0);
        plog("ai upscale: %dx%d texels in %.0f ms (%d thread%s, %s, here)\n", w - 2 * PAD, h - 2 * PAD, now_ms() - t0,
             s.threads, s.threads > 1 ? "s" : "", simd());
        if (ok) disk_put(hash, r);
        return insert(hash, ok ? std::move(r) : Result{});
    }
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.busy.insert(hash).second) return nullptr;
    if (s.queue.size() >= (size_t)MAX_QUEUE) {
        s.busy.erase(s.queue.front().hash);
        s.queue.pop_front();
    }
    s.queue.push_back({hash, std::move(rgba), w, h, sc, s.frame.load()});
    if (!s.started) {
        try {
            std::thread(worker).detach();
            s.started = true;
        } catch (const std::system_error&) {
            plog("ai upscale: no background thread; texture filtering stays xbr\n");
            s.broken = true;
            s.queue.clear();
            s.busy.clear();
            return nullptr;
        }
    }
    s.cv.notify_one();
    return nullptr;
}

void next_frame(int log_level) {
    State& s = st();
    s.frame.fetch_add(1);
    if (!s.started && !dk().on) return;
    std::vector<Done> d;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.done.empty()) return;
        d.swap(s.done);
        for (const Done& x : d) s.busy.erase(x.hash);
    }
    for (Done& x : d) {
        if (x.disk) {
            if (log_level >= 1) {
                if (x.r.px.empty()) plog("ai cache: a bad file dropped, drawn again\n");
                else plog("ai cache: %dx%d texels from disk in %.0f ms\n", x.w, x.h, x.ms);
            }
            if (!x.r.px.empty()) insert(x.hash, std::move(x.r)); // a bad one: unknown again, so asked for
            continue;
        }
        if (log_level >= 1)
            plog("ai upscale: %dx%d texels in %.0f ms (%d thread%s, %s)%s\n", x.w, x.h, x.ms, s.threads,
                 s.threads > 1 ? "s" : "", simd(), x.r.px.empty() ? ", failed" : "");
        insert(x.hash, std::move(x.r));
    }
    Disk& k = dk();
    std::lock_guard<std::mutex> lk(k.mu);
    for (const Done& x : d)
        if (x.disk) k.reading.erase(x.hash);
}

void release() {
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.queue.clear();
        s.busy.clear();
        s.done.clear();
        s.gen.fetch_add(1);
    }
    {
        Disk& k = dk();
        std::lock_guard<std::mutex> lk(k.mu);
        k.reads.clear();
        k.reading.clear();
    }
    std::unordered_map<uint64_t, Cached>().swap(s.cache);
    s.bytes = 0;
}

void resample(const Result& r, int s, std::vector<uint32_t>& out) {
    const int ow = r.w * s / 4, oh = r.h * s / 4;
    if (s == 4) { out = r.px; return; }
    out.resize((size_t)ow * oh);
    for (int oy = 0; oy < oh; oy++) {
        const float fy = std::min((float)r.h - 1, std::max(0.0f, (oy + 0.5f) * 4.0f / s - 0.5f));
        const int y0 = (int)fy, y1 = std::min(r.h - 1, y0 + 1);
        const float ty = fy - y0;
        for (int ox = 0; ox < ow; ox++) {
            const float fx = std::min((float)r.w - 1, std::max(0.0f, (ox + 0.5f) * 4.0f / s - 0.5f));
            const int x0 = (int)fx, x1 = std::min(r.w - 1, x0 + 1);
            const float tx = fx - x0;
            const uint32_t p[4] = {r.px[(size_t)y0 * r.w + x0], r.px[(size_t)y0 * r.w + x1], r.px[(size_t)y1 * r.w + x0],
                                   r.px[(size_t)y1 * r.w + x1]};
            uint32_t o = 0;
            for (int c = 0; c < 32; c += 8) {
                const float v = ((p[0] >> c & 255) * (1 - tx) + (p[1] >> c & 255) * tx) * (1 - ty) +
                                ((p[2] >> c & 255) * (1 - tx) + (p[3] >> c & 255) * tx) * ty;
                o |= (uint32_t)(v + 0.5f) << c;
            }
            out[(size_t)oy * ow + ox] = o;
        }
    }
}

const uint32_t* pixels(const Result& r, int s, std::vector<uint32_t>& tmp) {
    if (s == 4) return r.px.data();
    if (s == r.s && !r.at.empty()) return r.at.data();
    resample(r, s, tmp);
    return tmp.data();
}

void clear_disk() {
    std::error_code ec;
    uintmax_t n = 0;
    try {
        n = fs::remove_all(fs::path(g_base_dir + "aicache"), ec);
    } catch (...) {
        ec = std::make_error_code(std::errc::io_error);
    }
    if (ec) plog("ai cache: could not empty %saicache (%s)\n", g_base_dir.c_str(), ec.message().c_str());
    else if (g_settings.log_level >= 1) plog("ai cache: emptied (%llu files)\n", (unsigned long long)n);
}

bool run(const uint32_t* rgba, int w, int h, Result& out, int threads) { return run_g(rgba, w, h, out, threads, nullptr, 0); }

const char* simd() {
#if AI_NEON
    return "neon";
#elif AI_SSE2
    return use_avx2() ? "avx2" : "sse2";
#else
    return "plain";
#endif
}

} // namespace ai_up
