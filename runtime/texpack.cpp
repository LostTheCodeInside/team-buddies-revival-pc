// texpack.cpp - texture replacement pictures (see texpack.h): PNG reading and writing on tbmap's inflate, the
// textures/ folder, a custom level's own pictures, and the dump of the squares the renderer meets.
#include "texpack.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "files.h"
#include "psx.h"
#include "tbmap.h"

namespace texpack {

namespace {

u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

int paeth(int a, int b, int c) {
    const int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

struct Pic {
    std::string file;            // on disk (read when first used), or
    std::vector<u8> png;         // in memory (a custom level's)
    std::unique_ptr<Image> img;  // decoded
    bool tried = false;
};

std::mutex s_mu;
std::map<u64, Pic> s_global;     // textures/ next to the game
std::map<u64, Pic> s_level;      // the picked custom level's
std::map<u64, Pic> s_old;        // the ones before, kept one change longer
std::string s_dump;              // TB_TEXTURE_DUMP
std::set<u64> s_dumped;
std::atomic<bool> s_active{false};
std::atomic<u32> s_gen{1};   // anything in the maps above, or dumping
void update() { s_active = !s_global.empty() || !s_level.empty() || !s_dump.empty(); s_gen++; }

bool parse_name(const std::string& name, u64& h) {
    if (name.size() != 20 || name[16] != '.' || (name[17] | 0x20) != 'p' || (name[18] | 0x20) != 'n' || (name[19] | 0x20) != 'g')
        return false;
    h = 0;
    for (int i = 0; i < 16; i++) {
        const char c = name[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return false;
        h = h << 4 | (u64)v;
    }
    return true;
}

const Image* decode(u64 hash, Pic& p) {
    if (p.tried) return p.img.get();
    p.tried = true;
    std::vector<u8> bytes;
    if (!p.file.empty()) {
        if (FILE* f = fopen(p.file.c_str(), "rb")) {
            char buf[65536];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0 && bytes.size() < (64u << 20)) bytes.insert(bytes.end(), buf, buf + n);
            fclose(f);
        }
    }
    const std::vector<u8>& src = p.file.empty() ? p.png : bytes;
    auto img = std::make_unique<Image>();
    if (!png_read(src.data(), src.size(), *img)) {
        plog("textures: %016llx: not a PNG this game reads (8-bit, not interlaced)\n", (unsigned long long)hash);
        return nullptr;
    }
    p.png.clear();
    p.png.shrink_to_fit();
    p.img = std::move(img);
    return p.img.get();
}

}  // namespace

bool png_read(const u8* d, size_t n, Image& img) {
    static const u8 sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    if (n < 8 || memcmp(d, sig, 8)) return false;
    u32 w = 0, h = 0;
    int depth = 0, type = -1, inter = 0;
    std::vector<u8> idat, pal, trns;
    for (size_t at = 8; at + 12 <= n;) {
        const u32 len = be32(d + at);
        if (len > n - at - 12) return false;
        const u8* t = d + at + 4;
        const u8* c = t + 4;
        if (!memcmp(t, "IHDR", 4) && len >= 13) {
            w = be32(c); h = be32(c + 4); depth = c[8]; type = c[9]; inter = c[12];
        } else if (!memcmp(t, "PLTE", 4)) pal.assign(c, c + len);
        else if (!memcmp(t, "tRNS", 4)) trns.assign(c, c + len);
        else if (!memcmp(t, "IDAT", 4)) idat.insert(idat.end(), c, c + len);
        else if (!memcmp(t, "IEND", 4)) break;
        at += 12 + (size_t)len;
    }
    if (!w || !h || w > tbmap::PNG_MAX_SIDE || h > tbmap::PNG_MAX_SIDE || inter) return false;
    int channels;
    switch (type) {
    case 0: channels = 1; break;
    case 2: channels = 3; break;
    case 3: channels = 1; break;
    case 4: channels = 2; break;
    case 6: channels = 4; break;
    default: return false;
    }
    if (type == 3 ? (depth != 1 && depth != 2 && depth != 4 && depth != 8) : depth != 8) return false;
    if (idat.size() < 6) return false;
    const size_t bpp = std::max<size_t>(1, (size_t)channels * depth / 8);   // bytes per pixel, for the filters
    const size_t row = ((size_t)w * channels * depth + 7) / 8;
    std::vector<u8> raw;
    if (!tbmap::inflate(idat.data() + 2, idat.size() - 2, raw, (row + 1) * h) || raw.size() != (row + 1) * h) return false;
    std::vector<u8> prev(row, 0), cur(row);
    img.w = (int)w;
    img.h = (int)h;
    img.rgba.assign((size_t)w * h, 0);
    for (u32 y = 0; y < h; y++) {
        const u8* in = &raw[(row + 1) * y];
        const int f = in[0];
        for (size_t i = 0; i < row; i++) {
            const int a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], cc = i >= bpp ? prev[i - bpp] : 0;
            int v = in[1 + i];
            switch (f) {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: v += paeth(a, b, cc); break;
            default: return false;
            }
            cur[i] = (u8)v;
        }
        for (u32 x = 0; x < w; x++) {
            u32 r, g, b, a = 255;
            if (type == 3) {
                const u32 bit = x * depth, idx = (cur[bit / 8] >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
                if (idx * 3 + 2 >= pal.size()) return false;
                r = pal[idx * 3]; g = pal[idx * 3 + 1]; b = pal[idx * 3 + 2];
                if (idx < trns.size()) a = trns[idx];
            } else {
                const u8* p = &cur[(size_t)x * channels];
                r = p[0];
                g = channels >= 3 ? p[1] : p[0];
                b = channels >= 3 ? p[2] : p[0];
                if (channels == 2) a = p[1];
                if (channels == 4) a = p[3];
            }
            img.rgba[(size_t)y * w + x] = r | g << 8 | b << 16 | a << 24;
        }
        prev.swap(cur);
    }
    return true;
}

std::vector<u8> png_write(const Image& img) {
    std::vector<u8> out = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    auto chunk = [&](const char* type, const std::vector<u8>& data) {
        const u32 n = (u32)data.size();
        const u8 len[4] = {(u8)(n >> 24), (u8)(n >> 16), (u8)(n >> 8), (u8)n};
        out.insert(out.end(), len, len + 4);
        const size_t at = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        const u32 c = tbmap::crc32(&out[at], 4 + data.size());
        const u8 cb[4] = {(u8)(c >> 24), (u8)(c >> 16), (u8)(c >> 8), (u8)c};
        out.insert(out.end(), cb, cb + 4);
    };
    const u32 w = (u32)img.w, h = (u32)img.h;
    chunk("IHDR", {(u8)(w >> 24), (u8)(w >> 16), (u8)(w >> 8), (u8)w, (u8)(h >> 24), (u8)(h >> 16), (u8)(h >> 8), (u8)h, 8, 6, 0, 0, 0});
    std::vector<u8> raw;
    raw.reserve(((size_t)w * 4 + 1) * h);
    for (u32 y = 0; y < h; y++) {
        raw.push_back(0);
        for (u32 x = 0; x < w; x++) {
            const u32 p = img.rgba[(size_t)y * w + x];
            const u8 px[4] = {(u8)p, (u8)(p >> 8), (u8)(p >> 16), (u8)(p >> 24)};
            raw.insert(raw.end(), px, px + 4);
        }
    }
    std::vector<u8> z = {0x78, 0x01};   // zlib, stored blocks
    for (size_t at = 0; at < raw.size() || at == 0;) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        const bool last = at + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back((u8)n); z.push_back((u8)(n >> 8)); z.push_back((u8)~n); z.push_back((u8)(~n >> 8));
        z.insert(z.end(), raw.begin() + (long)at, raw.begin() + (long)(at + n));
        at += n;
        if (last) break;
    }
    u32 a = 1, b = 0;
    for (u8 v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    const u32 ad = b << 16 | a;
    z.push_back((u8)(ad >> 24)); z.push_back((u8)(ad >> 16)); z.push_back((u8)(ad >> 8)); z.push_back((u8)ad);
    chunk("IDAT", z);
    chunk("IEND", {});
    return out;
}

void init(const std::string& base_dir) {
    const char* env = getenv("TB_TEXTURES");
    const std::string dir = env && *env ? std::string(env) : base_dir + "textures";
    std::lock_guard<std::mutex> lk(s_mu);
    for (const std::string& name : list_files(dir, ".png")) {
        u64 h;
        if (parse_name(name, h)) s_global[h].file = dir + PATH_SEP + name;
    }
    if (!s_global.empty()) plog("textures: %zu pictures in %s\n", s_global.size(), dir.c_str());
    if (const char* d = getenv("TB_TEXTURE_DUMP"); d && *d) {
        s_dump = d;
        make_dirs(s_dump);
        plog("textures: every square drawn goes to %s\n", s_dump.c_str());
    }
    update();
}

void set_level(std::vector<std::pair<u64, std::vector<u8>>> pngs) {
    std::lock_guard<std::mutex> lk(s_mu);
    if (pngs.empty() && s_level.empty()) return;
    s_old.swap(s_level);   // the renderer may still hold the last pictures until its next frame (generation)
    s_level.clear();
    for (auto& p : pngs) s_level[p.first].png = std::move(p.second);
    update();
}

bool active() { return s_active.load(std::memory_order_relaxed); }
u32 generation() { return s_gen.load(std::memory_order_relaxed); }

const Image* find(u64 hash) {
    std::lock_guard<std::mutex> lk(s_mu);
    auto it = s_level.find(hash);
    if (it != s_level.end()) return decode(hash, it->second);
    it = s_global.find(hash);
    return it != s_global.end() ? decode(hash, it->second) : nullptr;
}

void dump(u64 hash, const u32* rgba, int w, int h) {
    {
        std::lock_guard<std::mutex> lk(s_mu);
        if (s_dump.empty() || !s_dumped.insert(hash).second) return;
    }
    Image img;
    img.w = w;
    img.h = h;
    img.rgba.assign(rgba, rgba + (size_t)w * h);
    const std::vector<u8> png = png_write(img);
    char name[32];
    snprintf(name, sizeof name, "%016llx.png", (unsigned long long)hash);
    if (FILE* f = fopen((s_dump + PATH_SEP + name).c_str(), "wb")) {
        fwrite(png.data(), 1, png.size(), f);
        fclose(f);
    }
}

}  // namespace texpack
