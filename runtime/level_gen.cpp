// level_gen.cpp - a battle level from a design text and a donor level (see level_gen.h).
//
// From the donor: the art (TIM, TIM.BND, MDL.BND), the model names, the base compound (house and flag pole around a
// base pad, per quarter), the PLD head and unit sides, the base pad picture (2 x 2 cells) and the looks of the cells
// (same corner shape, nearest height, the most common texture + palette there). A cell record = u16 tile, 4 bytes uv,
// byte 7 palette, vertex colours, +24 split diagonal: copied whole. From the design: heights, cells, objects, bases,
// goal points, crate zones, zone map; collision lines (CL2) and avoidance outlines (PLD block 7) around what units
// cannot reach; the animations: the donor's frames and a record for each cell with a look the donor animates.
// Ground looks by character (LOOK: the donor's flat cells of those kinds), a dry ford bed at water height ('m'), and
// objects from other levels (IMPORT: model + its textures copied into MDL.BND / TIM.BND, the source level's object
// type). Orientation: file rows run from z = -16384 up; the design's row 0 is the north (+z) edge.
//
// The bytes are fixed by the inputs and match the reference generator exactly: object placement draws from a
// Mersenne Twister seeded with init_by_array({4}) through rejection sampling (randrange), rounding is half to even,
// divisions and shifts of negatives floor, ties go to the first candidate in the order the reference keeps.
#include "level_gen.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <map>
#include <set>
#include <utility>

namespace {

typedef int64_t s64;
typedef uint64_t u64;
typedef std::string Buf;   // bytes; std::string compares like unsigned bytes

struct Fail { std::string msg; };
[[noreturn]] void fail(const std::string& m) { throw Fail{m}; }
std::string str(s64 v) { return std::to_string((long long)v); }

s64 fdiv(s64 a, s64 b) {   // floor division
    s64 q = a / b;
    if (a % b != 0 && ((a < 0) != (b < 0))) q--;
    return q;
}

// No floating point anywhere: the same bytes from every compiler and machine. Where the reference works in floats,
// the values are exact fractions here and get the same rounding.
s64 round_div(s64 n, s64 d) {   // n / d, rounded half to even
    if (d == 0) fail("a division by zero");
    if (d < 0) { n = -n; d = -d; }
    s64 q = fdiv(n, d);
    const s64 r2 = (n - q * d) * 2;   // twice the remainder: 0 <= r2 < 2d
    if (r2 > d || (r2 == d && (q & 1) != 0)) q++;
    return q;
}

s64 sabs(s64 v) { return v < 0 ? -v : v; }

s64 hyp(s64 a, s64 b) {   // the length of (a, b), rounded (it is never exactly half way for whole numbers)
    if (a == 0) return sabs(b);
    if (b == 0) return sabs(a);
    if (sabs(a) > 1000000000 || sabs(b) > 1000000000) fail("a number is out of range");
    const u64 n = (u64)(a * a) + (u64)(b * b);
    u64 lo = 0, hi = 3037000500u;   // the root: the largest s with s * s <= n
    while (lo < hi) {
        const u64 m = lo + (hi - lo + 1) / 2;
        if (m * m <= n) lo = m; else hi = m - 1;
    }
    return (s64)(n - lo * lo > lo ? lo + 1 : lo);   // sqrt(n) > lo + 1/2 exactly when n > lo * lo + lo
}

// ---- bytes ----

void need(const Buf& b, s64 o, s64 n, const char* what) {
    if (o < 0 || o > (s64)b.size() || (s64)b.size() - o < n) fail(std::string(what) + ": read past the end");
}
u32 rd8(const Buf& b, s64 o, const char* what) { need(b, o, 1, what); return (u8)b[(size_t)o]; }
u32 rd16(const Buf& b, s64 o, const char* what) {
    need(b, o, 2, what);
    return (u32)(u8)b[(size_t)o] | (u32)(u8)b[(size_t)o + 1] << 8;
}
s64 rds16(const Buf& b, s64 o, const char* what) { const u32 v = rd16(b, o, what); return v >= 0x8000 ? (s64)v - 0x10000 : (s64)v; }
u32 rd32(const Buf& b, s64 o, const char* what) { return rd16(b, o, what) | rd16(b, o + 2, what) << 16; }

// b[start:stop] with slice rules: negative counts from the end, both clamped
Buf slice(const Buf& b, s64 start, s64 stop) {
    const s64 n = (s64)b.size();
    if (start < 0) start = (std::max)(start + n, (s64)0); else if (start > n) start = n;
    if (stop < 0) stop = (std::max)(stop + n, (s64)0); else if (stop > n) stop = n;
    return stop > start ? b.substr((size_t)start, (size_t)(stop - start)) : Buf();
}

void put(Buf& o, s64 v, int bytes, s64 lo, s64 hi) {
    if (v < lo || v > hi) fail("the value " + str(v) + " does not fit its field");
    for (int k = 0; k < bytes; k++) o += (char)(u8)((u64)v >> (8 * k));
}
void pB(Buf& o, s64 v) { put(o, v, 1, 0, 255); }
void pH(Buf& o, s64 v) { put(o, v, 2, 0, 65535); }
void ph(Buf& o, s64 v) { put(o, v, 2, -32768, 32767); }
void pI(Buf& o, s64 v) { put(o, v, 4, 0, 4294967295LL); }

Buf upper(Buf s) { for (char& c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 32); return s; }
Buf lower(Buf s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32); return s; }
Buf stem(const Buf& name) { return name.substr(0, name.find('\0')); }   // up to the first NUL
bool starts(const Buf& s, const Buf& p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool ends(const Buf& s, const Buf& e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }

// ---- BIND: u32 'BIND', u32 n, n x (32-byte name, u32 offset, u32 size); each part + 4 zero bytes, padded to 4 ----

struct Part { Buf name, data; };
typedef std::vector<Part> Parts;

Parts unpack(const Buf& b, const std::string& what) {
    if (b.compare(0, 4, "BIND") != 0) fail(what + ": not a BIND");
    const s64 n = rd32(b, 4, "BIND");
    Parts parts;
    for (s64 i = 0; i < n; i++) {
        const s64 e = 8 + 40 * i;
        need(b, e, 40, "BIND");
        const s64 off = rd32(b, e + 32, "BIND"), size = rd32(b, e + 36, "BIND");
        if (off + size > (s64)b.size()) fail(what + ": part " + str(i) + " runs past the end");
        parts.push_back(Part{b.substr((size_t)e, 32), b.substr((size_t)off, (size_t)size)});
    }
    return parts;
}

Buf pack(const Parts& parts) {
    Buf head = "BIND", body;
    pI(head, (s64)parts.size());
    const s64 off = 8 + 40 * (s64)parts.size();
    for (const Part& p : parts) {
        head += p.name;
        pI(head, off + (s64)body.size());
        pI(head, (s64)p.data.size());
        body += p.data;
        body.append(4, '\0');
        while ((off + (s64)body.size()) % 4) body += '\0';
    }
    return head + body;
}

size_t part(const Parts& parts, const Buf& ext) {
    for (size_t i = 0; i < parts.size(); i++)
        if (ends(upper(stem(parts[i].name)), ext)) return i;
    fail("no " + ext);
}

// ---- PND: the terrain (ENG 800A5AC8); heights: RAM = -v * 64 ----

struct Pnd {
    const Buf* b;
    s64 models, objects, w, h, obj_at, rec2_at, heights_at, cells_at, tail_at, frames_at, anims_at, n3, n4;
    explicit Pnd(const Buf& buf) : b(&buf) {
        if (buf.compare(0, 4, "PSM0") != 0) fail("PND: no PSM0 header");
        models = rd16(buf, 4, "PND"); objects = rd16(buf, 6, "PND"); w = rd16(buf, 8, "PND"); h = rd16(buf, 10, "PND");
        obj_at = 12 + 32 * models;
        rec2_at = obj_at + 20 * objects;
        heights_at = rec2_at + 2 + 20 * (s64)rd16(buf, rec2_at, "PND");
        cells_at = heights_at + 2 * w * h;
        tail_at = cells_at + 28 * (w - 1) * (h - 1);
        frames_at = tail_at + 4 * (w - 1) * (h - 1);
        n3 = (std::max)(rds16(buf, frames_at, "PND frames"), (s64)0);
        anims_at = frames_at + 2 + 12 * n3;
        n4 = rd16(buf, anims_at, "PND anims");
        if (anims_at + 2 + 16 * n4 != (s64)buf.size()) fail("PND does not end after the anim records");
    }
    s64 height(s64 i, s64 j) const { return rds16(*b, heights_at + 2 * (j * w + i), "PND heights"); }
    s64 cell_at(s64 i, s64 j) const { return cells_at + 28 * (j * (w - 1) + i); }
    Buf cell(s64 i, s64 j) const {   // a whole 28-byte record
        const s64 o = cell_at(i, j);
        need(*b, o, 28, "PND cells");
        return b->substr((size_t)o, 28);
    }
};

// ---- PLD: 8-byte head, 17 u32 offsets from byte 8, 17 blocks each starting with its count ----

void pld_parse(const Buf& b, Buf& head, std::vector<Buf>& blocks) {
    s64 offs[17];
    for (int k = 0; k < 17; k++) offs[k] = rd32(b, 8 + 4 * k, "PLD");
    if (offs[0] != 68) fail("PLD: the first block is not at 68");
    blocks.assign(17, Buf());
    for (int k = 0; k < 17; k++) blocks[k] = slice(b, 8 + offs[k], 8 + (k < 16 ? offs[k + 1] : (s64)b.size() - 8));
    head = b.substr(0, 8);
}

Buf pld_pack(const Buf& head, const std::vector<Buf>& blocks) {
    Buf o = head;
    s64 at = 68;
    for (const Buf& x : blocks) {
        if (x.size() < 4 || x.size() % 4) fail("PLD: a block is not a whole number of words");
        pI(o, at);
        at += (s64)x.size();
    }
    for (const Buf& x : blocks) o += x;
    return o;
}

std::vector<std::pair<s64, s64>> pld_bases(const Buf& blk) {
    const s64 n = rd32(blk, 0, "PLD bases");
    std::vector<std::pair<s64, s64>> v;
    for (s64 i = 0; i < n; i++) v.push_back(std::make_pair(rds16(blk, 4 + 8 * i, "PLD bases"), rds16(blk, 6 + 8 * i, "PLD bases")));
    return v;
}

// ---- random: MT19937 seeded like init_by_array({4}); randrange through getrandbits + rejection ----

struct Random {
    u32 mt[624];
    int mti;
    explicit Random(u32 seed) {
        mt[0] = 19650218u;
        for (mti = 1; mti < 624; mti++) mt[mti] = 1812433253u * (mt[mti - 1] ^ (mt[mti - 1] >> 30)) + (u32)mti;
        const u32 key[1] = {seed};
        const int len = 1;
        int i = 1, j = 0;
        for (int k = 624 > len ? 624 : len; k; k--) {
            mt[i] = (mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1664525u)) + key[j] + (u32)j;
            i++; j++;
            if (i >= 624) { mt[0] = mt[623]; i = 1; }
            if (j >= len) j = 0;
        }
        for (int k = 623; k; k--) {
            mt[i] = (mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1566083941u)) - (u32)i;
            i++;
            if (i >= 624) { mt[0] = mt[623]; i = 1; }
        }
        mt[0] = 0x80000000u;
        mti = 624;
    }
    u32 next() {
        static const u32 mag[2] = {0u, 0x9908b0dfu};
        if (mti >= 624) {
            int k = 0;
            for (; k < 624 - 397; k++) {
                const u32 y = (mt[k] & 0x80000000u) | (mt[k + 1] & 0x7fffffffu);
                mt[k] = mt[k + 397] ^ (y >> 1) ^ mag[y & 1u];
            }
            for (; k < 623; k++) {
                const u32 y = (mt[k] & 0x80000000u) | (mt[k + 1] & 0x7fffffffu);
                mt[k] = mt[k + (397 - 624)] ^ (y >> 1) ^ mag[y & 1u];
            }
            const u32 y = (mt[623] & 0x80000000u) | (mt[0] & 0x7fffffffu);
            mt[623] = mt[396] ^ (y >> 1) ^ mag[y & 1u];
            mti = 0;
        }
        u32 y = mt[mti++];
        y ^= y >> 11;
        y ^= (y << 7) & 0x9d2c5680u;
        y ^= (y << 15) & 0xefc60000u;
        y ^= y >> 18;
        return y;
    }
    s64 below(s64 n) {   // 0 <= r < n, n >= 1: getrandbits(n.bit_length()) until below n
        if (n < 1 || n > 0xFFFFFFFFLL) fail("empty range for randrange()");
        int k = 0;
        while (k < 64 && (n >> k) != 0) k++;
        s64 r;
        do r = (s64)(next() >> (32 - k)); while (r >= n);
        return r;
    }
    s64 range(s64 stop) { if (stop <= 0) fail("empty range for randrange()"); return below(stop); }
    s64 range(s64 start, s64 stop, s64 step) {   // step > 0
        const s64 n = fdiv(stop - start + step - 1, step);
        if (n <= 0) fail("empty range for randrange()");
        return start + step * below(n);
    }
};

// ---- the design ----

// per character: 0..3 = level, 4 = water, 5 = ford bed at water height (Y, Z: a crate zone on it)
int level_of(char ch) {
    switch (ch) {
    case '#': case 'o': return 3;
    case '2': case 'x': case 'k': return 2;
    case '1': case 'T': case 'S': case 'F': case 'R': case 'P': return 1;
    case '.': case 't': case 'B': case 'y': case 'z': case 'g': case 's': case 'f': case 'r': case 'p': return 0;
    case '~': case '=': return 4;   // '=': still water, the same cell without its animation record
    case 'm': case 'n': case 'Y': case 'Z': return 5;   // 'n': a ford without its animation records
    default: return -1;
    }
}
// RAM height per level (file value = -RAM / 64): the donor's own flat heights
const s64 RAM[6] = {256, -256, -768, -1280, 512, 512};
const int WATER = 4;
const s64 CLIFF = 1024;   // a cell whose corners differ by this much is no-go
const u32 SEED = 4;

typedef std::pair<s64, s64> Kind;   // (texture block = tile / 64, palette byte 7)
// flat cells of these characters take these donor kinds instead of the most common one
std::vector<Kind> look_kinds(char ch) {
    std::vector<Kind> v;
    switch (ch) {
    case 's': case 'S': v.push_back(Kind(13, 105)); break;
    case 'f': case 'F': v.push_back(Kind(2, 25)); v.push_back(Kind(2, 15)); v.push_back(Kind(2, 6)); break;
    case 'm': case 'n': case 'Y': case 'Z': v.push_back(Kind(12, 32)); break;
    case '2': case 'x': case 'k': v.push_back(Kind(13, 111)); break;   // plateau tops green, not blue
    default: break;
    }
    return v;
}
// objects: character -> group; "fruit" = the donor's own trees, the others are imported
const char* obj_group(char ch) {
    switch (ch) {
    case 't': case 'T': return "fruit";
    case 'r': case 'R': case 'k': return "rock";
    case 'p': case 'P': return "pine";
    default: return 0;
    }
}
struct ImportModel { const char* name; s64 type; };
struct Import { const char* group; u32 entry; int n; ImportModel models[3]; };
const Import IMPORTS[2] = {
    {"rock", 251, 3, {{"FRN_B_ROCK1", 16}, {"FRN_B_ROCK2", 17}, {"FRN_B_ROCK3", 18}}},   // The Running Lamb
    {"pine", 251, 2, {{"FRN_TreeLong_Small", 2}, {"FRN_TreeLong_Large", 6}, {"", 0}}},
};

typedef std::array<std::array<char, 32>, 32> Grid;

bool is_space(u32 c) {
    return (c >= 9 && c <= 13) || (c >= 0x1C && c <= 0x20) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}
bool is_break(u32 c) {
    return c == 10 || c == 11 || c == 12 || c == 13 || c == 0x1C || c == 0x1D || c == 0x1E || c == 0x85 ||
           c == 0x2028 || c == 0x2029;
}

// the text (UTF-8) split into lines of code points: \n, \r\n, \r and the other line boundaries
std::vector<std::vector<u32>> design_lines(const char* text) {
    std::vector<u32> cps;
    const u8* p = (const u8*)text;
    while (*p) {
        u32 c = *p;
        int n;
        u32 lo;
        if (c < 0x80) { cps.push_back(c); p++; continue; }
        if (c >= 0xC2 && c <= 0xDF) { n = 1; c &= 0x1F; lo = 0x80; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 2; c &= 0x0F; lo = 0x800; }
        else if (c >= 0xF0 && c <= 0xF4) { n = 3; c &= 0x07; lo = 0x10000; }
        else fail("the design is not UTF-8");
        for (int k = 1; k <= n; k++) {   // stops at the terminating NUL (not a continuation byte)
            if ((p[k] & 0xC0) != 0x80) fail("the design is not UTF-8");
            c = c << 6 | (p[k] & 0x3Fu);
        }
        if (c < lo || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) fail("the design is not UTF-8");
        cps.push_back(c);
        p += n + 1;
    }
    std::vector<std::vector<u32>> lines;
    std::vector<u32> cur;
    for (size_t k = 0; k < cps.size(); k++) {
        if (!is_break(cps[k])) { cur.push_back(cps[k]); continue; }
        if (cps[k] == 13 && k + 1 < cps.size() && cps[k + 1] == 10) k++;
        lines.push_back(cur);
        cur.clear();
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

// the quarter (16 lines of 16 after the line "quarter:") turned 3 times, or the whole map (32 lines of 32 after the
// line "map:", north first: a map that is not the same all round) -> rows in file orientation (row 0 = south)
Grid read_design(const char* text) {
    if (!text) fail("no design");
    const std::vector<std::vector<u32>> lines = design_lines(text);
    const std::vector<u32> tag = {'q', 'u', 'a', 'r', 't', 'e', 'r', ':'}, whole = {'m', 'a', 'p', ':'};
    size_t at = 0;
    while (at < lines.size() && lines[at] != tag && lines[at] != whole) at++;
    if (at == lines.size()) fail("the design has no line \"quarter:\" or \"map:\"");
    const size_t n = lines[at] == whole ? 32 : 16;
    std::vector<std::vector<u32>> q;
    for (size_t k = at + 1; k < lines.size() && q.size() < n; k++) {
        bool blank = true;
        for (u32 c : lines[k]) if (!is_space(c)) { blank = false; break; }
        if (!blank) q.push_back(lines[k]);
    }
    bool shape = q.size() == n;
    for (const std::vector<u32>& l : q) shape = shape && l.size() == n;
    if (!shape) fail(n == 16 ? "quarter must be 16 lines of 16 characters" : "map must be 32 lines of 32 characters");
    std::set<u32> bad;
    for (const std::vector<u32>& l : q)
        for (u32 c : l)
            if (c >= 0x80 || c == 0 || level_of((char)c) < 0) bad.insert(c);
    if (!bad.empty()) {
        std::string m = "unknown characters";
        for (u32 c : bad) {
            if (c > 0x20 && c < 0x7F) { m += " '"; m += (char)c; m += "'"; continue; }
            m += " U+";
            for (int s = 12; s >= 0; s -= 4) m += "0123456789ABCDEF"[(c >> s) & 15];
        }
        fail(m);
    }
    Grid full;
    for (int r = 0; r < 32; r++) for (int c = 0; c < 32; c++) full[r][c] = n == 32 ? (char)q[r][c] : ' ';
    for (int r = 0; r < 16 && n == 16; r++) for (int c = 0; c < 16; c++) full[r][16 + c] = (char)q[r][c];
    for (int t = 0; t < 3 && n == 16; t++) {   // turn the whole map 90 degrees clockwise, keep what is set
        Grid turned;
        for (int r = 0; r < 32; r++) for (int c = 0; c < 32; c++) turned[r][c] = full[31 - c][r];
        for (int r = 0; r < 32; r++) for (int c = 0; c < 32; c++) if (full[r][c] == ' ') full[r][c] = turned[r][c];
    }
    Grid g;
    for (int rf = 0; rf < 32; rf++) g[rf] = full[31 - rf];
    return g;
}

// ---- the donor ----

struct Obj { s64 m, x, z, typ, rot; };
typedef std::array<s64, 5> ShapeKey;   // corner heights over the lowest corner, wet
struct Donor {
    std::vector<Buf> names;                        // 32-byte model names
    std::map<int, std::vector<Obj>> compound;      // quarter (x > 0) * 2 + (z > 0) -> house, flag (from the pad centre)
    std::vector<std::pair<s64, s64>> trees;        // (model, type)
    Buf head;                                      // PLD head
    s64 sides = 0;
    std::map<ShapeKey, size_t> shape_index;
    std::vector<ShapeKey> shape_keys;              // in first-seen order
    std::vector<std::vector<std::pair<s64, Buf>>> shape_cells;      // (4 x mean height, record)
    std::map<std::pair<s64, s64>, Buf> pads;       // the base pad picture: (i, j) -> record
    Buf frames;
    std::map<Buf, Buf> anims;                      // cell bytes 0..7 -> anim record bytes 2..15 (the timing)
    std::map<Kind, std::vector<Buf>> flats;        // flat dry cells by kind
};

int kind_of(const Buf& name) {   // 0 house, 1 flag pole, 2 tree
    if (starts(upper(name), "BSE")) return 0;
    if (lower(stem(name)) == "base_flag") return 1;
    return 2;
}
Kind cell_kind(const Buf& r) { return Kind((s64)rd16(r, 0, "cell") / 64, (s64)rd8(r, 7, "cell")); }
bool wet_at(const Buf& zm, s64 i, s64 j) {   // at least 2 of the cell's 4 half-cells water
    int n = 0;
    for (int a = 0; a < 2; a++)
        for (int b2 = 0; b2 < 2; b2++) n += ((u8)zm[(size_t)((2 * j + b2) * 128 + 2 * i + a)] & 0x1F) == 3;
    return n >= 2;
}

Donor donor_info(const Parts& parts) {
    Donor d;
    const Buf& b = parts[part(parts, ".PND")].data;
    const Pnd p(b);
    for (s64 k = 0; k < p.models; k++) d.names.push_back(slice(b, 12 + 32 * k, 44 + 32 * k));
    std::vector<Obj> objs;
    for (s64 k = 0; k < p.objects; k++) {
        const s64 o = p.obj_at + 20 * k;
        need(b, o, 20, "PND objects");
        const Obj ob = {rd16(b, o, ""), ((s64)rd16(b, o + 4, "") << 6) - 16384, 16384 - ((s64)rd16(b, o + 8, "") << 6),
                        rd16(b, o + 10, ""), rds16(b, o + 14, "")};
        if (ob.m >= (s64)d.names.size()) fail("PND: object " + str(k) + " names model " + str(ob.m) + " of " + str((s64)d.names.size()));
        objs.push_back(ob);
    }
    std::vector<Buf> blocks;
    pld_parse(parts[part(parts, ".PLD")].data, d.head, blocks);
    const std::vector<std::pair<s64, s64>> bases = pld_bases(blocks[0]);
    for (const std::pair<s64, s64>& bc : bases) {
        const s64 px = bc.first + 256, pz = bc.second + 256;
        std::vector<Obj> v;
        for (int what = 0; what < 2; what++) {   // the nearest house, the nearest flag pole
            const Obj* best = 0;
            s64 bd = 0;
            for (const Obj& o : objs) {
                if (kind_of(d.names[(size_t)o.m]) != what) continue;
                const s64 dd = (o.x - px) * (o.x - px) + (o.z - pz) * (o.z - pz);
                if (!best || dd < bd) { best = &o; bd = dd; }
            }
            if (!best) fail(what ? "the donor has no flag pole" : "the donor has no house");
            v.push_back(Obj{best->m, best->x - px, best->z - pz, best->typ, best->rot});
        }
        d.compound[(px > 0 ? 2 : 0) + (pz > 0 ? 1 : 0)] = v;
    }
    std::set<std::pair<s64, s64>> trees;
    for (const Obj& o : objs) if (kind_of(d.names[(size_t)o.m]) == 2) trees.insert(std::make_pair(o.m, o.typ));
    for (const std::pair<s64, s64>& t : trees) {
        const Buf& n = d.names[(size_t)t.first];
        if (n.find("lemon") != Buf::npos || n.find("apple") != Buf::npos) d.trees.push_back(t);
    }
    if (d.trees.empty()) d.trees.assign(trees.begin(), trees.end());
    d.sides = rd16(blocks[6], 2, "PLD units");
    const Buf& zm = parts[part(parts, ".PTH")].data;
    if (zm.size() < 16384) fail("PTH: the zone map is short");
    for (s64 j = 0; j < 64; j++)
        for (s64 i = 0; i < 64; i++) {
            const s64 hs[4] = {-p.height(i, j) * 64, -p.height(i + 1, j) * 64, -p.height(i, j + 1) * 64, -p.height(i + 1, j + 1) * 64};
            const s64 mn = (std::min)((std::min)(hs[0], hs[1]), (std::min)(hs[2], hs[3]));
            const ShapeKey key = {hs[0] - mn, hs[1] - mn, hs[2] - mn, hs[3] - mn, wet_at(zm, i, j) ? 1 : 0};
            std::map<ShapeKey, size_t>::iterator it = d.shape_index.find(key);
            if (it == d.shape_index.end()) {
                it = d.shape_index.insert(std::make_pair(key, d.shape_keys.size())).first;
                d.shape_keys.push_back(key);
                d.shape_cells.push_back(std::vector<std::pair<s64, Buf>>());
            }
            d.shape_cells[it->second].push_back(std::make_pair(hs[0] + hs[1] + hs[2] + hs[3], p.cell(i, j)));
        }
    for (const std::pair<s64, s64>& bc : bases) {   // the 2 x 2 cells around each pad centre
        const s64 vi = fdiv(bc.first + 256 + 16384, 512), vj = fdiv(bc.second + 256 + 16384, 512);
        for (s64 j = vj - 1; j <= vj; j++)
            for (s64 i = vi - 1; i <= vi; i++) d.pads[std::make_pair(i, j)] = p.cell(i, j);
    }
    d.frames = slice(b, p.frames_at, p.anims_at);
    for (s64 k = 0; k < p.n4; k++) {   // per animated look (cell bytes 0..7) the timing of its first record
        const s64 o = p.anims_at + 2 + 16 * k;
        need(b, o, 16, "PND anims");
        const s64 r0 = rd16(b, o, "");
        const s64 at = p.cell_at(r0 % 64, r0 / 64);
        const Buf key = slice(b, at, at + 28).substr(0, 8);
        if (!d.anims.count(key)) d.anims[key] = b.substr((size_t)o + 2, 14);
    }
    for (s64 j = 0; j < 64; j++)
        for (s64 i = 0; i < 64; i++) {
            const s64 h0 = p.height(i, j);
            if (p.height(i + 1, j) == h0 && p.height(i, j + 1) == h0 && p.height(i + 1, j + 1) == h0 && !wet_at(zm, i, j)) {
                const Buf r = p.cell(i, j);
                d.flats[cell_kind(r)].push_back(r);
            }
        }
    return d;
}

// the first record of g that is in g most often
Buf most_common(const std::vector<Buf>& g) {
    std::map<Buf, int> n;
    int top = 0;
    for (const Buf& r : g) top = (std::max)(top, ++n[r]);
    for (const Buf& r : g) if (n[r] == top) return r;
    fail("an empty group");
}

// picks: per group of records with the same bytes 0..7 (in byte order) its most common record
std::vector<Buf> group_picks(const std::vector<const Buf*>& recs) {
    std::map<Buf, std::vector<Buf>> groups;
    for (const Buf* r : recs) groups[r->substr(0, 8)].push_back(*r);
    std::vector<Buf> picks;
    for (const std::pair<const Buf, std::vector<Buf>>& g : groups) picks.push_back(most_common(g.second));
    return picks;
}

struct Looks {
    const Donor* d;
    std::map<char, std::pair<size_t, std::vector<std::vector<Buf>>>> flat;   // LOOK character -> (kinds, picks per kind)
    std::map<ShapeKey, size_t> best;                                        // (shape, wet) -> donor shape
    std::map<std::pair<size_t, s64>, std::vector<Buf>> near;                // (donor shape, sum of corners) -> picks

    // a flat cell of one of the character's kinds (k picks the kind and the tile + uv inside it)
    Buf flat_look(char ch, s64 k) {
        std::map<char, std::pair<size_t, std::vector<std::vector<Buf>>>>::iterator it = flat.find(ch);
        if (it == flat.end()) {
            std::vector<std::vector<Buf>> per;
            for (const Kind& t : look_kinds(ch)) {
                std::map<Kind, std::vector<Buf>>::const_iterator f = d->flats.find(t);
                if (f == d->flats.end()) continue;
                std::vector<const Buf*> recs;
                for (const Buf& r : f->second) recs.push_back(&r);
                per.push_back(group_picks(recs));
            }
            if (per.empty()) fail(std::string("the donor has no flat cell of the kinds of '") + ch + "'");
            it = flat.insert(std::make_pair(ch, std::make_pair(per.size(), per))).first;
        }
        const s64 nk = (s64)it->second.first;
        const std::vector<Buf>& picks = it->second.second[(size_t)(k % nk)];
        return picks[(size_t)((k / nk) % (s64)picks.size())];
    }

    static std::array<s64, 4> pat(const std::array<s64, 4>& r) {
        const s64 mx = (std::max)((std::max)(r[0], r[1]), (std::max)(r[2], r[3]));
        if (!mx) return r;
        std::array<s64, 4> o;
        for (int k = 0; k < 4; k++) o[k] = round_div(2 * r[k], mx);
        return o;
    }

    // donor cells of the same shape (else the same pattern with the nearest drop, else the nearest corners), then
    // the nearest mean height, then the most common kind there; k picks among its tile + uv groups
    Buf look(const s64 hs[4], bool wet, s64 k) {
        const s64 mn = (std::min)((std::min)(hs[0], hs[1]), (std::min)(hs[2], hs[3]));
        const ShapeKey key = {hs[0] - mn, hs[1] - mn, hs[2] - mn, hs[3] - mn, wet ? 1 : 0};
        std::map<ShapeKey, size_t>::iterator bi = best.find(key);
        if (bi == best.end()) {
            size_t s;
            std::map<ShapeKey, size_t>::const_iterator f = d->shape_index.find(key);
            if (f != d->shape_index.end()) s = f->second;
            else {
                const std::array<s64, 4> rel = {key[0], key[1], key[2], key[3]};
                std::vector<size_t> keys;
                for (size_t i = 0; i < d->shape_keys.size(); i++) if (d->shape_keys[i][4] == key[4]) keys.push_back(i);
                if (keys.empty()) for (size_t i = 0; i < d->shape_keys.size(); i++) keys.push_back(i);
                if (keys.empty()) fail("the donor has no cells");
                const std::array<s64, 4> pr = pat(rel);
                const s64 mrel = (std::max)((std::max)(rel[0], rel[1]), (std::max)(rel[2], rel[3]));
                bool found = false;
                s64 bd = 0;
                s = 0;
                for (size_t i : keys) {   // the same pattern: the nearest drop
                    const ShapeKey& sk = d->shape_keys[i];
                    const std::array<s64, 4> r = {sk[0], sk[1], sk[2], sk[3]};
                    if (pat(r) != pr) continue;
                    const s64 m = (std::max)((std::max)(r[0], r[1]), (std::max)(r[2], r[3]));
                    const s64 dd = m > mrel ? m - mrel : mrel - m;
                    if (!found || dd < bd) { found = true; bd = dd; s = i; }
                }
                if (!found)
                    for (size_t i : keys) {   // else the nearest corners
                        const ShapeKey& sk = d->shape_keys[i];
                        s64 dd = 0;
                        for (int c = 0; c < 4; c++) dd += sk[c] > rel[c] ? sk[c] - rel[c] : rel[c] - sk[c];
                        if (!found || dd < bd) { found = true; bd = dd; s = i; }
                    }
            }
            bi = best.insert(std::make_pair(key, s)).first;
        }
        const s64 sum = hs[0] + hs[1] + hs[2] + hs[3];
        const std::pair<size_t, s64> nk(bi->second, sum);
        std::map<std::pair<size_t, s64>, std::vector<Buf>>::iterator ni = near.find(nk);
        if (ni == near.end()) {
            const std::vector<std::pair<s64, Buf>>& cands = d->shape_cells[bi->second];
            s64 dm = 0;   // the nearest mean height's distance, x 4 (sums of the 4 corners)
            for (size_t i = 0; i < cands.size(); i++) {
                const s64 v = sabs(cands[i].first - sum);
                if (i == 0 || v < dm) dm = v;
            }
            std::vector<const Buf*> nr;
            for (const std::pair<s64, Buf>& c : cands) if (sabs(c.first - sum) <= dm + 4 * 128) nr.push_back(&c.second);
            std::map<Kind, s64> count;
            for (const Buf* r : nr) count[cell_kind(*r)]++;
            Kind top;
            s64 tc = -1;
            for (const std::pair<const Kind, s64>& c : count)   // the most common kind, ties: the highest kind
                if (c.second > tc || (c.second == tc && c.first > top)) { top = c.first; tc = c.second; }
            std::vector<const Buf*> of;
            for (const Buf* r : nr) if (cell_kind(*r) == top) of.push_back(r);
            ni = near.insert(std::make_pair(nk, group_picks(of))).first;
        }
        if (ni->second.empty()) fail("no donor cell for a shape");
        return ni->second[(size_t)(k % (s64)ni->second.size())];
    }
};

// ---- imported models ----

std::vector<Buf> words_of(const Buf& d) {   // [A-Za-z_][A-Za-z0-9_]{2,}, upper case
    std::vector<Buf> out;
    const auto head = [](u8 c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    const auto tail = [&](u8 c) { return head(c) || (c >= '0' && c <= '9'); };
    size_t p = 0;
    while (p < d.size()) {
        if (head((u8)d[p])) {
            size_t e = p + 1;
            while (e < d.size() && tail((u8)d[e])) e++;
            if (e - p >= 3) { out.push_back(upper(d.substr(p, e - p))); p = e; continue; }
        }
        p++;
    }
    return out;
}

typedef std::map<std::string, std::vector<std::pair<s64, s64>>> Groups;   // group -> (model index, type)

// the IMPORT models (their .LOD and the TIMs they name) copied from other levels into this level's MDL.BND / TIM.BND,
// their names added to the model list
Groups import_models(Parts& parts, bool (*entry)(u32, std::vector<u8>&), std::vector<Buf>& names) {
    const size_t mp = part(parts, "MDL.BND"), tp = part(parts, "TIM.BND");
    Parts mdl = unpack(parts[mp].data, "MDL.BND"), tim = unpack(parts[tp].data, "TIM.BND");
    std::set<Buf> mdl_stems, tim_stems;
    for (const Part& x : mdl) mdl_stems.insert(upper(stem(x.name)));
    for (const Part& x : tim) tim_stems.insert(upper(stem(x.name)));
    std::map<u32, Buf> entries;
    Groups groups;
    for (const Import& imp : IMPORTS) {
        std::map<u32, Buf>::iterator ei = entries.find(imp.entry);
        if (ei == entries.end()) {
            std::vector<u8> raw;
            if (!entry || !entry(imp.entry, raw)) fail("DAT entry " + str(imp.entry) + " (imported models) is not there");
            ei = entries.insert(std::make_pair(imp.entry, Buf(raw.begin(), raw.end()))).first;
        }
        const std::string what = "entry " + str(imp.entry);
        const Parts src = unpack(ei->second, what);
        const Buf& sb = src[part(src, ".PND")].data;
        const Pnd sp(sb);
        std::vector<Buf> snames;
        for (s64 k = 0; k < sp.models; k++) snames.push_back(slice(sb, 12 + 32 * k, 44 + 32 * k));
        const Parts smdl = unpack(src[part(src, "MDL.BND")].data, what + " MDL.BND");
        const Parts stim = unpack(src[part(src, "TIM.BND")].data, what + " TIM.BND");
        for (int mi = 0; mi < imp.n; mi++) {
            const Buf name = imp.models[mi].name, low = lower(name);
            const Buf* pn = 0;
            for (const Buf& n : snames) if (lower(stem(n)) == low) { pn = &n; break; }
            if (!pn) fail(what + " has no model " + name);
            bool have = false;
            for (const Buf& n : names) if (lower(stem(n)) == low) { have = true; break; }
            if (!have) names.push_back(*pn);
            size_t m = 0;
            while (lower(stem(names[m])) != low) m++;
            const Part* lod = 0;
            for (const Part& x : smdl) if (upper(stem(x.name)) == upper(name) + ".LOD") { lod = &x; break; }
            if (!lod) fail(what + " has no " + upper(name) + ".LOD");
            if (mdl_stems.insert(upper(stem(lod->name))).second) mdl.push_back(*lod);
            const std::vector<Buf> words = words_of(lod->data);
            for (const Part& t : stim) {   // the textures the model names (a word starts with the TIM's name)
                const Buf st = upper(stem(t.name));
                const size_t dot = st.rfind('.');
                const Buf ts = dot == Buf::npos ? st : st.substr(0, dot);
                bool named = false;
                for (const Buf& w : words) if (starts(w, ts)) { named = true; break; }
                if (named && tim_stems.insert(st).second) tim.push_back(t);
            }
            groups[imp.group].push_back(std::make_pair((s64)m, imp.models[mi].type));
        }
    }
    parts[mp].data = pack(mdl);
    parts[tp].data = pack(tim);
    return groups;
}

// ---- collision lines (CL2) and avoidance outlines (PLD block 7) ----
// What units cannot reach (no-go half-cells and whatever they cut off from the bases) is the obstacle. Its border with
// the reachable half-cells is traced into lines (the free side on the right), open where it meets the map edge. The
// wall line sits 64 units inside the obstacle; the outline point of each vertex lies 384 units out on the free side;
// normals are 4.12 and point to the free side; each edge is listed in every 4096-unit sector its bounding box touches
// within 256 units; an edge item's w = (outline point of vertex a, outline point of vertex b); vertex y = height / 64.

const int N = 128, U = 256, W0 = -16384, INSET = 64, OUTSET = 384, MARGIN = 256, MAXV = 200;
typedef std::vector<std::array<s64, 65>> Heights;   // [j][i] RAM height of the vertex, 65 x 65
typedef std::pair<s64, s64> V2;   // a point or a direction, in units

Buf reachable(const Buf& zm, const std::vector<std::pair<s64, s64>>& seeds) {
    Buf seen((size_t)(N * N), '\0');
    std::vector<int> st;
    for (const std::pair<s64, s64>& s : seeds) {
        const s64 k = s.second * N + s.first;
        if (k < 0 || k >= N * N) fail("a base is off the map");
        if (!((u8)zm[(size_t)k] & 0x10) && !seen[(size_t)k]) { seen[(size_t)k] = 1; st.push_back((int)k); }
    }
    while (!st.empty()) {
        const int k = st.back();
        st.pop_back();
        const int r = k / N, c = k % N;
        const int nb[4][2] = {{r + 1, c}, {r - 1, c}, {r, c + 1}, {r, c - 1}};
        for (int q = 0; q < 4; q++) {
            const int rr = nb[q][0], cc = nb[q][1];
            if (rr < 0 || rr >= N || cc < 0 || cc >= N) continue;
            const int kk = rr * N + cc;
            if (!seen[(size_t)kk] && !((u8)zm[(size_t)kk] & 0x10)) { seen[(size_t)kk] = 1; st.push_back(kk); }
        }
    }
    return seen;
}

typedef std::pair<int, int> Pt;   // lattice point (c, r)

// border segments between obstacle and free half-cells, free on the right, chained into lattice polylines
std::vector<std::vector<Pt>> trace(const Buf& free) {
    const int M = N + 1;
    const auto id = [](int c, int r) { return c * (N + 1) + r; };   // ascending = (c, r) order
    std::vector<std::vector<int>> seg((size_t)(M * M));               // start point -> end points, in insertion order
    for (int r = 0; r < N; r++)
        for (int c = 0; c < N; c++) {
            if (free[(size_t)(r * N + c)]) continue;
            if (c + 1 < N && free[(size_t)(r * N + c + 1)]) seg[(size_t)id(c + 1, r)].push_back(id(c + 1, r + 1));   // free east: go north
            if (c > 0 && free[(size_t)(r * N + c - 1)]) seg[(size_t)id(c, r + 1)].push_back(id(c, r));               // free west: go south
            if (r + 1 < N && free[(size_t)((r + 1) * N + c)]) seg[(size_t)id(c + 1, r + 1)].push_back(id(c, r + 1)); // free north: go west
            if (r > 0 && free[(size_t)((r - 1) * N + c)]) seg[(size_t)id(c, r)].push_back(id(c + 1, r));             // free south: go east
        }
    std::vector<u8> is_end((size_t)(M * M), 0);
    int left = 0;
    for (const std::vector<int>& v : seg) {
        if (!v.empty()) left++;
        for (int e : v) is_end[(size_t)e] = 1;
    }
    std::vector<int> starts_;
    for (int p = 0; p < M * M; p++) if (!seg[(size_t)p].empty() && !is_end[(size_t)p]) starts_.push_back(p);
    std::vector<std::vector<int>> lines;
    const auto walk = [&](int p) {
        std::vector<int> line(1, p);
        while (!seg[(size_t)p].empty()) {
            std::vector<int>& outs = seg[(size_t)p];
            if (outs.size() > 1 && line.size() > 1) {   // a pinch point: keep turning right (stay on this obstacle)
                const int prev = line[line.size() - 2];
                const int dx = p / M - prev / M, dz = p % M - prev % M;
                const auto key = [&](int q) { return -((q / M - p / M) * dz - (q % M - p % M) * dx); };
                std::stable_sort(outs.begin(), outs.end(), [&](int a, int b) { return key(a) < key(b); });
            }
            const int q = outs.front();
            outs.erase(outs.begin());
            if (outs.empty()) left--;
            line.push_back(q);
            p = q;
            if (p == line[0]) break;
        }
        return line;
    };
    for (int p : starts_)
        while (!seg[(size_t)p].empty()) lines.push_back(walk(p));
    int lo = 0;
    while (left > 0) {
        while (seg[(size_t)lo].empty()) lo++;
        lines.push_back(walk(lo));
    }
    std::vector<std::vector<Pt>> out;
    for (const std::vector<int>& li : lines) {   // drop the points in the middle of straight runs
        std::vector<Pt> l;
        for (int p : li) l.push_back(Pt(p / M, p % M));
        std::vector<Pt> keep(1, l[0]);
        for (size_t k = 1; k + 1 < l.size(); k++)
            if (l[k].first - l[k - 1].first != l[k + 1].first - l[k].first || l[k].second - l[k - 1].second != l[k + 1].second - l[k].second)
                keep.push_back(l[k]);
        keep.push_back(l.back());
        if (keep[0] == keep.back() && keep.size() > 2) {   // closed: the start may sit mid-run too
            const Pt a = keep[keep.size() - 2], b = keep[0], c = keep[1];
            if ((s64)(b.first - a.first) * (c.second - b.second) == (s64)(b.second - a.second) * (c.first - b.first)) {
                std::vector<Pt> k2(keep.begin() + 1, keep.end() - 1);
                k2.push_back(keep[1]);
                keep = k2;
            }
        }
        out.push_back(keep);
    }
    return out;
}

// unit right normals (free side) of each edge; the lines run along the half-cell grid (trace), so every edge is
// straight north, south, east or west and its normal is a whole unit step
std::vector<V2> normals(const std::vector<V2>& pts) {
    std::vector<V2> ns;
    for (size_t k = 0; k + 1 < pts.size(); k++) {
        const s64 dx = pts[k + 1].first - pts[k].first, dz = pts[k + 1].second - pts[k].second;
        if (!dx && !dz) fail("a zero-length wall edge");
        if (dx && dz) fail("a wall edge off the grid");
        const s64 L = sabs(dx) + sabs(dz);
        ns.push_back(V2(dz / L, -dx / L));
    }
    return ns;
}

// each point moved by d along the free side (miter on corners: with unit-step normals, a whole number of units)
std::vector<V2> offset(const std::vector<V2>& pts, const std::vector<V2>& ns, bool closed, s64 d) {
    std::vector<V2> res;
    const size_t n = ns.size();
    for (size_t k = 0; k < pts.size(); k++) {
        V2 n1, n2;
        if (closed) { n1 = ns[k == 0 ? n - 1 : k - 1]; n2 = ns[k % n]; }
        else { n1 = k > 0 ? ns[k - 1] : ns[0]; n2 = k < n ? ns[k] : ns[n - 1]; }
        const s64 sx = n1.first + n2.first, sz = n1.second + n2.second;
        const s64 dot = 1 + n1.first * n2.first + n1.second * n2.second;   // 0 (turning back), 1 (a corner), 2 (straight)
        const s64 f = dot > 0 ? d * 2 / dot : d;
        res.push_back(V2(pts[k].first + sx * f / 2, pts[k].second + sz * f / 2));   // sx * f is even
    }
    return res;
}

// the RAM height at x, z (bilinear between the vertices) / 64, rounded; a coordinate is held inside 0 .. 63.999
// vertices as the reference does, so the fractions count 1/512000 of a vertex
s64 terrain64(const Heights& hv, s64 x, s64 z) {
    const s64 D = 512000, TOP = 63999 * 512;
    s64 fx = (x + 16384) * 1000, fz = (z + 16384) * 1000;
    if (sabs(x) > 1000000 || sabs(z) > 1000000) fail("a wall point is off the map");
    if (fx < 0) fx = 0;
    if (fx > TOP) fx = TOP;
    if (fz < 0) fz = 0;
    if (fz > TOP) fz = TOP;
    const size_t i = (size_t)(fx / D), j = (size_t)(fz / D);
    const s64 u = fx % D, v = fz % D;
    const s64 h = (hv[j][i] * (D - u) + hv[j][i + 1] * u) * (D - v) + (hv[j + 1][i] * (D - u) + hv[j + 1][i + 1] * u) * v;
    return round_div(h, D * D * 64);
}

struct Walls { Buf cl2, b7, free; };

Walls walls_build(const Buf& zm, const std::vector<std::pair<s64, s64>>& seeds, const Heights& hv) {
    Walls w;
    w.free = reachable(zm, seeds);
    Buf shapes;
    s64 nshapes = 0;
    std::vector<std::vector<std::array<s64, 5>>> outlines;
    for (const std::vector<Pt>& lat : trace(w.free)) {
        const bool closed = lat[0] == lat.back();
        std::vector<V2> pts;
        for (const Pt& p : lat) pts.push_back(V2((s64)p.first * U + W0, (s64)p.second * U + W0));
        // long lines: open pieces of at most MAXV points (vertex numbers are bytes)
        std::vector<std::vector<V2>> pieces;
        if ((s64)pts.size() <= MAXV) pieces.push_back(pts);
        else
            for (size_t k = 0; k + 1 < pts.size(); k += MAXV - 1)
                pieces.push_back(std::vector<V2>(pts.begin() + (std::ptrdiff_t)k, pts.begin() + (std::ptrdiff_t)(std::min)(k + MAXV, pts.size())));
        for (const std::vector<V2>& piece : pieces) {
            const bool pc = closed && pieces.size() == 1;
            const std::vector<V2> ns = normals(piece);
            const std::vector<V2> wall = offset(piece, ns, pc, -INSET);
            const std::vector<V2> ring = pc ? std::vector<V2>(piece.begin(), piece.end() - 1) : piece;   // one per vertex
            const std::vector<V2> outl = offset(ring, ns, pc, OUTSET);
            const s64 oi = (s64)outlines.size();
            std::vector<std::array<s64, 5>> items;
            for (size_t k = 0; k < outl.size(); k++) {
                const s64 x = outl[k].first, z = outl[k].second, xi = x, zi = z;
                if (pc) {   // the normal: the mean of the two edges' (4.12)
                    const V2 a = ns[k == 0 ? ns.size() - 1 : k - 1], b = ns[k];
                    const V2 nxt = outl[(k + 1) % outl.size()];
                    items.push_back({xi, zi, (a.first + b.first) * 2048, (a.second + b.second) * 2048, hyp(nxt.first - x, nxt.second - z)});
                } else {   // open outlines in the donors: (x >> 8, z >> 8) in the normal fields, last length 46340
                    const s64 ln = k == outl.size() - 1 ? 46340 : hyp(outl[k + 1].first - x, outl[k + 1].second - z);
                    items.push_back({xi, zi, fdiv(xi, 256), fdiv(zi, 256), ln});
                }
            }
            outlines.push_back(items);
            std::vector<std::array<s64, 3>> verts;
            for (const V2& p : wall)
                verts.push_back({p.first, terrain64(hv, p.first, p.second), p.second});
            const s64 nring = (s64)ring.size();
            const auto ptof = [&](s64 v) { return pc ? v % nring : v; };
            std::map<int, std::vector<std::array<s64, 3>>> lists;
            for (size_t a = 0; a + 1 < verts.size(); a++) {
                const s64 x0 = (std::min)(verts[a][0], verts[a + 1][0]), x1 = (std::max)(verts[a][0], verts[a + 1][0]);
                const s64 z0 = (std::min)(verts[a][2], verts[a + 1][2]), z1 = (std::max)(verts[a][2], verts[a + 1][2]);
                for (int r = 0; r < 8; r++)
                    for (int c = 0; c < 8; c++) {
                        const s64 sx = c * 4096 + W0, sz = r * 4096 + W0;
                        if (x1 >= sx - MARGIN && x0 < sx + 4096 + MARGIN && z1 >= sz - MARGIN && z0 < sz + 4096 + MARGIN)
                            lists[r * 8 + c].push_back({(s64)a, (s64)a + 1, ptof((s64)a) | ptof((s64)a + 1) << 8});
                    }
            }
            // CL2 shape: u16 n, u8 k, u8 idx; n x (s16 x, y, z, 0); n normals (s16 nx, 0, nz, 0; 0 after the last);
            // k edge lists: u32 0, u8 slot, u8 idx, u16 m, m x (u8 a, u8 b, u16 w)
            pH(shapes, (s64)verts.size());
            pB(shapes, (s64)lists.size());
            pB(shapes, oi);
            for (const std::array<s64, 3>& v : verts) { ph(shapes, v[0]); ph(shapes, v[1]); ph(shapes, v[2]); ph(shapes, 0); }
            for (const V2& n : ns) { ph(shapes, n.first * 4096); ph(shapes, 0); ph(shapes, n.second * 4096); ph(shapes, 0); }
            for (int q = 0; q < 4; q++) ph(shapes, 0);
            for (const std::pair<const int, std::vector<std::array<s64, 3>>>& l : lists) {
                pI(shapes, 0);
                pB(shapes, l.first);
                pB(shapes, oi);
                pH(shapes, (s64)l.second.size());
                for (const std::array<s64, 3>& it : l.second) { pB(shapes, it[0]); pB(shapes, it[1]); pH(shapes, it[2]); }
            }
            nshapes++;
        }
    }
    pI(w.cl2, nshapes);
    w.cl2 += shapes;
    pI(w.b7, (s64)outlines.size());
    for (const std::vector<std::array<s64, 5>>& items : outlines) {
        pH(w.b7, (s64)items.size());
        pH(w.b7, 0);
        for (const std::array<s64, 5>& it : items) { ph(w.b7, it[0]); ph(w.b7, it[1]); ph(w.b7, it[2]); ph(w.b7, it[3]); pH(w.b7, it[4]); pH(w.b7, 0); }
    }
    return w;
}

// ---- tunnels: PLD block 10 ----

// 'o' = rock with a tunnel mouth on its face toward the ground character ('.' level 0) next to it. The mouth is the
// cliff's half-cell row next to that ground, the character wide (next 'o's with the same face make one mouth). Each
// mouth leads to the one turned half way round the map (the opposite corner). The game (80080520) takes the facing
// from the slope; a unit that walks into a mouth facing the cliff comes out at the middle of the other one.
// Block 10: u32 n, n x (u16 destination, u8 kind 0, u8 can enter 1, s16 x0, z0, x1, z1 in half-cells, inclusive).
struct Mouth { int dir; s64 x0, z0, x1, z1; };

Buf tunnels(const Grid& g) {
    static const int DR[4] = {1, -1, 0, 0}, DC[4] = {0, 0, 1, -1};   // ground to the north, south, east, west
    std::vector<Mouth> ms;
    for (int rf = 0; rf < 32; rf++)
        for (int c = 0; c < 32; c++) {
            if (g[rf][c] != 'o') continue;
            int dir = -1, n = 0;
            for (int k = 0; k < 4; k++) {
                const int r2 = rf + DR[k], c2 = c + DC[k];
                if (r2 < 0 || r2 > 31 || c2 < 0 || c2 > 31 || g[r2][c2] == 'o' || level_of(g[r2][c2]) != 0) continue;
                dir = k;
                n++;
            }
            if (n != 1) fail("a tunnel mouth ('o') needs exactly one ground character next to it");
            Mouth m = {dir, 4 * c, 4 * rf, 4 * c + 3, 4 * rf + 3};   // the character's half-cells
            if (dir == 0) m.z0 = m.z1 = 4 * rf + 5;
            if (dir == 1) m.z0 = m.z1 = 4 * rf - 2;
            if (dir == 2) m.x0 = m.x1 = 4 * c + 5;
            if (dir == 3) m.x0 = m.x1 = 4 * c - 2;
            bool joined = false;
            for (Mouth& o : ms) {
                if (o.dir != dir) continue;
                if (dir < 2 && o.z0 == m.z0 && o.x1 + 1 == m.x0) { o.x1 = m.x1; joined = true; break; }
                if (dir >= 2 && o.x0 == m.x0 && o.z1 + 1 == m.z0) { o.z1 = m.z1; joined = true; break; }
            }
            if (!joined) ms.push_back(m);
        }
    Buf b;
    pI(b, (s64)ms.size());
    for (const Mouth& m : ms) {
        s64 dest = -1;
        for (size_t k = 0; k < ms.size(); k++)
            if (ms[k].x0 == 127 - m.x1 && ms[k].z0 == 127 - m.z1 && ms[k].x1 == 127 - m.x0 && ms[k].z1 == 127 - m.z0) dest = (s64)k;
        if (dest < 0) fail("a tunnel mouth has no other end half way round the map");
        pH(b, dest);
        pB(b, 0);
        pB(b, 1);
        ph(b, m.x0);
        ph(b, m.z0);
        ph(b, m.x1);
        ph(b, m.z1);
    }
    return b;
}

// ---- the level ----

struct Flat { s64 x, z, r; };

Buf build(const char* design, const Buf& donor_bytes, bool (*entry)(u32, std::vector<u8>&)) {
    Random rnd(SEED);
    Parts parts = unpack(donor_bytes, "donor");
    Donor d = donor_info(parts);
    const Grid g = read_design(design);
    bool imported = false;
    for (const std::array<char, 32>& row : g)
        for (char ch : row) if (obj_group(ch) && std::string(obj_group(ch)) != "fruit") imported = true;
    Groups groups;
    if (imported) groups = import_models(parts, entry, d.names);
    groups["fruit"] = d.trees;
    std::vector<std::array<int, 64>> level(64);   // per cell, file orientation
    for (int j = 0; j < 64; j++)
        for (int i = 0; i < 64; i++)
            if ((level[j][i] = level_of(g[j / 2][i / 2])) < 0) fail("the turned map has a hole");
    // objects and the places that must stay flat
    std::vector<Obj> objects;
    std::vector<Flat> flat;
    std::vector<std::pair<s64, s64>> bases, goals;
    std::vector<s64> zones[3];   // crate zones x, y, z: half-cells
    std::vector<std::array<int, 3>> on_fords;   // crate zones Y, Z on a ford: zone, row, column
    for (int rf = 0; rf < 32; rf++)
        for (int c = 0; c < 32; c++) {
            const char ch = g[rf][c];
            const s64 x = (2 * c + 1) * 512 - 16384, z = (2 * rf + 1) * 512 - 16384;   // the middle of the character
            if (ch == 'B') {
                bases.push_back(std::make_pair(x, z));
                const std::map<int, std::vector<Obj>>::const_iterator it = d.compound.find((x > 0 ? 2 : 0) + (z > 0 ? 1 : 0));
                if (it == d.compound.end()) fail("the donor has no base in that quarter");
                for (const Obj& o : it->second) {
                    objects.push_back(Obj{o.m, x + o.x, z + o.z, o.typ, o.rot});
                    flat.push_back(Flat{x + o.x, z + o.z, 1024});
                }
                flat.push_back(Flat{x, z, 1024});
            } else if (obj_group(ch)) {
                const Groups::const_iterator gi = groups.find(obj_group(ch));
                if (gi == groups.end()) fail(std::string("no models for group ") + obj_group(ch));
                const std::vector<std::pair<s64, s64>>& grp = gi->second;
                const std::pair<s64, s64> mt = grp[(size_t)rnd.range((s64)grp.size())];
                const s64 ox = rnd.range(-256, 257, 64);
                const s64 oz = rnd.range(-256, 257, 64);
                const s64 rot = rnd.range(0, 4096, 256);
                objects.push_back(Obj{mt.first, x + ox, z + oz, mt.second, rot});
            } else if (ch == 'g') {
                goals.push_back(std::make_pair(x, z));
                flat.push_back(Flat{x, z, 768});
            }
            if (ch == 'x' || ch == 'y' || ch == 'z') {
                for (int a = 0; a < 4; a++)
                    for (int b = 0; b < 4; b++) zones[ch - 'x'].push_back((4 * rf + a) * 128 + 4 * c + b);
                flat.push_back(Flat{x, z, 768});
            }
            if (ch == 'Y' || ch == 'Z') on_fords.push_back(std::array<int, 3>{ch - 'X', rf, c});
        }
    if (bases.size() != 4) fail("need 4 B on the map (one in the quarter)");
    // heights: a vertex takes the highest of its cells (flat levels, like the donor's)
    Heights hv(65);
    for (int j = 0; j < 65; j++)
        for (int i = 0; i < 65; i++) {
            s64 mn = 0;
            bool any = false;
            for (int b = j - 1; b <= j; b++)
                for (int a = i - 1; a <= i; a++)
                    if (a >= 0 && a < 64 && b >= 0 && b < 64 && (!any || RAM[level[b][a]] < mn)) { mn = RAM[level[b][a]]; any = true; }
            hv[j][i] = mn;
        }
    for (const std::array<int, 3>& f : on_fords) {   // a crate zone on a ford: the half-cells of its flat bed
        size_t n = 0;
        for (int a = 0; a < 4; a++)
            for (int b = 0; b < 4; b++) {
                const int j = 2 * f[1] + a / 2, i = 2 * f[2] + b / 2;
                if (hv[j][i] != hv[j][i + 1] || hv[j][i] != hv[j + 1][i] || hv[j][i] != hv[j + 1][i + 1]) continue;
                zones[f[0]].push_back((4 * f[1] + a) * 128 + 4 * f[2] + b);
                n++;
            }
        if (!n) fail(std::string("crate zone ") + (char)('X' + f[0]) + " on a ford has no flat bed");
    }
    for (const Flat& f : flat) {   // what must be flat is: every vertex around it at one height
        std::set<s64> near;
        for (int j = 0; j < 65; j++)
            for (int i = 0; i < 65; i++) {
                const s64 dx = i * 512 - 16384 - f.x, dz = j * 512 - 16384 - f.z;
                if ((dx < 0 ? -dx : dx) <= f.r && (dz < 0 ? -dz : dz) <= f.r) near.insert(hv[j][i]);
            }
        if (near.size() != 1) {
            std::string m = "not flat near " + str(f.x) + "," + str(f.z) + ": heights";
            for (s64 h : near) m += " " + str(h);
            fail(m);
        }
    }
    // cells: the donor's look for the same shape at that height; the pad picture copied at each base
    // the pad picture under each B: the donor's pad of that quarter, wherever the design puts its own
    std::map<std::pair<s64, s64>, Buf> pads;
    for (const std::pair<s64, s64>& bc : bases) {
        const s64 vi = fdiv(bc.first + 256 + 16384, 512), vj = fdiv(bc.second + 256 + 16384, 512);
        s64 i0 = -1, j0 = -1;
        for (const std::pair<const std::pair<s64, s64>, Buf>& kv : d.pads)
            if ((kv.first.first >= 32) == (bc.first > 0) && (kv.first.second >= 32) == (bc.second > 0)) {
                if (i0 < 0 || kv.first.first < i0) i0 = kv.first.first;
                if (j0 < 0 || kv.first.second < j0) j0 = kv.first.second;
            }
        for (s64 b = 0; b < 2 && i0 >= 0; b++)
            for (s64 a = 0; a < 2; a++) {
                const std::map<std::pair<s64, s64>, Buf>::const_iterator it = d.pads.find(std::make_pair(i0 + a, j0 + b));
                if (it != d.pads.end()) pads[std::make_pair(vi - 1 + a, vj - 1 + b)] = it->second;
            }
    }
    Looks looks;
    looks.d = &d;
    Buf cells;
    std::vector<std::array<s64, 64>> slope(64);
    for (int j = 0; j < 64; j++)
        for (int i = 0; i < 64; i++) {
            const s64 hs[4] = {hv[j][i], hv[j][i + 1], hv[j + 1][i], hv[j + 1][i + 1]};
            slope[j][i] = (std::max)((std::max)(hs[0], hs[1]), (std::max)(hs[2], hs[3])) -
                          (std::min)((std::min)(hs[0], hs[1]), (std::min)(hs[2], hs[3]));
            const char ch = g[j / 2][i / 2];
            const std::map<std::pair<s64, s64>, Buf>::const_iterator pad = pads.find(std::make_pair((s64)i, (s64)j));
            if (pad != pads.end() && slope[j][i] == 0 && hs[0] == RAM[0]) cells += pad->second;
            else if (!look_kinds(ch).empty() && slope[j][i] == 0) cells += looks.flat_look(ch, i * 7 + j * 13);
            else cells += looks.look(hs, level[j][i] == WATER, i * 7 + j * 13);
        }
    // zone map: water type 3, no-go on steep cells
    Buf zm(16384, '\0');
    for (int j = 0; j < 64; j++)
        for (int i = 0; i < 64; i++) {
            const char v = (char)(slope[j][i] >= CLIFF ? 0x10 : (level[j][i] == WATER ? 3 : 0));
            for (int a = 0; a < 2; a++)
                for (int b = 0; b < 2; b++) zm[(size_t)((2 * j + b) * 128 + 2 * i + a)] = v;
        }
    for (int k = 0; k < 3; k++) {
        const std::string zn(1, (char)('x' + k));
        if (zones[k].empty()) fail("crate zone " + zn + " has no cells");
        for (s64 c : zones[k]) if (zm[(size_t)c] != 0) fail("crate zone " + zn + " on no-go or water");
    }
    // collision lines + avoidance outlines around what the bases cannot reach
    std::vector<std::pair<s64, s64>> seeds;
    for (const std::pair<s64, s64>& b : bases) seeds.push_back(std::make_pair(fdiv(b.first + 16384, 256), fdiv(b.second + 16384, 256)));
    const Walls w = walls_build(zm, seeds, hv);
    for (int k = 0; k < 3; k++)
        for (s64 c : zones[k]) if (!w.free[(size_t)c]) fail(std::string("crate zone ") + (char)('x' + k) + " cannot be reached");
    // the rim must stay out of reach, counted with diagonal steps too (a corner touch is caught); only water may run
    // out through it
    std::vector<u8> seen(16384, 0);
    std::vector<s64> st;
    for (const std::pair<s64, s64>& b : bases) {
        const s64 k = fdiv(b.second + 16384, 256) * 128 + fdiv(b.first + 16384, 256);
        seen[(size_t)k] = 1;
        st.push_back(k);
    }
    while (!st.empty()) {
        const s64 k = st.back();
        st.pop_back();
        const s64 r = k / 128, c = k % 128;
        for (s64 dr = -1; dr <= 1; dr++)
            for (s64 dc = -1; dc <= 1; dc++) {
                const s64 rr = r + dr, cc = c + dc;
                if (rr >= 0 && rr < 128 && cc >= 0 && cc < 128 && !seen[(size_t)(rr * 128 + cc)] && !((u8)zm[(size_t)(rr * 128 + cc)] & 0x10)) {
                    seen[(size_t)(rr * 128 + cc)] = 1;
                    st.push_back(rr * 128 + cc);
                }
            }
    }
    std::string bad;
    int nbad = 0;
    for (s64 k = 0; k < 16384; k++) {
        const s64 x = k % 128, z = k / 128;
        if (seen[(size_t)k] && ((u8)zm[(size_t)k] & 0x1F) != 3 && (std::min)((std::min)(x, z), (std::min)(127 - x, 127 - z)) < 4 && nbad++ < 6)
            bad += " (" + str(x) + ", " + str(z) + ")";
    }
    if (nbad) fail("units can reach the rim at half-cells (x, z)" + bad);
    // animations: a record for each cell with a look the donor animates
    Buf arecs;
    s64 narecs = 0;
    for (int j = 0; j < 64; j++)
        for (int i = 0; i < 64; i++) {
            const std::map<Buf, Buf>::const_iterator t = d.anims.find(cells.substr((size_t)(28 * (64 * j + i)), 8));
            if (t == d.anims.end() || g[j / 2][i / 2] == '=' || g[j / 2][i / 2] == 'n') continue;   // still: no record (16 bytes a cell)
            pH(arecs, 64 * j + i);
            arecs += t->second;
            narecs++;
        }
    // PND
    Buf pnd = "PSM0";
    pH(pnd, (s64)d.names.size());
    pH(pnd, (s64)objects.size());
    pH(pnd, 65);
    pH(pnd, 65);
    for (const Buf& n : d.names) pnd += n;
    for (const Obj& o : objects) {
        s64 i = round_div(o.x + 16384, 512), j = round_div(o.z + 16384, 512);
        if (i < 0) i += 65;   // negative indexes count from the end
        if (j < 0) j += 65;
        if (i < 0 || i > 64 || j < 0 || j > 64) fail("an object is off the map");
        pH(pnd, o.m); pH(pnd, 0); pH(pnd, fdiv(o.x + 16384, 64)); ph(pnd, fdiv(-hv[j][i], 64)); pH(pnd, fdiv(16384 - o.z, 64));
        pH(pnd, o.typ); pH(pnd, 0); ph(pnd, o.rot); pH(pnd, 0); pH(pnd, 0);
    }
    pH(pnd, 0);
    for (int j = 0; j < 65; j++) for (int i = 0; i < 65; i++) ph(pnd, fdiv(-hv[j][i], 64));
    pnd += cells;
    pnd.append(16384, '\0');
    if (narecs) pnd += d.frames; else ph(pnd, 0);
    pH(pnd, narecs);
    pnd += arecs;
    // PLD
    std::vector<Buf> blocks(17, Buf(4, '\0'));
    std::vector<std::pair<s64, s64>> order;   // north-west, north-east, south-east, south-west
    for (const std::pair<s64, s64>& p : bases) if (p.first < 0 && p.second > 0) order.push_back(p);
    for (const std::pair<s64, s64>& p : bases) if (p.first > 0 && p.second > 0) order.push_back(p);
    for (const std::pair<s64, s64>& p : bases) if (p.first > 0 && p.second < 0) order.push_back(p);
    for (const std::pair<s64, s64>& p : bases) if (p.first < 0 && p.second < 0) order.push_back(p);
    blocks[0].clear();
    pI(blocks[0], 4);
    for (const std::pair<s64, s64>& p : order) { ph(blocks[0], p.first - 256); ph(blocks[0], p.second - 256); pH(blocks[0], 512); pH(blocks[0], 512); }
    blocks[1].clear();
    pI(blocks[1], (s64)goals.size());
    for (const std::pair<s64, s64>& p : goals) { ph(blocks[1], p.first); ph(blocks[1], 0); ph(blocks[1], p.second); ph(blocks[1], 0); }
    blocks[3].clear();
    pI(blocks[3], 3);
    for (int k = 0; k < 3; k++) {
        std::vector<s64> cs = zones[k];
        std::sort(cs.begin(), cs.end());
        pI(blocks[3], (s64)cs.size());
        for (s64 c : cs) pH(blocks[3], c);
        if (cs.size() & 1) blocks[3].append(2, '\0');
    }
    blocks[6].clear();
    pH(blocks[6], 0);
    pH(blocks[6], d.sides);
    blocks[7] = w.b7;
    blocks[10] = tunnels(g);
    parts[part(parts, ".PND")].data = pnd;
    parts[part(parts, ".PLD")].data = pld_pack(d.head, blocks);
    parts[part(parts, ".CL2")].data = w.cl2;
    parts[part(parts, ".PTH")].data = zm + Buf(32, '\0');
    return pack(parts);
}

// ---- the MAP label ----

const s64 LW = 144, LH = 48;   // a label: 144 x 48 texels, 4-bit
const s64 HUE[3] = {24, 96, 184};

struct Label {
    std::vector<u16> c;   // LW x LH colours, PSX 15-bit (0: transparent)
    u16 box = 0;          // the box: the most common colour but white
    s64 lines[2][2] = {};   // the two text lines: first and last row
    u16 at(s64 x, s64 y) const { return c[(size_t)(y * LW + x)]; }
};

bool is_white(u16 c) { return (c & 0x7FFF) == 0x7FFF; }
s64 lum(u16 c) { return 299 * ((c & 31) << 3) + 587 * ((c >> 5 & 31) << 3) + 114 * ((c >> 10 & 31) << 3); }   // x 1000

// brightness against the box's: 0 (black) .. 256 (the box) .. 512 (white)
s64 ramp(u16 c, s64 lb) {
    const s64 l = lum(c);
    if (l <= lb) return lb ? 256 * l / lb : 0;
    return 256 + (lb >= 248000 ? 256 : std::min<s64>(256, 256 * (l - lb) / (248000 - lb)));
}

// sprite record (u16 CLUT, texture page, mode 0 = 4-bit, u, v, w, h) -> its texels; the box colour and text lines
Label read_label(const u16* vram, const u16* rec) {
    if (rec[2] != 0 || rec[5] != LW || rec[6] != LH) fail("a label sprite is not 144 x 48, 4-bit");
    Label L;
    L.c.resize((size_t)(LW * LH));
    const u32 clut = rec[0], tp = rec[1];
    for (s64 y = 0; y < LH; y++)
        for (s64 x = 0; x < LW; x++) {
            const u32 X = (tp & 15) * 256 + rec[3] + (u32)x, Y = (tp >> 4 & 1) * 256 + rec[4] + (u32)y;
            const u32 i = vram[(Y & 511) * 1024 + (X >> 2 & 1023)] >> (4 * (X & 3)) & 15;
            L.c[(size_t)(y * LW + x)] = vram[(clut >> 6 & 511) * 1024 + (((clut & 63) * 16 + i) & 1023)];
        }
    std::vector<u32> count(0x8000, 0);
    u32 most = 0;
    for (u16 c : L.c)
        if (c && !is_white(c)) most = std::max(most, ++count[c & 0x7FFF]);
    if (!most) fail("a label has no box");
    for (u16 c : L.c)   // ties: the first in row order
        if (c && !is_white(c) && count[c & 0x7FFF] == most) { L.box = (u16)(c & 0x7FFF); break; }
    s64 white[LH] = {}, first = -1, last = -1;
    for (s64 y = 0; y < LH; y++)
        for (s64 x = 6; x < LW - 6; x++) white[y] += is_white(L.at(x, y));
    for (s64 y = 6; y < LH - 6; y++)
        if (white[y]) { if (first < 0) first = y; last = y; }
    s64 mid = -1;
    for (s64 y = first + 6; first >= 0 && y < last - 5; y++)   // the emptiest row near the middle
        if (mid < 0 || white[y] < white[mid] || (white[y] == white[mid] && sabs(y - LH / 2) < sabs(mid - LH / 2))) mid = y;
    if (mid < 0) fail("a label has no two lines of text");
    L.lines[0][0] = first; L.lines[0][1] = mid; L.lines[1][0] = mid + 1; L.lines[1][1] = last;
    return L;
}

struct Glyph { s64 w = 0, h = 0; std::vector<s64> r; };   // r: -1 transparent, else the ramp

// letter k of a line: the columns of its white body, 2 texels of outline around, the box left out
Glyph cut(const Label& L, int line, int k) {
    const s64 y0 = L.lines[line][0], y1 = L.lines[line][1];
    auto col = [&](s64 x) { for (s64 y = y0; y <= y1; y++) if (is_white(L.at(x, y))) return true; return false; };
    s64 a = -1, b = -1;
    for (s64 x = 6, n = 0; x < LW - 6; x++) {
        if (!col(x)) continue;
        const s64 s = x;
        while (x < LW - 6 && col(x)) x++;
        if (n++ == k) { a = s; b = x - 1; break; }
    }
    if (a < 0) fail("a label lacks a letter");
    s64 t = -1, u = -1;
    for (s64 y = y0; y <= y1; y++)
        for (s64 x = a; x <= b; x++)
            if (is_white(L.at(x, y))) { if (t < 0) t = y; u = y; break; }
    Glyph g;
    g.w = b - a + 5; g.h = u - t + 5;
    g.r.assign((size_t)(g.w * g.h), -1);
    const s64 lb = lum(L.box);
    for (s64 y = t - 2; y <= u + 2; y++)
        for (s64 x = a - 2; x <= b + 2; x++) {
            const u16 c = L.at(x, y);
            if (c && (c & 0x7FFF) != L.box) g.r[(size_t)((y - t + 2) * g.w + x - a + 2)] = ramp(c, lb);
        }
    return g;
}

std::vector<u16> label(const u16* vram, const u16 (*recs)[7], const char* const words[2]) {
    const Label from[3] = {read_label(vram, recs[0]), read_label(vram, recs[1]), read_label(vram, recs[2])};
    const Label& base = from[1];   // FOOTIE LOOSE: its rim and box, the letters gone
    struct Px { s64 r, a; };       // ramp, alpha 0..256
    std::vector<Px> img((size_t)(LW * LH), Px{0, 0});
    const s64 lb = lum(base.box);
    for (s64 y = 0; y < LH; y++)
        for (s64 x = 0; x < LW; x++) {
            const u16 c = base.at(x, y);
            if (!c) continue;
            const bool inner = x >= 5 && x < LW - 5 && y >= 5 && y < LH - 5;
            img[(size_t)(y * LW + x)] = Px{inner ? 256 : is_white(c) ? 512 : ramp(c, lb), 256};
        }
    struct Src { int label, line, k; };   // index in from[], line, letter in the line
    // the letters the three labels have (each letter from one place, so the same look wherever it is used)
    static const struct { char c; Src s; } LETTERS[] = {
        {'F', {1, 0, 0}}, {'O', {1, 1, 1}}, {'S', {1, 1, 3}}, {'E', {1, 0, 5}}, {'T', {1, 0, 3}}, {'I', {1, 0, 4}},
        {'L', {1, 1, 0}}, {'U', {0, 1, 5}}, {'R', {0, 1, 4}}, {'A', {0, 1, 1}}, {'N', {0, 1, 2}}, {'M', {0, 1, 6}},
        {'P', {0, 0, 3}}, {'D', {2, 1, 0}}, {'G', {2, 1, 2}}, {'H', {2, 0, 0}}};
    if (!words[0] || !*words[0]) fail("the name has no letters");
    const int rows = words[1] && *words[1] ? 2 : 1;   // one word: one line, half way between the two
    for (int row = 0; row < rows; row++) {
        const s64 th = base.lines[row][1] - base.lines[row][0] + 1 + 4;
        const s64 top = rows == 2 ? base.lines[row][0] : fdiv(base.lines[0][0] + base.lines[1][1] + 5 - th, 2);
        std::vector<Glyph> gs;
        std::vector<s64> tws;   // each letter's width: scaled to the line's height
        s64 width = -1;
        for (const char* p = words[row]; *p; p++) {
            const Src* s = nullptr;
            for (const auto& l : LETTERS)
                if (l.c == *p) s = &l.s;
            if (!s) fail(std::string("the game's labels have no letter '") + *p + "'");
            gs.push_back(cut(from[s->label], s->line, s->k));
            tws.push_back(std::max<s64>(1, round_div(gs.back().w * th, gs.back().h)));
            width += tws.back() - 1;
        }
        const s64 room = LW - 10;   // inside the rim
        if (width * 3 > room * 5) fail(std::string("the word ") + words[row] + " is too long for the label");
        if (width > room) {   // a long word: its letters narrower (60 % at the least), the same height
            s64 w2 = -1;
            for (s64& tw : tws) {
                tw = std::max<s64>(1, (tw - 1) * room / width) + 1;
                w2 += tw - 1;
            }
            width = w2;
        }
        s64 x0 = fdiv(LW - width, 2);
        for (size_t gi = 0; gi < gs.size(); gi++) {   // 4 x 4 samples a texel, laid over what is there
            const Glyph& g = gs[gi];
            const s64 tw = tws[gi];
            for (s64 ty = 0; ty < th; ty++)
                for (s64 tx = 0; tx < tw; tx++) {
                    s64 n = 0, sum = 0;
                    for (s64 sy = 0; sy < 4; sy++)
                        for (s64 sx = 0; sx < 4; sx++) {
                            const s64 gx = (tx * 8 + sx * 2 + 1) * g.w / (tw * 8), gy = (ty * 8 + sy * 2 + 1) * g.h / (th * 8);
                            const s64 r = g.r[(size_t)(gy * g.w + gx)];
                            if (r >= 0) { n++; sum += r; }
                        }
                    const s64 X = x0 + tx, Y = top - 2 + ty;
                    if (!n || X < 0 || X >= LW || Y < 0 || Y >= LH) continue;
                    Px& p = img[(size_t)(Y * LW + X)];
                    const s64 ag = n * 16, a = ag + p.a * (256 - ag) / 256;
                    p.r = std::min<s64>(512, (sum / n * ag * 256 + p.r * p.a * (256 - ag)) / (a * 256));
                    p.a = a;
                }
            x0 += tw - 1;
        }
    }
    std::vector<u16> out((size_t)(16 + LH * LW / 4), 0);
    for (s64 k = 1; k < 16; k++) {   // 15 shades from black through the hue to white
        const s64 r = (k - 1) * 512 / 14;
        u16 v = 0;
        for (int i = 0; i < 3; i++) {
            const s64 h = r <= 256 ? HUE[i] * r / 256 : HUE[i] + (248 - HUE[i]) * (r - 256) / 256;
            v = (u16)(v | (h >> 3) << (5 * i));
        }
        out[(size_t)k] = std::max<u16>(1, v);
    }
    for (s64 y = 0; y < LH; y++)
        for (s64 x = 0; x < LW; x++) {
            const Px& p = img[(size_t)(y * LW + x)];
            const s64 i = p.a < 128 ? 0 : 1 + (p.r * 14 + 256) / 512;
            out[(size_t)(16 + y * (LW / 4) + x / 4)] |= (u16)(i << (4 * (x & 3)));
        }
    return out;
}

// ---- the loading picture ----

const s64 PW = 640, PH = 480;

std::vector<u16> picture(const std::vector<u8>& t, const char* what) {   // a 16-bit TIM of 640 x 480 at (0, 0)
    auto w16 = [&](size_t o) { return (u32)t[o] | (u32)t[o + 1] << 8; };
    if (t.size() < (size_t)(20 + PW * PH * 2) || w16(0) != 0x10 || w16(2) || w16(4) != 2 || w16(6) || w16(12) || w16(14) ||
        w16(16) != PW || w16(18) != PH)
        fail(std::string(what) + " is not a 640 x 480 16-bit picture");
    std::vector<u16> p((size_t)(PW * PH));
    for (size_t i = 0; i < p.size(); i++) p[i] = (u16)w16(20 + 2 * i);
    return p;
}

s64 chan(u16 c, int k) { return c >> (5 * k) & 31; }
bool white5(u16 c) { return chan(c, 0) >= 25 && chan(c, 1) >= 25 && chan(c, 2) >= 25; }   // a letter's body
s64 lum5(u16 c) { return 299 * chan(c, 0) + 587 * chan(c, 1) + 114 * chan(c, 2); }          // 0 .. 31000

struct Blob { std::vector<s64> px; s64 x0, y0, x1, y1; };   // pixels (y * PW + x) and box (x1, y1 past the end)

// the white areas (4-connected) inside a rectangle, in row order of their first pixel
std::vector<Blob> blobs(const std::vector<u16>& p, s64 x0, s64 y0, s64 x1, s64 y1) {
    std::vector<u8> seen((size_t)(PW * PH), 0);
    std::vector<Blob> out;
    for (s64 y = y0; y < y1; y++)
        for (s64 x = x0; x < x1; x++) {
            if (seen[(size_t)(y * PW + x)] || !white5(p[(size_t)(y * PW + x)])) continue;
            Blob b{{}, x, y, x + 1, y + 1};
            std::vector<s64> todo{y * PW + x};
            seen[(size_t)(y * PW + x)] = 1;
            while (!todo.empty()) {
                const s64 i = todo.back(), X = i % PW, Y = i / PW;
                todo.pop_back();
                b.px.push_back(i);
                b.x0 = std::min(b.x0, X); b.y0 = std::min(b.y0, Y); b.x1 = std::max(b.x1, X + 1); b.y1 = std::max(b.y1, Y + 1);
                const s64 nx[4] = {X - 1, X + 1, X, X}, ny[4] = {Y, Y, Y - 1, Y + 1};
                for (int k = 0; k < 4; k++) {
                    const s64 j = ny[k] * PW + nx[k];
                    if (nx[k] < x0 || nx[k] >= x1 || ny[k] < y0 || ny[k] >= y1 || seen[(size_t)j] || !white5(p[(size_t)j])) continue;
                    seen[(size_t)j] = 1;
                    todo.push_back(j);
                }
            }
            out.push_back(std::move(b));
        }
    return out;
}

// d2[q]: the least squared distance from q to one of px, where it is at most r2 (else left as it was)
void near(std::vector<s64>& d2, const std::vector<s64>& px, s64 r2) {
    s64 r = 0;
    while ((r + 1) * (r + 1) <= r2) r++;
    for (s64 i : px) {
        const s64 X = i % PW, Y = i / PW;
        for (s64 dy = -r; dy <= r; dy++)
            for (s64 dx = -r; dx <= r; dx++) {
                const s64 x = X + dx, y = Y + dy, e = dx * dx + dy * dy;
                if (e > r2 || x < 0 || x >= PW || y < 0 || y >= PH) continue;
                s64& d = d2[(size_t)(y * PW + x)];
                d = std::min(d, e);
            }
    }
}

// Four Fords from above, north up, as the game draws its ground (ENG 800A69B4, 8001ABEC): a cell is a quad of the
// level's ground TIM (4-bit): u16 tile = the texel column (tile & ~255) + u, u = tile & 255, v = byte 2, corners 1..3
// by the signed deltas in bytes 3..6 (1: +d0 +d1, 2: +d2 +d3, 3: both), palette byte 7. Each corner is shaded by its
// vertex's light, from the heights (ENG 800A66EC lights the vertex normals; here 55 + 73 x the normal along a fixed
// light, fitted to the game's values: flat ground 105 of 128). 10 pixels a cell, the middle 48 rows of cells. A base
// pad (block 13, the plain one, in a team colour) gets the nearest grass cell of its column: no pads in the picture.
s64 isqrt(s64 x) {   // floor of the square root, x >= 0
    s64 r = 0;
    for (s64 bit = (s64)1 << 60; bit; bit >>= 2)
        if (x >= r + bit) { x -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
    return r;
}

// a level's ground art: its ground TIM (4-bit, 16-colour palettes), its .PND and the vertex light (of 128)
struct GroundArt {
    Parts parts;
    const Buf* tim;
    Pnd pnd;
    s64 cw, ch, io, iw, ih;   // palette width, palettes, the image's offset, texels across and down
    std::vector<s64> light;   // 65 x 65
    explicit GroundArt(const Buf& level)
        : parts(unpack(level, "the level")), tim(&parts[part(parts, ".TIM")].data), pnd(parts[part(parts, ".PND")].data) {
        const Buf& t = *tim;
        if (pnd.w != 65 || pnd.h != 65) fail("the level: not 64 x 64 cells");
        if (rd32(t, 0, "TIM") != 0x10 || rd32(t, 4, "TIM") != 8) fail("the level: the ground is not a 4-bit TIM");
        const s64 clen = rd32(t, 8, "TIM");
        cw = rd16(t, 16, "TIM"); ch = rd16(t, 18, "TIM"); io = 8 + clen;
        iw = 4 * rd16(t, io + 8, "TIM"); ih = rd16(t, io + 10, "TIM");
        if (cw != 16 || clen < 12 + 2 * cw * ch) fail("the level: the ground TIM has no 16-colour palettes");
        need(t, io + 12, iw * ih / 2, "TIM");
        light.assign(65 * 65, 0);
        for (s64 j = 0; j < 65; j++)
            for (s64 i = 0; i < 65; i++) {
                const s64 hx = -64 * (pnd.height(std::min<s64>(64, i + 1), j) - pnd.height(std::max<s64>(0, i - 1), j));
                const s64 hz = -64 * (pnd.height(i, std::min<s64>(64, j + 1)) - pnd.height(i, std::max<s64>(0, j - 1)));
                const s64 n = isqrt(hx * hx + 512 * 512 + hz * hz), dot = std::max<s64>(0, -hx * 1926 + 512 * 2792 - hz * 2296);
                light[(size_t)(j * 65 + i)] = (55 * 4096 * n + 73 * dot) / (4096 * n);
            }
    }
    GroundArt(const GroundArt&) = delete;
    GroundArt& operator=(const GroundArt&) = delete;
    u16 texel(s64 pal, s64 tx, s64 v) const {   // texel (tx, v) in palette pal
        if (pal >= ch) fail("the level: a cell's palette is past the TIM's");
        if (tx >= iw || v >= ih) fail("the level: a cell's texture is outside the ground TIM");
        const s64 byte = (u8)(*tim)[(size_t)(io + 12 + v * (iw / 2) + tx / 2)];
        return (u16)rd16(*tim, 20 + 2 * (pal * cw + (tx & 1 ? byte >> 4 : byte & 15)), "TIM");
    }
};

std::vector<u16> ground(const Buf& level) {
    const GroundArt art(level);
    const Pnd& pnd = art.pnd;
    const std::vector<s64>& light = art.light;
    std::vector<Buf> cells;
    for (s64 j = 0; j < 64; j++)
        for (s64 i = 0; i < 64; i++) cells.push_back(pnd.cell(i, j));
    auto pad = [](const Buf& c) { return rd16(c, 0, "cell") / 64 == 13 && (u8)c[7] != 111 && (u8)c[7] != 105; };
    const s64 S = 20;   // weights in 20ths of a cell: pixel centres at 1, 3 .. 19
    std::vector<u16> p((size_t)(PW * PH), 0);
    for (s64 j = 0; j < 64; j++)
        for (s64 i = 0; i < 64; i++) {
            const Buf* c = &cells[(size_t)(j * 64 + i)];
            if (pad(*c)) {
                static const s64 dj[6] = {2, -2, 3, -3, 4, -4};
                for (s64 d : dj) {
                    const s64 k = j + d;
                    if (k < 0 || k >= 64) continue;
                    const Buf& o = cells[(size_t)(k * 64 + i)];
                    if (!pad(o) && (u8)o[7] == 111) { c = &o; break; }
                }
            }
            const s64 tile = rd16(*c, 0, "cell");
            if (tile == 0xFFFF) continue;
            const s64 u0 = tile & 255, v0 = (u8)(*c)[2], pal = (u8)(*c)[7], col = tile & ~(s64)255;
            const s64 d[4] = {(int8_t)(*c)[3], (int8_t)(*c)[4], (int8_t)(*c)[5], (int8_t)(*c)[6]};
            const s64 U[4] = {u0, u0 + d[0], u0 + d[2], u0 + d[0] + d[2]}, V[4] = {v0, v0 + d[1], v0 + d[3], v0 + d[1] + d[3]};
            const s64 L[4] = {light[(size_t)(j * 65 + i)], light[(size_t)(j * 65 + i + 1)], light[(size_t)((j + 1) * 65 + i)],
                              light[(size_t)((j + 1) * 65 + i + 1)]};
            for (s64 sy = 0; sy < 10; sy++) {
                const s64 y = 639 - (j * 10 + sy) - 80;   // north up, rows 80 .. 559 of the 640
                if (y < 0 || y >= PH) continue;
                for (s64 sx = 0; sx < 10; sx++) {
                    const s64 fx = 2 * sx + 1, fy = 2 * sy + 1;
                    const s64 w[4] = {(S - fx) * (S - fy), fx * (S - fy), (S - fx) * fy, fx * fy};   // sum S * S
                    s64 u = 0, v = 0, l = 0;
                    for (int k = 0; k < 4; k++) { u += U[k] * w[k]; v += V[k] * w[k]; l += L[k] * w[k]; }
                    u = fdiv(u, S * S) & 255;
                    v = fdiv(v, S * S) & 255;
                    const u16 t = art.texel(pal, col + u, v);
                    u16 o = 0;
                    for (int k = 0; k < 3; k++) o = (u16)(o | std::min<s64>(31, chan(t, k) * l / (S * S * 128)) << (5 * k));
                    p[(size_t)(y * PW + i * 10 + sx)] = o;
                }
            }
        }
    return p;
}

// The level's objects for perspective(): each .PND object (+0 model, +4 x / 64, +6 height / 64, +8 z / 64 from the
// north edge, +14 turn in 4096ths about the up axis, as the game turns it: Ry(-turn)) as world triangles of its model, MDL.BND <name>.LOD (ENG
// 8009C508 / 8009C8F4), its first level of detail. A .LOD: char[32] name, u16 levels, u16 flags, then the levels: u32
// header length, u16 ?, u16 parts. A part: u32 length, u32 w0, w1 (its place in the model, ENG 800AF284: angles of
// 4096 a turn in w0's bytes 2, 1, 0 x 16, made R = Rz Ry Rx of their negatives (800AE990); 13-bit signed offsets),
// u8 r, g, b at +12, the TIM's name at +32 (char[8]; "no_tex!": flat in r, g, b), then u32 size and its draw stream
// (ENG 800AFBF8): u32 words, 6-bit fields f0..f3; bit 31 clear: 40 bytes, three vertices into slots f0..f2 (s16 x, y
// at +4, +8, +12, z at +36, +16, +18); set: a triangle on slots f0..f2 or a quad (f3 set: triangles 0 1 2, 1 3 2),
// bit 30: textured, u, v bytes at +4 (12 bytes, else 4). The game's RAM has y down: world = (x, -y, z). Integers
// only: sines from a Taylor series in 1/2^28, rotations in 1/16384. A model or TIM that is missing or does not read
// leaves the objects out (the ground is still drawn).
s64 isin(s64 a) {   // sin(a / 4096 of a turn) in 1/16384
    a &= 4095;
    const s64 sg = a >= 2048 ? -1 : 1;
    a &= 2047;
    if (a > 1024) a = 2048 - a;
    const s64 x = a * 2 * 843314857 / 4096, x2 = (x * x) >> 28;   // pi in 1/2^28: 843314857
    s64 term = x, sum = x;
    for (s64 k = 1; k <= 6; k++) {
        term = fdiv(-term * x2, (2 * k) * (2 * k + 1) * ((s64)1 << 28));
        sum += term;
    }
    return sg * ((sum + 8192) >> 14);
}
s64 icos(s64 a) { return isin(a + 1024); }

struct M3 { s64 m[3][3]; };
M3 mmul(const M3& a, const M3& b) {
    M3 r;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r.m[i][j] = fdiv(a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + 8192, 16384);
    return r;
}
s64 sbits(s64 v, int n) { v &= ((s64)1 << n) - 1; return v >> (n - 1) ? v - ((s64)1 << n) : v; }

struct MTim { const Buf* b; s64 io, iw, ih; };   // a 4-bit model TIM: its image's offset, texels across and down
struct MTri { s64 p[3][3], uv[3][2], tim, rgb[3]; };   // world corners, texels, TIM (-1: flat), colour

void lod_tris(const Buf& b, const M3& ro, const s64 pos[3], const std::map<Buf, s64>& timix, std::vector<MTri>& out) {
    if (rd16(b, 32, "LOD") == 0) return;
    const s64 hlen = rd32(b, 36, "LOD"), nparts = rd16(b, 42, "LOD");
    s64 p = 36 + hlen;
    for (s64 k = 0; k < nparts; k++) {
        const s64 plen = rd32(b, p, "LOD");
        const s64 w0 = rd32(b, p + 4, "LOD"), w1 = rd32(b, p + 8, "LOD");
        const s64 rgb[3] = {rd8(b, p + 12, "LOD"), rd8(b, p + 13, "LOD"), rd8(b, p + 14, "LOD")};
        need(b, p + 32, 8, "LOD");
        const std::map<Buf, s64>::const_iterator ti = timix.find(upper(stem(slice(b, p + 32, p + 40))) + ".TIM");
        const s64 tim = ti == timix.end() ? -1 : ti->second;
        const s64 dsize = rd32(b, p + plen, "LOD"), s0 = p + plen + 4;
        need(b, s0, dsize, "LOD");
        const s64 ax = -(((w0 >> 16) & 255) << 4) & 4095, ay = -(((w0 >> 8) & 255) << 4) & 4095, az = -((w0 & 255) << 4) & 4095;
        const M3 rx = {{{16384, 0, 0}, {0, icos(ax), -isin(ax)}, {0, isin(ax), icos(ax)}}};
        const M3 ry = {{{icos(ay), 0, isin(ay)}, {0, 16384, 0}, {-isin(ay), 0, icos(ay)}}};
        const M3 rz = {{{icos(az), -isin(az), 0}, {isin(az), icos(az), 0}, {0, 0, 16384}}};
        const M3 m = mmul(ro, mmul(rz, mmul(ry, rx)));
        const s64 t[3] = {sbits(((w0 >> 30) & 1) << 12 | ((w0 >> 24) & 63) << 6 | w1 >> 26, 13), sbits(w1 >> 13, 13), sbits(w1, 13)};
        s64 tw[3];
        for (int i = 0; i < 3; i++) tw[i] = fdiv(ro.m[i][0] * t[0] + ro.m[i][1] * t[1] + ro.m[i][2] * t[2] + 8192, 16384) + pos[i];
        s64 slot[64][3];
        bool full[64] = {};
        for (s64 s = s0; s + 4 <= s0 + dsize;) {
            const s64 cmd = rd32(b, s, "LOD");
            if (cmd == 0) break;
            const s64 f[4] = {cmd & 63, cmd >> 6 & 63, cmd >> 12 & 63, cmd >> 18 & 63};
            if (!(cmd >> 31)) {
                need(b, s, 40, "LOD");
                const s64 v[3][3] = {{rds16(b, s + 4, ""), rds16(b, s + 6, ""), rds16(b, s + 36, "")},
                                     {rds16(b, s + 8, ""), rds16(b, s + 10, ""), rds16(b, s + 16, "")},
                                     {rds16(b, s + 12, ""), rds16(b, s + 14, ""), rds16(b, s + 18, "")}};
                for (int q = 0; q < 3; q++) {
                    for (int i = 0; i < 3; i++)
                        slot[f[q]][i] = fdiv(m.m[i][0] * v[q][0] + m.m[i][1] * v[q][1] + m.m[i][2] * v[q][2] + 8192, 16384) + tw[i];
                    slot[f[q]][1] = -slot[f[q]][1];   // world y up
                    full[f[q]] = true;
                }
                s += 40;
                continue;
            }
            const int n = f[3] ? 4 : 3;
            for (int q = 0; q < n; q++)
                if (!full[f[q]]) fail("LOD: a polygon on an empty slot");
            s64 uv[4][2] = {};
            const bool tex = (cmd >> 30 & 1) && tim >= 0;
            if (cmd >> 30 & 1) {
                for (int q = 0; q < n; q++) { uv[q][0] = rd8(b, s + 4 + 2 * q, "LOD"); uv[q][1] = rd8(b, s + 5 + 2 * q, "LOD"); }
                s += 12;
            } else s += 4;
            static const int sets[2][3] = {{0, 1, 2}, {1, 3, 2}};
            for (int h = 0; h < n - 2; h++) {
                MTri tr;
                for (int q = 0; q < 3; q++) {
                    const int c = sets[h][q];
                    for (int i = 0; i < 3; i++) tr.p[q][i] = slot[f[c]][i];
                    tr.uv[q][0] = uv[c][0]; tr.uv[q][1] = uv[c][1];
                }
                for (int i = 0; i < 3; i++) tr.rgb[i] = rgb[i];
                tr.tim = tex ? tim : -1;
                out.push_back(tr);
            }
        }
        p = s0 + (dsize & ~(s64)1);
    }
}

// ts: TIM.BND's parts, which tims point into
std::vector<MTri> level_models(const GroundArt& art, Parts& ts, std::vector<MTim>& tims) {
    std::vector<MTri> tris;
    try {
        std::map<Buf, const Buf*> mdl;
        const Parts ms = unpack(art.parts[part(art.parts, "MDL.BND")].data, "MDL.BND");
        for (const Part& q : ms) mdl[upper(stem(q.name))] = &q.data;
        ts = unpack(art.parts[part(art.parts, "TIM.BND")].data, "TIM.BND");
        std::map<Buf, s64> timix;
        for (const Part& q : ts) {
            const Buf& t = q.data;
            if (rd32(t, 0, "TIM") != 0x10 || rd32(t, 4, "TIM") != 8 || rd16(t, 16, "TIM") < 16) continue;   // 4-bit, a palette
            const s64 io = 8 + rd32(t, 8, "TIM"), iw = 4 * rd16(t, io + 8, "TIM"), ih = rd16(t, io + 10, "TIM");
            need(t, io + 12, iw * ih / 2, "TIM");
            timix[upper(stem(q.name))] = (s64)tims.size();
            tims.push_back(MTim{&q.data, io, iw, ih});
        }
        const Pnd& pnd = art.pnd;
        const Buf& b = *pnd.b;
        for (s64 k = 0; k < pnd.objects; k++) {
            const s64 o = pnd.obj_at + 20 * k;
            need(b, o, 20, "PND objects");
            const s64 m = rd16(b, o, "");
            if (m >= pnd.models) fail("PND: an object's model is past the list");
            const std::map<Buf, const Buf*>::const_iterator it = mdl.find(upper(stem(slice(b, 12 + 32 * m, 44 + 32 * m))) + ".LOD");
            if (it == mdl.end()) continue;
            // the game's turn (ENG 800A5AC8 reads +14; 80073950 builds the matrix from it negated): Ry(-t), and
            // t = 2048 - (+14) when |+12| > 500 (no shipped level has that)
            s64 a = rds16(b, o + 14, "");
            if (sabs(rds16(b, o + 12, "")) > 500) a = 2048 - a;
            const M3 ro = {{{icos(a), 0, -isin(a)}, {0, 16384, 0}, {isin(a), 0, icos(a)}}};
            const s64 pos[3] = {((s64)rd16(b, o + 4, "") << 6) - 16384, -64 * rds16(b, o + 6, ""), 16384 - ((s64)rd16(b, o + 8, "") << 6)};
            lod_tris(*it->second, ro, pos, timix, tris);
        }
    } catch (const Fail&) {
        tris.clear();
        tims.clear();
    }
    return tris;
}

// The ground seen through a camera (LevelView, level_gen.h), drawn at 1280 x 960 and averaged 2 x 2. Each cell is two
// triangles split on the game's diagonal (byte 24 set: corners 1 and 2, else 0 and 3; corners 0..3 = (i, j),
// (i + 1, j), (i, j + 1), (i + 1, j + 1)), projected with integers only: camera axes in 1/16384, screen positions in
// 1/16 pixel, a z-buffer of 1/z and the place in the cell (fi, fj in 1/1024) interpolated in 1/z (perspective
// correct). Each sample is then textured and lit as ground() does at that place. Triangles nearer than 256 or
// larger than 2048 samples across are left out (none for k_map48_view). Then the level's objects (level_models) in
// the same z-buffer: both sides of each triangle, lit as the ground by its normal turned to the camera; textured
// ones take the texel (u, v interpolated in 1/z; texel 0 is see-through) x colour / 128, flat ones colour / 8.
std::vector<u16> perspective(const Buf& level, const LevelView& view) {
    const GroundArt art(level);
    const Pnd& pnd = art.pnd;
    const s64 SW = 1280, SH = 960, Q = 16384;
    const s64 e[3] = {view.eye[0], view.eye[1], view.eye[2]};
    const s64 fw[3] = {(s64)view.at[0] - e[0], (s64)view.at[1] - e[1], (s64)view.at[2] - e[2]};
    const s64 fl = isqrt(fw[0] * fw[0] + fw[1] * fw[1] + fw[2] * fw[2]), rl = isqrt(fw[0] * fw[0] + fw[2] * fw[2]);
    if (rl == 0 || view.focal <= 0) fail("the camera: looking straight up or down, or no focal length");
    const s64 F[3] = {fw[0] * Q / fl, fw[1] * Q / fl, fw[2] * Q / fl};   // forward
    const s64 Rt[3] = {fw[2] * Q / rl, 0, -fw[0] * Q / rl};              // right (level)
    const s64 U[3] = {(F[1] * Rt[2] - F[2] * Rt[1]) / Q, (F[2] * Rt[0] - F[0] * Rt[2]) / Q, (F[0] * Rt[1] - F[1] * Rt[0]) / Q};
    const s64 focal = 2 * (s64)view.focal * 16;                          // at 1280 x 960, in 1/16 pixel
    struct V { s64 x, y, q; bool ok; };
    std::vector<V> vs(65 * 65);
    for (s64 j = 0; j < 65; j++)
        for (s64 i = 0; i < 65; i++) {
            const s64 p[3] = {i * 512 - 16384 - e[0], 64 * pnd.height(i, j) - e[1], j * 512 - 16384 - e[2]};
            const s64 cx = p[0] * Rt[0] + p[1] * Rt[1] + p[2] * Rt[2];
            const s64 cy = p[0] * U[0] + p[1] * U[1] + p[2] * U[2];
            const s64 cz = p[0] * F[0] + p[1] * F[1] + p[2] * F[2];
            V& v = vs[(size_t)(j * 65 + i)];
            v.ok = cz >= 256 * Q;
            if (!v.ok) continue;
            v.x = SW * 8 + fdiv(focal * cx, cz);
            v.y = SH * 8 - fdiv(focal * cy, cz);
            v.q = ((s64)1 << 38) / cz;   // 2^24 / z
        }
    std::vector<s64> depth((size_t)(SW * SH), 0);   // 2^8 x interpolated 2^24 / z; 0 = no ground
    std::vector<int32_t> at((size_t)(SW * SH), -1);     // cell j * 64 + i
    std::vector<u16> fi((size_t)(SW * SH)), fj((size_t)(SW * SH));
    auto edge = [](const V& a, const V& b, s64 x, s64 y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
    for (s64 j = 0; j < 64; j++)
        for (s64 i = 0; i < 64; i++) {
            const V* c[4] = {&vs[(size_t)(j * 65 + i)], &vs[(size_t)(j * 65 + i + 1)], &vs[(size_t)((j + 1) * 65 + i)],
                             &vs[(size_t)((j + 1) * 65 + i + 1)]};
            static const int split03[2][3] = {{0, 1, 3}, {0, 3, 2}}, split12[2][3] = {{0, 1, 2}, {1, 3, 2}};
            const int (*tris)[3] = pnd.cell(i, j)[24] ? split12 : split03;
            for (int t = 0; t < 2; t++) {
                const int k0 = tris[t][0], k1 = tris[t][1], k2 = tris[t][2];
                const V &a = *c[k0], &b = *c[k1], &d = *c[k2];
                if (!a.ok || !b.ok || !d.ok) continue;
                s64 area = edge(a, b, d.x, d.y);
                if (area == 0) continue;
                const s64 sg = area < 0 ? -1 : 1;
                area *= sg;
                const s64 x0 = std::max<s64>(0, fdiv(std::min({a.x, b.x, d.x}) - 8, 16)),
                          x1 = std::min<s64>(SW - 1, fdiv(std::max({a.x, b.x, d.x}) - 8, 16) + 1),
                          y0 = std::max<s64>(0, fdiv(std::min({a.y, b.y, d.y}) - 8, 16)),
                          y1 = std::min<s64>(SH - 1, fdiv(std::max({a.y, b.y, d.y}) - 8, 16) + 1);
                if (x1 - x0 > 2048 || y1 - y0 > 2048) continue;
                const s64 di[4] = {0, 1, 0, 1}, dj[4] = {0, 0, 1, 1};
                for (s64 y = y0; y <= y1; y++)
                    for (s64 x = x0; x <= x1; x++) {
                        const s64 px = x * 16 + 8, py = y * 16 + 8;
                        const s64 w0 = sg * edge(b, d, px, py), w1 = sg * edge(d, a, px, py), w2 = sg * edge(a, b, px, py);
                        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                        const s64 q0 = w0 * a.q, q1 = w1 * b.q, q2 = w2 * d.q, den = q0 + q1 + q2;
                        if (den <= 0) continue;
                        const s64 z = (den << 8) / area;
                        const size_t o = (size_t)(y * SW + x);
                        if (z <= depth[o]) continue;
                        depth[o] = z;
                        at[o] = (int32_t)(j * 64 + i);
                        fi[o] = (u16)(((q0 * di[k0] + q1 * di[k1] + q2 * di[k2]) << 10) / den);
                        fj[o] = (u16)(((q0 * dj[k0] + q1 * dj[k1] + q2 * dj[k2]) << 10) / den);
                    }
            }
        }
    Parts tparts;
    std::vector<MTim> tims;
    const std::vector<MTri> tris = level_models(art, tparts, tims);
    std::vector<u16> mc(tris.empty() ? 0 : (size_t)(SW * SH));   // an object's sample (at = -2)
    for (const MTri& t : tris) {
        V v[3];
        bool ok = true;
        for (int k = 0; k < 3; k++) {
            const s64 p[3] = {t.p[k][0] - e[0], t.p[k][1] - e[1], t.p[k][2] - e[2]};
            const s64 cz = p[0] * F[0] + p[1] * F[1] + p[2] * F[2];
            if (cz < 256 * Q) { ok = false; break; }
            v[k].x = SW * 8 + fdiv(focal * (p[0] * Rt[0] + p[1] * Rt[1] + p[2] * Rt[2]), cz);
            v[k].y = SH * 8 - fdiv(focal * (p[0] * U[0] + p[1] * U[1] + p[2] * U[2]), cz);
            v[k].q = ((s64)1 << 38) / cz;
        }
        if (!ok) continue;
        const s64 a[3] = {t.p[1][0] - t.p[0][0], t.p[1][1] - t.p[0][1], t.p[1][2] - t.p[0][2]};
        const s64 b[3] = {t.p[2][0] - t.p[0][0], t.p[2][1] - t.p[0][1], t.p[2][2] - t.p[0][2]};
        s64 nv[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        const s64 nl = isqrt(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]);
        if (nl == 0) continue;
        if (nv[0] * (t.p[0][0] - e[0]) + nv[1] * (t.p[0][1] - e[1]) + nv[2] * (t.p[0][2] - e[2]) > 0)
            for (s64& c : nv) c = -c;
        const s64 lt = (55 * 4096 * nl + 73 * std::max<s64>(0, -nv[0] * 1926 + nv[1] * 2792 - nv[2] * 2296)) / (4096 * nl);
        s64 area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) continue;
        const s64 sg = area < 0 ? -1 : 1;
        area *= sg;
        const s64 x0 = std::max<s64>(0, fdiv(std::min({v[0].x, v[1].x, v[2].x}) - 8, 16)),
                  x1 = std::min<s64>(SW - 1, fdiv(std::max({v[0].x, v[1].x, v[2].x}) - 8, 16) + 1),
                  y0 = std::max<s64>(0, fdiv(std::min({v[0].y, v[1].y, v[2].y}) - 8, 16)),
                  y1 = std::min<s64>(SH - 1, fdiv(std::max({v[0].y, v[1].y, v[2].y}) - 8, 16) + 1);
        if (x1 - x0 > 2048 || y1 - y0 > 2048) continue;
        const MTim* tm = t.tim >= 0 ? &tims[(size_t)t.tim] : nullptr;
        for (s64 y = y0; y <= y1; y++)
            for (s64 x = x0; x <= x1; x++) {
                const s64 px = x * 16 + 8, py = y * 16 + 8;
                const s64 w0 = sg * edge(v[1], v[2], px, py), w1 = sg * edge(v[2], v[0], px, py), w2 = sg * edge(v[0], v[1], px, py);
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                const s64 q0 = w0 * v[0].q, q1 = w1 * v[1].q, q2 = w2 * v[2].q, den = q0 + q1 + q2;
                if (den <= 0) continue;
                const s64 z = (den << 8) / area;
                const size_t o = (size_t)(y * SW + x);
                if (z <= depth[o]) continue;
                u16 col = 0;
                if (tm) {
                    const s64 u = std::min(tm->iw - 1, (q0 * t.uv[0][0] + q1 * t.uv[1][0] + q2 * t.uv[2][0]) / den);
                    const s64 w = std::min(tm->ih - 1, (q0 * t.uv[0][1] + q1 * t.uv[1][1] + q2 * t.uv[2][1]) / den);
                    const s64 byte = (u8)(*tm->b)[(size_t)(tm->io + 12 + w * (tm->iw / 2) + u / 2)];
                    const u16 tx = (u16)rd16(*tm->b, 20 + 2 * (u & 1 ? byte >> 4 : byte & 15), "TIM");
                    if (tx == 0) continue;   // see-through
                    for (int k = 0; k < 3; k++) col = (u16)(col | std::min<s64>(31, chan(tx, k) * t.rgb[k] * lt / (128 * 128)) << (5 * k));
                } else
                    for (int k = 0; k < 3; k++) col = (u16)(col | std::min<s64>(31, t.rgb[k] * lt / (8 * 128)) << (5 * k));
                depth[o] = z;
                at[o] = -2;
                mc[o] = col;
            }
    }
    std::vector<u16> p((size_t)(PW * PH), 0);
    for (s64 y = 0; y < PH; y++)
        for (s64 x = 0; x < PW; x++) {
            s64 sum[3] = {0, 0, 0};
            for (s64 s = 0; s < 4; s++) {
                const size_t o = (size_t)((2 * y + s / 2) * SW + 2 * x + s % 2);
                if (at[o] == -2) {
                    for (int k = 0; k < 3; k++) sum[k] += chan(mc[o], k);
                    continue;
                }
                if (at[o] < 0) continue;
                const s64 i = at[o] % 64, j = at[o] / 64, a = fi[o], b = fj[o];
                const Buf c = pnd.cell(i, j);
                const s64 tile = rd16(c, 0, "cell");
                if (tile == 0xFFFF) continue;
                const s64 u0 = tile & 255, v0 = (u8)c[2], pal = (u8)c[7], col = tile & ~(s64)255;
                const s64 d[4] = {(int8_t)c[3], (int8_t)c[4], (int8_t)c[5], (int8_t)c[6]};
                const s64 u = fdiv(u0 * 1024 + d[0] * a + d[2] * b, 1024) & 255, v = fdiv(v0 * 1024 + d[1] * a + d[3] * b, 1024) & 255;
                const std::vector<s64>& L = art.light;
                const s64 l = L[(size_t)(j * 65 + i)] * (1024 - a) * (1024 - b) + L[(size_t)(j * 65 + i + 1)] * a * (1024 - b) +
                              L[(size_t)((j + 1) * 65 + i)] * (1024 - a) * b + L[(size_t)((j + 1) * 65 + i + 1)] * a * b;
                const u16 t = art.texel(pal, col + u, v);
                for (int k = 0; k < 3; k++) sum[k] += std::min<s64>(31, chan(t, k) * l / ((s64)1024 * 1024 * 128));
            }
            u16 o = 0;
            for (int k = 0; k < 3; k++) o = (u16)(o | (sum[k] + 2) / 4 << (5 * k));
            p[(size_t)(y * PW + x)] = o;
        }
    return p;
}

// a letter: picture (0 Quarry, 1 FLOG RAW, 2 HOT DOGGIE), body box, pixels, bounce (its top under its line's)
struct Letter { char c; int from; s64 x0, y0, x1, y1, n, dy; };

// the map from above (no pads) or through view, with words[0] over words[1] in the game's letters (see level_gen.h)
std::vector<u16> loading(const Buf& level, const std::vector<u8>* src[3], const char* const words[2], const LevelView* view) {
    const std::vector<u16> pic[3] = {picture(*src[0], "entry 367"), picture(*src[1], "entry 375"), picture(*src[2], "entry 380")};
    std::vector<u16> p = view ? perspective(level, *view) : ground(level);
    // the letters, as the coverage of their white (0 .. 256: black outline .. white), in two lines
    static const Letter L[11] = {
        {'F', 1, 243, 151, 273, 210, 1144, 1},    // FLOG RAW
        {'O', 0, 451, 169, 498, 227, 1935, 1},    // QUARRELSOME
        {'U', 0, 96, 169, 144, 229, 1934, 1},
        {'R', 0, 203, 168, 257, 228, 2015, 0},
        {'D', 2, 183, 217, 233, 274, 2081, 2},    // HOT DOGGIE
        {'S', 0, 398, 169, 446, 230, 1801, 1},
        {'G', 1, 367, 150, 412, 210, 1745, 0},    // FLOG
        {'E', 0, 317, 170, 350, 228, 1359, 2},    // QUARRELSOME
        {'A', 0, 145, 166, 201, 232, 1913, -2},
        {'L', 0, 357, 169, 393, 227, 1390, 1},
        {'T', 2, 342, 144, 385, 204, 1354, 1},    // HOT
    };
    const int rows = words[1] && *words[1] ? 2 : 1;   // one word: one line, half way between the two
    const s64 TOP[2] = {rows == 2 ? 168 : 204, 241}, GAP = 3, M = 3;
    if (!words[0] || !*words[0]) fail("the name has no letters");
    std::vector<s64> cover((size_t)(PW * PH), 0);
    for (int row = 0; row < rows; row++) {
        std::vector<const Letter*> ls;
        s64 width = -GAP;
        for (const char* c = words[row]; *c; c++) {
            const Letter* l = nullptr;
            for (const Letter& k : L)
                if (k.c == *c) l = &k;
            if (!l) fail(std::string("no letter ") + *c + " in the loading pictures");
            ls.push_back(l);
            width += l->x1 - l->x0 + GAP;
        }
        if (width + 2 * (M + 6) > PW) fail(std::string("the word ") + words[row] + " is too long for the picture");
        s64 x = PW / 2 - fdiv(width, 2);
        for (const Letter* l : ls) {
            const std::vector<Blob> bs = blobs(pic[l->from], l->x0 - M, l->y0 - M, l->x1 + M, l->y1 + M);
            const Blob* b = nullptr;
            for (const Blob& c : bs)
                if (!b || c.px.size() > b->px.size()) b = &c;
            if (!b || (s64)b->px.size() != l->n || b->x0 != l->x0 || b->y0 != l->y0 || b->x1 != l->x1 || b->y1 != l->y1)
                fail("a letter of entry " + str(l->from == 0 ? 367 : l->from == 1 ? 375 : 380) + " is not the one expected");
            std::vector<s64> e((size_t)(PW * PH), 1 << 30);
            near(e, b->px, 2);
            for (s64 y = l->y0 - M; y < l->y1 + M; y++)
                for (s64 xx = l->x0 - M; xx < l->x1 + M; xx++) {
                    if (e[(size_t)(y * PW + xx)] > 2) continue;
                    const s64 c = std::min<s64>(256, lum5(pic[l->from][(size_t)(y * PW + xx)]) * 256 / 31000);
                    const s64 X = x + xx - l->x0, Y = TOP[row] + l->dy + y - l->y0;
                    s64& v = cover[(size_t)(Y * PW + X)];
                    v = std::max(v, c);
                }
            x += l->x1 - l->x0 + GAP;
        }
    }
    // the outline: black up to 4.3 from the white (half coverage or more), fading out to 5.3
    std::vector<s64> body;
    for (s64 i = 0; i < PW * PH; i++)
        if (cover[(size_t)i] >= 128) body.push_back(i);
    std::vector<s64> e((size_t)(PW * PH), 1 << 30);
    near(e, body, 28);
    s64 alpha[29];   // by squared distance: 256 x (5.3 - the distance), 0 .. 256
    for (s64 d = 0; d <= 28; d++) {
        s64 r = 0;   // 256 x the distance, rounded down
        while ((r + 1) * (r + 1) <= d * 65536) r++;
        alpha[d] = std::min<s64>(256, std::max<s64>(0, 1357 - r));
    }
    for (s64 i = 0; i < PW * PH; i++) {
        const s64 d = e[(size_t)i], c = cover[(size_t)i], a = d <= 28 ? alpha[d] : 0;
        if (!a && !c) continue;
        u16 v = (u16)(p[(size_t)i] & 0x8000);
        for (int k = 0; k < 3; k++)
            v = (u16)(v | (chan(p[(size_t)i], k) * (256 - a) * (256 - c) + 31 * c * 256 + 32768) / 65536 << (5 * k));
        p[(size_t)i] = v;
    }
    return p;
}

}   // namespace

bool level_gen(const char* design, const std::vector<u8>& donor, bool (*entry)(u32 n, std::vector<u8>& out),
               std::vector<u8>& out, std::string& err) {
    out.clear();
    err.clear();
    try {
        const Buf b = build(design, Buf(donor.begin(), donor.end()), entry);
        if (b.size() > LEVEL_GEN_LIMIT)
            fail("the level is " + str((s64)b.size()) + " bytes, more than Quarry's size word " + str(LEVEL_GEN_LIMIT));
        out.assign(b.begin(), b.end());
        return true;
    } catch (const Fail& f) {
        err = f.msg;
    } catch (const std::exception& e) {
        err = std::string("level_gen: ") + e.what();
    }
    out.clear();
    return false;
}

bool level_label(const u16* vram, const u16 (*sprites)[7], const char* const words[2], std::vector<u16>& out,
                 std::string& err) {
    err.clear();
    try {
        out = label(vram, sprites, words);
        return true;
    } catch (const Fail& f) {
        err = f.msg;
    } catch (const std::exception& e) {
        err = std::string("level_label: ") + e.what();
    }
    out.clear();
    return false;
}

bool level_label(const u16* vram, const u16 (*sprites)[7], std::vector<u16>& out, std::string& err) {
    static const char* const four_fords[2] = {"FOUR", "FORDS"};
    return level_label(vram, sprites, four_fords, out, err);
}

bool level_loading(const std::vector<u8>& level, const std::vector<u8>& quarry, const std::vector<u8>& flog,
                   const std::vector<u8>& doggie, std::vector<u16>& out, std::string& err) {
    static const char* const four_fords[2] = {"FOUR", "FORDS"};
    return level_loading(level, quarry, flog, doggie, four_fords, out, err);
}

bool level_loading(const std::vector<u8>& level, const std::vector<u8>& quarry, const std::vector<u8>& flog,
                   const std::vector<u8>& doggie, const char* const words[2], std::vector<u16>& out,
                   std::string& err) {
    return level_loading(level, quarry, flog, doggie, words, nullptr, out, err);
}

bool level_overview(const std::vector<u8>& level, std::vector<u16>& out, std::string& err) {
    err.clear();
    try {
        out = ground(Buf(level.begin(), level.end()));
        return true;
    } catch (const Fail& f) {
        err = f.msg;
    } catch (const std::exception& e) {
        err = std::string("level_overview: ") + e.what();
    }
    out.clear();
    return false;
}

bool level_loading(const std::vector<u8>& level, const std::vector<u8>& quarry, const std::vector<u8>& flog,
                   const std::vector<u8>& doggie, const char* const words[2], const LevelView* view,
                   std::vector<u16>& out, std::string& err) {
    err.clear();
    try {
        const std::vector<u8>* src[3] = {&quarry, &flog, &doggie};
        out = loading(Buf(level.begin(), level.end()), src, words, view);
        return true;
    } catch (const Fail& f) {
        err = f.msg;
    } catch (const std::exception& e) {
        err = std::string("level_loading: ") + e.what();
    }
    out.clear();
    return false;
}
