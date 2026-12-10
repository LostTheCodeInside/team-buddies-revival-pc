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
