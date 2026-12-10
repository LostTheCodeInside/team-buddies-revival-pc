// six.cpp - more than four players in a match (switch g_six).
//
// The game has room for 8 teams and 8 bases, but only 4 players, cameras and views, and a map brings 2 to 4 bases.
// With g_six on, the recompiled code (recomp.cpp: k_patches, k_moves) uses larger copies of the short tables in RAM the
// game never touches, loops over six where it looped over four, and calls the functions below. With g_six off the
// game runs as it was written: nothing here is called and no address changes.
//   80004000 the units: 24 places of 932 bytes (SIX_UNITS; the game's own 16 places at 80110058 stay unused)
//   8000A000 bases: u32 count, then 8 bytes each (the map's own, then one for every further team)
//   8000A200 the teams' first units: the level's row, with a slot for every team
//   8000A400 players (316 bytes each)      8000AC00 cameras      8000AF00 views
//   8000B000 per view 12 bytes: view, camera, player              8000B080 kill rows
//   8000B300 kills of teams 5 to 8 as victims: u16 [killer team][victim - 4]
//   8000B340 the options of players 5 and 6: the game's options (8004A9C4) have four rows a setting, these are rows 5 and 6
//   8000B400 the animation frames of the added bases' pads: 16 bytes each, 32 a base
//   8000C000 the records of the added bases' houses and flag poles, as a level has them: 20 bytes each
//   8000C400 the level's list of crate drop zones with the added bases' zones at its end
//   8000CC00 the crate settings of the battle type, with rows for the added zones: 40 bytes each
// g_six must not change while a match runs: it is set at the machine reset that starts or ends an online session
// (six_session), on with 5 or 6 players. Their pads are in a second multitap in port 2 (sio.cpp), pad slots 4 and 5.
// The menus before the match know four players; six_humans makes the match one of all the session's players,
// a team each.
// Battle Hill online with 3 or 4 players (s_hill, g_six stays off): its Death Match is in BATTLE SELECT's list, and
// with 3 or 4 teams the map gets bases for teams 3 and 4 (six_hill_level, six_hill), at the first two of the homes it
// has for six, with their houses, flag poles and pads and the teams' first units; nothing else of the above.
//
// Test harness, without an online session: TB_SIX=1 turns it on. TB_SIX_TEAMS=2..8 and TB_SIX_HUMANS=2..6 (default 6),
// TB_SIX_BASES="x,y;x,y": corners of the added bases, TB_SIX_HOUSES="x,y,turn,x,y,turn;...": their houses and flag poles
// (4096 a circle), TB_SIX_ZONES="like,side;x,y;x,y": their crate drop zones, squares of side x side ground cells that
// work as the level's zone `like`, TB_SIX_SWAP=0 or 2: teams 1 and 2 (or 3 and 4) start at the added bases, TB_SIX_AUTO=1: players 3 to 6 walk and fight by themselves, 2: all six
// chase each other, TB_SIX_VIEW=0..5 or "cycle": the view shown, TB_SIX_LOG=1: where the players are,
// TB_SIX_BUDDIES=n: a crate with a buddy for a team every n steps, TB_SIX_KILL=n: a unit of teams 1 to 3 dies every n steps.
#include "rec.h"
#include "region.h"
#include "psx.h"
#include "platform_common.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static const bool s_env = [] { const char* e = getenv("TB_SIX"); return e && *e == '1'; }();
bool g_six = s_env;
int g_six_pick[2] = {-1, -1};
extern u64 g_dbg_frames;

namespace {

const u32 CFG = ra(0x8004B394u);    // match setup: u16 +0 views, +2 human players, +4 teams, u32 +8 split layout
const u32 TEAMS = ra(0x800BAC58u), TEAM_SIZE = 228;   // +0 colour, +16 lost, +84 in the battle
const u32 BASES = 0x8000A000u, SPAWN = 0x8000A200u, HUMANS = 0x8000A400u, HUMAN_SIZE = 316, KILLS = 0x8000B300u;
const u32 KILL_ROWS = 0x8000B080u;   // the game's kill rows (800B9B6C) for six teams (recomp.cpp k_moves)
const u32 OPTIONS = ra(0x8004A9C4u), OPTIONS6 = 0x8000B340u;   // a player: u32 +12 button layout, +28 vibration, u8 +80 +84 camera
const u32 GROUND = ra(0x800BB3F4u), FRAMES = ra(0x800BB3FCu), ANIMS = ra(0x800BB400u), ANIM_COUNT = ra(0x800BB404u), PAD_FRAMES = 0x8000B400u;
const u32 PADS = ra(0x8004A904u), PAD_STATUS = ra(0x8004A994u), PAD_FLAGS = ra(0x8004A98Cu);   // 16 bytes a pad; a byte a pad
const u32 OBJECTS = ra(0x800BB40Cu), OBJECT_COUNT = ra(0x800BE000u), OBJECT_SIZE = 244, SECTIONS = ra(0x800BE004u), RECORDS = 0x8000C000u;
const u32 BASE = ra(0x801166A0u), BASE_SIZE = 328;
const u32 HEIGHTS = ra(0x800BB3E4u);   // the ground's vertices: 65 x 65, 8 bytes each, s16 +0 height
const u32 UNITS = ra(0x8010C230u), UNIT_PLACES = SIX_UNIT_PLACES;   // the list of units (buddies and ghosts): u32 +4 in use
const u32 GHOSTS = ra(0x8004AA6Cu);  // the battle's GHOSTS (a Death Match's lives, 0 = OFF), as BATTLE SELECT's START set it
const u32 ZONES = 0x8000C400u, ZONES_SIZE = 0x800, CRATES = 0x8000CC00u, CRATES_ROW = 40, MAX_ZONES = 16;
const int PAD_OF[6] = {0, 4, 1, 2, 3, 5};   // test harness: player -> pad slot (players 1 and 2 keep the real pads)
int s_session;   // the players of the online session (5 or 6), 0 without one
int s_hill;         // the players of an online session of 3 or 4, 0 without one: Battle Hill's Death Match is open
int s_hill_teams;   // this level is that Death Match in such a session, with this many teams (3 or 4); else 0
int s_small;        // the players of an online session of 2 to 4, 0 without one (computer teams: 3 or 4 teams with 2)

int env_count(const char* name, int max) {
    const char* e = getenv(name);
    const int n = e ? atoi(e) : 6;
    return n < 2 || n > max ? 6 : n;
}
int teams() { static const int n = env_count("TB_SIX_TEAMS", 8); return s_session ? s_session : s_hill_teams ? s_hill_teams : n; }
int humans() { static const int n = env_count("TB_SIX_HUMANS", 6); return s_session ? s_session : n; }

// the teams the menus did not set up (test harness: 3 and up; a session: 5 and up) get a colour no other team has:
// in a session the one its player picked on the team screen (online_menu.cpp), if it is still free
void colours() {
    u32 used = 0;
    const int own = s_session || s_hill_teams ? 4 : 2;
    for (int i = 0; i < own; i++) used |= 1u << (mem_read32(TEAMS + i * TEAM_SIZE) & 15);
    for (int i = own; i < teams(); i++) {
        const int k = six_colour(used, s_session && i - own < 2 ? g_six_pick[i - own] : -1, 1);
        if (k >= 0) { used |= 1u << k; mem_write32(TEAMS + i * TEAM_SIZE, (u32)k); }
    }
    if (s_session) {   // for the tests: the colours in the match against the ones picked
        char s[48];
        int n = 0;
        for (int i = 0; i < teams() && n < 40; i++) n += snprintf(s + n, sizeof s - n, " %u", mem_read32(TEAMS + i * TEAM_SIZE) & 15);
        plog("six: team colours%s (picked %d, %d)\n", s, g_six_pick[0], g_six_pick[1]);
    }
}

// an added base stands on flat ground, as the map's own do: the vertices around its centre get the centre's height
void base_flat(const s16* at) {
    const u32 g = mem_read32(HEIGHTS);
    const int i = (at[0] + 16640) >> 9, j = (at[1] + 16640) >> 9;
    if (!g || i < 1 || j < 1 || i > 63 || j > 63) return;
    const u16 y = mem_read16(g + (u32)(j * 65 + i) * 8);
    for (int b = -1; b <= 1; b++)
        for (int a = -1; a <= 1; a++) mem_write16(g + (u32)((j + b) * 65 + i + a) * 8, y);
}

// The pad of added base k (0 and up) is a picture on the ground: the four cells around its centre become copies of the
// four of the map's first base, with animation records and frames of their own (the game writes the team's colour into
// the frames). The record table is long enough for 6 more bases (recomp.cpp: 800A6138). A cell that has a record of the
// level's own is left as it is, except under a map variant: its designer put the base there, so the pad's record takes
// that record's place.
struct MapVariant;
const MapVariant* variant();
void base_pad(u32 k, const s16* from, const s16* to) {
    const u32 cells = mem_read32(GROUND), recs = mem_read32(ANIMS), frames = mem_read32(FRAMES), n = mem_read32(ANIM_COUNT);
    if (!cells || !recs || !frames || k >= 6) return;
    u32 add = 0;
    for (u32 q = 0; q < 4; q++) {
        const u32 src = (u32)(((from[1] + 16384) >> 9) + (int)(q >> 1)) * 64 + ((from[0] + 16384) >> 9) + (q & 1);
        const u32 dst = (u32)(((to[1] + 16384) >> 9) + (int)(q >> 1)) * 64 + ((to[0] + 16384) >> 9) + (q & 1);
        if (src >= 4096 || dst >= 4096) continue;
        u32 a = 0, there = 0;
        for (u32 r = 0; r < n; r++) {
            const u32 key = mem_read16(recs + r * 16);
            if (key == src) a = recs + r * 16;
            if (key == dst) there = recs + r * 16;
        }
        const u32 count = a ? mem_read16(a + 8) : 0;
        if ((there && !variant()) || !count || count > 8) continue;   // another animated cell, or no pad to copy
        for (u32 b = 0; b < 16; b += 4) mem_write32(cells + dst * 16 + b, mem_read32(cells + src * 16 + b));
        const u32 to_frames = PAD_FRAMES + (frames & 15) + (k * 4 + q) * 128;
        for (u32 b = 0; b < count * 16; b += 4) mem_write32(to_frames + b, mem_read32(frames + mem_read32(a + 12) * 16 + b));
        const u32 t = there ? there : recs + (n + add++) * 16;
        for (u32 b = 0; b < 16; b += 4) mem_write32(t + b, mem_read32(a + b));
        mem_write16(t, (u16)dst);
        mem_write32(t + 12, (to_frames - frames) >> 4);   // the game: frames + (first + frame) * 16, in 32 bits
    }
    mem_write32(ANIM_COUNT, n + add);
}

// Where players 5 and 6 live (3 to 6 on a two-player map): the corner of the base, its house and its flag pole (x, z,
// turn), and the middle of its crate drop zone (0, 0: none; on the maps that have no zone for each of their own bases).
struct Home { s16 x, z, house[3], pole[3], zone[2]; };
const int HOMES = 4;
// x, z: the corner of the map's first base (0, 0: Four Fords, whose first base is Quarry's: picked by the map). The
// added drop zones are squares of side x side ground cells (256 units each) with the crate settings of the map's zone
// `like`. A home's corner is never 0, 0 (corners are 256 + n * 512): the rows with 2 homes end there.
struct Map { s16 x, z; Home home[HOMES]; u8 like, side; };
const Map MAPS[] = {
    {-5888, 5376, {{5376, -2304, {9984, 0, 0}, {9984, -1792, 3072}},   // Quarrelsome Quarry
     {-5888, 1280, {-9728, 0, 2048}, {-9984, 1792, 1024}}}},
    {11520, -12032, {{11008, -2304, {9472, 1536, 512}, {8704, -256, 2560}, {9216, -1280}},   // Sphinx Jinx
     {-9984, -1792, {-11776, 1536, 512}, {-11520, -128, 3072}, {-9216, 1024}}}, 4, 4},
    {-4864, -4352, {{-5888, -13056, {-3072, -12800, 0}, {-3328, -11008, 0}},   // Flock Rocking Bleats
     {8960, -3840, {13312, -6144, 0}, {12544, -3840, 0}}}},
    {-8448, 7936, {{-5376, 2816, {-7424, 2560, 2048}, {-6656, 4352, 512}},   // Ice Scream
     {3328, -2816, {6656, -2304, 0}, {5632, -4352, 2560}}}},
    {-13568, 13056, {{3328, -256, {6400, 0, 1024}, {7680, 1792, 0}, {1280, 3840}},   // Chocks Wahay!
     {-4352, 256, {-6656, 0, 1024}, {-7936, -1792, 0}, {-1280, -3840}}}, 0, 6},
    {-256, -9472, {{-6912, -3840, {-8192, -5888, 3072}, {-6400, -5888, 0}},   // Temple Tantrum
     {7424, 2816, {8448, 5632, 1024}, {9472, 3840, 3584}}}},
    {11008, 3840, {{-13568, -9984, {-13312, -12544, 0}, {-11264, -11264, 0}, {-13824, -3072}},   // Space City
     {9472, 13056, {12288, 12800, 0}, {10240, 11520, 0}, {4096, 11264}}}, 0, 4},
    {-256, 7936, {{3840, 3840, {9216, 6400, 0}, {8704, 4352, 3072}},   // Flog Raw (Bomb-Ball)
     {-4352, -4352, {-6144, -9216, 0}, {-4352, -8704, 0}}}},
    {-9472, -256, {{256, -2304, {3584, -2048, 0}, {2304, -3840, 2560}},   // Slippery Pop Shot (Bomb-Ball)
     {-4352, 1792, {-1536, 3584, 0}, {-1792, 1792, 3072}}}},
    {256, -6912, {{7424, 2816, {11520, 7168, 0}, {9472, 7424, 2048}},   // Virtual Brutality (Domination)
     {-7936, 2304, {-10752, 7168, 0}, {-8960, 7680, 0}}}},
    {-5376, 4864, {{-256, 4864, {512, 9216, 0}, {-1280, 8192, 2560}},   // A Nile-ation (Domination)
     {-256, -5376, {0, -10752, 0}, {-1792, -9728, 1536}}}},
    {3328, 2816, {{-256, 4864, {-2304, 3584, 0}, {-2304, 5376, 1024}},   // Battle Hill (two players): a ring of six
     {256, -4864, {3072, -6400, 0}, {3072, -4608, 1024}},                // around the middle with the map's own two,
     {-3840, 1792, {-6656, 2304, 0}, {-5120, 512, 3584}},                // each across from another
     {3840, -1792, {9728, -1536, 0}, {8448, 256, 1536}}}},
    {0, 0, {{-12032, 13056, {-12288, 11264, 2048}, {-10496, 11264, 0}, {-9984, 12800}},   // Four Fords: the outer
     {11520, -13568, {12288, -11264, 0}, {10496, -11264, 2048}, {9984, -12800}}}, 1, 4},  // corners NW and SE
    {0, 512, {{-768, 11008, {-1536, 13824, 0}, {1280, 13824, 2048}, {2304, 11776}},      // the 48th map (picked by
     {-256, -12032, {1536, -13824, 2048}, {-1280, -13824, 0}, {-2304, -11776}}}, 1, 4},  // the map): its north and
                                                                                        // south islands
};
// Four Fords: trees that move aside for bases 5 and 6 (the base, 0 or 1, x, z, then where to; the same ground height):
// those where the houses go, and the two pines in front of base 6's pad (the view looks north)
const s16 FORDS_TREES[][5] = {
    {0, -13632, 10880, -14400, 9472}, {0, -11712, 10624, -12928, 7552}, {0, -12800, 11584, -14400, 7552},
    {1, 13824, -10816, 14400, -9984}, {1, 11840, -10944, 12928, -7552}, {1, 12672, -11840, 14400, -7552},
    {1, 10688, -14592, 12416, -9216}, {1, 11648, -15040, 14336, -11264}};

// Map variants: the Death Match maps with the ground, bases, houses, flag poles and crate drop zones a player laid out
// in the map editor (map_variants.inc, our data: it names the level's own vertices, half-cells, cells and objects by
// number). Only with g_six (online: 5 or 6 players) and a Death Match on a map in the table, or Battle Hill's Death
// Match with 3 or 4 teams in a session of 3 or 4 (s_hill): the map as the disc has it is for two teams, so it
// stays that for two. All of it is set while the level loads and the battle is set up, from the table alone:
// the same on every machine.
struct MapVariant {
    u16 level;          // CFG +16
    u8 own;             // the map's own bases (the rest are six_bases's)
    const s16* h; int nh;            // vertex, height
    const s16* g; int ng;            // half-cell, ground byte
    const s16* t; int nt;            // cell, the cell of the level whose tile (the record's first 7 fields) it takes
    const s16* pads; int npads;      // the pads of the map's own bases that move: cell, the cell it goes to
    s16 base[6][2];                  // the bases' corners
    s16 obj[6][2][3];                // each base's house and flag pole: x, z, turn (4096 a circle)
    s16 idx[4][2];                   // the map's own bases: the objects that are their house and flag pole
    const s16* zones;                // count, then for each zone n and n ground cells; nullptr: the level's
};
#include "map_variants.inc"
const u16 HILL_LEVEL = 0x1;   // Battle Hill (CFG +16)

const MapVariant* variant() {
    if (mem_read16(CFG + 18) != 1 || extra_on() || pack_on()) return nullptr;   // Four Fords, custom levels: their base map's level too
    const u16 level = mem_read16(CFG + 16);
    // asked while the level loads, before six_hill_level: from the session and the match setup, as it does
    const int nt = mem_read16(CFG + 4);
    const bool hill = s_small && level == HILL_LEVEL && nt >= 3 && nt <= 4;
    if (!g_six && !hill) return nullptr;
    for (const MapVariant& v : VARIANTS)
        if (v.level == level) return &v;
    return nullptr;
}

// the homes of the added bases of the map whose first base is at x, z: how many have a base (and how many a house),
// and what their drop zones are like
int homes(int x, int z, Home* h, int* houses, int* like = nullptr, int* side = nullptr) {
    int n = 0, k = 0, l = 0, s = 0;
    if (extra_on()) { x = 0; z = extra_index() == 2 ? 512 : 0; }
    for (const Map& q : MAPS)
        if (q.x == x && q.z == z) {
            for (n = 0; n < HOMES && (q.home[n].x || q.home[n].z); n++) h[n] = q.home[n];
            l = q.like; s = q.side;
        }
    if (const MapVariant* v = variant(); v && n >= 2)
        for (int i = 0; i < n && v->own + i < 6; i++) {
            h[i].x = v->base[v->own + i][0]; h[i].z = v->base[v->own + i][1];
            for (int a = 0; a < 3; a++) h[i].house[a] = v->obj[v->own + i][0][a], h[i].pole[a] = v->obj[v->own + i][1][a];
        }
    k = n;
    if (const char* e = getenv("TB_SIX_BASES"); e && *e) {
        int a, b, used;
        for (n = k = 0; n < HOMES && sscanf(e, "%d,%d%n", &a, &b, &used) == 2; n++) {
            h[n] = Home{(s16)a, (s16)b, {}, {}, {}};
            e += used;
            if (*e == ';') e++;
        }
        if (const char* w = getenv("TB_SIX_ZONES"); w && sscanf(w, "%d,%d%n", &l, &s, &used) == 2) {
            w += used;
            for (int i = 0; i < n && sscanf(w, ";%d,%d%n", &a, &b, &used) == 2; i++, w += used) h[i].zone[0] = (s16)a, h[i].zone[1] = (s16)b;
        }
        if (const char* w = getenv("TB_SIX_HOUSES"); w && *w) {
            int v[6];
            for (; k < n && sscanf(w, "%d,%d,%d,%d,%d,%d%n", v, v + 1, v + 2, v + 3, v + 4, v + 5, &used) == 6; k++) {
                for (int i = 0; i < 3; i++) h[k].house[i] = (s16)v[i], h[k].pole[i] = (s16)v[3 + i];
                w += used;
                if (*w == ';') w++;
            }
        }
    }
    *houses = k;
    if (like) *like = l;
    if (side) *side = s;
    return n;
}

// the map's bases (u32 count, 8 bytes each), the level's section 0; while the level loads SECTIONS is 8 bytes too low
u32 base_list(u32 low) { const u32 s = mem_read32(SECTIONS) + low; return s + mem_read32(s); }

int s_zones, s_own_zones, s_like;   // the added drop zones of this level, the level's own, the one the added ones work as
int s_houses, s_own_objects, s_home_of[8];   // the added houses of this level, the level's own objects, a base's house
u32 s_resume;
s16 s_h0[65 * 65];   // map variant: the level's heights before the variant's (six_ground keeps the objects' height above
bool s_h0_ok;        // the ground) and the map's own houses and flag poles that move: their object and where they were
struct Moved { int i; s16 x, z; } s_moved[8];
int s_nmoved;
bool is_name(u32 a, const char* s, bool whole) {   // the levels have them in capitals and small letters
    for (; *s; a++, s++) if (toupper(mem_read8(a)) != *s) return false;
    return !whole || !mem_read8(a);
}
u32 object(int i) { return mem_read32(OBJECTS) + (u32)i * OBJECT_SIZE; }

int ground(int x, int z, const s16* hs = nullptr) {   // hs: heights of our own (65 x 65) instead of the level's
    const u32 g = mem_read32(HEIGHTS);
    const int i = (x + 16384) >> 9, j = (z + 16384) >> 9, fx = (x + 16384) & 511, fz = (z + 16384) & 511;
    if (i < 0 || j < 0 || i > 63 || j > 63) return 0;
    auto h = [&](int a, int b) { return hs ? (int)hs[b * 65 + a] : (int)(s16)mem_read16(g + (u32)(b * 65 + a) * 8); };
    const int p = h(i, j) * (512 - fx) + h(i + 1, j) * fx, q = h(i, j + 1) * (512 - fx) + h(i + 1, j + 1) * fx;
    return (p * (512 - fz) + q * fz) >> 18;
}

u64 s_match_at;   // the vblank after the last step of a match: the menus must not see the test pads

u32 unit_of(int i) { return mem_read32(HUMANS + i * HUMAN_SIZE); }
int ux(u32 u) { return (s16)mem_read16(u + 8); }
int uy(u32 u) { return (s16)mem_read16(u + 12); }

// TB_SIX_AUTO=2: go for the nearest other player and hit; a step aside when stuck
u32 chase(int i, u32 n, u32 other) {
    static int lx[6], ly[6];
    static u32 stuck[6], aside[6];
    const u32 u = unit_of(i);
    if (!u) return (n + i) % 60 < 2 ? 0x4000 : 0;   // out: on through the results
    int best = -1, bd = 1 << 30;
    for (int k = 0; k < humans(); k++) {
        const u32 v = k == i ? 0 : unit_of(k);
        if (!v) continue;
        const int dx = ux(v) - ux(u), dy = uy(v) - uy(u), d = dx * dx + dy * dy;
        if (d < bd) bd = d, best = k;
    }
    if (best < 0) return other;
    stuck[i] = ux(u) == lx[i] && uy(u) == ly[i] ? stuck[i] + 1 : 0;
    lx[i] = ux(u), ly[i] = uy(u);
    if (stuck[i] > 25) aside[i] = n + 60, stuck[i] = 0;
    if (aside[i] > n) return other | (bd < 500 * 500 && (n + i) % 8 < 3 ? 0x8000 : 0);
    const int dx = ux(unit_of(best)) - ux(u), dy = uy(unit_of(best)) - uy(u);
    u32 b = 0;
    if (abs(dx) * 2 > abs(dy)) b |= dx > 0 ? 0x20 : 0x80;
    if (abs(dy) * 2 > abs(dx)) b |= dy > 0 ? 0x10 : 0x40;
    if (bd < 500 * 500 && (n + i) % 8 < 3) b |= 0x8000;
    if (bd < 500 * 500 && (n + i) % 40 < 2) b |= 0x2000;
    return b;
}

} // namespace

// The team colours are 0 to 8; TEAM SELECT never gives 3, the grey of a team that is off.
int six_colour(u32 used, int want, int dir) {
    int k = want < 0 || want > 8 ? 0 : want;
    for (int i = 0; i < 9; i++, k = (k + (dir < 0 ? 8 : 1)) % 9)
        if (k != 3 && !((used >> k) & 1)) return k;
    return -1;
}

// netplay.cpp, at the machine reset that starts an online session (its players) or ends one (0). A session decides
// alone: the test switch must not turn it on for one machine of a smaller session.
void six_session(int players) {
    g_six_pick[0] = g_six_pick[1] = -1;
    s_session = players >= 5 && players <= 6 ? players : 0;
    g_six = players > 0 ? s_session != 0 : s_env;
    s_hill = players >= 3 && players <= 4 ? players : 0;
    s_small = players >= 2 && players <= 4 ? players : 0;
    s_hill_teams = 0;
    if (s_session) plog("six: a session of %d players\n", s_session);
    if (s_hill) plog("six: a session of %d players: Battle Hill is in the Death Match list\n", s_hill);
}

// ENG 800A5BC0, the level's objects (before six_objects): is this Battle Hill's Death Match in an online session of
// 2 to 4 (s_small), with 3 or 4 teams? Then its two bases get one for every further team (six_bases: the first homes
// of the map's row in MAPS), and the hooks of the added bases (recomp.cpp) run with six_hill() until the next level.
// The same on every machine: the session, the match setup and the level's base list.
bool six_hill_level() {
    s_hill_teams = 0;
    if (!s_small || extra_on() || mem_read16(CFG + 18) != 1) return false;   // CFG +18: the battle type, 1 Death Match
    const int t = mem_read16(CFG + 4);
    const u32 list = base_list(8);
    if (t < 3 || t > 4 || mem_read32(list) != 2 || (s16)mem_read16(list + 4) != 3328 || (s16)mem_read16(list + 6) != 2816)
        return false;   // Battle Hill: two bases, the first at 3328, 2816
    s_hill_teams = t;
    plog("six: Battle Hill for %d teams: bases for teams 3 and up\n", t);
    return true;
}
bool six_hill() { return s_hill_teams != 0; }

// More land, a prototype on one map: on Chocks Wahay! the no-go band of cliffs along the map's edge becomes ground of
// the islands next to it; the thin rims between the islands and the middle stay: the ways between them do not change.
// Only with g_six (online: 5 or 6 players) or, in a hidden run, TB_MORE_LAND=1 (any number of players, offline too).
// Everything comes from the level's own grids, in integers and in a fixed order: the same on every machine, and all of
// it in the 2 MB of RAM the online check covers. The model of the rule (and a check against a RAM dump) is the test
// harness's more_land.py.
namespace {
const u32 ZONE_MAP = ra(0x800BB3F8u);   // 128 x 128 half-cells of 256 units, a byte each: bit 0x10 = no unit goes there
const u16 CHOCKS_WAHAY = 0x1B;      // CFG +16, the level (+12 is only its row in a menu list)
u8 s_new[4096], s_pure[4096];       // cells, from land() for ground_tiles(): ground now / never any no-go

bool more_land_on() {
    static const char* const e = hidden_run() ? getenv("TB_MORE_LAND") : nullptr;
    return (g_six || (e && *e == '1')) && mem_read16(CFG + 16) == CHOCKS_WAHAY;
}

// calls f(neighbour) for the 4 neighbours of half-cell p inside the map
template <class F> void around(int p, F f) {
    const int j = p >> 7, i = p & 127;
    if (j < 127) f(p + 128);
    if (j > 0) f(p - 128);
    if (i < 127) f(p + 1);
    if (i > 0) f(p - 1);
}

// the zone map: the edge band and small no-go next to it become land; s_new / s_pure for the cells; the vertices
// next to the new cells take the island's height. false: no grids
bool land() {
    const u32 g = mem_read32(HEIGHTS), z = mem_read32(ZONE_MAP);
    if (!g || !z) return false;
    enum : u8 { NOGO = 1, EDGE = 2, OPEN = 4, LAND = 8, SEEN = 16 };
    static u8 f[16384];
    static u16 q[16384];
    int n = 0, nogo = 0;
    for (int p = 0; p < 16384; p++) {
        f[p] = mem_read8(z + (u32)p) & 0x10 ? NOGO : 0;
        nogo += f[p] & NOGO;
        const int j = p >> 7, i = p & 127;
        if ((f[p] & NOGO) && (j == 0 || j == 127 || i == 0 || i == 127)) { f[p] |= EDGE; q[n++] = (u16)p; }
    }
    for (int h = 0; h < n; h++)   // the edge band: no-go joined to the edge of the map
        around(q[h], [&](int b) { if ((f[b] & (NOGO | EDGE)) == NOGO) { f[b] |= EDGE; q[n++] = (u16)b; } });
    for (int j = 0; j < 128; j++)   // the band a 5 x 5 square of no-go covers (outside the map counts as no-go)
        for (int i = 0; i < 128; i++) {
            bool all = true;
            for (int b = -2; b <= 2 && all; b++)
                for (int a = -2; a <= 2 && all; a++)
                    all = j + b < 0 || j + b > 127 || i + a < 0 || i + a > 127 || (f[(j + b) * 128 + i + a] & NOGO);
            if (!all) continue;
            for (int b = -2; b <= 2; b++)
                for (int a = -2; a <= 2; a++)
                    if (j + b >= 0 && j + b < 128 && i + a >= 0 && i + a < 128 && (f[(j + b) * 128 + i + a] & EDGE))
                        f[(j + b) * 128 + i + a] |= OPEN;
        }
    for (int p = 0; p < 16384; p++) if (f[p] & OPEN) f[p] |= LAND;
    for (int p = 0; p < 16384; p++) {   // a small piece of the other no-go next to that goes too
        if ((f[p] & (NOGO | OPEN | SEEN)) != NOGO) continue;
        int m = 0;
        bool touch = false;
        f[p] |= SEEN;
        q[m++] = (u16)p;
        for (int h = 0; h < m; h++)
            around(q[h], [&](int b) {
                touch |= (f[b] & OPEN) != 0;
                if ((f[b] & (NOGO | OPEN | SEEN)) == NOGO) { f[b] |= SEEN; q[m++] = (u16)b; }
            });
        if (m < 64 && touch) for (int h = 0; h < m; h++) f[q[h]] |= LAND;
    }
    int to_land = 0;
    for (int p = 0; p < 16384; p++)
        if (f[p] & LAND) { mem_write8(z + (u32)p, mem_read8(z + (u32)p) & ~0x10); to_land++; }
    const auto left = [&](int j, int i) { return (f[j * 128 + i] & (NOGO | LAND)) == NOGO; };
    for (int c = 0; c < 4096; c++) {   // cells: 2 x 2 half-cells
        const int j = (c >> 6) * 2, i = (c & 63) * 2;
        bool any = false, stays = false, had = false;
        for (int b = 0; b < 2; b++)
            for (int a = 0; a < 2; a++) {
                any |= (f[(j + b) * 128 + i + a] & LAND) != 0;
                stays |= left(j + b, i + a);
                had |= (f[(j + b) * 128 + i + a] & NOGO) != 0;
            }
        s_new[c] = any && !stays;
        s_pure[c] = !had;
    }
    // vertices next to a new cell (and to no no-go that stays) take the height and colour of the nearest vertex whose
    // four cells never had no-go, when its height value is greater (y points down: the cliffs come down to it)
    static s16 from[65 * 65];
    static u8 cand[65 * 65];
    n = 0;
    for (int v = 0; v < 65 * 65; v++) {
        const int vj = v / 65, vi = v % 65;
        bool by_new = false, stays = false, pure = true;
        for (int cj = vj - 1; cj <= vj; cj++)
            for (int ci = vi - 1; ci <= vi; ci++) {
                if (cj < 0 || cj > 63 || ci < 0 || ci > 63) continue;
                by_new |= s_new[cj * 64 + ci] != 0;
                pure &= s_pure[cj * 64 + ci] != 0;
            }
        for (int b = 2 * vj - 1; b <= 2 * vj; b++)
            for (int a = 2 * vi - 1; a <= 2 * vi; a++)
                if (b >= 0 && b < 128 && a >= 0 && a < 128) stays |= left(b, a);
        cand[v] = by_new && !stays;
        from[v] = !cand[v] && pure ? (s16)v : (s16)-1;
        if (from[v] >= 0) q[n++] = (u16)v;
    }
    for (int h = 0; h < n; h++) {
        const int v = q[h], vj = v / 65, vi = v % 65;
        const int next[4] = {vj < 64 ? v + 65 : -1, vj > 0 ? v - 65 : -1, vi < 64 ? v + 1 : -1, vi > 0 ? v - 1 : -1};
        for (int b : next)
            if (b >= 0 && cand[b] && from[b] < 0) { from[b] = from[v]; q[n++] = (u16)b; }
    }
    int raised = 0;
    for (int v = 0; v < 65 * 65; v++) {
        if (!cand[v] || from[v] < 0) continue;
        const u32 at = g + (u32)v * 8, src = g + (u32)from[v] * 8;
        if ((s16)mem_read16(src) <= (s16)mem_read16(at)) continue;
        mem_write16(at, mem_read16(src));
        for (u32 b = 4; b < 7; b++) mem_write8(at + b, mem_read8(src + b));
        raised++;
    }
    plog("six: more land: %d of %d no-go half-cells to land (%d left), %d vertices raised\n", to_land, nogo, nogo - to_land, raised);
    return true;
}

// the new cells get the map's main ground: the tile most cells that never had no-go have (the lowest of equal counts),
// turned as the map turns it (the same picture with its four corners in another order), the turn by a hash of the cell;
// the animated cells (the ends of the streams) keep theirs
void ground_tiles() {
    const u32 t = mem_read32(GROUND), recs = mem_read32(ANIMS), na = mem_read32(ANIM_COUNT);
    if (!t) return;
    struct Tile {
        u8 b[16];
        bool operator<(const Tile& o) const { return memcmp(b, o.b, 16) < 0; }
        bool operator==(const Tile& o) const { return !memcmp(b, o.b, 16); }
    };
    const auto tile = [&](int c) { Tile x; for (u32 k = 0; k < 16; k++) x.b[k] = mem_read8(t + (u32)c * 16 + k); return x; };
    std::vector<Tile> all;
    for (int c = 0; c < 4096; c++) if (s_pure[c]) all.push_back(tile(c));
    if (all.empty()) return;
    std::sort(all.begin(), all.end());
    Tile top = all[0];
    size_t best = 0;
    for (size_t a = 0, b; a < all.size(); a = b) {
        for (b = a; b < all.size() && all[b] == all[a]; b++) {}
        if (b - a > best) { best = b - a; top = all[a]; }
    }
    const auto corners = [](const Tile& x) {
        u16 k[4];
        for (int i = 0; i < 4; i++) k[i] = (u16)(x.b[i * 4] << 8 | x.b[i * 4 + 1]);
        std::sort(k, k + 4);
        return (u64)k[0] << 48 | (u64)k[1] << 32 | (u64)k[2] << 16 | k[3];
    };
    std::vector<Tile> turns;
    for (size_t a = 0; a < all.size(); a++) {
        const Tile& x = all[a];
        if (a && x == all[a - 1]) continue;
        bool same = corners(x) == corners(top);
        for (int k : {2, 3, 6, 7, 10, 11, 14, 15}) same &= x.b[k] == top.b[k];
        if (same) turns.push_back(x);
    }
    int tiled = 0;
    for (int c = 0; c < 4096; c++) {
        if (!s_new[c]) continue;
        bool animated = false;
        for (u32 r = 0; r < na && !animated; r++) animated = mem_read16(recs + r * 16) == (u32)c;
        if (animated) continue;
        const u32 h = (u32)(c & 63) * 0x9E3779B1u ^ (u32)(c >> 6) * 0x85EBCA77u;
        const Tile& x = turns[(h >> 16) % turns.size()];
        for (u32 k = 0; k < 16; k++) mem_write8(t + (u32)c * 16 + k, x.b[k]);
        tiled++;
    }
    plog("six: more land: %d cells get the ground tile (%u turns)\n", tiled, (unsigned)turns.size());
}

// the map variant's ground: heights, the zone map, the pads of the map's own bases that move (their 16 bytes and their
// animation records: the game finds a pad by its cells) and the tiles (the 7 first fields of a cell of the level, read
// before any is written). false: no variant for this level
bool variant_ground() {
    s_h0_ok = false;
    const MapVariant* v = variant();
    const u32 g = mem_read32(HEIGHTS), z = mem_read32(ZONE_MAP), t = mem_read32(GROUND);
    const u32 recs = mem_read32(ANIMS), na = mem_read32(ANIM_COUNT);
    if (!v || !g || !z || !t) return false;
    for (int k = 0; k < 65 * 65; k++) s_h0[k] = (s16)mem_read16(g + (u32)k * 8);
    s_h0_ok = true;
    for (int k = 0; k < v->nh; k++)
        if (v->h[2 * k] >= 0 && v->h[2 * k] < 65 * 65) mem_write16(g + (u32)v->h[2 * k] * 8, (u16)v->h[2 * k + 1]);
    for (int k = 0; k < v->ng; k++)
        if (v->g[2 * k] >= 0 && v->g[2 * k] < 16384) mem_write8(z + (u32)v->g[2 * k], (u8)v->g[2 * k + 1]);
    const auto cell = [](s16 c) { return c >= 0 && c < 4096; };
    std::vector<u8> b((size_t)(v->npads * 16 + v->nt * 14));
    for (int k = 0; k < v->npads; k++)
        if (cell(v->pads[2 * k])) for (u32 a = 0; a < 16; a++) b[k * 16 + a] = mem_read8(t + (u32)v->pads[2 * k] * 16 + a);
    for (int k = 0; k < v->npads; k++)
        if (cell(v->pads[2 * k]) && cell(v->pads[2 * k + 1]))
            for (u32 a = 0; a < 16; a++) mem_write8(t + (u32)v->pads[2 * k + 1] * 16 + a, b[k * 16 + a]);
    int moved = 0;
    for (u32 r = 0; recs && r < na; r++) {
        const u16 key = mem_read16(recs + r * 16);
        for (int k = 0; k < v->npads; k++)
            if (key == (u16)v->pads[2 * k] && cell(v->pads[2 * k + 1])) { mem_write16(recs + r * 16, (u16)v->pads[2 * k + 1]); moved++; break; }
    }
    u8* tb = b.data() + v->npads * 16;
    for (int k = 0; k < v->nt; k++)
        if (cell(v->t[2 * k + 1])) for (u32 a = 0; a < 14; a++) tb[k * 14 + a] = mem_read8(t + (u32)v->t[2 * k + 1] * 16 + a);
    for (int k = 0; k < v->nt; k++)
        if (cell(v->t[2 * k]) && cell(v->t[2 * k + 1]))
            for (u32 a = 0; a < 14; a++) mem_write8(t + (u32)v->t[2 * k] * 16 + a, tb[k * 14 + a]);
    plog("six: map variant 0x%X: %d heights, %d ground, %d pad cells (%d animated), %d tiles\n", v->level, v->nh, v->ng,
         v->npads, moved, v->nt);
    return true;
}
} // namespace

// the level loader's own steps, run again on the new grids (generated code, looked up by address: a build of another
// region has no function of these names, and never gets here since its recompiled code carries no hooks)
const u32 ENG_HEIGHT_BOUNDS = ra(0x800A7FBCu);   // the heights' bounds: a0, a1 = the 8 x 8 blocks' lowest and highest, a2 = the heights
const u32 ENG_CELL_LIGHT = ra(0x800A74C0u);      // the light of the cells, from the heights and the tiles

// ENG 800A5A88, loading a level: after the zone map (800A65BC). The heights, their bounds, the tiles, the animated cells
// and the light (800A5AC8) are in already: change the grids, then work out the bounds and the light again. The CPU's
// registers are as they were after, so the loader goes on as if nothing had happened.
void six_more_land(CPU* c) {
    const bool more = more_land_on() && land();
    if (more) ground_tiles();
    const bool var = variant_ground();   // after more land: the variant was laid out on the map with it
    if (!more && !var) return;
    u32 r[32];
    memcpy(r, c->r, sizeof r);
    const u32 hi = c->hi, lo = c->lo;
    c->r[4] = mem_read32(ra(0x800BB3ECu));
    c->r[5] = mem_read32(ra(0x800BB3E8u));
    c->r[6] = mem_read32(HEIGHTS);
    const RecFn bounds = rec_lookup(ENG_HEIGHT_BOUNDS), light = rec_lookup(ENG_CELL_LIGHT);
    if (!bounds || !light) { plog("six: the level loader's steps are not in this build\n"); memcpy(c->r, r, sizeof r); return; }
    c->r[31] = ra(0x800A5A90u);
    bounds(c);
    c->r[31] = ra(0x800A5A90u);
    light(c);
    memcpy(c->r, r, sizeof r);
    c->hi = hi;
    c->lo = lo;
}

// ENG 800A5BC0, the level's objects: their count (v0) has been stored; the names of the models (a0 of them, 32 bytes
// each) and the records follow at s2 + 4. A map has a house and a flag pole for each of its own bases: an added base
// gets copies of them at its own place, after the level's own objects.
void six_objects(CPU* c) {
    s_houses = 0; s_resume = 0;
    s_own_objects = (int)(c->r[2] & 0xFFFF);
    for (int& k : s_home_of) k = -1;
    const u32 models = c->r[4], names = c->r[18] + 4, recs = names + models * 32;
    s_nmoved = 0;
    if (const MapVariant* v = variant(); v && models <= 256)   // the map's own houses and flag poles, in the level's records
        for (int b = 0; b < v->own && b < 4; b++)
            for (int k = 0; k < 2; k++) {
                const int i = v->idx[b][k];
                const u32 r = recs + (u32)i * 20;
                if (i < 0 || i >= s_own_objects || mem_read16(r) >= models || s_nmoved >= 8) continue;
                const s16* a = v->obj[b][k];
                const u16 x = (u16)((a[0] + 16384) >> 6), z = (u16)((16384 - a[1]) >> 6), turn = (u16)(-a[2] & 0xFFF);
                if (mem_read16(r + 4) == x && mem_read16(r + 8) == z && mem_read16(r + 14) == turn) continue;
                s_moved[s_nmoved++] = Moved{i, (s16)((mem_read16(r + 4) << 6) - 16384), (s16)(16384 - (mem_read16(r + 8) << 6))};
                mem_write16(r + 4, x); mem_write16(r + 8, z); mem_write16(r + 14, turn);
            }
    const u32 list = base_list(8);
    const u32 bases = mem_read32(list);
    if (!bases || bases > 4 || models > 256 || mem_read16(CFG + 2) < 2) return;
    Home h[HOMES];
    int n = 0;
    homes((s16)mem_read16(list + 4), (s16)mem_read16(list + 6), h, &n);
    if (n > teams() - (int)bases) n = teams() - (int)bases;
    for (const auto& t : FORDS_TREES)   // Four Fords: room for the added houses, base 6's pad in view
        if (extra_index() == 1 && t[0] < n)
            for (int i = 0; i < s_own_objects; i++) {
                const u32 r = recs + (u32)i * 20;
                if (mem_read16(r + 4) != (u16)((t[1] + 16384) >> 6) || mem_read16(r + 8) != (u16)((16384 - t[2]) >> 6)) continue;
                mem_write16(r + 4, (u16)((t[3] + 16384) >> 6));
                mem_write16(r + 8, (u16)((16384 - t[4]) >> 6));
                plog("six: Four Fords: tree %d from %d,%d to %d,%d\n", i, t[1], t[2], t[3], t[4]);
            }
    u32 src[2] = {};
    for (int i = 0; i < s_own_objects; i++) {
        const u32 r = recs + (u32)i * 20, m = mem_read16(r);
        if (m >= models) continue;
        if (is_name(names + m * 32, "BSE_", false)) src[0] = r;
        if (is_name(names + m * 32, "BASE_FLAG", true)) src[1] = r;
    }
    if (n <= 0 || !src[0] || !src[1]) return;
    for (int k = 0; k < n * 2; k++) {
        const u32 to = RECORDS + (u32)k * 20;
        const s16* at = k & 1 ? h[k / 2].pole : h[k / 2].house;
        for (u32 b = 0; b < 20; b += 4) mem_write32(to + b, mem_read32(src[k & 1] + b));
        mem_write16(to + 4, (u16)((at[0] + 16384) >> 6));
        mem_write16(to + 6, 0);                              // the ground there is not loaded yet (six_ground)
        mem_write16(to + 8, (u16)((16384 - at[1]) >> 6));
        mem_write16(to + 12, 0);
        mem_write16(to + 14, (u16)(-at[2] & 0xFFF));
        mem_write16(to + 16, 0);
    }
    s_houses = n;
    mem_write16(OBJECT_COUNT, (u16)(s_own_objects + n * 2));
}
// ENG 800A5CB8 and 800A5DF4, the loop over the records (s2; s3 = its index): the added ones, then on in the level's data
void six_record(CPU* c) { if (s_houses && (int)c->r[19] == s_own_objects) { s_resume = c->r[18]; c->r[18] = RECORDS; } }
void six_records_end(CPU* c) { if (s_resume) { c->r[18] = s_resume; s_resume = 0; } }
// Four Fords: an added house stands on ground made flat under it (5 x 5 vertices, 2048 wide), at the height most of
// them have (a tie: the middle's)
void house_flat(int x, int z) {
    const u32 g = mem_read32(HEIGHTS);
    const int i = (x + 16384) >> 9, j = (z + 16384) >> 9;
    if (!g || i < 2 || j < 2 || i > 62 || j > 62) return;
    auto at = [&](int k) { return g + (u32)((j + k / 5 - 2) * 65 + i + k % 5 - 2) * 8; };   // k: 0..24, row by row
    const u16 mid = mem_read16(at(12));
    u16 y = mid;
    int most = 0;
    for (int k = 0; k < 25; k++) {
        const u16 v = mem_read16(at(k));
        int n = 0;
        for (int m = 0; m < 25; m++)
            if (mem_read16(at(m)) == v) n++;
        if (n > most || (n == most && v == mid)) { most = n; y = v; }
    }
    for (int k = 0; k < 25; k++) mem_write16(at(k), y);
}

// ENG 800A61FC, before the objects' shapes are made: the ground is there now
void six_ground() {
    for (int k = 0; k < s_houses * 2; k++) {
        const u32 o = object(s_own_objects + k);
        if (!(k & 1) && extra_on()) house_flat((s16)mem_read16(o + 8), (s16)mem_read16(o + 12));
        mem_write16(o + 10, (u16)ground((s16)mem_read16(o + 8), (s16)mem_read16(o + 12)));
        plog("six: added %s at %d,%d,%d turn %u\n", k & 1 ? "flag pole" : "house", (s16)mem_read16(o + 8), (s16)mem_read16(o + 10),
             (s16)mem_read16(o + 12), mem_read16(o + 18));
    }
    if (!s_h0_ok) return;
    // map variant: the level's objects keep their height above the ground (the variant's ground, where they are now)
    s_h0_ok = false;
    int lifted = 0;
    for (int i = 0; i < s_own_objects; i++) {
        const u32 o = object(i);
        const int x = (s16)mem_read16(o + 8), z = (s16)mem_read16(o + 12);
        int x0 = x, z0 = z;
        for (int k = 0; k < s_nmoved; k++)
            if (s_moved[k].i == i) {
                x0 = s_moved[k].x; z0 = s_moved[k].z;
                plog("six: map variant: object %d from %d,%d to %d,%d turn %u\n", i, x0, z0, x, z, mem_read16(o + 18));
            }
        const int d = ground(x, z) - ground(x0, z0, s_h0);
        if (d) { mem_write16(o + 10, (u16)((s16)mem_read16(o + 10) + d)); lifted++; }
    }
    plog("six: map variant: %d objects to the new ground\n", lifted);
}
// GAME 800E3214: the house (s4) and the flag pole (s6) the game found for base s3
void six_house(CPU* c) {
    const int k = c->r[19] < 8 ? s_home_of[c->r[19]] : -1;
    if (k >= 0) { c->r[20] = object(s_own_objects + k * 2); c->r[22] = object(s_own_objects + k * 2 + 1); }
    else if (const MapVariant* v = variant(); v && c->r[19] < v->own && c->r[19] < 4) {   // the ones laid out for it
        const s16* p = v->idx[c->r[19]];
        if (p[0] >= 0 && p[0] < s_own_objects && p[1] >= 0 && p[1] < s_own_objects) { c->r[20] = object(p[0]); c->r[22] = object(p[1]); }
    }
}

// GAME 800E2F58: the map's base list (s5) is replaced by a copy with a base for every team
void six_bases(CPU* c) {
    const u32 a = c->r[21];
    const u32 n = mem_read32(a);
    s16 p[8][4] = {};
    for (u32 i = 0; i < n && i < 8; i++)
        for (int k = 0; k < 4; k++) p[i][k] = (s16)mem_read16(a + 4 + i * 8 + k * 2);
    Home h[HOMES];
    int houses = 0;
    const int known = homes(p[0][0], p[0][1], h, &houses);
    if (const MapVariant* v = variant())   // the map's own bases where the variant has them (their pads moved with the level)
        for (u32 i = 0; i < n && i < v->own && i < 6; i++) { p[i][0] = v->base[i][0]; p[i][1] = v->base[i][1]; }
    // a map without a row: the map's own bases in their order around the middle; an added base goes between two that
    // are next to each other (not two across the map: between those is the middle, the ball's spot in BOMB-BALL)
    u32 ring[8] = {};
    if (n && n <= 8) {
        int cx = 0, cz = 0;
        for (u32 i = 0; i < n; i++) cx += p[i][0], cz += p[i][1];
        cx /= (int)n; cz /= (int)n;
        int angle[8];
        for (u32 i = 0; i < n; i++) {   // an integer pseudo-angle (0..4096), the same on every machine
            const int dx = p[i][0] - cx, dz = p[i][1] - cz, s = (dx < 0 ? -dx : dx) + (dz < 0 ? -dz : dz);
            const int t = s ? dx * 1024 / s : 0;
            angle[i] = dz >= 0 ? 1024 - t : 3072 + t;
            ring[i] = i;
        }
        for (u32 i = 1; i < n; i++)
            for (u32 k = i; k > 0 && angle[ring[k]] < angle[ring[k - 1]]; k--) { const u32 v = ring[k]; ring[k] = ring[k - 1]; ring[k - 1] = v; }
    }
    for (u32 i = n; n && i < (u32)teams(); i++) {
        int x = 0, y = 0;
        if ((int)(i - n) < known) { x = h[i - n].x; y = h[i - n].z; }
        else {   // between two of the map's own: every other pair around the ring, so that the added ones face each other
            const u32 k = n >= 4 ? (i - n) * 2 % n : (i - n) % n, q = ring[k], r = ring[(k + 1) % n];
            x = (((p[q][0] + p[r][0]) / 2 + 512) & ~511) - 256; y = (((p[q][1] + p[r][1]) / 2 + 512) & ~511) - 256;
        }
        p[i][0] = (s16)x; p[i][1] = (s16)y; p[i][2] = p[i][3] = 512;
    }
    const u32 t = n > (u32)teams() ? n : (u32)teams();
    for (int k = 0; k < s_houses && n + k < 8; k++) s_home_of[n + k] = k;
    if (const char* w = getenv("TB_SIX_SWAP")) {
        const u32 f = (u32)atoi(w);
        for (u32 q = 0; q < 2 && n + q < t && f + q < n; q++) {
            for (int k = 0; k < 4; k++) { const s16 v = p[f + q][k]; p[f + q][k] = p[n + q][k]; p[n + q][k] = v; }
            s_home_of[f + q] = s_home_of[n + q]; s_home_of[n + q] = -1;
        }
    }
    for (int i = 0; i < 8; i++)   // taken: the game gives a base the nearest free house
        if (s_home_of[i] >= 0)
            for (int k = 0; k < 2; k++) mem_write32(object(s_own_objects + s_home_of[i] * 2 + k) + 188, BASE + (u32)i * BASE_SIZE);
    mem_write32(BASES, t);
    for (u32 i = 0; i < t && i < 8; i++) {
        for (int k = 0; k < 4; k++) mem_write16(BASES + 4 + i * 8 + k * 2, (u16)p[i][k]);
        plog("six: base %u at %d,%d%s\n", i, p[i][0], p[i][1], i < n ? "" : " (added)");
        if (i >= n) { base_flat(p[i]); base_pad(i - n, p[0], p[i]); }
    }
    c->r[21] = BASES;
    colours();
}

// GAME 800E2034: the level's crate drop zones (u16 count, then for each u32 n and n ground cells, u16, in pairs). On a
// map with zones for each of its own bases the added bases get one too, at the end of a copy of the list.
u32 six_zones(u32 list) {
    s_zones = 0;
    const u32 bases = base_list(0), own = mem_read16(list), n = mem_read32(bases);
    if (const MapVariant* v = variant(); v && v->zones && own && own <= MAX_ZONES) {   // the variant's zones, all of them
        const int count = v->zones[0];
        int like = 0, side = 0, houses = 0;
        Home h[HOMES];
        homes((s16)mem_read16(bases + 4), (s16)mem_read16(bases + 6), h, &houses, &like, &side);
        u32 to = ZONES + 4;
        bool fits = count >= 1 && count <= MAX_ZONES && like >= 0 && like < (int)own;
        for (int z = 0, at = 1; fits && z < count; z++) {
            const int cells = v->zones[at];
            fits = cells >= 1 && to + 4 + (u32)((cells + 1) & ~1) * 2 <= ZONES + ZONES_SIZE;
            if (!fits) break;
            mem_write32(to, (u32)cells);
            to += 4;
            for (int q = 0; q < cells; q++, to += 2) mem_write16(to, (u16)v->zones[at + 1 + q]);
            if (cells & 1) { mem_write16(to, 0); to += 2; }
            at += 1 + cells;
        }
        if (fits) {
            mem_write32(ZONES, mem_read32(list));
            mem_write16(ZONES, (u16)count);
            s_zones = count - (int)own; s_own_zones = (int)own; s_like = like;   // six_crates: rows for all of them
            plog("six: map variant: %d crate drop zones (the level has %u)\n", count, own);
            return ZONES;
        }
        plog("six: map variant: the zones do not fit, the level's stay\n");
    }
    if (!n || n > 4 || own >= MAX_ZONES) return list;
    u32 len = 4;
    for (u32 k = 0; k < own; k++) {
        const u32 cells = mem_read32(list + len);
        if (cells > ZONES_SIZE / 2) return list;
        len += 4 + ((cells + 1) & ~1u) * 2;
    }
    Home h[HOMES];
    int houses = 0, like = 0, side = 0;
    int k = homes((s16)mem_read16(bases + 4), (s16)mem_read16(bases + 6), h, &houses, &like, &side);
    if (k > teams() - (int)n) k = teams() - (int)n;
    const u32 cells = (u32)(side * side);
    if (k <= 0 || side < 1 || side > 16 || like < 0 || like >= (int)own) return list;
    u32 add = 0, to = ZONES + len;
    for (int i = 0; i < k; i++) {
        if (!h[i].zone[0] && !h[i].zone[1]) continue;
        if (own + add >= MAX_ZONES || to + 4 + ((cells + 1) & ~1u) * 2 > ZONES + ZONES_SIZE) break;
        const int x = ((h[i].zone[0] + 16384) >> 8) - side / 2, z = ((h[i].zone[1] + 16384) >> 8) - side / 2;
        if (x < 0 || z < 0 || x + side > 128 || z + side > 128) continue;
        mem_write32(to, cells);
        to += 4;
        for (u32 q = 0; q < cells; q++, to += 2) mem_write16(to, (u16)((z + (int)q / side) << 7 | (x + (int)q % side)));
        if (cells & 1) { mem_write16(to, 0); to += 2; }
        add++;
        plog("six: added drop zone at %d,%d (%d x %d cells, as zone %d)\n", h[i].zone[0], h[i].zone[1], side, side, like);
    }
    if (!add) return list;
    for (u32 b = 0; b < len; b += 4) mem_write32(ZONES + b, mem_read32(list + b));
    mem_write16(ZONES, (u16)(own + add));
    s_zones = (int)add; s_own_zones = (int)own; s_like = like;
    return ZONES;
}
// ENG 8006E050: the battle type's crate settings (a0 rows from row a1 of the table a2, a row for each of the level's
// drop zones): the added zones get those of zone s_like
void six_crates(CPU* c) {
    if (!s_zones) return;
    const u32 own = (u32)s_own_zones, from = c->r[6] + c->r[5] * CRATES_ROW;
    if (c->r[4] != own) { plog("six: %u crate rows for %u drop zones\n", c->r[4], own); return; }
    for (u32 k = 0; k < own + (u32)s_zones; k++)
        for (u32 b = 0; b < CRATES_ROW; b += 4)
            mem_write32(CRATES + k * CRATES_ROW + b, mem_read32(from + (k < own ? k : (u32)s_like) * CRATES_ROW + b));
    c->r[4] = own + (u32)s_zones; c->r[5] = 0; c->r[6] = CRATES;
}

// ENG 8006E230: the teams' first units
void six_before_spawn(CPU*) { mem_write16(CFG + 4, (u16)teams()); colours(); }

// after the call at ENG 8006E274: the level's table of first units (s1; row s0 = one team count) is replaced by one
// row with a slot for every team; teams the level has no slot for take the slots of the others in turn
void six_spawn(CPU* c) {
    const u32 a = c->r[17], row = c->r[16];
    const u32 rows = mem_read32(a), n2 = mem_read32(a + 4);
    const u32 re = a + 8 + row * 8, sl = a + 8 + rows * 8, rec = sl + n2 * 8;
    const u32 have = mem_read32(re), idx = mem_read32(re + 4);
    const u32 t = teams();
    mem_write32(SPAWN, 1); mem_write32(SPAWN + 4, t);
    mem_write32(SPAWN + 8, t); mem_write32(SPAWN + 12, 0);
    const u32 nsl = SPAWN + 16, nrec = nsl + t * 8;
    u32 first = 0;
    for (u32 i = 0; i < t; i++) {
        const u32 s = sl + (idx + (have ? i % have : 0)) * 8, cnt = mem_read32(s), f = mem_read32(s + 4);
        mem_write32(nsl + i * 8, cnt); mem_write32(nsl + i * 8 + 4, first);
        for (u32 k = 0; k < cnt; k++)
            for (u32 b = 0; b < 16; b += 4) mem_write32(nrec + (first + k) * 16 + b, mem_read32(rec + (f + k) * 16 + b));
        first += cnt;
    }
    c->r[17] = SPAWN; c->r[16] = 0;
}

// ENG 8006EC10: the teams keep their order (the game's shuffle table knows four)
void six_perm(CPU* c) { c->r[21] = 0; }

// Online, every battle (2 to 6 players, every battle type): the teams get the bases in an order drawn for that battle.
// ENG 8006EB4C gives team i base s5[i] (a byte each) when s5 is set and base i when not; the game itself sets s5 only
// for a Death Match and battle type 3, from a table of 2 or 24 orders. The loop gives each base its team (team +216,
// base +324), the colour of the base's pad (800A55BC), house and flag pole (base +312, +316); the first units, the
// cameras and the crate drop zones go by the team's base from there on. Any of the bases can be drawn: in a battle of
// two on a map with four, any two of the four; with g_six also the ones six_bases added.
// The seed is the lockstep frame, the same on every machine at this point of the game and a new one for every battle;
// the order comes from an integer hash and a Fisher-Yates shuffle of its own (a library's shuffle is not the same on
// Windows, Linux and the Mac). Offline nothing here runs: the recompiled code calls it only while netplay_active().
// Test harness, hidden runs only (TB_HIDDEN): TB_BASES=<number> draws with that seed instead, TB_BASES=2,0,1 gives
// team 1 base 2, team 2 base 0, team 3 base 1 (a different base for every team, else it is drawn as usual).
namespace {
const u32 BASE_COUNT = ra(0x8011669Cu), TEAM_COUNT = ra(0x800BDFBCu);
const u32 ORDER = 0x8000A1F0u;     // 8 bytes: team -> base, s5 of the loop
const u32 NO_HOUSE = 0x8000A100u;  // what the loop colours for a base without a house or a flag pole (+70, +72)
u32 s_no_house;                    // the bases that got NO_HOUSE (bit a base), for bases_online_end

u32 mix(u32 x) {   // an integer hash (lowbias32): the same on every machine and compiler
    x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
    return x;
}

// TB_BASES (test harness): an order of the bases for the teams (true), or its number as the seed
bool forced(u32 bases, u32 teams, u8* order, u32* seed) {
    static const char* const e = hidden_run() ? getenv("TB_BASES") : nullptr;
    if (!e || !*e) return false;
    if (!strchr(e, ',')) { *seed = (u32)strtoul(e, nullptr, 10); return false; }
    u8 o[8];   // order is only written when the whole list is good: the draw below needs it untouched
    u32 n = 0, used = 0;
    for (const char* s = e; *s && n < 8; n++) {
        char* end;
        const unsigned long b = strtoul(s, &end, 10);
        if (end == s || b >= bases || ((used >> b) & 1)) { n = 0; break; }
        used |= 1u << b;
        o[n] = (u8)b;
        s = *end == ',' ? end + 1 : end;
        if (*end && *end != ',') { n = 0; break; }
    }
    if (n == teams) {
        for (u32 b = 0; b < bases; b++) if (!((used >> b) & 1)) o[n++] = (u8)b;   // the rest, unused
        for (u32 i = 0; i < n; i++) order[i] = o[i];
        return true;
    }
    plog("bases: TB_BASES=%s is no order of %u bases for %u teams: drawn as usual\n", e, bases, teams);
    return false;
}
} // namespace

// ENG 8006EC18, before the loop over the teams (v1 = their count)
void bases_online(CPU* c) {
    const u32 bases = mem_read32(BASE_COUNT), teams = mem_read32(TEAM_COUNT);
    s_no_house = 0;
    if (bases < 2 || bases > 8 || teams < 1 || teams > bases) {
        plog("bases: %u teams, %u bases: the game's own order\n", teams, bases);
        return;
    }
    u8 order[8];
    for (u32 i = 0; i < 8; i++) order[i] = (u8)i;
    u32 seed = mix(netplay_frame() * 0x9E3779B1u + 0x7F4A7C15u);
    const bool fixed = forced(bases, teams, order, &seed);
    if (!fixed) {
        u32 s = seed;
        for (u32 i = bases - 1; i > 0; i--) {   // Fisher-Yates
            s = mix(s + 0x9E3779B9u);
            const u32 j = s % (i + 1);
            const u8 t = order[i]; order[i] = order[j]; order[j] = t;
        }
    }
    for (u32 i = 0; i < 8; i++) mem_write8(ORDER + i, order[i]);
    c->r[21] = ORDER;
    char s[160];
    int n = 0;
    for (u32 i = 0; i < teams && n < 120; i++) {
        const u32 b = BASE + order[i] * BASE_SIZE;
        n += snprintf(s + n, sizeof s - n, " %u:%u@%d,%d", i + 1, order[i], (s16)mem_read16(b + 184), (s16)mem_read16(b + 186));
        for (u32 k = 312; k <= 316; k += 4)
            if (!mem_read32(b + k)) { mem_write32(b + k, NO_HOUSE); s_no_house |= 1u << order[i]; }
    }
    plog("bases: frame %u, %s %08X, %u of %u bases, team:base@x,z%s%s\n", netplay_frame(), fixed ? "TB_BASES" : "seed", seed,
         teams, bases, s, s_no_house ? " (some without a house)" : "");
}

// ENG 8006ED48, after the loop: a base without a house or a flag pole has none again
void bases_online_end(CPU*) {
    for (u32 i = 0; i < 8; i++)
        if ((s_no_house >> i) & 1)
            for (u32 k = 312; k <= 316; k += 4)
                if (mem_read32(BASE + i * BASE_SIZE + k) == NO_HOUSE) mem_write32(BASE + i * BASE_SIZE + k, 0);
    s_no_house = 0;
}

// ENG 800A1FD4: the match's setup, before anything is built for it
void six_humans(CPU*) {
    if (mem_read16(CFG + 2) < 2) return;   // one player: as it is
    mem_write16(CFG, (u16)humans());
    mem_write16(CFG + 2, (u16)humans());
    mem_write16(CFG + 4, (u16)teams());
    mem_write32(CFG + 8, 0);               // one full-screen view each
    plog("six: %d players, %d teams\n", humans(), teams());
}

// ENG 800A2758: which pad a player reads
void six_pad_index(CPU*) {
    if (mem_read16(CFG + 2) < 2) return;
    for (int i = s_session ? 0 : 2; i < humans(); i++)   // a session: player n has pad slot n (both multitaps)
        mem_write32(HUMANS + i * HUMAN_SIZE + 12, (mem_read32(HUMANS + i * HUMAN_SIZE + 12) & 0xFFFFu) | (u32)(s_session ? i : PAD_OF[i]) << 16);
}

// SYS 80040A04, after the game read the pads: the pads of players 3 to 6. Without TB_SIX_AUTO they hold nothing;
// with it each walks its own way and presses its own buttons, the same in every run.
void six_pads() {
    static const char* e = getenv("TB_SIX_AUTO");
    static const bool log = getenv("TB_SIX_LOG") != nullptr;
    static u32 was[6];
    if (s_session || !s_match_at || g_dbg_frames > s_match_at + 10) return;   // a session has real pads
    const bool autop = e && (*e == '1' || *e == '2');
    const u32 n = (u32)(g_dbg_frames / 2);
    for (int i = e && *e == '2' ? 0 : 2; i < humans(); i++) {
        const u32 a = PADS + PAD_OF[i] * 16;
        u32 b = 0;
        if (autop) {
            static const u32 dir[8] = {0x10, 0x10 | 0x20, 0x20, 0x20 | 0x40, 0x40, 0x40 | 0x80, 0x80, 0x80 | 0x10};
            u32 h = (n / 45 + 1) * 2654435761u + (u32)i * 40503u * 2654435761u;
            h ^= h >> 15;
            if ((h & 7) != 7 || i & 1) b |= dir[(h >> 8) & 7];
            if ((n + i * 7) % 30 < 3) b |= 0x4000;          // cross
            if ((n + i * 11) % 50 < 2) b |= 0x2000;         // circle
            if ((n + i * 5) % 90 < 2) b |= 0x8000;          // square
            if (*e == '2') b = chase(i, n, b);
        }
        if (log && g_dbg_frames % 30 < 2)
            if (const u32 u = unit_of(i)) plog("six: player %d at %d,%d held %02X\n", i, ux(u), uy(u), b & 0xFF);
        mem_write32(a, b | (b & ~was[i]) << 16);   // held, and new presses
        was[i] = b;
        mem_write8(a + 14, b & 0x80 ? 0 : b & 0x20 ? 255 : 128);   // the stick follows the direction buttons
        mem_write8(a + 15, b & 0x10 ? 0 : b & 0x40 ? 255 : 128);
        mem_write8(PAD_STATUS + PAD_OF[i], 0x74);
        mem_write8(PAD_FLAGS + PAD_OF[i], mem_read8(PAD_FLAGS) & ~0xCu);
    }
}

// ENG 8007840C, 800A4228, 80078D0C: a kill row holds four victims; victims 5 and up are counted in KILLS
void six_kill(CPU* c) { if (c->r[16] >= 4) c->r[3] = KILLS + c->r[5] * 8 + (c->r[16] & 3) * 2; }
u32 six_kills(CPU* c) { return c->r[16] >= 4 ? mem_read16(KILLS + c->r[22] * 8 + (c->r[16] & 3) * 2) : mem_read16(c->r[17]); }
void six_kill_reset() { for (u32 i = 0; i < 64; i += 4) mem_write32(KILLS + i, 0); }

// ENG 80078600, the awards at the end of a battle, for five or six teams: the game's own has arrays of four in its
// frame. The same scores out of the kill rows (KILL_ROWS: 44 bytes a team, u16; +0 the kills of teams 1-4, victims 5
// and 6 in KILLS) and the same choice: three rounds, each gives the highest score above 5000 of all awards and teams to
// that team (its first free slot of three at +38) and takes that award from the others.
void six_awards(u32 n) {
    if (n < 2 || !mem_read16(CFG + 18)) return;
    if (n > 6) n = 6;
    auto f = [](u32 t, u32 at) { return (u32)mem_read16(KILL_ROWS + t * 44 + at); };
    auto kills = [&](u32 t, u32 v) { return v < 4 ? f(t, v * 2) : (u32)mem_read16(KILLS + t * 8 + (v & 3) * 2); };
    for (u32 t = 0; t < n; t++)
        for (u32 k = 0; k < 3; k++) mem_write16(KILL_ROWS + t * 44 + 38 + k * 2, 0xFFFF);
    u32 score[11][6] = {};   // u32: the game's sums wrap the same way, and are compared signed
    for (u32 t = 0; t < n; t++) {
        u32 all = 0, others = 0;
        for (u32 v = 0; v < n; v++) { all += kills(t, v); if (v != t) others += kills(t, v); }
        score[0][t] = 400 * f(t, 36) + 2000 * kills(t, t);
        score[1][t] = 30 * f(t, 28) + 8 * f(t, 14) - (u32)((s32)score[0][t] / 2);
        score[2][t] = 1800 * others - 6000 * f(t, 26);
        score[3][t] = 200 * f(t, 10) + 90 * f(t, 14);
        score[4][t] = f(t, 8) + 1000 * all + 600 * f(t, 26) + 800 * f(t, 32) + 800 * f(t, 34);
        score[5][t] = 3000 * f(t, 32);
        score[6][t] = 5000 + 1000 * f(t, 24) - 1000 * f(t, 22) - 2000 * others;
        score[7][t] = 500 * f(t, 22) - 500 * f(t, 24) + 1000 * others;
        score[8][t] = 700 * f(t, 16) + 2500 * f(t, 30);
        score[9][t] = 40 * f(t, 18);
        score[10][t] = 40 * f(t, 20);
    }
    for (int round = 0; round < 3; round++) {
        s32 best = 5000;
        int award = -1, team = -1;
        for (int a = 0; a < 11; a++)
            for (u32 t = 0; t < n; t++)
                if ((s32)score[a][t] > best) { best = (s32)score[a][t]; award = a; team = (int)t; }
        if (award < 0) continue;
        for (u32 t = 0; t < n; t++) score[award][t] = 0;
        for (u32 k = 0; k < 3; k++) {
            const u32 slot = KILL_ROWS + (u32)team * 44 + 38 + k * 2;
            if (mem_read16(slot) == 0xFFFF) { mem_write16(slot, (u16)award); break; }
        }
    }
}

// The options have room for four players. Rows 5 and 6 at the same offsets in the copy at OPTIONS6 do not overlap;
// this is what to add to the address of a row.
u32 six_options(u32 player) { return player - 4 < 2 ? OPTIONS6 - OPTIONS : 0; }
// SYS 800427C8, where the game sets its four up: standard buttons, no vibration, the cameras as it has them
void six_options_init() {
    for (u32 p = 4; p < 6; p++) {
        mem_write32(OPTIONS6 + 12 + p * 4, 0);
        mem_write32(OPTIONS6 + 28 + p * 4, 0);
        mem_write8(OPTIONS6 + 80 + p, 1);
        mem_write8(OPTIONS6 + 84 + p, 0);
    }
}
// SYS 80042CE8 without a player: the camera of all (the end of a battle)
void six_camera_all(u32 mode) { for (u32 p = 4; p < 6; p++) mem_write8(OPTIONS6 + 84 + p, (u8)mode); }
// GAME 800EE6E0, ENG 800A2658: the game stops the motors of pads 1 to 4
void six_motors_off() { for (u32 p = 4; p < 6; p++) { mem_write8(PADS + p * 16 + 12, 0); mem_write8(PADS + p * 16 + 13, 0); } }

// In every battle but Death Match a team left without a unit gets one again (ENG 800A457C): its place is kept. but: a
// team not to count (0: none).
u32 kept_places(u32 but) {
    if (mem_read16(CFG + 18) == 1) return 0;   // CFG +18: the battle type, 1 Death Match
    u32 k = 0;
    for (u32 i = 0; i < (u32)teams(); i++) {
        const u32 at = TEAMS + i * TEAM_SIZE;
        k += at != but && !mem_read32(at + 84);
    }
    return k;
}

// ENG 800779AC brings team a0 up to a1 units: at the start (BOMB-BALL: 3), after a goal, and one when it has none. The
// game does not look at the pool: with five or six teams the target is cut to the team's share of the places and to
// the places left (after the kept ones).
u32 six_fill(CPU* c) {
    const u32 team = c->r[4], want = c->r[5], have = mem_read32(team + 84), n = (u32)teams();
    const u32 used = mem_read32(UNITS + 4) + kept_places(team), left = used < UNIT_PLACES ? UNIT_PLACES - used : 0;
    u32 to = n ? UNIT_PLACES / n : want;
    if (to > want) to = want;
    if (to > have + left) to = have + left;
    if (to < want) plog("six: team %u gets %u units, not %u (units %u)\n", (team - TEAMS) / TEAM_SIZE, to, want, mem_read32(UNITS + 4));
    return to;
}
// ENG 80064B18: a unit that comes out of an object (a ghost's buddy, ...). Not when no place is left (then the game does
// what it does when there is no unit to make).
bool six_full() {
    static bool was_full = false;   // one log line when it gets full, not one for every call while it is
    const bool full = mem_read32(UNITS + 4) + kept_places(0) >= UNIT_PLACES;
    if (full && !was_full) plog("six: no unit out of an object, no place left (frame %u)\n", (unsigned)g_dbg_frames);
    was_full = full;
    return full;
}

// ENG 8006D0B8, the teams of a level: CAPTURE (CFG +18 = 2) adds the level's neutral groups (four) after the teams.
// With g_six they start at team 6 and the table of teams holds eight, so two of them: six_groups(n) is the number of
// groups the game sets up out of n, and six_dropped(g) skips the level's entries of the others (recomp.cpp patches).
const u32 SIX_GROUPS = 2;
static bool capture() { return mem_read16(CFG + 18) == 2; }
u32 six_groups(u32 n) { return capture() && n > SIX_GROUPS ? SIX_GROUPS : n; }
bool six_dropped(u32 group) { return capture() && group >= SIX_GROUPS; }
// GAME 800EA498, a unit in a zone: the zone's list of teams (+68) and its mask (+6) use the four-player numbers of
// the neutral teams (4 to 7). With g_six they are 6 and 7: the number the zone is checked with is the one they have
// with four players. The players' teams are turned away before (zone +84 = 6: team below the player count).
u32 six_zone_team(u32 t) { return capture() && t >= 6 && t < 8 ? t - 2 : t; }

// MNU 800CC0C0, BATTLE SELECT's list of maps is in (file 2): for each map from +4 a u16 count and a u16 first record,
// records of 4 bytes (most players, battle type, u16 level). Battle Hill's death match (map 0: 2, 1, level 1) is for
// two players; with g_six the menus know four, so it says four as the other maps' do, and so it does online with 3
// or 4 players (s_hill: six_hill_level adds the bases), and with 2 while the host has computer teams on (they may
// make 3 or 4 teams). Otherwise (offline, or a session of 2) it says two again,
// should the file in RAM still be the one a 3-6 player session changed.
void six_menu_maps() {
    const u32 a = mem_read32(ra(0x800CDBB4u)) & RAM_MASK, t = 0x80000000u | a;
    if (!a || a >= RAM_BYTES - 0x1000) return;
    const bool open = g_six || s_hill || (s_small && online_bots());   // online, 3 to 6 players, or computer teams
    const u32 n = mem_read16(t + 4), first = mem_read16(t + 6), from = open ? 2 : 4, to = open ? 4 : 2;
    for (u32 k = 0; k < n && k < 8; k++) {
        const u32 r = t + (first + k) * 4;
        if (r >= 0x80000000u + RAM_BYTES - 4 || mem_read8(r) != from || mem_read8(r + 1) != 1 || mem_read16(r + 2) != 1) continue;
        mem_write8(r, to);
        plog(open ? "six: Battle Hill is open for the session's players\n" : "six: Battle Hill is for two players again\n");
    }
}

// ENG 8006D3C8, before a placed unit (PLD block 6) gets its place: is a pool full, the list of units or the placed
// units' (NPC_UNITS, rec.h)? Each list: u32 places, u32 in use. Then the unit is left out, as the game does no check.
bool unit_pools_full() {
    const u32 lists[2] = {UNITS, UNITS + 0x18};
    for (u32 l : lists)
        if (mem_read32(l + 4) >= mem_read32(l)) {
            plog("level: a placed unit is left out, %s is full (%u places)\n", l == UNITS ? "the list of units" : "the placed units' pool", mem_read32(l));
            return true;
        }
    return false;
}

// ENG 800713C4, a buddy from a crate: is there room for one more in team t? (If not the game does what it does for a team
// of four.) With g_six there are places for 24 units (recomp.cpp moves them to SIX_UNITS): six teams of four. Every team
// keeps two places: one with a single buddy can always get another. With GHOSTS in a Death Match a team down to one
// buddy needs a second place for a moment: its ghost is made while that buddy still has its place (ENG 800605B8), and
// the buddy it comes back as while the ghost still has its own (ENG 80064D0C). So one more place stays free, but only
// while some other team has a single buddy: six full teams of four still fit.
bool six_room(u32 t) {
    u32 own = 0, places = mem_read32(UNITS + 4) + 1 + kept_places(TEAMS + t * TEAM_SIZE);
    bool single = false;
    for (u32 i = 0; i < (u32)teams(); i++) {
        const u32 at = TEAMS + i * TEAM_SIZE, n = mem_read32(at + 84) + (i == t);
        if (!n) continue;
        if (i == t) own = n;
        single |= i != t && n == 1;
        places += mem_read32(at + 16) ? 1 : n < 2 ? 2 - n : 0;
    }
    if (single && mem_read16(CFG + 18) == 1 && mem_read32(GHOSTS)) places++;   // CFG +18: the battle type, 1 Death Match
    return own <= 4 && places <= UNIT_PLACES;
}
// GAME 800E118C: a new unit. The game does not look whether there is a place left.
void six_unit() {
    if (mem_read32(UNITS + 4) >= UNIT_PLACES) plog("six: no place for another unit (frame %u)\n", (unsigned)g_dbg_frames);
}

// test harness, TB_SIX_BUDDIES=n: every n steps the next team's leader opens a crate with a buddy in it
const u32 s_buddies = [] { const char* e = getenv("TB_SIX_BUDDIES"); return e ? (u32)atoi(e) : 0u; }();
static void buddies(CPU* c) {
    static u32 was;
    const u32 now = mem_read32(ra(0x800BDF98u)), items = mem_read32(ra(0x800BC328u)), item = mem_read32(ra(0x800BC32Cu));   // steps
    if (now == was || now % s_buddies) return;
    was = now;
    const u32 t = now / s_buddies % (u32)teams(), team = TEAMS + t * TEAM_SIZE;
    const u32 who = mem_read32(team + 28);
    u32 k = 0;
    while (k < items && mem_read32(item + k * 24 + 4) != 3) k++;
    RecFn open = rec_lookup(ra(0x800704B4u));
    if (!who || !mem_read32(team + 84) || k == items || !open) return;
    const CPU keep = *c;
    c->r[4] = item + k * 24; c->r[5] = who | 0x80000000u; c->r[6] = (who | 0x80000000u) + 8;
    c->r[29] -= 64;
    open(c);
    *c = keep;
    char s[64];
    int n = 0;
    for (int i = 0; i < teams() && n < 50; i++) n += snprintf(s + n, sizeof s - n, " %u%s", mem_read32(TEAMS + i * TEAM_SIZE + 84), mem_read32(TEAMS + i * TEAM_SIZE + 16) ? "g" : "");
    plog("six: crate for team %u: units %u, teams%s\n", t, mem_read32(UNITS + 4), s);
}

// test harness, TB_SIX_KILL=n: every n steps a unit of the next team of the first three dies (and what else there is of it)
const u32 s_kill = [] { const char* e = getenv("TB_SIX_KILL"); return e ? (u32)atoi(e) : 0u; }();
static void kill() {
    static u32 was;
    const u32 now = mem_read32(ra(0x800BDF98u));
    if (now == was || now % s_kill) return;
    was = now;
    const u32 t = now / s_kill % 3u, team = TEAMS + t * TEAM_SIZE, n = mem_read32(team + 84);
    if (!n || mem_read32(team + 16)) return;
    const u32 u = mem_read32(team + 56 + now / s_kill / 3u % n * 4);
    if (!u) return;
    mem_write16(u + 178, mem_read16(u + 176));
    plog("six: a unit of team %u dies: units %u, its team %u, ghosts left %d\n", t, mem_read32(UNITS + 4), n, (s16)mem_read16(team + 42));
}

// GAME 800EE51C, the check of an objective (a0). A Death Match's counter only counts the level's own teams, so its end
// is decided here: not before one team is left; then the level's conditions are made to pass (sticky flag +20).
bool six_not_over(CPU* c) {
    const u32 a = c->r[4];
    if (s_buddies) buddies(c);
    if (s_kill) kill();
    if (mem_read16(CFG + 2) < 2 || mem_read32(a + 4) != 5 || (s16)mem_read16(a + 10) != -1) return false;
    int left = 0;
    u32 state = 0;
    for (int i = 0; i < teams(); i++) {
        const bool in = mem_read32(TEAMS + i * TEAM_SIZE + 84) != 0, lost = mem_read32(TEAMS + i * TEAM_SIZE + 16) != 0;
        state |= (u32)in << i | (u32)lost << (8 + i);
        left += in && !lost;
    }
    static u32 s_state = ~0u;
    if (state != s_state) {
        s_state = state;
        plog("six: teams in the battle %02X, lost %02X: %d left (frame %u)\n", state & 0xFF, state >> 8, left, (unsigned)g_dbg_frames);
    }
    if (left > 1) return true;
    for (u32 i = 0; i < mem_read16(a + 8) && i < 8; i++) mem_write32((mem_read32(a + 12 + i * 4) | 0x80000000u) + 20, 1);
    return false;
}

// online_view.cpp, at every step of a match. true: a match of several players without a session (test harness)
bool six_match_step() {
    s_match_at = g_dbg_frames + 1;
    return !s_session && mem_read16(CFG) >= 2;
}
u32 six_view() {
    static const char* e = getenv("TB_SIX_VIEW");
    if (!e || !*e) return 0;
    if (*e == 'c') return (u32)(g_dbg_frames / 60) % (u32)humans();
    return (u32)atoi(e);
}
