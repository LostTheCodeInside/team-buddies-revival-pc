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
u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

int paeth(int a, int b, int c) {
    const int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}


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

std::vector<u8> make_tim(const std::vector<u32>& rgba, int pw, int ph, int w, int h) {
    std::vector<u8> out(20 + (size_t)w * h * 2, 0);
    const u32 head[5] = {0x10, 2, 12 + (u32)(w * h * 2), 0, (u32)w | (u32)h << 16};
    memcpy(out.data(), head, 20);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const u32 c = rgba[(size_t)(y * ph / h) * pw + (size_t)(x * pw / w)];
            u16 v = (u16)(((c >> 3) & 31) | (((c >> 11) & 31) << 5) | (((c >> 19) & 31) << 10));
            if (!v) v = 0x8000;
            memcpy(&out[20 + 2 * ((size_t)y * w + x)], &v, 2);
        }
    return out;
}

bool unzip_each(const std::vector<u8>& zip, u32 max_files, u64 max_bytes,
                const std::function<bool(const std::string&, u32, std::vector<u8>&)>& fn, std::string& err) {
    const size_t n = zip.size();
    if (n < 22) { err = "not a zip file"; return false; }
    // the end of central directory record: the last "PK\5\6" with room for its comment
    size_t e = n - 22;
    for (;; e--) {
        if (rd32(&zip[e]) == 0x06054B50u && e + 22 + rd16(&zip[e + 20]) == n) break;
        if (e == 0 || n - e > 22 + 65535) { err = "not a zip file"; return false; }
    }
    const u32 count = rd16(&zip[e + 10]), dir_size = rd32(&zip[e + 12]), dir_at = rd32(&zip[e + 16]);
    if ((u64)dir_at + dir_size > e || count > max_files) { err = count > max_files ? "too many files" : "a damaged zip file"; return false; }
    for (size_t at = dir_at, i = 0; i < count; i++) {
        if (at + 46 > e || rd32(&zip[at]) != 0x02014B50u) { err = "a damaged zip file"; return false; }
        const u32 made_by = rd16(&zip[at + 4]), flags = rd16(&zip[at + 8]), method = rd16(&zip[at + 10]), crc = rd32(&zip[at + 16]);
        const u32 csize = rd32(&zip[at + 20]), usize = rd32(&zip[at + 24]);
        const u32 nl = rd16(&zip[at + 28]), xl = rd16(&zip[at + 30]), cl = rd16(&zip[at + 32]), attr = rd32(&zip[at + 38]);
        const u32 local = rd32(&zip[at + 42]);
        if (at + 46 + nl > e) { err = "a damaged zip file"; return false; }
        std::string name((const char*)&zip[at + 46], nl);
        at += 46 + (size_t)nl + xl + cl;
        if (name.empty() || name.back() == '/') continue;   // a folder
        if (flags & 1) { err = name + " is encrypted"; return false; }
        if (method != 0 && method != 8) { err = name + ": unsupported compression (only stored or deflated)"; return false; }
        if (usize > max_bytes) { err = name + " is too big"; return false; }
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
        const u32 mode = (made_by >> 8) == 3 ? attr >> 16 : 0;   // made on Unix: the file's mode in the high half
        if (!fn(name, mode, out)) return false;
    }
    return true;
}

bool unzip(const std::vector<u8>& zip, std::vector<std::pair<std::string, std::vector<u8>>>& files, std::string& err) {
    files.clear();
    u64 total = 0;
    return unzip_each(zip, 4096, MAX_PACKAGE_BYTES, [&](const std::string& name, u32, std::vector<u8>& data) {
        total += data.size();
        if (total > 2ull * MAX_PACKAGE_BYTES) { err = name + " is too big"; return false; }
        files.emplace_back(name, std::move(data));
        return true;
    }, err);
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
    const std::vector<u8>* loading = nullptr;
    std::vector<std::pair<std::string, std::vector<u8>>> parts;
    for (const auto& f : files) {
        if (f.first.compare(0, top.size(), top)) continue;
        const std::string rel = lower(f.first.substr(top.size()));
        if (rel == "manifest.json") manifest = &f.second;
        else if (rel == "level.bind") whole = &f.second;
        else if (rel == "loading.png") loading = &f.second;
        else if (rel == "music.mp3") {   // the level's own battle music: an ID3 tag or an MPEG audio frame first
            const std::vector<u8>& b = f.second;
            const bool id3 = b.size() > 10 && b[0] == 'I' && b[1] == 'D' && b[2] == '3';
            const bool frame = b.size() > 4 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0;
            if (!id3 && !frame) { err = "music.mp3 is not an MP3 file"; return false; }
            out.song = b;
        }
        else if (rel.compare(0, 6, "rules/") == 0) {   // rules/deathmatch.bin ...: the battle's mission script
            const std::string t = rel.substr(6);
            const u32 mode = t == "deathmatch.bin" ? DEATHMATCH : t == "bombball.bin" ? BOMBBALL : t == "domination.bin" ? DOMINATION
                             : t == "capture.bin" ? CAPTURE : 0;
            if (!mode) { err = "rules/" + t + ": the name must be deathmatch, bombball, domination or capture .bin"; return false; }
            if (f.second.size() < 0x38 || f.second.size() > (256u << 10)) { err = "rules/" + t + " is not a mission script"; return false; }
            out.rules.emplace_back(mode, f.second);
        } else if (rel.compare(0, 6, "units/") == 0) {   // units/STCOMMANDO.BIN ...: unit stats, in place of the base map's
            std::string n = rel.substr(6);
            for (char& ch : n) if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
            bool ok = n.size() > 6 && n.size() < 32 && n.compare(0, 2, "ST") == 0 && n.compare(n.size() - 4, 4, ".BIN") == 0;
            for (char ch : n) ok = ok && ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.');
            if (!ok || f.second.size() > (64u << 10)) { err = "units/" + n + ": not a unit stats file (ST<NAME>.BIN)"; return false; }
            out.units.emplace_back(n, f.second);
        }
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
    // the pictures' sizes, before any is read (PNG_MAX_SIDE, MAX_LEVEL_PIXELS)
    u64 pixels = 0;
    auto picture = [&](const std::vector<u8>& png, const std::string& name) {
        u32 w = 0, h = 0;
        if (!png_size(png.data(), png.size(), w, h)) { err = name + " is not a PNG"; return false; }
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
    if (loading && !picture(*loading, "loading.png")) return false;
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
    if (const Json* mf = m.get("made_from"))   // only shown (the launcher): a value it can't use is left out
        if (whole_in(*mf, 0, 47)) out.made_from = (int)mf->num;
    auto mode_of = [](const Json& v) -> u32 {
        const std::string s = v.kind == Json::STR ? lower(v.str) : "";
        return s == "deathmatch" ? DEATHMATCH : s == "bombball" ? BOMBBALL : s == "domination" ? DOMINATION : s == "capture" ? CAPTURE : 0;
    };
    if (const Json* modes = m.get("modes")) {
        if (modes->kind != Json::ARR) { err = "manifest.json: \"modes\" must be a list"; return false; }
        for (const Json& v : modes->arr) {
            const u32 bit = mode_of(v);
            if (!bit) { err = "manifest.json: unknown mode \"" + (v.kind == Json::STR ? v.str : std::string("?")) + "\""; return false; }
            out.modes |= bit;
        }
    }
    if (const Json* mu = m.get("music")) {
        if (!whole_in(*mu, 0, 7)) {
            err = "manifest.json: \"music\" must be one of the game's tracks, 0 to 7";
            return false;
        }
        out.music = (int)mu->num;
    }
    if (const Json* cr = m.get("crates")) {   // [[normal, mega] x 6]
        bool ok = cr->kind == Json::ARR && cr->arr.size() == 6;
        for (size_t i = 0; ok && i < cr->arr.size(); i++) {
            const Json& pr = cr->arr[i];
            ok = pr.kind == Json::ARR && pr.arr.size() == 2;
            for (size_t k = 0; ok && k < 2; k++)
                ok = whole_in(pr.arr[k], 0, 179);
            if (ok) out.crates.emplace_back((int)pr.arr[0].num, (int)pr.arr[1].num);
        }
        if (!ok) { err = "manifest.json: \"crates\" must be 6 pairs of toys [normal, mega], 0 to 179"; return false; }
    }
    // format 2: the crate zones' settings, LEVELS.BIN rows (docs/TBMAP_FORMAT.md); a rate of 0 with an end crashes the game
    if (const Json* zs = m.get("zones")) {
        bool ok = zs->kind == Json::ARR && zs->arr.size() <= 255;
        for (size_t i = 0; ok && i < zs->arr.size(); i++) {
            const Json& row = zs->arr[i];
            ok = row.kind == Json::ARR && row.arr.size() == 10;
            std::array<s32, 10> r{};
            for (size_t k = 0; ok && k < 10; k++) {
                ok = whole_in(row.arr[k], -2147483648.0, 2147483647.0); // the s32 range, on the double: then the cast
                if (ok) r[k] = (s32)row.arr[k].num;
            }
            if (ok && ((r[6] == 0 && r[4] != 0) || (r[7] == 0 && r[5] != 0))) {
                err = "manifest.json: crate zone " + std::to_string(i + 1) + ": a rate of 0 with an end";
                return false;
            }
            if (ok) out.zones.push_back(r);
        }
        if (!ok) { err = "manifest.json: \"zones\" must be a list of at most 255 rows of 10 integers"; return false; }
        out.has_zones = true;
    }
    // format 2: {"type": "capture", "players": 4, "rules": 6}, one per battle type
    if (const Json* battles = m.get("battles")) {
        if (battles->kind != Json::ARR || battles->arr.empty() || battles->arr.size() > 4) {
            err = "manifest.json: \"battles\" must be a list of 1 to 4 battles";
            return false;
        }
        out.modes = 0;
        for (const Json& b : battles->arr) {
            const Json* t = b.kind == Json::OBJ ? b.get("type") : nullptr;
            Battle bt;
            bt.mode = t ? mode_of(*t) : 0;
            if (!bt.mode) { err = "manifest.json: a battle's \"type\" must be deathmatch, bombball, domination or capture"; return false; }
            if (out.modes & bt.mode) { err = "manifest.json: two battles of the same type"; return false; }
            if (const Json* pl = b.get("players")) {
                if (!whole_in(*pl, 2, 6)) {
                    err = "manifest.json: a battle's \"players\" must be 2 to 6";
                    return false;
                }
                bt.players = (int)pl->num;
            }
            if (const Json* r = b.get("rules")) {
                if (!whole_in(*r, 0, 45)) {
                    err = "manifest.json: a battle's \"rules\" must be one of the game's maps, 0 to 45";
                    return false;
                }
                bt.rules = (int)r->num;
            }
            out.modes |= bt.mode;
            out.battles.push_back(bt);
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
    if (loading) {   // the loading picture: made a TIM when the disc's size is known (cdrom.cpp)
        Image img;
        if (!png_read(loading->data(), loading->size(), img) || img.w < 1 || img.h < 1) { err = "loading.png is not a PNG this game reads"; return false; }
        out.loading = std::move(img.rgba);
        out.loading_w = img.w;
        out.loading_h = img.h;
    }
    out.hash = fnv(bytes.data(), bytes.size());
    return true;
}

bool png_size(const u8* d, size_t n, u32& w, u32& h) {
    static const u8 sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    if (n < 8 + 8 + 13 || memcmp(d, sig, 8) || memcmp(d + 12, "IHDR", 4)) return false;
    w = be32(d + 16);
    h = be32(d + 20);
    return true;
}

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
    if (!w || !h || w > PNG_MAX_SIDE || h > PNG_MAX_SIDE || inter) return false;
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
    if (!inflate(idat.data() + 2, idat.size() - 2, raw, (row + 1) * h) || raw.size() != (row + 1) * h) return false;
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
        const u32 c = crc32(&out[at], 4 + data.size());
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

std::vector<std::string> list(const std::string& dir) {
    std::vector<std::string> out;
    for (const std::string& f : list_files(dir, ".tbmap")) out.push_back(dir + PATH_SEP + f);
    return out;
}

}  // namespace tbmap
