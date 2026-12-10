// tbmap.cpp - the .tbmap package (see tbmap.h): a zip reader (stored and deflated files), a small JSON reader for the
// manifest, and the level put together as the game's BIND. Standard library only; no file is ever written.
#include "tbmap.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

#include "files.h"

namespace tbmap {

u64 fnv(const u8* p, size_t n, u64 h) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

namespace {

typedef uint16_t u16;

u32 rd16(const u8* p) { return (u32)p[0] | (u32)p[1] << 8; }
u32 rd32(const u8* p) { return rd16(p) | rd16(p + 2) << 16; }

}  // namespace

u32 crc32(const u8* p, size_t n, u32 start) {
    static u32 table[256];
    if (!table[1])
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    u32 c = start ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

namespace {

// ---------------------------------------------------------------- inflate (RFC 1951)
struct Huffman {
    u16 count[16];    // codes of each length
    u16 symbol[320];  // the symbols, ordered by code
};

struct Inflate {
    const u8* in;
    size_t len, pos = 0;
    u32 bits = 0, nbits = 0;
    std::vector<u8>& out;
    size_t limit;
    bool bad = false;

    Inflate(const u8* p, size_t n, std::vector<u8>& o, size_t lim) : in(p), len(n), out(o), limit(lim) {}

    u32 need(u32 n) {
        while (nbits < n) {
            if (pos >= len) { bad = true; return 0; }
            bits |= (u32)in[pos++] << nbits;
            nbits += 8;
        }
        const u32 v = bits & ((1u << n) - 1);
        bits >>= n;
        nbits -= n;
        return v;
    }

    // canonical codes from their lengths; false when the lengths over-fill the code space
    static bool build(Huffman& h, const u8* lengths, int n) {
        memset(h.count, 0, sizeof h.count);
        for (int i = 0; i < n; i++) h.count[lengths[i]]++;
        h.count[0] = 0;
        int left = 1;
        for (int l = 1; l < 16; l++) {
            left = (left << 1) - h.count[l];
            if (left < 0) return false;
        }
        u16 offs[16];
        offs[1] = 0;
        for (int l = 1; l < 15; l++) offs[l + 1] = (u16)(offs[l] + h.count[l]);
        for (int i = 0; i < n; i++)
            if (lengths[i]) h.symbol[offs[lengths[i]]++] = (u16)i;
        return true;
    }

    int decode(const Huffman& h) {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= (int)need(1);
            if (bad) return -1;
            const int count = h.count[l];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        bad = true;
        return -1;
    }

    bool codes(const Huffman& lit, const Huffman& dist) {
        static const u16 lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99,
                                      115, 131, 163, 195, 227, 258};
        static const u8 lextra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const u16 dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025,
                                      1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const u8 dextra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11,
                                      12, 12, 13, 13};
        for (;;) {
            int s = decode(lit);
            if (s < 0) return false;
            if (s < 256) {
                if (out.size() >= limit) return false;
                out.push_back((u8)s);
            } else if (s == 256) {
                return true;
            } else {
                s -= 257;
                if (s >= 29) return false;
                const size_t n = lbase[s] + need(lextra[s]);
                const int d = decode(dist);
                if (d < 0 || d >= 30) return false;
                const size_t back = dbase[d] + need(dextra[d]);
                if (bad || back > out.size() || out.size() + n > limit) return false;
                for (size_t i = 0; i < n; i++) out.push_back(out[out.size() - back]);
            }
        }
    }

    bool run() {
        int last;
        do {
            last = (int)need(1);
            const u32 type = need(2);
            if (bad) return false;
            if (type == 0) {  // stored
                bits = nbits = 0;
                if (pos + 4 > len) return false;
                const u32 n = rd16(in + pos), nn = rd16(in + pos + 2);
                pos += 4;
                if ((n ^ 0xFFFF) != nn || pos + n > len || out.size() + n > limit) return false;
                out.insert(out.end(), in + pos, in + pos + n);
                pos += n;
            } else if (type == 1) {  // fixed codes
                static Huffman lit, dist;
                static bool made = false;
                if (!made) {
                    u8 l[288];
                    int i = 0;
                    for (; i < 144; i++) l[i] = 8;
                    for (; i < 256; i++) l[i] = 9;
                    for (; i < 280; i++) l[i] = 7;
                    for (; i < 288; i++) l[i] = 8;
                    build(lit, l, 288);
                    for (i = 0; i < 30; i++) l[i] = 5;
                    build(dist, l, 30);
                    made = true;
                }
                if (!codes(lit, dist)) return false;
            } else if (type == 2) {  // dynamic codes
                static const u8 order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                const int nlen = (int)need(5) + 257, ndist = (int)need(5) + 1, ncode = (int)need(4) + 4;
                if (bad || nlen > 286 || ndist > 30) return false;
                u8 l[320] = {};
                for (int i = 0; i < ncode; i++) l[order[i]] = (u8)need(3);
                Huffman lencode;
                if (!build(lencode, l, 19)) return false;
                memset(l, 0, sizeof l);
                for (int i = 0; i < nlen + ndist;) {
                    int s = decode(lencode);
                    if (s < 0) return false;
                    if (s < 16) { l[i++] = (u8)s; continue; }
                    u8 v = 0;
                    int rep;
                    if (s == 16) {
                        if (!i) return false;
                        v = l[i - 1];
                        rep = 3 + (int)need(2);
                    } else if (s == 17) {
                        rep = 3 + (int)need(3);
                    } else {
                        rep = 11 + (int)need(7);
                    }
                    if (i + rep > nlen + ndist) return false;
                    while (rep--) l[i++] = v;
                }
                Huffman lit, dist;
                if (!l[256] || !build(lit, l, nlen) || !build(dist, l + nlen, ndist)) return false;
                if (!codes(lit, dist)) return false;
            } else {
                return false;
            }
        } while (!last && !bad);
        return !bad;
    }
};

// ---------------------------------------------------------------- JSON (what a manifest needs)
struct Json {
    enum Kind { NUL, BOOL, NUM, STR, ARR, OBJ } kind = NUL;
    double num = 0;
    bool b = false;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;
    const Json* get(const char* k) const {
        auto it = obj.find(k);
        return kind == OBJ && it != obj.end() ? &it->second : nullptr;
    }
};

struct JsonReader {
    const char* p;
    const char* end;
    int depth = 0;
    void ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++; }
    bool lit(const char* w) {
        const size_t n = strlen(w);
        if ((size_t)(end - p) < n || memcmp(p, w, n)) return false;
        p += n;
        return true;
    }
    static void utf8(std::string& s, u32 c) {
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 63)); }
        else { s += (char)(0xE0 | c >> 12); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
    }
    bool string(std::string& s) {
        if (p >= end || *p != '"') return false;
        for (p++; p < end && *p != '"'; p++) {
            if ((u8)*p < 0x20) return false;
            if (*p != '\\') { s += *p; continue; }
            if (++p >= end) return false;
            switch (*p) {
            case '"': case '\\': case '/': s += *p; break;
            case 'b': s += '\b'; break;
            case 'f': s += '\f'; break;
            case 'n': s += '\n'; break;
            case 'r': s += '\r'; break;
            case 't': s += '\t'; break;
            case 'u': {
                if (end - p < 5) return false;
                u32 c = 0;
                for (int i = 1; i <= 4; i++) {
                    const char h = p[i];
                    c = c * 16 + (u32)(h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 :
                                       h >= 'A' && h <= 'F' ? h - 'A' + 10 : 99);
                    if (c > 0xFFFF) return false;
                }
                utf8(s, c);
                p += 4;
                break;
            }
            default: return false;
            }
        }
        if (p >= end) return false;
        p++;
        return true;
    }
    bool value(Json& v) {
        ws();
        if (p >= end || ++depth > 32) return false;
        bool ok = true;
        if (*p == '{') {
            v.kind = Json::OBJ;
            p++;
            ws();
            if (p < end && *p == '}') p++;
            else
                for (;;) {
                    std::string k;
                    ws();
                    if (!string(k)) return false;
                    ws();
                    if (p >= end || *p++ != ':') return false;
                    if (!value(v.obj[k])) return false;
                    ws();
                    if (p < end && *p == ',') { p++; continue; }
                    if (p < end && *p == '}') { p++; break; }
                    return false;
                }
        } else if (*p == '[') {
            v.kind = Json::ARR;
            p++;
            ws();
            if (p < end && *p == ']') p++;
            else
                for (;;) {
                    v.arr.emplace_back();
                    if (!value(v.arr.back())) return false;
                    ws();
                    if (p < end && *p == ',') { p++; continue; }
                    if (p < end && *p == ']') { p++; break; }
                    return false;
                }
        } else if (*p == '"') {
            v.kind = Json::STR;
            ok = string(v.str);
        } else if (lit("true")) { v.kind = Json::BOOL; v.b = true; }
        else if (lit("false")) { v.kind = Json::BOOL; }
        else if (lit("null")) { v.kind = Json::NUL; }
        else {
            v.kind = Json::NUM;
            const char* s = p;
            if (p < end && *p == '-') p++;
            while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) p++;
            if (p == s) return false;
            v.num = strtod(std::string(s, p).c_str(), nullptr);
        }
        depth--;
        return ok;
    }
};

std::string lower(std::string s) {
    for (char& ch : s) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    return s;
}

std::string text(const Json& m, const char* k, size_t most) {
    const Json* v = m.get(k);
    if (!v || v->kind != Json::STR) return "";
    std::string s = v->str.substr(0, most);
    for (char& ch : s) if ((u8)ch < 0x20) ch = ' ';
    return s;
}

}  // namespace

bool inflate(const u8* in, size_t n, std::vector<u8>& out, size_t limit) {
    out.clear();
    Inflate inf(in, n, out, limit);
    return inf.run();
}

bool unzip(const std::vector<u8>& zip, std::vector<std::pair<std::string, std::vector<u8>>>& files, std::string& err) {
    files.clear();
    const size_t n = zip.size();
    if (n < 22) { err = "not a zip file"; return false; }
    // the end of central directory record: the last "PK\5\6" with room for its comment
    size_t e = n - 22;
    for (;; e--) {
        if (rd32(&zip[e]) == 0x06054B50u && e + 22 + rd16(&zip[e + 20]) == n) break;
        if (e == 0 || n - e > 22 + 65535) { err = "not a zip file"; return false; }
    }
    const u32 count = rd16(&zip[e + 10]), dir_size = rd32(&zip[e + 12]), dir_at = rd32(&zip[e + 16]);
    if ((u64)dir_at + dir_size > e || count > 4096) { err = "a damaged zip file"; return false; }
    u64 total = 0;
    for (size_t at = dir_at, i = 0; i < count; i++) {
        if (at + 46 > e || rd32(&zip[at]) != 0x02014B50u) { err = "a damaged zip file"; return false; }
        const u32 flags = rd16(&zip[at + 8]), method = rd16(&zip[at + 10]), crc = rd32(&zip[at + 16]);
        const u32 csize = rd32(&zip[at + 20]), usize = rd32(&zip[at + 24]);
        const u32 nl = rd16(&zip[at + 28]), xl = rd16(&zip[at + 30]), cl = rd16(&zip[at + 32]), local = rd32(&zip[at + 42]);
        if (at + 46 + nl > e) { err = "a damaged zip file"; return false; }
        std::string name((const char*)&zip[at + 46], nl);
        at += 46 + (size_t)nl + xl + cl;
        if (name.empty() || name.back() == '/') continue;   // a folder
        if (flags & 1) { err = name + " is encrypted"; return false; }
        if (method != 0 && method != 8) { err = name + ": unsupported compression (only stored or deflated)"; return false; }
        total += usize;
        if (usize > MAX_PACKAGE_BYTES || total > 2ull * MAX_PACKAGE_BYTES) { err = name + " is too big"; return false; }
        if ((u64)local + 30 > n || rd32(&zip[local]) != 0x04034B50u) { err = "a damaged zip file"; return false; }
        const size_t data = (size_t)local + 30 + rd16(&zip[local + 26]) + rd16(&zip[local + 28]);
        if ((u64)data + csize > n) { err = "a damaged zip file"; return false; }
        std::vector<u8> out;
        if (method == 0) {
            if (csize != usize) { err = "a damaged zip file"; return false; }
            out.assign(zip.begin() + data, zip.begin() + data + csize);
        } else {
            out.reserve(usize);
            Inflate inf(&zip[data], csize, out, usize);
            if (!inf.run() || out.size() != usize) { err = name + ": damaged compressed data"; return false; }
        }
        if (crc32(out.data(), out.size()) != crc) { err = name + ": damaged (CRC)"; return false; }
        for (char& ch : name) if (ch == '\\') ch = '/';
        files.emplace_back(name, std::move(out));
    }
    return true;
}

std::vector<u8> make_bind(const std::vector<std::pair<std::string, std::vector<u8>>>& files) {
    std::vector<u8> out(8 + 40 * files.size(), 0);
    memcpy(out.data(), "BIND", 4);
    const u32 n = (u32)files.size();
    memcpy(&out[4], &n, 4);
    for (size_t i = 0; i < files.size(); i++) {
        if (i) {
            while (out.size() & 3) out.push_back(0);
            out.insert(out.end(), 4, 0);   // the gap the game's BINDs have between files
        }
        const u32 at = (u32)out.size(), size = (u32)files[i].second.size();
        std::string name = files[i].first.substr(files[i].first.find_last_of('/') + 1);
        for (char& ch : name) if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        memcpy(&out[8 + 40 * i], name.data(), std::min<size_t>(name.size(), 31));
        memcpy(&out[8 + 40 * i + 32], &at, 4);
        memcpy(&out[8 + 40 * i + 36], &size, 4);
        out.insert(out.end(), files[i].second.begin(), files[i].second.end());
    }
    while (out.size() & 3) out.push_back(0);
    out.insert(out.end(), 4, 0);
    return out;
}

// a whole number from lo to hi: the range is checked on the double first, so a later cast to an integer is defined
// (NaN and the infinities fail the comparisons)
static bool whole_in(const Json& v, double lo, double hi) {
    return v.kind == Json::NUM && v.num >= lo && v.num <= hi && v.num == std::floor(v.num);
}

// an id that can name a file on every system: no leading or trailing dot, and no Windows device name before the
// first dot (CON, PRN, AUX, NUL, COM1-9, LPT1-9, also COM0 and LPT0); ids are lower case already
static bool id_names_a_file(const std::string& id) {
    if (id.empty() || id.front() == '.' || id.back() == '.') return false;
    const std::string stem = id.substr(0, id.find('.'));
    static const char* const k_dev[] = {"con", "prn", "aux", "nul"};
    for (const char* d : k_dev) if (stem == d) return false;
    if (stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) && stem[3] >= '0' && stem[3] <= '9')
        return false;
    return true;
}

bool parse(const std::vector<u8>& bytes, const std::string& file, Map& out, std::string& err) {
    out = Map();
    out.file = file;
    if (bytes.size() > MAX_PACKAGE_BYTES) { err = "bigger than " + std::to_string(MAX_PACKAGE_BYTES >> 20) + " MB"; return false; }
    std::vector<std::pair<std::string, std::vector<u8>>> files;
    if (!unzip(bytes, files, err)) return false;
    // the files at the top, or all in one folder (a zip made from the package's folder)
    std::string top;
    for (const auto& f : files)
        if (lower(f.first.substr(f.first.find_last_of('/') + 1)) == "manifest.json") {
            top = f.first.substr(0, f.first.size() - strlen("manifest.json"));
            break;
        }
    const std::vector<u8>* manifest = nullptr;
    const std::vector<u8>* whole = nullptr;
    std::vector<std::pair<std::string, std::vector<u8>>> parts;
    for (const auto& f : files) {
        if (f.first.compare(0, top.size(), top)) continue;
        const std::string rel = lower(f.first.substr(top.size()));
        if (rel == "manifest.json") manifest = &f.second;
        else if (rel == "level.bind") whole = &f.second;
        else if (rel.compare(0, 6, "level/") == 0 && rel.find('/', 6) == std::string::npos) parts.push_back(f);
        else if (rel.compare(0, 9, "textures/") == 0 && rel.size() == 9 + 20 && rel.compare(25, 4, ".png") == 0) {
            u64 h = 0;
            bool hex = true;
            for (size_t i = 9; i < 25; i++) {
                const char c = rel[i];
                hex &= (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                h = h << 4 | (u64)(c <= '9' ? c - '0' : c - 'a' + 10);
            }
            if (hex) out.textures.emplace_back(h, f.second);
        }
    }
    // the pictures' sizes from their headers, before any is read (PNG_MAX_SIDE, MAX_LEVEL_PIXELS)
    auto png_size = [](const std::vector<u8>& d, u32& w, u32& h) {
        static const u8 sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
        if (d.size() < 8 + 8 + 13 || memcmp(d.data(), sig, 8) || memcmp(d.data() + 12, "IHDR", 4)) return false;
        w = (u32)d[16] << 24 | (u32)d[17] << 16 | (u32)d[18] << 8 | d[19];
        h = (u32)d[20] << 24 | (u32)d[21] << 16 | (u32)d[22] << 8 | d[23];
        return true;
    };
    u64 pixels = 0;
    auto picture = [&](const std::vector<u8>& png, const std::string& name) {
        u32 w = 0, h = 0;
        if (!png_size(png, w, h)) { err = name + " is not a PNG"; return false; }
        if (!w || !h || w > PNG_MAX_SIDE || h > PNG_MAX_SIDE) {
            err = name + " is " + std::to_string(w) + " x " + std::to_string(h) + ": at most " + std::to_string(PNG_MAX_SIDE) +
                  " on each side";
            return false;
        }
        pixels += (u64)w * h;
        if (pixels > MAX_LEVEL_PIXELS) {
            err = "the level's pictures are too big together (at most " + std::to_string(MAX_LEVEL_PIXELS >> 20) + " million pixels)";
            return false;
        }
        return true;
    };
    for (const auto& t : out.textures) {
        char name[40];
        snprintf(name, sizeof name, "textures/%016llx.png", (unsigned long long)t.first);
        if (!picture(t.second, name)) return false;
    }
    if (!manifest) { err = "no manifest.json"; return false; }
    Json m;
    JsonReader r{(const char*)manifest->data(), (const char*)manifest->data() + manifest->size()};
    if (!r.value(m) || m.kind != Json::OBJ) { err = "manifest.json is not a JSON object"; return false; }
    const Json* fmt = m.get("format");
    const int format = fmt && whole_in(*fmt, 1, 1e9) ? (int)fmt->num : 0;
    if (format < 1) { err = "manifest.json: no \"format\""; return false; }
    if (format > FORMAT) { err = "made for a newer version of the game (format " + std::to_string(format) + ")"; return false; }
    out.id = text(m, "id", 64);
    out.version = text(m, "version", 32);
    out.name = text(m, "name", 64);
    out.author = text(m, "author", 64);
    out.description = text(m, "description", 512);
    if (out.id.empty()) { err = "manifest.json: no \"id\""; return false; }
    for (char ch : out.id)
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_')) {
            err = "manifest.json: \"id\" may hold only a-z 0-9 . - _";
            return false;
        }
    // the id names the level's file in maps/ (<id>.tbmap, <id>-<hash>.tbmap): Windows refuses names that start or end
    // with a dot, and a name whose part before the first dot is a device (con, nul, com1...), whatever follows
    if (!id_names_a_file(out.id)) {
        err = "manifest.json: \"id\" cannot start or end with a dot, or be a Windows device name (con, prn, aux, nul, "
              "com1-9, lpt1-9)";
        return false;
    }
    if (out.name.empty()) out.name = out.id;
    const Json* base = m.get("base");
    if (!base || !whole_in(*base, 0, 45)) {
        err = "manifest.json: \"base\" must be one of the game's maps, 0 to 45";
        return false;
    }
    out.base = (int)base->num;
    if (const Json* modes = m.get("modes")) {
        if (modes->kind != Json::ARR) { err = "manifest.json: \"modes\" must be a list"; return false; }
        for (const Json& v : modes->arr) {
            const std::string s = v.kind == Json::STR ? lower(v.str) : "";
            const u32 bit = s == "deathmatch" ? DEATHMATCH : s == "bombball" ? BOMBBALL : s == "domination" ? DOMINATION :
                            s == "capture" ? CAPTURE : 0;
            if (!bit) { err = "manifest.json: unknown mode \"" + s + "\""; return false; }
            out.modes |= bit;
        }
    }
    if (whole) {
        out.level = *whole;
    } else if (!parts.empty()) {
        // the game reads a level's files by their place: TIM, TIM.BND, MDL.BND, PLD, PND, CL2, PTH
        static const char* const order[7] = {".tim", "tim.bnd", "mdl.bnd", ".pld", ".pnd", ".cl2", ".pth"};
        std::vector<std::pair<std::string, std::vector<u8>>> sorted;
        for (const char* suffix : order) {
            const size_t sl = strlen(suffix);
            const std::pair<std::string, std::vector<u8>>* hit = nullptr;
            for (const auto& f : parts) {
                const std::string nm = lower(f.first.substr(f.first.find_last_of('/') + 1));
                const bool bnd = nm == "tim.bnd" || nm == "mdl.bnd";
                if (nm.size() >= sl && nm.compare(nm.size() - sl, sl, suffix) == 0 && (bnd || suffix[0] == '.')) {
                    if (suffix[0] == '.' && bnd) continue;
                    if (hit) { err = "level/ holds two " + std::string(suffix) + " files"; return false; }
                    hit = &f;
                }
            }
            if (!hit) { err = "level/ has no " + std::string(suffix) + " file"; return false; }
            sorted.push_back(*hit);
        }
        if (sorted.size() != parts.size()) { err = "level/ holds files the game does not read"; return false; }
        out.level = make_bind(sorted);
    } else {
        err = "no level (level.bind or the level/ folder)";
        return false;
    }
    if (out.level.size() < 8 + 7 * 40 || memcmp(out.level.data(), "BIND", 4) || rd32(&out.level[4]) != 7) {
        err = "the level is not a BIND of 7 files";
        return false;
    }
    if (out.level.size() > MAX_LEVEL_BYTES) { err = "the level is bigger than " + std::to_string(MAX_LEVEL_BYTES >> 20) + " MB"; return false; }
    for (u32 i = 0; i < 7; i++) {
        const u32 at = rd32(&out.level[8 + 40 * i + 32]), size = rd32(&out.level[8 + 40 * i + 36]);
        if ((u64)at + size > out.level.size()) { err = "the level's BIND is damaged"; return false; }
    }
    out.hash = fnv(bytes.data(), bytes.size());
    return true;
}

std::vector<std::string> list(const std::string& dir) {
    std::vector<std::string> out;
    for (const std::string& f : list_files(dir, ".tbmap")) out.push_back(dir + PATH_SEP + f);
    return out;
}

}  // namespace tbmap
