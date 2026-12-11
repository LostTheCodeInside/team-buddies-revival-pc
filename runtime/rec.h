// rec.h - interface between the recompiled game code and the native runtime.
#pragma once
#include <cstdint>
#include <cstring>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

struct CPU {
    u32 r[32];
    u32 hi, lo;
    u32 pc;        // interpreter / diagnostics only
    u32 cop0[32];  // 12 = SR, 13 = CAUSE, 14 = EPC
    u32 escape;    // pending non-local return target (see recomp: "escapes"), 0 = none
};

extern CPU g_cpu;

// ------------------------------------------------------------------ timing
// g_cycles counts executed guest instructions; the scheduler converts to CPU cycles.
extern u64 g_cycles;
extern u64 g_next_event;
void rt_events(CPU* c);

#define CYCLES(n) (g_cycles += (n))
#define SAFEPOINT() do { if (g_cycles >= g_next_event) rt_events(c); } while (0)

// ------------------------------------------------------------------ memory
// Main RAM: 16 MB, eight times the PlayStation's 2 MB, for custom levels (maps/*.tbmap) bigger than the game's own.
// The game finds its size at start (bios.cpp: the SN startup's RAM size word) and gives what is above its 2 MB to its
// heap. 16 MB is the most the console's DMA can reach: its addresses, and the GPU's linked lists, are 24 bits.
constexpr u32 RAM_BYTES = 0x01000000, RAM_MASK = RAM_BYTES - 1;
// The top 1 MB is the port's: the game is told its RAM ends below it (bios.cpp), so its heap and stack never reach it.
constexpr u32 PORT_RAM = 0x80000000u + RAM_BYTES - 0x100000;
// The units placed by a level (PLD block 6: farmers, legionnaires, yetis, mechs ...) live in a pool of 9 places
// (GAME 800E0F5C); custom levels may place more: 24 places of 904 bytes at PORT_RAM (recomp.cpp patches, all builds).
const u32 NPC_UNITS = PORT_RAM, NPC_PLACES = 24;
// BATTLE SELECT's map table with the custom levels' own battles (cdrom.cpp maps_table): 16 KB after the units
const u32 MAPS_TABLE = PORT_RAM + 0x10000, MAPS_TABLE_BYTES = 0x4000;
// LEVELS.BIN (every map's settings, the crate zones' among them) with a custom level's own crate zone rows (cdrom.cpp
// zones_levels): 64 KB after the map table
const u32 LEVELS_COPY = PORT_RAM + 0x20000, LEVELS_COPY_BYTES = 0x10000;
void zones_levels(CPU* c);   // USA ENG 8006DDC8 (a0 the map's record, a1 LEVELS.BIN): a custom level's own crate zones
bool unit_pools_full();   // ENG 8006D3C8: no place for one more placed unit (it is left out, as when a pool is full)
extern u8* g_ram;
extern u8 g_scratch[1024]; // data cache used as scratchpad

u8 io_read8(u32 a);
u16 io_read16(u32 a);
u32 io_read32(u32 a);
void io_write8(u32 a, u8 v);
void io_write16(u32 a, u16 v);
void io_write32(u32 a, u32 v);

static inline u8 mem_read8(u32 a) {
    u32 p = a & 0x1FFFFFFF;
    if (p < RAM_BYTES) return g_ram[p & RAM_MASK];
    if ((p & 0xFFFFFC00) == 0x1F800000) return g_scratch[p & 0x3FF];
    return io_read8(a);
}
static inline u16 mem_read16(u32 a) {
    u32 p = a & 0x1FFFFFFF;
    u16 v;
    if (p < RAM_BYTES) { memcpy(&v, g_ram + (p & (RAM_MASK & ~1u)), 2); return v; }
    if ((p & 0xFFFFFC00) == 0x1F800000) { memcpy(&v, g_scratch + (p & 0x3FE), 2); return v; }
    return io_read16(a);
}
static inline u32 mem_read32(u32 a) {
    u32 p = a & 0x1FFFFFFF;
    u32 v;
    if (p < RAM_BYTES) { memcpy(&v, g_ram + (p & (RAM_MASK & ~3u)), 4); return v; }
    if ((p & 0xFFFFFC00) == 0x1F800000) { memcpy(&v, g_scratch + (p & 0x3FC), 4); return v; }
    return io_read32(a);
}
// debugging aid: writes to [g_watch_lo, g_watch_lo + g_watch_len) are reported (TB_WATCH)
extern u32 g_watch_lo, g_watch_len;
void watch_hit(u32 a, u32 v, int size);

static inline void mem_write8(u32 a, u8 v) {
    u32 p = a & 0x1FFFFFFF;
    if (p < RAM_BYTES) {
        if ((p & RAM_MASK) - g_watch_lo < g_watch_len) watch_hit(a, v, 1);
        g_ram[p & RAM_MASK] = v;
        return;
    }
    if ((p & 0xFFFFFC00) == 0x1F800000) { g_scratch[p & 0x3FF] = v; return; }
    io_write8(a, v);
}
static inline void mem_write16(u32 a, u16 v) {
    u32 p = a & 0x1FFFFFFF;
    if (p < RAM_BYTES) {
        if ((p & (RAM_MASK & ~1u)) - g_watch_lo < g_watch_len) watch_hit(a, v, 2);
        memcpy(g_ram + (p & (RAM_MASK & ~1u)), &v, 2);
        return;
    }
    if ((p & 0xFFFFFC00) == 0x1F800000) { memcpy(g_scratch + (p & 0x3FE), &v, 2); return; }
    io_write16(a, v);
}
static inline void mem_write32(u32 a, u32 v) {
    u32 p = a & 0x1FFFFFFF;
    if (p < RAM_BYTES) {
        if ((p & (RAM_MASK & ~3u)) - g_watch_lo < g_watch_len) watch_hit(a, v, 4);
        memcpy(g_ram + (p & (RAM_MASK & ~3u)), &v, 4);
        return;
    }
    if ((p & 0xFFFFFC00) == 0x1F800000) { memcpy(g_scratch + (p & 0x3FC), &v, 4); return; }
    io_write32(a, v);
}

// ------------------------------------------------------------------ instruction helpers
static inline void op_mult(CPU* c, u32 a, u32 b) {
    s64 r = (s64)(s32)a * (s64)(s32)b;
    c->lo = (u32)r;
    c->hi = (u32)((u64)r >> 32);
}
static inline void op_multu(CPU* c, u32 a, u32 b) {
    u64 r = (u64)a * b;
    c->lo = (u32)r;
    c->hi = (u32)(r >> 32);
}
static inline void op_div(CPU* c, u32 a, u32 b) {
    s32 n = (s32)a, d = (s32)b;
    if (d == 0) { c->hi = a; c->lo = n >= 0 ? 0xFFFFFFFFu : 1u; }
    else if (a == 0x80000000u && d == -1) { c->lo = 0x80000000u; c->hi = 0; }
    else { c->lo = (u32)(n / d); c->hi = (u32)(n % d); }
}
static inline void op_divu(CPU* c, u32 a, u32 b) {
    if (b == 0) { c->lo = 0xFFFFFFFFu; c->hi = a; }
    else { c->lo = a / b; c->hi = a % b; }
}
static inline u32 op_lwl(u32 r, u32 a) {
    u32 w = mem_read32(a & ~3u);
    switch (a & 3) {
    case 0: return (r & 0x00FFFFFF) | (w << 24);
    case 1: return (r & 0x0000FFFF) | (w << 16);
    case 2: return (r & 0x000000FF) | (w << 8);
    default: return w;
    }
}
static inline u32 op_lwr(u32 r, u32 a) {
    u32 w = mem_read32(a & ~3u);
    switch (a & 3) {
    case 0: return w;
    case 1: return (r & 0xFF000000) | (w >> 8);
    case 2: return (r & 0xFFFF0000) | (w >> 16);
    default: return (r & 0xFFFFFF00) | (w >> 24);
    }
}
static inline void op_swl(u32 a, u32 r) {
    u32 al = a & ~3u, m = mem_read32(al);
    switch (a & 3) {
    case 0: m = (m & 0xFFFFFF00) | (r >> 24); break;
    case 1: m = (m & 0xFFFF0000) | (r >> 16); break;
    case 2: m = (m & 0xFF000000) | (r >> 8); break;
    default: m = r; break;
    }
    mem_write32(al, m);
}
static inline void op_swr(u32 a, u32 r) {
    u32 al = a & ~3u, m = mem_read32(al);
    switch (a & 3) {
    case 0: m = r; break;
    case 1: m = (m & 0x000000FF) | (r << 8); break;
    case 2: m = (m & 0x0000FFFF) | (r << 16); break;
    default: m = (m & 0x00FFFFFF) | (r << 24); break;
    }
    mem_write32(al, m);
}

// ------------------------------------------------------------------ coprocessors
u32 cop0_read(CPU* c, u32 reg);
void cop0_write(CPU* c, u32 reg, u32 v);
void cop0_rfe(CPU* c);

u32 gte_read_data(u32 reg);
void gte_write_data(u32 reg, u32 v);
u32 gte_read_ctrl(u32 reg);
void gte_write_ctrl(u32 reg, u32 v);
void gte_command(u32 op);
void rt_hook_frustum_planes(CPU* c); // after ENG 800AAA14 (the recompiler's return hooks): widescreen side planes

// more than four players (six.cpp); called from the recompiler's patches (recomp.cpp: k_patches), only with g_six on
extern bool g_six;
void six_session(int players);
bool six_hill_level();   // Battle Hill online with 3 or 4 teams (s_small): the added bases' hooks run with these too
bool six_hill();
void six_more_land(CPU* c);
void six_objects(CPU* c);
void six_record(CPU* c);
void six_records_end(CPU* c);
void six_ground();
void six_house(CPU* c);
void six_bases(CPU* c);
u32 six_zones(u32 list);
void six_crates(CPU* c);
void six_before_spawn(CPU* c);
void six_spawn(CPU* c);
void six_perm(CPU* c);
void six_humans(CPU* c);
void six_pad_index(CPU* c);
void six_pads();
void six_kill(CPU* c);
u32 six_kills(CPU* c);
void six_kill_reset();
void six_awards(u32 n);
u32 six_options(u32 player);
void six_options_init();
void six_camera_all(u32 mode);
void six_motors_off();
bool six_room(u32 team);
// with g_six the units live at SIX_UNITS, SIX_UNIT_PLACES of them, 932 bytes each (six.cpp; recomp.cpp patches)
const u32 SIX_UNITS = 0x80004000u, SIX_UNIT_PLACES = 24;
u32 six_fill(CPU* c);
bool six_full();
u32 six_groups(u32 n);
bool six_dropped(u32 group);
u32 six_zone_team(u32 t);
void six_menu_maps();
void six_unit();
bool six_not_over(CPU* c);
// hud_source.cpp: the battle HUD's routines, hooked at entry (a0) and just before they return (recomp/region_*.inc),
// and the text a number of it was formatted into
enum { HUD_SRC_NONE, HUD_SRC_ICON, HUD_SRC_PODS, HUD_SRC_STATS, HUD_SRC_STATS_ICON, HUD_SRC_TIMER };
void hud_src_enter(int src, u32 a0);
void hud_src_leave(int src);
void hud_src_text(u32 str);
bool six_match_step();
u32 six_view();
// online, every battle: the teams' bases in a drawn order (six.cpp); called from the recompiler's patches only while
// netplay_active()
bool netplay_active();
u32 netplay_frame();
// Four Fords, a 47th map in BATTLE SELECT (cdrom.cpp: built at start from the disc); called from the recompiler's
// patches (recomp.cpp: k_patches), the ones that change something only with g_extra on. extra_on: it is the map
// picked; extra_level_hash: the built level's hash (0: none)
extern bool g_extra;
bool extra_on();
u32 extra_index();   // 0: none, 1: Four Fords, 2: the 48th map
bool pack_on();      // a custom level (maps/*.tbmap) is picked
u64 extra_level_hash();
u64 cd_dat_hash();  // BUDDIES.DAT's index and level entries as on the disc (an edited image differs)
u32 extra_file(u32 file);
u32 extra_rec(u32 file);   // the map whose battle records BATTLE SELECT reads for file (a custom level's own, in MAPS_TABLE)
void maps_table();         // MNU 800CC0E4: the map table loaded; the copy with the custom levels' battles
void cd_dat_load(u32 n);   // SYS 8003C508: BUDDIES.DAT entry n is loaded (a custom level's loading picture)
u32 extra_type(u32 file, u32 type);
u32 extra_last(u32 type);
u32 extra_last_menu();
void extra_pick(CPU* c);
void extra_off();
void extra_label(CPU* c);
void bases_online(CPU* c);
void bases_online_end(CPU* c);
// the European disc's language screen (LNG), from the recompiler's entry hook: the language to take without showing
// it (its screen's order: 0 English, 1 Italian, 2 Spanish), -1 = show it (platform_common.cpp)
int rt_language();
// online TEAM SELECT (online_menu.cpp), from the recompiler's entry hooks: the stars, and what makes way for six panels
bool online_no_stars();
bool online_ts_hide(u32 ra);
// online, the radar without the other players' units (online_view.cpp), from the recompiler's hooks
void online_radar_mark(u32 ra, u32 pos);
void online_radar_mark_end();

// ------------------------------------------------------------------ control flow
void rt_call(CPU* c, u32 addr);                 // indirect / cross-overlay call
void rt_jump(CPU* c, u32 target, u32 ra_entry); // indirect jump that left the function
void rt_bios(CPU* c, u32 vector);               // A0/B0/C0 kernel call (function number in t1)
void rt_syscall(CPU* c, u32 pc);
void rt_break(CPU* c, u32 pc);
void rt_invalid(CPU* c, u32 pc);

// ------------------------------------------------------------------ tables emitted by recomp
typedef void (*RecFn)(CPU*);
struct RecFunc {
    u32 addr;
    int img;
    RecFn fn;
    u32 sig0, sig1;
};
struct RecCheck { u32 a, w; };
struct RecImage {
    const char* name;
    u32 base, end;
    int nchk;
    RecCheck chk[8];
};
extern const RecFunc g_rec_funcs[];
extern const int g_rec_func_count;
extern const RecImage g_rec_images[];

// The game this build was recompiled from (g_rec_images[0] is the boot executable): its file on the disc
// ("SLUS_008.69"), its code ("SLUS-00869": the save folder) and its region ("USA", "Europe", or "").
const char* game_exe();
const char* game_code();
const char* game_region();
extern const int g_rec_image_count;
