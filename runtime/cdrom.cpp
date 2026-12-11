// cdrom.cpp - CD-ROM controller reading straight from the user's CUE/BIN image,
// including XA-ADPCM streaming audio and CD-DA playback.
#include "rec.h"
#include "region.h"
#include "psx.h"
#include "level_gen.h"
#include "tbmap.h"
#include "texpack.h"
#include "files.h"
#include "mp3.h"
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <mutex>
#include <stdexcept>
#ifndef _WIN32
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif

// ---------------------------------------------------------------- disc image
struct TrackFile { FILE* f; u32 start_lba; u32 sectors; };
struct Track { int num; bool audio; u32 start; u32 length; }; // start = LBA of INDEX 01
static std::vector<TrackFile> s_files;
static std::vector<Track> s_tracks;
static u32 s_disc_sectors;

static u32 msf_to_lba(int m, int s, int f) { return (u32)((m * 60 + s) * 75 + f); }

static void cd_extra_level();
static void cd_packs();
static void cd_dat_levels();

bool cd_open(const std::string& cue_path) {
    std::string path = cue_path;
    std::string dir;
    size_t sl = path.find_last_of("/\\");
    if (sl != std::string::npos) dir = path.substr(0, sl + 1);
    std::ifstream cue(path);
    if (!cue) return false;
    std::string line;
    u32 lba = 0;
    int cur_track = 0;
    bool cur_audio = false;
    u32 file_start = 0;
    while (std::getline(cue, line)) {
        size_t p;
        if ((p = line.find("FILE \"")) != std::string::npos) {
            size_t q = line.find('"', p + 6);
            std::string name = line.substr(p + 6, q - p - 6);
            FILE* f = fopen((dir + name).c_str(), "rb");
            if (!f) { plog("cd: cannot open %s\n", (dir + name).c_str()); return false; }
            _fseeki64(f, 0, SEEK_END);
            u32 n = (u32)(_ftelli64(f) / 2352);
            file_start = lba;
            s_files.push_back({f, lba, n});
            lba += n;
        } else if ((p = line.find("TRACK ")) != std::string::npos) {
            cur_track = atoi(line.c_str() + p + 6);
            cur_audio = line.find("AUDIO") != std::string::npos;
        } else if ((p = line.find("INDEX 01 ")) != std::string::npos) {
            int m, s, f;
            if (sscanf(line.c_str() + p + 9, "%d:%d:%d", &m, &s, &f) == 3)
                s_tracks.push_back({cur_track, cur_audio, file_start + msf_to_lba(m, s, f), 0});
        }
    }
    s_disc_sectors = lba;
    for (size_t i = 0; i < s_tracks.size(); i++)
        s_tracks[i].length = (i + 1 < s_tracks.size() ? s_tracks[i + 1].start : s_disc_sectors) - s_tracks[i].start;
    plog("cd: %zu tracks, %u sectors\n", s_tracks.size(), s_disc_sectors);
    if (!s_files.empty()) cd_extra_level();
    if (!s_files.empty()) cd_packs();
    if (!s_files.empty()) cd_dat_levels();
    return !s_files.empty();
}

// Four Fords: BATTLE SELECT's 47th map (file 46, after the game's 46), DEATH MATCH only. Built at start from the
// disc's own art (level_gen.cpp: BUDDIES.DAT entry 219, Quarrelsome Quarry's level, and the models of entry 251) to
// fourfords.inc's design; g_extra only when it is built, else the list keeps the game's 46 maps. The map is Quarry's
// death match for everything but its level data: the game is told file 6 (level id 8, Quarry's tables), and entry 219
// is read from the built level while the 47th map is the one picked. The level fits Quarry's size word in the index
// (the game reads that many bytes; the rest is zeros). Its MAP name is drawn from the letters of the game's own
// labels into VRAM the menu leaves free, (832,400) and the CLUT at (832,448). The recompiled menu calls the extra_*
// functions below (recomp.cpp: k_patches); with g_extra off they change nothing. Online every machine builds the
// same bytes (netplay.cpp: the level's hash is part of the disc check). TB_EXTRA_LEVEL=<level file> (for tests; the
// part after a comma is ignored): that file instead of the built level.
// The 48th map (file 47: map48.inc's design and name) is made the same way, after Four Fords and only with it. It is
// in the list with 2 to 6 players (six.cpp MAPS: its own homes for bases 5 and 6, on its north and south islands);
// its loading picture is its map from above, without a name.
#include "map48.inc"
bool g_extra;
static const u32 EXTRAS = 2;                  // Four Fords, the 48th map
static std::atomic<u32> s_extra_pick;         // 1 + the extra map that is picked (BATTLE SELECT, MNU 800C94F0), 0 none
static u32 s_extras;                          // the extra maps built: Four Fords, then the 48th map
static u32 s_extra_lba, s_extra_sectors;      // Quarry's level on the disc
static std::vector<u8> s_extra_data[EXTRAS];  // the 2048 data bytes of those sectors, from each built level
static u64 s_extra_hash;                      // FNV-1a of the built levels one after the other, 0 without one
static const u32 EXTRA_FILE = 46, EXTRA_AS = 6, EXTRA_TYPE = 1, EXTRA_SPRITE = 35;
static const char* const EXTRA_NAME[EXTRAS] = {"Four Fords (the 47th map)", "the 48th map"};
static const char* const EXTRA_TAG[EXTRAS] = {"Four Fords", "the 48th map"};
static const u32 MENU_FILE = ra(0x800CF392u), MENU_SPRITES = ra(0x800CDBC0u), MENU_SPRITE_OF = ra(0x800CD15Cu);
static const u32 MENU_TYPE = ra(0x800CD1D8u), MENU_TYPES = ra(0x800CD1B8u);   // BATTLE SELECT: the type row, its record types
static const u32 LABEL_FROM[3] = {21, 23, 29};   // the labels the letters come from (level_label)

// Custom levels (tbmap.h): the .tbmap packages in maps/ next to the game, read at start. Each is one more map in
// BATTLE SELECT after the extra maps above, with the base map it names standing in for it: the game is told that map
// (its world, rules and player count; its level records give the battle types, the package's modes pick among them),
// and its level entry in the game's copy of the BUDDIES.DAT index (SYS: sector, size per entry) points while the
// package is picked at sectors past the end of the disc, which cd_read_raw_sector serves from the package's level.
// The level can be as big as the game's heap allows (16 MB of RAM, rec.h), not only as big as the base map's.
struct Served {           // a BUDDIES.DAT entry served from a package while it is picked
    u32 entry;            // 0: none yet (a loading picture, cd_dat_load; a mission script, maps_table)
    std::vector<u8> data;
    u32 at = 0;           // its first sector, from the package's first
    u32 was[2] = {0, 0};  // the game's index entry (sector, size) while it points here
    u32 mode = 0;         // a mission script: the battle type (tbmap::Mode) it is for
};
struct Pack {
    tbmap::Map map;
    u32 lba, sectors;     // where its entries are served: past the end of the disc, one after the other
    std::vector<Served> served;   // the base map's level first, then what format 2 replaces (pack_build)
    std::vector<u8> levels;       // format 2 "zones": the game's LEVELS.BIN with them (zones_levels), empty none
};
static std::vector<Pack> s_packs;
static std::vector<u32> s_view;               // the packages BATTLE SELECT offers, by index: all of them, or online the
                                              // session's one (cd_session_pack): every machine sees the same list
static u32 s_dat, s_dat_size;                 // BUDDIES.DAT's first sector and size: no entry reaches past its end
static std::atomic<u32> s_pack_pick;          // 1 + the package that is picked, 0 none
static u32 s_pack_lba;                        // the first sector past the disc that packages are served at
static u32 s_music_lba, s_music_sectors;      // TEAMBUDG.XA: the battle music, 8 tracks interleaved (channels 0-7)
static u8 s_pack_head[24];                    // a data sector's header (Mode 2 Form 1), for the packages' sectors
static const u32 DAT_INDEX = ra(0x80043B60u);   // SYS: the game's copy of the BUDDIES.DAT index, sector + size per entry
static const u32 PACK_FILE_TYPES[5] = {0, tbmap::DEATHMATCH, tbmap::CAPTURE, tbmap::DOMINATION, tbmap::BOMBBALL};   // by record type

bool extra_on() { return s_extra_pick.load(std::memory_order_relaxed) != 0; }
u32 extra_index() { return s_extra_pick.load(std::memory_order_relaxed); }
bool pack_on() { return s_pack_pick.load(std::memory_order_relaxed) != 0; }
u64 extra_level_hash() { return s_extra_hash; }

static bool is_extra(u32 file) { return g_extra && file >= EXTRA_FILE && file < EXTRA_FILE + s_extras; }
static const Pack* pack_of(u32 file) {
    const u32 first = EXTRA_FILE + s_extras;
    return g_extra && file >= first && file - first < s_view.size() ? &s_packs[s_view[file - first]] : nullptr;
}

u32 extra_file(u32 file) {
    if (const Pack* p = pack_of(file)) return (u32)p->map.base;
    return is_extra(file) ? EXTRA_AS : file;
}

// BATTLE SELECT's map table (MNU file 2, loaded at MNU 800CC0C0; MAP_TABLE points at it): a u16 at +2 the number of
// maps (46), then from +4 per map a u16 count and a u16 first record (in 4-byte units from the table's start); a
// record is u8 most players, u8 battle type (1 death match, 2 capture, 3 domination, 4 bomb ball; 0 and 5 the game's
// own), u16 mission (the battle's script: BUDDIES.DAT entry 559 + mission, its team rules and win conditions).
// Custom levels of format 2 (tbmap::Battle) have battles of their own: the table is copied to MAPS_TABLE (the port's
// RAM) with an entry for every BATTLE SELECT file, the custom levels' made from their battles (the mission of the
// rules map's battle of that type), and MAP_TABLE points at the copy. A custom level without battles gets its base
// map's entry: its records, filtered by its modes (extra_type). Every machine of a session has the same view
// (s_view), so the same copy.
static const u32 MAP_TABLE = ra(0x800CDBB4u);
static bool s_maps_copied;   // MAP_TABLE is the copy
static u32 mission_entry(u32 mission);   // BUDDIES.DAT's entry of a battle's mission script
static u32 record_type(u32 mode) {
    return mode == tbmap::DEATHMATCH ? 1u : mode == tbmap::CAPTURE ? 2u : mode == tbmap::DOMINATION ? 3u : mode == tbmap::BOMBBALL ? 4u : 0u;
}
void maps_table() {
    s_maps_copied = false;
    const u32 a = mem_read32(MAP_TABLE) & RAM_MASK;
    if (!g_extra || s_view.empty() || !a || a >= RAM_BYTES - 0x1000) return;
    const u32 t = 0x80000000u | a, maps = mem_read16(t + 2);
    if (maps == 0 || maps > EXTRA_FILE) return;
    u32 end = 1 + maps;   // the original's records: from 1 + maps to end (4-byte units)
    for (u32 m = 0; m < maps; m++) end = std::max(end, (u32)(mem_read16(t + 6 + 4 * m) + mem_read16(t + 4 + 4 * m)));
    const u32 files = EXTRA_FILE + s_extras + (u32)s_view.size(), head = 1 + files, shift = head - (1 + maps);
    u32 extra = 0;
    for (u32 v : s_view) extra += (u32)s_packs[v].map.battles.size();
    if ((head + (end - 1 - maps) + extra) * 4 > MAPS_TABLE_BYTES) { plog("cd: map table: too big for the copy\n"); return; }
    // the mission of a game map's battle of a record type, -1 none
    auto mission = [&](u32 m, u32 type) -> int {
        if (m >= maps) return -1;
        const u32 n = mem_read16(t + 4 + 4 * m), first = mem_read16(t + 6 + 4 * m);
        for (u32 r = 0; r < n && r < 16; r++)
            if (mem_read8(t + (first + r) * 4 + 1) == type) return (int)mem_read16(t + (first + r) * 4 + 2);
        return -1;
    };
    const u32 c = MAPS_TABLE;
    mem_write32(c, mem_read32(t));
    for (u32 m = 0; m < files; m++) mem_write32(c + 4 + 4 * m, 0);
    for (u32 m = 0; m < maps; m++) {
        mem_write16(c + 4 + 4 * m, mem_read16(t + 4 + 4 * m));
        mem_write16(c + 6 + 4 * m, (u16)(mem_read16(t + 6 + 4 * m) + shift));
    }
    for (u32 r = 1 + maps; r < end; r++) mem_write32(c + 4 * (r + shift), mem_read32(t + 4 * r));
    u32 next = end + shift;
    for (u32 i = 0; i < s_view.size(); i++) {
        const tbmap::Map& p = s_packs[s_view[i]].map;
        const u32 at = c + 4 + 4 * (EXTRA_FILE + s_extras + i);
        if (p.battles.empty()) {   // the base map's
            mem_write32(at, mem_read32(c + 4 + 4 * (u32)p.base));
            continue;
        }
        const u32 first = next;
        for (const tbmap::Battle& b : p.battles) {
            const u32 type = record_type(b.mode);
            int ms = mission(b.rules >= 0 ? (u32)b.rules : (u32)p.base, type);
            for (u32 m = 0; ms < 0 && m < maps; m++) ms = mission(m, type);
            if (ms < 0) { plog("cd: %s: no battle of type %u in the game to take the rules from\n", p.name.c_str(), type); continue; }
            mem_write8(c + 4 * next, (u8)b.players);
            mem_write8(c + 4 * next + 1, (u8)type);
            mem_write16(c + 4 * next + 2, (u16)ms);
            plog("cd: %s: battle type %u, %d players, mission %d\n", p.name.c_str(), type, b.players, ms);
            next++;
        }
        mem_write16(at, (u16)(next - first));
        mem_write16(at + 2, (u16)first);
    }
    // the packages' mission scripts (rules/<type>.bin): in place of their battle's mission, as their records have it
    for (u32 i = 0; i < s_view.size(); i++) {
        Pack& pk = s_packs[s_view[i]];
        const u32 f = EXTRA_FILE + s_extras + i, at = c + 4 + 4 * f;
        const u32 n = mem_read16(at), first = mem_read16(at + 2);
        for (Served& e : pk.served) {
            if (!e.mode) continue;
            e.entry = 0;
            for (u32 r = 0; r < n && r < 16; r++)
                if (mem_read8(c + 4 * (first + r) + 1) == record_type(e.mode))
                    e.entry = mission_entry(mem_read16(c + 4 * (first + r) + 2));
            if (e.entry) plog("cd: %s: its rules for battle type %u in place of entry %u\n", pk.map.name.c_str(), record_type(e.mode), e.entry);
            else plog("cd: %s: rules for a battle type it has not\n", pk.map.name.c_str());
        }
    }
    mem_write32(MAP_TABLE, MAPS_TABLE);
    s_maps_copied = true;
}
// BATTLE SELECT asks by its file; once a custom level is picked (extra_pick: the game's settings hold its base map)
// the battle is set up from the base map's number, so that one means the picked level's own battles too
u32 extra_rec(u32 file) {
    if (!s_maps_copied || mem_read32(MAP_TABLE) != MAPS_TABLE) return extra_file(file);
    if (pack_of(file)) return file;
    if (const u32 k = s_pack_pick.load(std::memory_order_relaxed)) {
        const Pack& p = s_packs[k - 1];
        if (file == (u32)p.map.base && !p.map.battles.empty())
            for (u32 i = 0; i < s_view.size(); i++)
                if (s_view[i] == k - 1) return EXTRA_FILE + s_extras + i;
    }
    return extra_file(file);
}

// a level record's battle type, for an extra map: only Quarry's death match record counts; for a package the base
// map's records of the types it offers (0xFF matches no type); a package's own battles (maps_table) all count
u32 extra_type(u32 file, u32 type) {
    if (const Pack* p = pack_of(file))
        return !p->map.battles.empty() || !p->map.modes || (type < 5 && (p->map.modes & PACK_FILE_TYPES[type])) ? type : 0xFFu;
    return is_extra(file) && type != EXTRA_TYPE ? 0xFFu : type;
}

// the last file of BATTLE SELECT's map list for a battle type (a level record's type): for death match 47 (the 48th
// map; 46, Four Fords, with 5 or 6 players), the game's 45 for the others (their lists, and the time the menu takes
// over them, as before); after them the packages that offer that type
u32 extra_last(u32 type) {
    for (u32 i = (u32)s_view.size(); g_extra && i-- > 0;) {
        const u32 modes = s_packs[s_view[i]].map.modes;
        if (!modes || (type < 5 && (modes & PACK_FILE_TYPES[type]))) return EXTRA_FILE + s_extras + i;
    }
    return g_extra && type == EXTRA_TYPE ? EXTRA_FILE + s_extras - 1 : EXTRA_FILE - 1;
}
// the same for the type on BATTLE SELECT's type row
u32 extra_last_menu() { return extra_last(mem_read32(MENU_TYPES + 4 * (mem_read16(MENU_TYPE) & 3u))); }

static u32 s_loading_entry, s_loading_was[2];   // the picture entry pointing at the package's, 0 none
static bool s_loading_due;                       // START was pressed: the next picture is the loading screen
static void loading_restore() {
    if (!s_loading_entry) return;
    mem_write32(DAT_INDEX + 8 * s_loading_entry, s_loading_was[0]);
    mem_write32(DAT_INDEX + 8 * s_loading_entry + 4, s_loading_was[1]);
    s_loading_entry = 0;
}
// a package picked (1 + its index) or none (0): the base map's index entry points at the package's sectors, or is
// the game's own again
static void pack_pick(u32 k) {
    const u32 was = s_pack_pick.exchange(k);
    if (was == k) return;
    if (was) {
        Pack& p = s_packs[was - 1];
        loading_restore();
        for (size_t i = p.served.size(); i-- > 0;) {
            if (!p.served[i].entry) continue;
            mem_write32(DAT_INDEX + 8 * p.served[i].entry, p.served[i].was[0]);
            mem_write32(DAT_INDEX + 8 * p.served[i].entry + 4, p.served[i].was[1]);
        }
        plog("cd: %s not picked\n", p.map.name.c_str());
        texpack::set_level({});
    }
    if (k) {
        Pack& p = s_packs[k - 1];
        for (Served& e : p.served) {
            if (!e.entry) continue;
            e.was[0] = mem_read32(DAT_INDEX + 8 * e.entry);
            e.was[1] = mem_read32(DAT_INDEX + 8 * e.entry + 4);
            mem_write32(DAT_INDEX + 8 * e.entry, p.lba + e.at - s_dat);
            mem_write32(DAT_INDEX + 8 * e.entry + 4, (u32)e.data.size());
        }
        plog("cd: %s picked (%s, in place of map %d, %zu entries)\n", p.map.name.c_str(), p.map.file.c_str(), p.map.base, p.served.size());
        texpack::set_level(p.map.textures);
    }
}

// MNU 800C94F0: BATTLE SELECT stores the picked map (c->r[2]) in the game's settings before the battle
void extra_pick(CPU* c) {
    const u32 f = c->r[2] & 0xFFFFu, k = is_extra(f) ? f - EXTRA_FILE + 1 : 0, was = s_extra_pick.exchange(k);
    if (was && was != k) plog("cd: %s not picked\n", EXTRA_NAME[was - 1]);
    if (k && k != was) plog("cd: %s picked\n", EXTRA_NAME[k - 1]);
    if (k) c->r[2] = EXTRA_AS;
    const Pack* p = pack_of(f);
    pack_pick(p ? (u32)(p - s_packs.data()) + 1 : 0);
    s_loading_due = p != nullptr;
    if (p) c->r[2] = (u32)p->map.base;
}

// every other place that stores a map in the game's settings (story, demo, training, reset)
void extra_off() {
    if (const u32 k = s_extra_pick.exchange(0)) plog("cd: %s: another map is set\n", EXTRA_TAG[k - 1]);
    pack_pick(0);
}

// a package's MAP name in BATTLE SELECT: its name in the letters of the game's labels when they have them all (as
// extra_label below), else the base map's
static void pack_label(CPU* c, const Pack& p) {
    c->r[4] = (u32)(s32)(s16)mem_read16(MENU_SPRITE_OF + 2 * (u32)p.map.base);
    std::string up = p.map.name;
    for (char& ch : up) if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    const size_t sp = up.find(' ');
    const std::string w0 = up.substr(0, sp), w1 = sp == std::string::npos ? "" : up.substr(sp + 1);
    const char* const words[2] = {w0.c_str(), w1.c_str()};
    u16 from[3][7];
    for (u32 s = 0; s < 3; s++)
        for (u32 k = 0; k < 7; k++) from[s][k] = mem_read16(MENU_SPRITES + 20 * LABEL_FROM[s] + 2 * k);
    const u16* v = gpu_vram_shared();
    std::vector<u16> label;
    std::string err;
    if (!level_label(v, from, words, label, err)) return;
    const u16 rec[7] = {(u16)((448 << 6) | (832 >> 4)), 29, 0, 0, 144, 144, 48};
    for (u32 k = 0; k < 7; k++) mem_write16(MENU_SPRITES + 20 * EXTRA_SPRITE + 2 * k, rec[k]);
    bool same = memcmp(v + 448 * 1024 + 832, label.data(), 32) == 0;
    for (u32 y = 0; same && y < 48; y++) same = memcmp(v + (400 + y) * 1024 + 832, &label[16 + 36 * y], 72) == 0;
    if (!same) {
        gpu_vram_write(832, 400, 36, 48, &label[16]);
        gpu_vram_write(832, 448, 16, 1, label.data());
    }
    c->r[4] = EXTRA_SPRITE;
}

// MNU 800C9E44: BATTLE SELECT draws the MAP name of the current map, sprite c->r[4] (800CAC6C draws record
// MENU_SPRITES + 20 * sprite: u16 CLUT, texture page, mode 0 = 4-bit, u, v, w, h). Record 35 is unused there. The
// label is drawn on every call from VRAM as every machine of a session has it (gpu_vram_shared), so the same on all;
// while the letters are not there, Quarry's name.
void extra_label(CPU* c) {
    const s16 f = (s16)mem_read16(MENU_FILE);
    if (f >= (s16)EXTRA_FILE && pack_of((u32)f)) return pack_label(c, *pack_of((u32)f));
    if (f < (s16)EXTRA_FILE || !is_extra((u32)f)) return;
    const u32 m = (u32)f - EXTRA_FILE;
    u16 from[3][7];
    for (u32 s = 0; s < 3; s++)
        for (u32 k = 0; k < 7; k++) from[s][k] = mem_read16(MENU_SPRITES + 20 * LABEL_FROM[s] + 2 * k);
    const u16* v = gpu_vram_shared();
    std::vector<u16> label;
    std::string err;
    if (!(m ? level_label(v, from, k_map48_name, label, err) : level_label(v, from, label, err))) {
        static bool s_told[EXTRAS];
        if (!s_told[m]) { s_told[m] = true; plog("cd: %s: no label (%s), Quarry's name meanwhile\n", EXTRA_TAG[m], err.c_str()); }
        c->r[4] = (u32)(s32)(s16)mem_read16(MENU_SPRITE_OF + 2 * EXTRA_AS);
        return;
    }
    const u16 rec[7] = {(u16)((448 << 6) | (832 >> 4)), 29, 0, 0, 144, 144, 48};   // page 29 = (832,256), v 144 = y 400
    for (u32 k = 0; k < 7; k++) mem_write16(MENU_SPRITES + 20 * EXTRA_SPRITE + 2 * k, rec[k]);
    // into VRAM whenever it is not there (the menu may reuse that VRAM); not through GP0: a word sent there while the
    // game has a command or an upload under way would be taken as part of it
    bool same = memcmp(v + 448 * 1024 + 832, label.data(), 32) == 0;
    for (u32 y = 0; same && y < 48; y++) same = memcmp(v + (400 + y) * 1024 + 832, &label[16 + 36 * y], 72) == 0;
    if (!same) {
        gpu_vram_write(832, 400, 36, 48, &label[16]);
        gpu_vram_write(832, 448, 16, 1, label.data());
    }
    c->r[4] = EXTRA_SPRITE;
}

static bool read_disc_sector(u32 lba, u8* out) {
    for (auto& tf : s_files) {
        if (lba >= tf.start_lba && lba < tf.start_lba + tf.sectors) {
            _fseeki64(tf.f, (long long)(lba - tf.start_lba) * 2352, SEEK_SET);
            return fread(out, 1, 2352, tf.f) == 2352;
        }
    }
    memset(out, 0, 2352);
    return false;
}

bool cd_read_raw_sector(u32 lba, u8* out) {
    if (const u32 k = s_pack_pick.load(std::memory_order_relaxed); k && lba >= s_pack_lba) {
        const Pack& p = s_packs[k - 1];
        if (lba - p.lba < p.sectors) {   // a package's entry: a data sector made for it
            memcpy(out, s_pack_head, 24);
            const u32 at = lba + 150;
            out[12] = (u8)((at / 4500 / 10) << 4 | (at / 4500 % 10));
            out[13] = (u8)((at / 75 % 60 / 10) << 4 | (at / 75 % 60 % 10));
            out[14] = (u8)((at % 75 / 10) << 4 | (at % 75 % 10));
            const u32 s = lba - p.lba;
            const Served* e = &p.served[0];
            for (const Served& x : p.served) if (s >= x.at) e = &x;
            const size_t o = (size_t)(s - e->at) * 2048, n = o < e->data.size() ? std::min<size_t>(2048, e->data.size() - o) : 0;
            if (n) memcpy(out + 24, &e->data[o], n);
            memset(out + 24 + n, 0, 2352 - 24 - n);
            return true;
        }
    }
    bool ok = read_disc_sector(lba, out);
    const u32 k = s_extra_pick.load(std::memory_order_relaxed);
    if (ok && k && lba - s_extra_lba < s_extra_sectors)
        memcpy(out + 24, &s_extra_data[k - 1][(size_t)(lba - s_extra_lba) * 2048], 2048);
    return ok;
}

bool cd_find_file(const char* name, u32& lba, u32& size) {
    u8 raw[2352];
    if (!cd_read_raw_sector(16, raw)) return false;
    const u8* pvd = raw + 24;
    u32 rlba = *(const u32*)(pvd + 156 + 2), rsize = *(const u32*)(pvd + 156 + 10);
    size_t nl = strlen(name);
    for (u32 s = 0; s < (rsize + 2047) / 2048; s++) {
        if (!cd_read_raw_sector(rlba + s, raw)) return false;
        const u8* d = raw + 24;
        for (u32 p = 0; p < 2048;) {
            u8 len = d[p];
            if (!len) break;
            u8 n = d[p + 32];
            const char* nm = (const char*)d + p + 33;
            if (n >= nl && _strnicmp(nm, name, nl) == 0 && (n == nl || nm[nl] == ';')) {
                lba = *(const u32*)(d + p + 2);
                size = *(const u32*)(d + p + 10);
                return true;
            }
            p += len;
        }
    }
    return false;
}

// BUDDIES.DAT's index ("BD", u16 entries: 767 on the USA disc, 1269 on the European one; then u32 start sector and
// u32 size per entry): its first 6 sectors
// size (if given): BUDDIES.DAT's size in bytes
static bool dat_index(const char* tag, u32& dat, std::vector<u8>& index, u32* size = nullptr) {
    u32 dat_size;
    if (!cd_find_file("BUDDIES.DAT", dat, dat_size)) { plog("cd: %s: no BUDDIES.DAT\n", tag); return false; }
    u8 raw[2352];
    index.assign(6 * 2048, 0);
    for (u32 s = 0; s < 6; s++) {
        if (!read_disc_sector(dat + s, raw)) { plog("cd: %s: BUDDIES.DAT index unreadable\n", tag); return false; }
        memcpy(&index[s * 2048], raw + 24, 2048);
    }
    if (index[0] != 'B' || index[1] != 'D') { plog("cd: %s: BUDDIES.DAT index not found\n", tag); return false; }
    if (index[4] != 6 || index[5] || index[6] || index[7]) { plog("cd: %s: BUDDIES.DAT index is not 6 sectors\n", tag); return false; }
    if (size) *size = dat_size;
    return true;
}

#include "fourfords.inc"

// The archive's layout by build of the game. The level BINDs are one block (Quarry's at + EXTRA_AS, The Running
// Lamb's, whose rocks and pines the extra maps import, 38 after it): from entry 213 on the USA disc, 513 on the
// European SCES-02986 and 473 on SCES-01923, the same bytes. The loading pictures the extra maps' own pictures take
// their letters from are the USA disc's 640 x 480 ones; the European discs draw their own at 640 x 512 (0: none,
// Quarry's picture stays).
struct DatLayout { u32 levels, pic_quarry, pic_flog, pic_doggie; };
static const DatLayout& dat_layout() {
    static const DatLayout usa = {213, 367, 375, 380}, pal = {513, 0, 0, 0}, sces01923 = {473, 0, 0, 0};
    if (!strcmp(game_code(), "SCES-01923")) return sces01923;
    return strcmp(game_region(), "Europe") == 0 ? pal : usa;
}
// the mission scripts follow the game's 46 levels (USA 259 + mission, European 559 + mission)
static u32 mission_entry(u32 mission) { return dat_layout().levels + 46 + mission; }
static const u32 USA_LEVELS = 213, LEVEL_BLOCK = 48;   // level_gen's designs name the USA disc's entries

// BUDDIES.DAT entry n from the disc as it is (the level files of TB_LEVEL_FILE left out), for level_gen
static std::vector<u8> s_dat_index;
static bool dat_entry(u32 n, std::vector<u8>& out) {
    if (s_dat_index.size() < 12 + 8 * ((size_t)n + 1)) return false;
    auto word = [](size_t off) { u32 v; memcpy(&v, &s_dat_index[off], 4); return v; };
    const u32 start = word(4 + 8 * (size_t)n), size = word(8 + 8 * (size_t)n), next = word(4 + 8 * ((size_t)n + 1));
    if (next <= start || size > (u64)(next - start) * 2048 || (u64)start * 2048 + size > s_dat_size) return false;
    out.assign(size, 0);
    u8 raw[2352];
    for (u32 o = 0; o < size; o += 2048) {
        if (!read_disc_sector(s_dat + start + o / 2048, raw)) return false;
        memcpy(&out[o], raw + 24, std::min<u32>(2048, size - o));
    }
    return true;
}

// the European disc's text in language lang (0 English, 1 Italian, 2 Spanish): BUDDIES.DAT entry 13 + lang (dat_entry
// numbering), lines of CR LF, '#' a comment; the game's own text table (STRINGS) takes the other lines in order, 281
// of them. Empty: not this disc, or the entry does not read as that.
std::vector<std::string> cd_text_lines(int lang) {
    std::vector<std::string> lines;
    std::vector<u8> raw;
    if (strcmp(game_code(), "SCES-02986") != 0 || lang < 0 || lang > 2 || !dat_entry(13 + (u32)lang, raw)) return lines;
    std::string all(raw.begin(), raw.end()), line;
    for (size_t p = 0; p < all.size();) {
        size_t e = all.find('\n', p);
        if (e == std::string::npos) e = all.size();
        line = all.substr(p, e - p);
        p = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\0')) line.pop_back();
        if (!line.empty() && line[0] != '#') lines.push_back(line);
    }
    if (lines.size() != 281) {
        plog("cd: the text of language %d has %zu lines, not 281: left alone\n", lang, lines.size());
        lines.clear();
    }
    return lines;
}

// a design's entry (the USA disc's numbering) on this disc
static bool dat_entry_of_design(u32 n, std::vector<u8>& out) {
    return dat_entry(n >= USA_LEVELS && n < USA_LEVELS + LEVEL_BLOCK ? n - USA_LEVELS + dat_layout().levels : n, out);
}

static void cd_extra_level() {
    if (!dat_index("Four Fords", s_dat, s_dat_index, &s_dat_size)) return;
    auto word = [&](u32 off) { u32 v; memcpy(&v, &s_dat_index[off], 4); return v; };
    const u32 e = dat_layout().levels + EXTRA_AS, start = word(4 + 8 * e), size = word(8 + 8 * e), next = word(4 + 8 * (e + 1));
    const std::string quarry_entry = std::to_string(e), lamb_entry = std::to_string(e - EXTRA_AS + 38);
    u64 all = 1469598103934665603ull;
    for (u32 m = 0; m < EXTRAS; m++) {   // Four Fords first: the 48th map only with it
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<u8> data;
        std::string err, from = "entries " + quarry_entry + " and " + lamb_entry;
        if (const char* env = m ? nullptr : getenv("TB_EXTRA_LEVEL"); env && *env) {
            from = std::string(env).substr(0, std::string(env).find(','));
            std::ifstream f(from, std::ios::binary);
            if (f) data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            if (data.empty()) err = "cannot read " + from;
        } else {
            try {   // a damaged disc image: no extra map, never a crash at start
                std::vector<u8> donor;
                if (!dat_entry(e, donor)) err = "no entry " + quarry_entry;
                else level_gen(m ? k_map48_design : k_fourfords_design, donor, dat_entry_of_design, data, err);
            } catch (const std::exception& x) {
                err = std::string("disc data: ") + x.what();
                data.clear();
            }
        }
        if (err.empty() && (next <= start || data.empty() || data.size() > size || size > (u64)(next - start) * 2048))
            err = std::to_string(data.size()) + " bytes, entry " + quarry_entry + " holds 1.." + std::to_string(size);
        if (!err.empty()) {
            if (m) plog("cd: the 48th map not built (%s): BATTLE SELECT has 47 maps\n", err.c_str());
            else plog("cd: Four Fords not built (%s): BATTLE SELECT has the game's 46 maps\n", err.c_str());
            break;
        }
        u64 h = 1469598103934665603ull;
        for (u8 b : data) {
            h = (h ^ b) * 1099511628211ull;
            all = (all ^ b) * 1099511628211ull;
        }
        const size_t bytes = data.size();
        const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        data.resize((size_t)(next - start) * 2048, 0);
        s_extra_data[m] = std::move(data);
        s_extras = m + 1;
        s_extra_hash = all;
        plog("cd: %s built from %s: %zu bytes, fnv %016llx, %lld ms\n", EXTRA_NAME[m], from.c_str(), bytes,
             (unsigned long long)h, ms);
    }
    if (!s_extras) return;
    if (s_extras == EXTRAS) plog("cd: the 48th map (5-6 players too) is in BATTLE SELECT\n");
    s_extra_lba = s_dat + start;
    s_extra_sectors = next - start;
    g_extra = true;
}

// The custom levels in maps/ (TB_MAPS: another folder): each one read, checked and given its sectors past the disc.
// Their hashes join the extra maps' (extra_level_hash): online, every machine has to have the same packages.
static std::string maps_dir() {
    const char* env = getenv("TB_MAPS");
    return env && *env ? std::string(env) : g_base_dir + "maps";
}

// the BUDDIES.DAT entries a package serves: its level, then (format 2) the config bundle with its crates
static u32 s_config_entry;   // the config bundle (TOYS.BIN first, then the crate recipes), 0 not found yet
static bool config_entry() {
    if (s_config_entry) return true;
    const u32 n = s_dat_index.size() >= 8 ? (u32)(s_dat_index.size() / 8 - 2) : 0;
    u8 raw[2352];
    for (u32 e = dat_layout().levels; e < n; e++) {
        u32 start;
        memcpy(&start, &s_dat_index[4 + 8 * (size_t)e], 4);
        if (!read_disc_sector(s_dat + start, raw)) continue;
        if (!memcmp(raw + 24, "BIND", 4) && !memcmp(raw + 24 + 8, "TOYS.BIN", 9)) { s_config_entry = e; return true; }
    }
    return false;
}
// a BIND's files by name, as they are
static bool bind_files(const std::vector<u8>& bind, std::vector<std::pair<std::string, std::vector<u8>>>& files) {
    files.clear();
    if (bind.size() < 8 || memcmp(bind.data(), "BIND", 4)) return false;
    u32 count;
    memcpy(&count, &bind[4], 4);
    if (count >= 512 || bind.size() < 8 + 40 * (size_t)count) return false;
    for (u32 i = 0; i < count; i++) {
        const char* nm = (const char*)&bind[8 + 40 * i];
        u32 at, size;
        memcpy(&at, &bind[8 + 40 * i + 32], 4);
        memcpy(&size, &bind[8 + 40 * i + 36], 4);
        if ((u64)at + size > bind.size()) return false;
        files.emplace_back(std::string(nm, strnlen(nm, 32)), std::vector<u8>(bind.begin() + at, bind.begin() + at + size));
    }
    return true;
}
// the unit stats of map 0 (a BIND of ST*.BIN, STCOMMANDO.BIN first); map m's are the entry m after it
static u32 s_units_entry;
static bool units_entry() {
    if (s_units_entry) return true;
    const u32 n = s_dat_index.size() >= 8 ? (u32)(s_dat_index.size() / 8 - 2) : 0;
    u8 raw[2352];
    for (u32 e = dat_layout().levels; e < n; e++) {
        u32 start;
        memcpy(&start, &s_dat_index[4 + 8 * (size_t)e], 4);
        if (read_disc_sector(s_dat + start, raw) && !memcmp(raw + 24, "BIND", 4) && !memcmp(raw + 24 + 8, "STCOMMANDO.BIN", 15)) {
            s_units_entry = e;
            return true;
        }
    }
    return false;
}
// the game's settings of every BATTLE SELECT map, the crate zones' rows among them (a BIND, LEVELS.BIN first). The
// game reads it as a resource of its own (SYS 8003C378, resource 454), not through the BUDDIES.DAT index, so it is
// handed to the reader of the zones' settings instead (zones_levels)
static u32 s_levels_entry;
static bool levels_entry() {
    if (s_levels_entry) return true;
    const u32 n = s_dat_index.size() >= 8 ? (u32)(s_dat_index.size() / 8 - 2) : 0;
    u8 raw[2352];
    for (u32 e = dat_layout().levels; e < n; e++) {
        u32 start;
        memcpy(&start, &s_dat_index[4 + 8 * (size_t)e], 4);
        if (read_disc_sector(s_dat + start, raw) && !memcmp(raw + 24, "BIND", 4) && !memcmp(raw + 24 + 8, "LEVELS.BIN", 11)) {
            s_levels_entry = e;
            return true;
        }
    }
    return false;
}
// LEVELS.BIN with map m's crate zones given their own rows: u16 record count; 0x80 bytes a record (+0x74 the zones'
// row count, +0x78 the first row); then two tables; then the 40-byte rows. The game's rows are shared between maps, so
// the package's go after the last one, as the level editor writes them (editor_server.py apply_zonecfg)
static bool levels_with_zones(std::vector<u8>& lv, int m, const std::vector<std::array<s32, 10>>& zones) {
    if (lv.size() < 4) return false;
    u16 nrec;
    memcpy(&nrec, lv.data(), 2);
    const size_t tab = 4 + (size_t)nrec * 0x80;
    if (m < 0 || m >= nrec || lv.size() < tab + 12) return false;
    u32 n1, n2;
    memcpy(&n1, &lv[tab], 4);
    memcpy(&n2, &lv[tab + 4], 4);
    const size_t rows = tab + 12 + (size_t)n1 * 28 + (size_t)n2 * 4;
    if (n1 > 4096 || n2 > 4096 || rows > lv.size()) return false;
    const u32 first = (u32)((lv.size() - rows + 39) / 40), count = (u32)zones.size();
    // the room in the port's RAM (LEVELS_COPY) for the game's rows and the package's, before anything is written
    if (zones.size() > 255 || rows + ((size_t)first + zones.size()) * 40 > LEVELS_COPY_BYTES) return false;
    lv.resize(rows + (size_t)first * 40);
    for (const auto& z : zones) {
        const size_t at = lv.size();
        lv.resize(at + 40);
        memcpy(&lv[at], z.data(), 40);
    }
    memcpy(&lv[4 + (size_t)m * 0x80 + 0x74], &count, 4);
    memcpy(&lv[4 + (size_t)m * 0x80 + 0x78], count ? &first : &count, 4);
    return true;
}

// USA ENG 8006DDC8 / European 800702F4 sets up a battle's crate zones from LEVELS.BIN (a1) for the map's record (a0):
// while a custom level with its own "zones" is picked, a1 becomes a copy with them (LEVELS_COPY), when the game's own
// copy is the one on the disc (the same bytes for the part the package's was made from)
void zones_levels(CPU* c) {
    const u32 k = s_pack_pick.load(std::memory_order_relaxed);
    if (!k || k > s_packs.size()) return;
    const Pack& p = s_packs[k - 1];
    if (p.levels.empty()) return;
    const u32 m = c->r[4] & 0xFFFFu, at = c->r[5];
    if (m != (u32)p.map.base) { plog("cd: %s: crate zones asked for record %u, not its map %d: the game's\n", p.map.name.c_str(), m, p.map.base); return; }
    u16 nrec;
    memcpy(&nrec, p.levels.data(), 2);
    const size_t head = 4 + (size_t)nrec * 0x80;
    if (head > p.levels.size() || p.levels.size() > LEVELS_COPY_BYTES) return;   // levels_with_zones made it fit
    for (size_t i = 0; i < head; i += 4)   // the game's copy: the records as on the disc, but this map's two zone words
        if ((i < 4 + (size_t)m * 0x80 + 0x74 || i >= 4 + (size_t)m * 0x80 + 0x7C) &&
            mem_read32(at + (u32)i) != *(const u32*)&p.levels[i]) {
            plog("cd: %s: the game's LEVELS.BIN is not the disc's: its crate zones left as they are\n", p.map.name.c_str());
            return;
        }
    for (size_t i = 0; i < p.levels.size(); i++) mem_write8(LEVELS_COPY + (u32)i, p.levels[i]);
    c->r[5] = LEVELS_COPY;
    plog("cd: %s: its own crate zone settings (%zu zones)\n", p.map.name.c_str(), p.map.zones.size());
}

static void pack_build(Pack& p) {
    p.served.clear();
    p.served.push_back({dat_layout().levels + (u32)p.map.base, p.map.level});
    if (!p.map.crates.empty() && config_entry()) {
        // every toys choice's recipe (the BIND's *_BT_*.BIN members: BATTLE SELECT's TOYS row picks one) becomes the
        // level's: u32 6, then 6 u16 pairs (normal toy, mega toy)
        std::vector<u8> bind;
        std::vector<std::pair<std::string, std::vector<u8>>> files;
        if (dat_entry(s_config_entry, bind) && bind.size() >= 8 && !memcmp(bind.data(), "BIND", 4)) {
            u32 count;
            memcpy(&count, &bind[4], 4);
            std::vector<u8> recipe(28, 0);
            recipe[0] = 6;
            for (size_t i = 0; i < 6; i++) {
                const u16 a = (u16)p.map.crates[i].first, b = (u16)p.map.crates[i].second;
                memcpy(&recipe[4 + 4 * i], &a, 2);
                memcpy(&recipe[6 + 4 * i], &b, 2);
            }
            bool ok = count < 512 && bind.size() >= 8 + 40 * (size_t)count;
            for (u32 i = 0; ok && i < count; i++) {
                const char* nm = (const char*)&bind[8 + 40 * i];
                u32 at, size;
                memcpy(&at, &bind[8 + 40 * i + 32], 4);
                memcpy(&size, &bind[8 + 40 * i + 36], 4);
                ok = (u64)at + size <= bind.size();
                const std::string name(nm, strnlen(nm, 32));
                if (ok) files.emplace_back(name, name.find("_BT_") != std::string::npos ? recipe
                                                                                       : std::vector<u8>(bind.begin() + at, bind.begin() + at + size));
            }
            if (ok) p.served.push_back({s_config_entry, tbmap::make_bind(files)});
        }
    }
    if (!p.map.units.empty() && units_entry()) {   // the base map's unit stats with the package's files in their place
        std::vector<u8> bind;
        std::vector<std::pair<std::string, std::vector<u8>>> files;
        if (dat_entry(s_units_entry + (u32)p.map.base, bind) && bind_files(bind, files)) {
            u32 used = 0;
            for (auto& f : files)
                for (const auto& u : p.map.units)
                    if (f.first == u.first) { f.second = u.second; used++; }
            if (used < p.map.units.size()) plog("cd: %s: %zu of units/ are not files of the game's unit stats\n", p.map.name.c_str(), p.map.units.size() - used);
            p.served.push_back({s_units_entry + (u32)p.map.base, tbmap::make_bind(files)});
        }
    }
    p.levels.clear();
    if (p.map.has_zones && levels_entry()) {   // the crate zones' settings, given to the game where it reads them
        std::vector<u8> bind;
        std::vector<std::pair<std::string, std::vector<u8>>> files;
        if (dat_entry(s_levels_entry, bind) && bind_files(bind, files) && !files.empty() && files[0].first == "LEVELS.BIN" &&
            levels_with_zones(files[0].second, p.map.base, p.map.zones))
            p.levels = files[0].second;
        else plog("cd: %s: its crate zones' settings left out (the game's LEVELS.BIN is not as expected)\n", p.map.name.c_str());
    }
    for (const auto& r : p.map.rules) {   // entry 0: the battle's mission, once BATTLE SELECT's table is in (maps_table)
        Served e{0, r.second};
        e.mode = r.first;
        p.served.push_back(e);
    }
    if (!p.map.loading.empty())   // entry 0: given when the game asks (cd_dat_load); the disc's size: 640 x 512 or 480
        p.served.push_back({0, tbmap::make_tim(p.map.loading, p.map.loading_w, p.map.loading_h, 640,
                                               strcmp(game_region(), "Europe") == 0 ? 512 : 480)});
    u32 at = 0;
    for (Served& e : p.served) { e.at = at; at += (u32)((e.data.size() + 2047) / 2048); }
    p.sectors = at;
}

// SYS 8003C508, the game loads BUDDIES.DAT entry n (8003C4E0, after it waited for the drive): the first loading
// picture it asks for after BATTLE SELECT's START (640 x 512 on the European discs, 640 x 480 on the USA one: 655380
// or 614420 bytes, a few more with padding; the battle's loading screen) is the picked custom level's loading.png, while it is picked
void cd_dat_load(u32 n) {
    const u32 k = s_pack_pick.load(std::memory_order_relaxed);
    if (!k || !s_loading_due || n == 0 || n == s_loading_entry) return;
    const u32 size = mem_read32(DAT_INDEX + 8 * n + 4);
    if (size != 655380 && size != 655384 && size != 614420 && size != 614424) return;   // 640 x 512 or 480, 15-bit
    s_loading_due = false;
    const Pack& p = s_packs[k - 1];
    for (const Served& e : p.served)
        if (e.entry == 0) {
            loading_restore();
            s_loading_entry = n;
            s_loading_was[0] = mem_read32(DAT_INDEX + 8 * n);
            s_loading_was[1] = size;
            mem_write32(DAT_INDEX + 8 * n, p.lba + e.at - s_dat);
            mem_write32(DAT_INDEX + 8 * n + 4, (u32)e.data.size());
            plog("cd: %s: its loading picture in place of entry %u\n", p.map.name.c_str(), n);
        }
}

// A level that came from a host, as cd_session_pack writes it: <id>-<16 lower-case hex digits>.tbmap, the digits the
// hash of the file's bytes (tbmap::fnv). A player's own file that only has such a name is not one, and is never
// removed here.
static bool host_name(const std::string& path, u64& hash) {
    const size_t n = path.size();
    if (n < 23 || path.compare(n - 6, 6, ".tbmap") || path[n - 23] != '-') return false;
    hash = 0;
    for (size_t i = n - 22; i < n - 6; i++) {
        const char c = path[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        hash = hash << 4 | (u64)(c <= '9' ? c - '0' : c - 'a' + 10);
    }
    return true;
}
static bool from_host(const std::string& path, const std::vector<u8>& bytes) {
    u64 hash;
    return !bytes.empty() && host_name(path, hash) && tbmap::fnv(bytes.data(), bytes.size()) == hash;
}
// a package's bytes (empty: it cannot be read, or it is bigger than a package may be)
static std::vector<u8> pack_bytes(const std::string& path) {
    std::vector<u8> bytes;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        _fseeki64(f, 0, SEEK_END);
        const long long n = _ftelli64(f);
        _fseeki64(f, 0, SEEK_SET);
        if (n > 0 && n <= (long long)tbmap::MAX_PACKAGE_BYTES) {
            bytes.resize((size_t)n);
            if (fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) bytes.clear();
        }
        fclose(f);
    }
    return bytes;
}

static void cd_packs() {
    const std::string dir = maps_dir();
    std::vector<std::string> files = tbmap::list(dir);
    if (files.empty()) return;
    // This machine's own levels first, in the order of their names (list_files: by bytes, on every system); then the
    // copies from a host, the newest first. Of two with one id the first is kept: a level of its own before a host's
    // copy, and of a host's level the copy that came last. The launcher's Maps page orders them the same way.
    struct Copy { std::string path; std::filesystem::file_time_type time; };
    std::vector<Copy> copies;
    files.erase(std::remove_if(files.begin(), files.end(), [&](const std::string& f) {
        u64 hash;
        if (!host_name(f, hash) || !from_host(f, pack_bytes(f))) return false;
        std::error_code ec;
        copies.push_back({f, std::filesystem::last_write_time(std::filesystem::path(f), ec)});
        if (ec) copies.back().time = std::filesystem::file_time_type::min();
        return true;
    }), files.end());
    std::stable_sort(copies.begin(), copies.end(), [](const Copy& a, const Copy& b) { return a.time > b.time; });
    const size_t own = files.size();
    for (const Copy& c : copies) files.push_back(c.path);
    if (!strcmp(game_code(), "SCES-01923")) {   // its address of the game's DAT index is not known yet (region_sces01923.inc)
        plog("cd: custom levels are not supported on this disc yet: %zu left out\n", files.size());
        return;
    }
    if (!s_dat && !dat_index("custom levels", s_dat, s_dat_index, &s_dat_size)) return;
    u8 raw[2352];
    if (!read_disc_sector(s_dat, raw)) return;
    memcpy(s_pack_head, raw, 24);
    s_pack_lba = std::max<u32>(s_disc_sectors + 150, s_dat + (s_dat_size + 2047) / 2048 + 150);
    u32 lba = s_pack_lba;
    for (size_t i = 0; i < files.size(); i++) {
        const std::string& path = files[i];
        const std::vector<u8> bytes = pack_bytes(path);
        Pack p;
        std::string err;
        if (bytes.empty()) err = "cannot read it, or it is bigger than " + std::to_string(tbmap::MAX_PACKAGE_BYTES >> 20) + " MB";
        else tbmap::parse(bytes, path, p.map, err);
        bool taken = false;   // its id is a level's that is in already
        for (const Pack& q : s_packs)
            if (err.empty() && q.map.id == p.map.id) { err = "the same id as " + q.map.file; taken = true; }
        if (taken && i >= own && from_host(path, bytes)) {
            // a host's copy whose id is one of this machine's own levels, or a newer copy's of the same level: it
            // would be left out at every start, so it goes (the host sends it again if needed). One that cannot be
            // parsed stays, left out: a newer game may read it
            plog("cd: custom level %s removed: a copy from a host, left out (%s)\n", path.c_str(), err.c_str());
            file_delete(path);
            continue;
        }
        if (!err.empty()) { plog("cd: custom level %s left out: %s\n", path.c_str(), err.c_str()); continue; }
        pack_build(p);
        p.lba = lba;
        lba += p.sectors;
        plog("cd: custom level %s: \"%s\" %s by %s, %zu bytes, %zu texture pictures, in place of map %d, BATTLE SELECT file %u\n",
             path.c_str(), p.map.name.c_str(), p.map.version.c_str(), p.map.author.c_str(), p.map.level.size(),
             p.map.textures.size(), p.map.base, EXTRA_FILE + s_extras + (u32)s_packs.size());
        s_packs.push_back(std::move(p));
    }
    if (s_packs.empty()) return;
    u32 size = 0;
    if (cd_find_file("TEAMBUDG.XA", s_music_lba, size)) s_music_sectors = (size + 2047) / 2048;
    for (u32 i = 0; i < s_packs.size(); i++) s_view.push_back(i);
    g_extra = true;
}

// ---- online (netplay.cpp): the host's custom level travels to the players, and a session sees that one alone
u64 cd_pack_hash(u32 file) { const Pack* p = pack_of(file); return p ? p->map.hash : 0; }
u32 cd_session_pack_file() { return EXTRA_FILE + s_extras; }
// A BATTLE SELECT map's loading picture (its art with its name): the English ones are one block in BUDDIES.DAT, from
// Battle Hill's (USA 366, European SCES-02986 664; 0: not known), in this order of the maps' files
static const int kCoverOf[][2] = {{0, 0}, {6, 1}, {11, 2}, {8, 3}, {17, 4}, {21, 5}, {25, 6}, {31, 7}, {34, 8}, {42, 9},
                                  {43, 10}, {44, 11}, {38, 12}, {39, 13}, {40, 14}, {41, 15}, {35, 16}, {45, 17}, {36, 18}, {37, 19}};
static u32 cover_base() {
    if (!strcmp(game_code(), "SCES-01923")) return 0;
    return strcmp(game_region(), "Europe") == 0 ? 664 : 366;
}
// RGBA8 w x h (r low) averaged down to ow x oh, as a PNG at path
static bool write_scaled(const std::string& path, const std::vector<u32>& rgba, int w, int h, int ow, int oh) {
    if (w <= 0 || h <= 0 || rgba.size() < (size_t)w * h) return false;
    tbmap::Image img;
    img.w = ow;
    img.h = oh;
    img.rgba.resize((size_t)ow * oh);
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++) {
            const int x0 = x * w / ow, x1 = std::max(x0 + 1, (x + 1) * w / ow), y0 = y * h / oh, y1 = std::max(y0 + 1, (y + 1) * h / oh);
            u32 c[3] = {0, 0, 0}, n = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++, n++) {
                    const u32 p = rgba[(size_t)yy * w + xx];
                    c[0] += p & 255; c[1] += p >> 8 & 255; c[2] += p >> 16 & 255;
                }
            img.rgba[(size_t)y * ow + x] = c[0] / n | (c[1] / n) << 8 | (c[2] / n) << 16 | 0xFF000000u;
        }
    const std::vector<u8> png = tbmap::png_write(img);
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(png.data(), 1, png.size(), f) == png.size();
    fclose(f);
    return ok;
}
// a 15-bit TIM (the loading pictures' kind) as RGBA8; false for another kind
static bool tim15_rgba(const std::vector<u8>& t, std::vector<u32>& out, int& w, int& h) {
    if (t.size() < 20 || t[0] != 0x10 || (t[4] & 7) != 2) return false;
    w = t[16] | t[17] << 8;
    h = t[18] | t[19] << 8;
    if (w <= 0 || h <= 0 || t.size() < 20 + (size_t)w * h * 2) return false;
    out.resize((size_t)w * h);
    for (size_t i = 0; i < out.size(); i++) {
        const u32 p = t[20 + 2 * i] | t[21 + 2 * i] << 8;
        out[i] = (p & 31) * 255 / 31 | ((p >> 5) & 31) * 255 / 31 << 8 | ((p >> 10) & 31) * 255 / 31 << 16 | 0xFF000000u;
    }
    return true;
}

// --map-pictures DIR (the launcher's map picker): each map from above as DIR/map_<n>.png (BATTLE SELECT's 0..47) and
// DIR/custom_<id>.png, 160 x 120; maps whose level does not draw are left out. Each map's cover, its loading picture
// (the game's art with the map's name; a custom level's loading.png), as DIR/cover_<n>.png and DIR/cover_custom_<id>.png,
// 160 x 128 (the USA disc's 160 x 120). Returns how many were written.
int cd_map_pictures(const std::string& dir) {
    make_dirs(dir);
    // the custom levels' pictures of an earlier run go: a level removed, or changed so that it has no cover or does
    // not draw, keeps none
    for (const std::string& f : list_files(dir, ".png"))
        if (f.compare(0, 7, "custom_") == 0 || f.compare(0, 13, "cover_custom_") == 0) file_delete(dir + PATH_SEP + f);
    auto write = [&](const std::vector<u8>& level, const std::string& name) {
        std::vector<u16> pic;
        std::string err;
        // a level with no collision part (CL2) is no battle map: the game's lobby, map 33 (LOBBY.PND, laid out apart)
        auto battle_map = [&] {
            u32 n = 0;
            if (level.size() < 8 || memcmp(level.data(), "BIND", 4) != 0) return true;
            memcpy(&n, &level[4], 4);
            for (u32 i = 0; i < n && 8 + 40 * (size_t)(i + 1) <= level.size(); i++) {
                const char* nm = (const char*)&level[8 + 40 * (size_t)i];
                const size_t len = strnlen(nm, 32);
                if (len >= 4 && memcmp(nm + len - 4, ".CL2", 4) == 0) return true;
            }
            return false;
        };
        if (!level.empty() && !battle_map()) return false;
        if (level.empty() || !level_overview(level, pic, err)) { plog("map pictures: %s: %s\n", name.c_str(), err.c_str()); return false; }
        tbmap::Image img;
        img.w = 160;
        img.h = 120;
        img.rgba.resize((size_t)img.w * img.h);
        for (int y = 0; y < img.h; y++)
            for (int x = 0; x < img.w; x++) {
                u32 r = 0, g = 0, b = 0;
                for (int k = 0; k < 16; k++) {
                    const u16 p = pic[(size_t)(y * 4 + k / 4) * 640 + x * 4 + k % 4];
                    r += (p & 31) * 255 / 31; g += ((p >> 5) & 31) * 255 / 31; b += ((p >> 10) & 31) * 255 / 31;
                }
                img.rgba[(size_t)y * img.w + x] = r / 16 | (g / 16) << 8 | (b / 16) << 16 | 0xFF000000u;
            }
        const std::vector<u8> png = tbmap::png_write(img);
        if (FILE* f = fopen((dir + PATH_SEP + name + ".png").c_str(), "wb")) { fwrite(png.data(), 1, png.size(), f); fclose(f); return true; }
        return false;
    };
    int n = 0;
    std::vector<u8> e;
    for (u32 f = 0; f < EXTRA_FILE; f++) n += dat_entry(dat_layout().levels + f, e) && write(e, "map_" + std::to_string(f));
    for (u32 m = 0; m < s_extras; m++) n += write(s_extra_data[m], "map_" + std::to_string(EXTRA_FILE + m));
    for (const Pack& p : s_packs) n += write(p.map.level, "custom_" + p.map.id);
    const bool eu = strcmp(game_region(), "Europe") == 0;
    const int cw = 160, ch = eu ? 128 : 120;
    if (const u32 base = cover_base())
        for (const auto& c : kCoverOf) {
            std::vector<u32> rgba;
            int w, h;
            if (dat_entry(base + (u32)c[1], e) && tim15_rgba(e, rgba, w, h))
                n += write_scaled(dir + PATH_SEP + "cover_" + std::to_string(c[0]) + ".png", rgba, w, h, cw, ch);
            else plog("map pictures: cover_%d: entry %u is not a loading picture\n", c[0], base + (u32)c[1]);
        }
    for (const Pack& p : s_packs)
        if (!p.map.loading.empty())
            n += write_scaled(dir + PATH_SEP + "cover_custom_" + p.map.id + ".png", p.map.loading, p.map.loading_w, p.map.loading_h, cw, ch);
    plog("map pictures: %d written to %s\n", n, dir.c_str());
    return n;
}

std::string cd_pack_id(u32 file) { const Pack* p = pack_of(file); return p ? p->map.id : ""; }
// a file of the disc copied as it is to path (streamed: BUDDIES.DAT is ~190 MB); false if it is not there or cannot be
// written
static bool cd_copy_file(const char* name, const std::string& path) {
    u32 lba, size;
    if (!cd_find_file(name, lba, size)) return false;
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    u8 raw[2352];
    bool ok = true;
    for (u32 o = 0; o < size && ok; o += 2048) {
        ok = read_disc_sector(lba + o / 2048, raw) && fwrite(raw + 24, 1, std::min<u32>(2048, size - o), f) == std::min<u32>(2048, size - o);
    }
    fclose(f);
    return ok;
}

// --editor-data DIR (the launcher's level editor): the disc's files the editor reads, as its setup puts them in
// teambudd/estratto/ (BUDDIES.DAT as BUDDIES.DAT.orig, the game's code files, SYSTEM.CNF), and the disc's code in
// DIR/disc.txt; the editor's prepare step unpacks them. The editor knows the European disc's numbering (SCES-02986).
int cd_editor_data(const std::string& dir) {
    const std::string est = dir + PATH_SEP + "estratto";
    make_dirs(est);
    static const char* const kFiles[] = {"SYSTEM.CNF", "SYS.BIN", "ENG.BIN", "GAME.BIN", "OVERLAY.DAT"};
    int n = 0;
    for (const char* f : kFiles) n += cd_copy_file(f, est + PATH_SEP + f);
    if (!cd_copy_file("BUDDIES.DAT", est + PATH_SEP + "BUDDIES.DAT.orig")) { plog("editor data: no BUDDIES.DAT\n"); return 0; }
    if (FILE* f = fopen((dir + PATH_SEP + "disc.txt").c_str(), "w")) { fprintf(f, "%s\n", game_code()); fclose(f); }
    plog("editor data: BUDDIES.DAT and %d more files of %s in %s\n", n, game_code(), est.c_str());
    return n + 1;
}

int cd_pack_file_by_id(const std::string& id) {
    for (u32 i = 0; i < s_view.size(); i++)
        if (s_packs[s_view[i]].map.id == id) return (int)(EXTRA_FILE + s_extras + i);
    return -1;
}
// the package at a BATTLE SELECT file: its base map, its modes (tbmap::Mode bits, 0 all) and name; false none
bool cd_pack_info(u32 file, u32& base, u32& modes, std::string& name) {
    const Pack* p = pack_of(file);
    if (!p) return false;
    base = (u32)p->map.base;
    modes = p->map.modes;
    name = p->map.name;
    return true;
}
static const Pack* pack_by_hash(u64 hash) {
    for (const Pack& p : s_packs) if (p.map.hash == hash) return &p;
    return nullptr;
}
bool cd_has_pack(u64 hash) { return pack_by_hash(hash) != nullptr; }
// the package's file as it is on disk (to send it), false if it is gone or changed since the start
bool cd_pack_file(u64 hash, std::vector<u8>& out) {
    out.clear();
    const Pack* p = pack_by_hash(hash);
    if (!p) return false;
    if (FILE* f = fopen(p->map.file.c_str(), "rb")) {
        u8 buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0 && out.size() <= tbmap::MAX_PACKAGE_BYTES) out.insert(out.end(), buf, buf + n);
        fclose(f);
    }
    return !out.empty() && tbmap::fnv(out.data(), out.size()) == hash;
}
// at the machine reset that starts (hash: the session's level, 0 none; got: its file when it came from the host) or
// ends (end) an online session: BATTLE SELECT offers that level alone, or every package again. A level from the
// host is kept in maps/ as <id>-<hash>.tbmap (the hash: of the whole file, tbmap::fnv), so it never takes the place
// of this machine's own level of that id, written as <name>.part first and renamed once it is all on disk.
void cd_session_pack(u64 hash, std::vector<u8>&& got, bool end) {
    s_pack_pick = 0;   // the machine starts again: its RAM (the game's index) is new, nothing to put back
    texpack::set_level({});
    if (!got.empty() && !pack_by_hash(hash)) {
        Pack p;
        std::string err;
        const std::string dir = maps_dir();
        if (tbmap::parse(got, dir + PATH_SEP + "(from the host)", p.map, err)) {
            make_dirs(dir);
            char tail[24];
            snprintf(tail, sizeof tail, "-%016llx.tbmap", (unsigned long long)hash);
            p.map.file = dir + PATH_SEP + p.map.id + tail;
            const std::string part = p.map.file + ".part";
            bool saved = false;
            if (FILE* f = fopen(part.c_str(), "wb")) {
                saved = fwrite(got.data(), 1, got.size(), f) == got.size();
                saved = fclose(f) == 0 && saved;
            }
            if (!saved || !file_move(part, p.map.file, MOVE_DURABLE)) {
                file_delete(part);
                plog("cd: the host's custom level could not be kept in %s (it is used for this session)\n", dir.c_str());
            } else {
                // the other copies of that level from a host go (maps/ keeps one copy an id): files that are a host's
                // copy by their hash, with this id inside, and not a level this game has loaded (that one is still
                // read, cd_pack_file: it goes at the next start, where the newest copy is the one kept)
                for (const std::string& f : list_files(dir, ".tbmap")) {
                    const std::string other = dir + PATH_SEP + f;
                    u64 h;
                    if (other == p.map.file || !host_name(other, h)) continue;
                    bool loaded = false;
                    for (const Pack& q : s_packs) loaded = loaded || q.map.file == other;
                    const std::vector<u8> bytes = loaded ? std::vector<u8>() : pack_bytes(other);
                    tbmap::Map m;
                    std::string e;
                    if (!from_host(other, bytes) || !tbmap::parse(bytes, other, m, e) || m.id != p.map.id) continue;
                    file_delete(other);
                    plog("cd: %s removed: another copy of the host's level\n", f.c_str());
                }
            }
            u32 lba = s_pack_lba;
            for (const Pack& q : s_packs) lba = std::max(lba, q.lba + q.sectors);
            if (!lba) {   // the first package of this machine: the sectors past the disc and their header
                u8 raw[2352];
                if (!s_dat && !dat_index("custom levels", s_dat, s_dat_index, &s_dat_size)) return;
                if (read_disc_sector(s_dat, raw)) memcpy(s_pack_head, raw, 24);
                lba = s_pack_lba = std::max<u32>(s_disc_sectors + 150, s_dat + (s_dat_size + 2047) / 2048 + 150);
            }
            pack_build(p);
            p.lba = lba;
            plog("cd: custom level from the host: \"%s\" %s, kept as %s\n", p.map.name.c_str(), p.map.version.c_str(), p.map.file.c_str());
            s_packs.push_back(std::move(p));
            g_extra = true;
        } else {
            plog("cd: the host's custom level is not usable here: %s\n", err.c_str());
        }
    }
    s_view.clear();
    if (end) {
        for (u32 i = 0; i < s_packs.size(); i++) s_view.push_back(i);
    } else if (const Pack* p = pack_by_hash(hash)) {
        s_view.push_back((u32)(p - s_packs.data()));
        plog("cd: online: BATTLE SELECT offers \"%s\" alone, file %u\n", p->map.name.c_str(), cd_session_pack_file());
    }
    // the offered packages' sectors one after the other from the first past the disc: the game's index (RAM) points
    // there, so a session's level sits at the same sectors on every machine, whatever else each one has
    u32 lba = s_pack_lba;
    for (u32 i : s_view) { s_packs[i].lba = lba; lba += s_packs[i].sectors; }
}

// BUDDIES.DAT's index and the level entries (a block of 48, dat_layout), hashed at start: a disc image whose levels
// were edited (the level editor's ISO) has another fingerprint, so it never plays online with the original
static u64 s_dat_hash;
u64 cd_dat_hash() { return s_dat_hash; }
static void cd_dat_levels() {
    if (!s_dat && !dat_index("the disc's levels", s_dat, s_dat_index, &s_dat_size)) return;
    u64 h = tbmap::fnv(s_dat_index.data(), s_dat_index.size());
    std::vector<u8> e;
    for (u32 n = 0; n < LEVEL_BLOCK; n++)
        if (dat_entry(dat_layout().levels + n, e)) h = tbmap::fnv(e.data(), e.size(), h);
    s_dat_hash = h;
    plog("cd: the disc's levels: fnv %016llx\n", (unsigned long long)h);
}

// Four Fords' loading screen. The game shows Quarry's loading picture (BUDDIES.DAT entry 367, uploaded whole to
// (0,0) as the level loads), which has Quarry's name in it. While the 47th map is the one picked, that upload is
// drawn with level_loading()'s picture instead: Four Fords' own ground and objects (trees, rocks, houses) seen as in
// the game (k_fourfords_view, a camera over its north ford), FOUR over FORDS in the game's letters (made the first
// time it is needed, during the load, from the built level and the disc's pictures). Only what the renderer shows
// changes: the VRAM a session shares (gpu.cpp) and the game's RAM keep Quarry's picture, so the game runs the same
// on every machine whatever it shows. The 48th map: the same through k_map48_view (a camera over the ark) with its
// own name (k_map48_name).
static u64 fnv16(const u16* p, size_t n) {
    u64 h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (((h ^ (p[i] & 0xFFu)) * 1099511628211ull) ^ (p[i] >> 8)) * 1099511628211ull;
    return h;
}

const u16* extra_loading(int x, int y, int w, int h, const u16* data) {
    const u32 k = s_extra_pick.load(std::memory_order_relaxed);
    if (!g_extra || !k || x || y || w != 640 || h != 480) return data;
    const u32 m = k - 1;
    static int s_made[EXTRAS];              // 0 not yet, 1 made, -1 failed (Quarry's picture stays)
    static std::vector<u16> s_pic[EXTRAS];  // each map's picture
    static u64 s_quarry;                    // FNV-1a of Quarry's picture as the game uploads it
    if (!s_made[m]) {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<u8> quarry, flog, doggie;
        std::string err;
        const DatLayout& L = dat_layout();
        if (!L.pic_quarry) err = "this disc's loading pictures are not the ones the letters come from";
        else if (!dat_entry(L.pic_quarry, quarry) || !dat_entry(L.pic_flog, flog) || !dat_entry(L.pic_doggie, doggie))
            err = "entries " + std::to_string(L.pic_quarry) + ", " + std::to_string(L.pic_flog) + ", " + std::to_string(L.pic_doggie) + " unreadable";
        else if (m ? level_loading(s_extra_data[m], quarry, flog, doggie, k_map48_name, &k_map48_view, s_pic[m], err)
                   : level_loading(s_extra_data[m], quarry, flog, doggie, k_fourfords_name, &k_fourfords_view, s_pic[m], err)) {
            std::vector<u16> q((size_t)640 * 480);
            for (size_t i = 0; i < q.size(); i++) q[i] = (u16)(quarry[20 + 2 * i] | quarry[21 + 2 * i] << 8);
            s_quarry = fnv16(q.data(), q.size());
        }
        s_made[m] = err.empty() ? 1 : -1;
        const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (s_made[m] > 0) plog("cd: %s: loading picture made, %lld ms\n", EXTRA_TAG[m], ms);
        else plog("cd: %s: no loading picture (%s), Quarry's is shown\n", EXTRA_TAG[m], err.c_str());
    }
    return s_made[m] > 0 && fnv16(data, (size_t)640 * 480) == s_quarry ? s_pic[m].data() : data;
}

std::vector<u8> cd_read_file(const char* name) {
    u32 lba, size;
    std::vector<u8> out;
    if (!cd_find_file(name, lba, size)) return out;
    out.resize(size);
    u8 raw[2352];
    for (u32 o = 0; o < size; o += 2048) {
        cd_read_raw_sector(lba++, raw);
        memcpy(&out[o], raw + 24, std::min<u32>(2048, size - o));
    }
    return out;
}

// ---------------------------------------------------------------- controller state
static u8 bcd(int v) { return (u8)(((v / 10) << 4) | (v % 10)); }
static int unbcd(u8 v) { return (v >> 4) * 10 + (v & 15); }

enum { ST_ERROR = 1, ST_MOTOR = 2, ST_SEEKERR = 4, ST_IDERR = 8, ST_SHELL = 16, ST_READ = 32, ST_SEEK = 64, ST_PLAY = 128 };

static u8 s_index;
static std::deque<u8> s_params, s_resp;
static u8 s_ienable = 0x1F, s_iflag = 0;
static u8 s_stat = ST_MOTOR;
static u8 s_mode = 0;
static u8 s_filter_file, s_filter_chan;
static u32 s_setloc = 0, s_pos = 0;
static bool s_setloc_pending = false;
static bool s_reading = false, s_playing = false;
static bool s_busy = false;
static bool s_muted = false, s_adpcm_mute = false;
static u8 s_vol_ll = 0x80, s_vol_lr = 0, s_vol_rl = 0, s_vol_rr = 0x80;
static u8 s_pvol_ll = 0x80, s_pvol_lr = 0, s_pvol_rl = 0, s_pvol_rr = 0x80;
static u8 s_last_header[8];
static int s_play_track = 0;

static u8 s_sector[2352];
static bool s_sector_ready = false;
static std::vector<u8> s_fifo;
static size_t s_fifo_pos = 0;

struct PendingInt { u8 type; std::vector<u8> resp; u64 due; std::vector<u8> sector; }; // due = earliest cpu time; INT1 carries its sector
static std::deque<PendingInt> s_queue;

// ---------------------------------------------------------------- audio (XA + CD-DA), 44.1 kHz stereo ring
static std::mutex s_audio_mtx;
static std::deque<s16> s_audio; // interleaved L/R

static void audio_push(s16 l, s16 r) {
    s_audio.push_back(l);
    s_audio.push_back(r);
    if (s_audio.size() > 44100 * 2) { s_audio.pop_front(); s_audio.pop_front(); }
}

void cd_get_audio(s16* out, int frames) {
    std::lock_guard<std::mutex> lk(s_audio_mtx);
    for (int i = 0; i < frames; i++) {
        s16 l = 0, r = 0;
        if (s_audio.size() >= 2) { l = s_audio.front(); s_audio.pop_front(); r = s_audio.front(); s_audio.pop_front(); }
        if (s_muted) { l = r = 0; }
        int ol = (l * s_pvol_ll + r * s_pvol_rl) >> 7;
        int orr = (l * s_pvol_lr + r * s_pvol_rr) >> 7;
        out[i * 2] = (s16)std::clamp(ol, -32768, 32767);
        out[i * 2 + 1] = (s16)std::clamp(orr, -32768, 32767);
    }
}

// XA-ADPCM decoder
static s32 s_xa_old[2][2];
static double s_xa_phase = 0;
static s16 s_xa_prev[2];

int g_dbg_xa_peak, g_dbg_cdvol;
static void xa_output(const s16* l, const s16* r, int n, int rate) {
    g_dbg_cdvol = s_pvol_ll | s_pvol_rr << 8 | (s_muted ? 0x10000 : 0) | (s_adpcm_mute ? 0x20000 : 0);
    // resample to 44100 Hz with linear interpolation
    double step = (double)rate / 44100.0;
    std::lock_guard<std::mutex> lk(s_audio_mtx);
    for (int i = 0; i < n;) {
        double t = s_xa_phase;
        s16 a0 = i == 0 ? s_xa_prev[0] : l[i - 1], a1 = l[i];
        s16 b0 = i == 0 ? s_xa_prev[1] : r[i - 1], b1 = r[i];
        audio_push((s16)(a0 + (a1 - a0) * t), (s16)(b0 + (b1 - b0) * t));
        s_xa_phase += step;
        while (s_xa_phase >= 1.0) { s_xa_phase -= 1.0; i++; }
        (void)t;
    }
    if (n) { s_xa_prev[0] = l[n - 1]; s_xa_prev[1] = r[n - 1]; }
    for (int i = 0; i < n; i++) g_dbg_xa_peak = std::max({g_dbg_xa_peak, std::abs((int)l[i]), std::abs((int)r[i])});
}

// A custom level's own battle music (its music.mp3, tbmap.h): it plays in place of a sector of TEAMBUDG.XA, as much
// of it as that sector would have played, so it keeps the pace of the game's stream (and pauses with it). The drive
// reads what it reads with or without it: only the sound changes, never what the game or the other players compute.
static Mp3 s_song;
static u64 s_song_pack;          // the package s_song was opened for (its hash), 0 none
static bool s_song_restart;      // the level was read again (a battle starts): the song from its start
static double s_song_frac;       // the song's frames owed, below one

// the song for the picked package k (1 + index): true when it has one and it plays
static bool song_for(u32 k) {
    if (const u64 h = k ? s_packs[k - 1].map.hash : 0; s_song_pack != h) {
        s_song_pack = h;
        s_song.close();
        s_song_frac = 0;
        if (k && !s_packs[k - 1].map.song.empty()) {
            if (s_song.open(s_packs[k - 1].map.song)) plog("cd: %s: its own music (%d Hz)\n", s_packs[k - 1].map.name.c_str(), s_song.rate());
            else plog("cd: %s: music.mp3 can't be read, the game's track plays\n", s_packs[k - 1].map.name.c_str());
        }
    }
    if (s_song.is_open() && s_song_restart) { s_song.rewind(); s_song_restart = false; s_song_frac = 0; }
    return s_song.is_open();
}

static void song_decode(const u8* raw) {
    const u8 ci = raw[16 + 3];
    const bool stereo = (ci & 3) == 1, eight = ((ci >> 4) & 3) == 1;
    const int rate = ((ci >> 2) & 3) == 1 ? 18900 : 37800;
    const int n = 18 * (eight ? 4 : 8) * 28 / (stereo ? 2 : 1);   // what xa_decode makes of the sector, per side
    s_song_frac += (double)n * s_song.rate() / rate;
    const size_t frames = (size_t)s_song_frac;
    s_song_frac -= (double)frames;
    std::vector<s16> L(frames), R(frames);
    s_song.read(L.data(), R.data(), frames);
    if (!s_adpcm_mute) xa_output(L.data(), R.data(), (int)frames, s_song.rate());
}

static void xa_decode(const u8* raw) {
    const u8* sub = raw + 16;
    u8 ci = sub[3];
    bool stereo = (ci & 3) == 1;
    int rate = ((ci >> 2) & 3) == 1 ? 18900 : 37800;
    bool eight = ((ci >> 4) & 3) == 1;
    static const int K0[4] = {0, 60, 115, 98}, K1[4] = {0, 0, -52, -55};
    std::vector<s16> L, R;
    L.reserve(4032);
    R.reserve(4032);
    const u8* data = raw + 24;
    for (int g = 0; g < 18; g++) {
        const u8* grp = data + g * 128;
        int units = eight ? 4 : 8;
        for (int u = 0; u < units; u++) {
            u8 hdr = grp[4 + u];
            int shift = hdr & 0x0F;
            if (shift > 12) shift = 9;
            int filt = (hdr >> 4) & 3;
            int ch = stereo ? (u & 1) : 0;
            s32& o1 = s_xa_old[ch][0];
            s32& o2 = s_xa_old[ch][1];
            s16 out[28];
            for (int j = 0; j < 28; j++) {
                const u8* wd = grp + 16 + j * 4;
                s32 smp;
                if (eight) smp = (s16)(wd[u] << 8);
                else smp = (s16)(((wd[u / 2] >> ((u & 1) * 4)) & 0xF) << 12);
                smp >>= shift;
                smp += (o1 * K0[filt] + o2 * K1[filt] + 32) >> 6;
                smp = std::clamp(smp, -32768, 32767);
                o2 = o1;
                o1 = smp;
                out[j] = (s16)smp;
            }
            if (stereo) {
                if (u & 1) R.insert(R.end(), out, out + 28);
                else L.insert(L.end(), out, out + 28);
            } else {
                L.insert(L.end(), out, out + 28);
            }
        }
    }
    if (!stereo) R = L;
    size_t n = std::min(L.size(), R.size());
    if (!s_adpcm_mute) xa_output(L.data(), R.data(), (int)n, rate);
}

// ---------------------------------------------------------------- interrupts
static void update_irq() {
    if (s_iflag & s_ienable & 0x1F) irq_raise(IRQ_CDROM);
}

static void deliver_next(int) {
    if (g_settings.log_level >= 3) plog("cd deliver: iflag=%02X ien=%02X queue=%zu at %llu (sr=%08X depth=%d)\n", s_iflag, s_ienable, s_queue.size(), cpu_now(), g_cpu.cop0[12], g_exception_depth);
    if (s_iflag & 7) return; // previous interrupt not acknowledged yet
    if (s_queue.empty()) return;
    PendingInt p = s_queue.front();
    s_queue.pop_front();
    s_resp.assign(p.resp.begin(), p.resp.end());
    if (p.type == 1 && !p.sector.empty()) { memcpy(s_sector, p.sector.data(), 2352); memcpy(s_last_header, s_sector + 12, 8); s_sector_ready = true; }
    s_iflag = (s_iflag & ~7) | p.type;
    if (p.type == 3) s_busy = false;
    update_irq();
}

static void schedule_delivery() {
    if (s_queue.empty() || (s_iflag & 7) || sched_active(EV_CDROM_CMD)) return;
    u64 now = cpu_now(), due = s_queue.front().due;
    sched_set(EV_CDROM_CMD, due > now + 500 ? due - now : 500, deliver_next);
}

static void push_int(u8 type, std::vector<u8> resp, u64 delay) {
    u64 due = cpu_now() + delay;
    if (!s_queue.empty() && s_queue.back().due > due) due = s_queue.back().due;
    s_queue.push_back({type, std::move(resp), due});
    schedule_delivery();
}

static u8 stat() {
    u8 s = s_stat & ~(ST_READ | ST_PLAY | ST_SEEK);
    if (s_reading) s |= ST_READ;
    if (s_playing) s |= ST_PLAY;
    return s;
}

// Sectors that only fill the game's memory come FAST_READ times as fast as the drive's speed: a ReadN (not ReadS, the
// movies) with no XA sound in the stream (mode bit 0x40: the music plays at its own pace), and every sector of a custom
// level (past the disc). The game's loads take a fraction of the time, in emulated frames too, so also without
// fast_loading and online. The drive waits for the game when it has not taken them (ev_read): none is lost.
static const u64 FAST_READ = 8;
static bool s_read_n;   // the read under way is a ReadN
static bool fast_sector() {
    return (s_read_n && !(s_mode & 0x40)) || (s_pack_pick.load(std::memory_order_relaxed) && s_pos >= s_pack_lba);
}
static u64 sector_period() {
    const u64 p = (s_mode & 0x80) ? CPU_HZ / 150 : CPU_HZ / 75;
    return s_reading && fast_sector() ? p / FAST_READ : p;
}

// ---------------------------------------------------------------- sector reading
static void ev_read(int);

static int track_of(u32 lba) {
    int t = 1;
    for (auto& tr : s_tracks) if (lba >= tr.start - (tr.num > 1 ? 150 : 0)) t = tr.num;
    return t;
}

static void ev_read(int) {
    if (!s_reading && !s_playing) return;
    sched_set(EV_CDROM_READ, sector_period(), ev_read);
    // a fast sector (sector_period): when the game has not taken the 8 the drive holds, the drive waits for it instead
    // of losing one, else the game finds what it read wrong and reads it again, over and over on a busy machine
    if (!s_playing && fast_sector()) {
        int held = 0;
        for (auto& q : s_queue) if (q.type == 1) held++;
        if (held >= 8) return;
    }
    u8 raw[2352];
    cd_read_raw_sector(s_pos, raw);
    u32 lba = s_pos++;
    if (g_settings.log_level >= 3) plog("cd read lba %u%s\n", lba, s_playing ? " (audio)" : "");
    if (s_playing) {
        // CD-DA: 588 stereo frames per sector
        {
            std::lock_guard<std::mutex> lk(s_audio_mtx);
            const s16* smp = (const s16*)raw;
            for (int i = 0; i < 588; i++) audio_push(smp[i * 2], smp[i * 2 + 1]);
        }
        if ((s_mode & 0x04) && (lba % 10) == 0) {
            u32 abs = lba + 150;
            int tn = track_of(lba);
            u32 rel = lba - s_tracks[std::max(0, tn - 1)].start;
            bool use_abs = (lba / 10) & 1;
            u32 v = use_abs ? abs : rel;
            u8 mm = bcd(v / 75 / 60), ss = bcd((v / 75) % 60), ff = bcd(v % 75);
            push_int(1, {stat(), bcd(tn), 1, mm, (u8)(use_abs ? ss : ss | 0x80), ff, 0, 0}, 1000);
        }
        int tn = track_of(lba);
        const Track& tr = s_tracks[std::max(0, tn - 1)];
        if ((s_mode & 0x02) && s_pos >= tr.start + tr.length) {
            s_playing = false;
            push_int(4, {stat()}, 1000);
        }
        return;
    }
    memcpy(s_last_header, raw + 12, 8);
    const u8* sub = raw + 16;
    bool form2 = (sub[2] & 0x20) != 0, audio = (sub[2] & 0x04) != 0, rt = (sub[2] & 0x40) != 0;
    (void)rt;
    if ((s_mode & 0x40) && form2 && audio) {
        u8 chan = s_filter_chan;
        const u32 k = s_pack_pick.load(std::memory_order_relaxed);
        const bool battle_music = k && lba >= s_music_lba && lba < s_music_lba + s_music_sectors;
        // a custom level's music (format 2): its track of the battle music's 8 channels instead of the base map's
        if (battle_music && s_packs[k - 1].map.music >= 0) {
            chan = (u8)s_packs[k - 1].map.music;
            static u32 s_told;
            if (s_told != k) { s_told = k; plog("cd: %s: music track %u instead of %u\n", s_packs[k - 1].map.name.c_str(), chan, s_filter_chan); }
        }
        if (!(s_mode & 0x08) || (sub[0] == s_filter_file && sub[1] == chan)) {
            if (battle_music && song_for(k)) song_decode(raw);   // its own music.mp3
            else xa_decode(raw);
        }
        return;
    }
    // a sector of the picked package's level: a battle on it starts, its own music from the beginning
    if (s_pack_pick.load(std::memory_order_relaxed) && lba >= s_pack_lba) s_song_restart = true;
    if ((s_mode & 0x08) && form2 && audio) return;
    // the drive buffers sectors until the host takes them; each INT1 hands over the next one
    int buffered = 0;
    for (auto& q : s_queue) if (q.type == 1) buffered++;
    if (buffered >= 8) {
        for (auto it = s_queue.begin(); it != s_queue.end(); ++it)
            if (it->type == 1) { s_queue.erase(it); break; } // overrun: the oldest sector is lost
    }
    u64 due = cpu_now() + 100;
    if (!s_queue.empty() && s_queue.back().due > due) due = s_queue.back().due;
    s_queue.push_back({1, {stat()}, due, std::vector<u8>(raw, raw + 2352)});
    schedule_delivery();
}

static void start_reading() {
    s_reading = true;
    s_playing = false;
    u64 delay = sector_period();
    if (s_setloc_pending) { s_pos = s_setloc; s_setloc_pending = false; delay += 30000; }
    sched_set(EV_CDROM_READ, delay, ev_read);
}

// ---------------------------------------------------------------- commands
static void command(u8 cmd) {
    std::vector<u8> p(s_params.begin(), s_params.end());
    s_params.clear();
    const u64 ACK = 20000;
    s_busy = true;
    if (g_settings.log_level >= 2) {
        char pb[64] = "";
        for (size_t k = 0; k < p.size() && k < 8; k++) snprintf(pb + strlen(pb), 8, " %02X", p[k]);
        plog("cd cmd %02X%s (pos %u mode %02X)\n", cmd, pb, s_pos, s_mode);
    }
    switch (cmd) {
    case 0x01: push_int(3, {stat()}, ACK); break;
    case 0x02:
        if (p.size() >= 3) {
            s_setloc = msf_to_lba(unbcd(p[0]), unbcd(p[1]), unbcd(p[2]));
            s_setloc = s_setloc >= 150 ? s_setloc - 150 : 0;
            s_setloc_pending = true;
        }
        push_int(3, {stat()}, ACK);
        break;
    case 0x03: { // Play
        int tn = p.empty() ? 0 : unbcd(p[0]);
        if (tn > 0 && tn <= (int)s_tracks.size()) { s_pos = s_tracks[tn - 1].start; s_setloc_pending = false; }
        else if (s_setloc_pending) { s_pos = s_setloc; s_setloc_pending = false; }
        s_play_track = track_of(s_pos);
        s_reading = false;
        s_playing = true;
        push_int(3, {stat()}, ACK);
        sched_set(EV_CDROM_READ, sector_period(), ev_read);
        break;
    }
    case 0x04: case 0x05: push_int(3, {stat()}, ACK); break;
    case 0x06: case 0x1B: // ReadN / ReadS
        s_read_n = cmd == 0x06;
        start_reading();
        push_int(3, {stat()}, ACK);
        break;
    case 0x07: s_stat |= ST_MOTOR; push_int(3, {stat()}, ACK); push_int(2, {stat()}, 300000); break;
    case 0x08:
        s_reading = s_playing = false;
        sched_cancel(EV_CDROM_READ);
        push_int(3, {stat()}, ACK);
        s_stat &= ~ST_MOTOR;
        push_int(2, {stat()}, 300000);
        break;
    case 0x09: { // Pause
        bool was = s_reading || s_playing;
        push_int(3, {stat()}, ACK);
        s_reading = s_playing = false;
        sched_cancel(EV_CDROM_READ);
        for (auto it = s_queue.begin(); it != s_queue.end();) { if (it->type == 1) it = s_queue.erase(it); else ++it; }
        push_int(2, {stat()}, was ? 200000 : 9000);
        break;
    }
    case 0x0A: // Init
        s_mode = 0;
        s_reading = s_playing = false;
        sched_cancel(EV_CDROM_READ);
        s_stat = ST_MOTOR;
        push_int(3, {stat()}, 60000);
        push_int(2, {stat()}, 120000);
        break;
    case 0x0B: s_muted = true; push_int(3, {stat()}, ACK); break;
    case 0x0C: s_muted = false; push_int(3, {stat()}, ACK); break;
    case 0x0D:
        if (p.size() >= 2) { s_filter_file = p[0]; s_filter_chan = p[1]; }
        push_int(3, {stat()}, ACK);
        break;
    case 0x0E: if (!p.empty()) s_mode = p[0]; push_int(3, {stat()}, ACK); break;
    case 0x0F: push_int(3, {stat(), s_mode, 0, s_filter_file, s_filter_chan}, ACK); break;
    case 0x10: push_int(3, std::vector<u8>(s_last_header, s_last_header + 8), ACK); break;
    case 0x11: {
        u32 lba = s_pos;
        int tn = track_of(lba);
        const Track& tr = s_tracks[std::max(0, tn - 1)];
        u32 rel = lba >= tr.start ? lba - tr.start : tr.start - lba;
        u32 abs = lba + 150;
        push_int(3, {bcd(tn), 1, bcd(rel / 75 / 60), bcd((rel / 75) % 60), bcd(rel % 75), bcd(abs / 75 / 60), bcd((abs / 75) % 60), bcd(abs % 75)}, ACK);
        break;
    }
    case 0x12: push_int(3, {stat()}, ACK); push_int(2, {stat()}, 100000); break;
    case 0x13: push_int(3, {stat(), 1, bcd((int)s_tracks.size())}, ACK); break;
    case 0x14: {
        int tn = p.empty() ? 0 : unbcd(p[0]);
        u32 lba = tn == 0 ? s_disc_sectors : (tn <= (int)s_tracks.size() ? s_tracks[tn - 1].start : 0);
        lba += 150;
        push_int(3, {stat(), bcd(lba / 75 / 60), bcd((lba / 75) % 60)}, ACK);
        break;
    }
    case 0x15: case 0x16: // SeekL / SeekP
        s_reading = s_playing = false;
        sched_cancel(EV_CDROM_READ);
        if (s_setloc_pending) { s_pos = s_setloc; s_setloc_pending = false; }
        push_int(3, {stat()}, ACK);
        push_int(2, {stat()}, 120000);
        break;
    case 0x19: {
        u8 sub = p.empty() ? 0 : p[0];
        if (sub == 0x20) push_int(3, {0x94, 0x09, 0x19, 0xC0}, ACK);
        else push_int(3, {stat()}, ACK);
        break;
    }
    case 0x1A: // GetID: licensed NTSC-U data disc
        push_int(3, {stat()}, ACK);
        push_int(2, {0x02, 0x00, 0x20, 0x00, 'S', 'C', 'E', 'A'}, 33000);
        break;
    case 0x1C: push_int(3, {stat()}, ACK); break;
    case 0x1E: push_int(3, {stat()}, ACK); push_int(2, {stat()}, 500000); break;
    default:
        log_once(("cd" + std::to_string(cmd)).c_str(), "cd: unknown command %02X\n", cmd);
        push_int(5, {(u8)(stat() | ST_ERROR), 0x40}, ACK);
        break;
    }
}

void cd_init() {
    s_index = 0;
    s_params.clear();
    s_resp.clear();
    s_queue.clear();
    s_iflag = 0;
    s_ienable = 0x1F; // the BIOS leaves CD interrupts enabled after boot
    s_stat = ST_MOTOR;
    // the rest as at power-on too: cd_init is also the soft reset that starts an online session (the disc stays open)
    s_mode = 0;
    s_filter_file = s_filter_chan = 0;
    s_setloc = s_pos = 0;
    s_setloc_pending = false;
    s_reading = s_playing = false;
    s_busy = false;
    // a Four Fords pick of offline play is not the map of the session this reset may start (BATTLE SELECT picks
    // again): without this, this machine would read the built level where the others read Quarry's
    if (const u32 k = s_extra_pick.exchange(0)) plog("cd: %s: not picked (reset)\n", EXTRA_TAG[k - 1]);
    s_muted = s_adpcm_mute = false;
    s_vol_ll = 0x80; s_vol_lr = 0; s_vol_rl = 0; s_vol_rr = 0x80;
    s_pvol_ll = 0x80; s_pvol_lr = 0; s_pvol_rl = 0; s_pvol_rr = 0x80;
    memset(s_last_header, 0, sizeof s_last_header);
    s_play_track = 0;
    memset(s_sector, 0, sizeof s_sector);
    s_sector_ready = false;
    s_fifo.clear();
    s_fifo_pos = 0;
    {
        std::lock_guard<std::mutex> lk(s_audio_mtx);
        s_audio.clear();
    }
    memset(s_xa_old, 0, sizeof s_xa_old);
    s_xa_phase = 0;
    memset(s_xa_prev, 0, sizeof s_xa_prev);
}

static u8 cd_read_impl(u32 off);
u8 cd_read(u32 off) {
    u8 v = cd_read_impl(off);
    if (g_settings.log_level >= 4) plog("cd r%u.%u = %02X\n", off, s_index, v);
    return v;
}
static u8 cd_read_impl(u32 off) {
    switch (off) {
    case 0: {
        u8 v = s_index;
        if (!s_xa_old[0][0] && false) v |= 4;
        if (s_params.empty()) v |= 8;
        if (s_params.size() < 16) v |= 16;
        if (!s_resp.empty()) v |= 32;
        if (s_fifo_pos < s_fifo.size()) v |= 64;
        if (s_busy) v |= 128;
        return v;
    }
    case 1: {
        if (s_resp.empty()) return 0;
        u8 v = s_resp.front();
        s_resp.pop_front();
        return v;
    }
    case 2: {
        if (s_fifo_pos < s_fifo.size()) return s_fifo[s_fifo_pos++];
        return 0;
    }
    case 3:
        if (s_index & 1) return s_iflag | 0xE0;
        return s_ienable | 0xE0;
    }
    return 0;
}

void cd_write(u32 off, u8 v) {
    if (g_settings.log_level >= 3) plog("cd w%u.%u = %02X\n", off, s_index, v);
    switch (off) {
    case 0: s_index = v & 3; return;
    case 1:
        switch (s_index) {
        case 0: command(v); break;
        case 3: s_vol_rr = v; break;
        default: break;
        }
        return;
    case 2:
        switch (s_index) {
        case 0: if (s_params.size() < 16) s_params.push_back(v); break;
        case 1: s_ienable = v & 0x1F; update_irq(); break;
        case 2: s_vol_ll = v; break;
        case 3: s_vol_rl = v; break;
        }
        return;
    case 3:
        switch (s_index) {
        case 0:
            if (v & 0x80) {
                // a second request while the fifo still holds data is ignored
                if (s_sector_ready && s_fifo_pos >= s_fifo.size()) {
                    size_t sz = (s_mode & 0x20) ? 2340 : 2048;
                    const u8* src = (s_mode & 0x20) ? s_sector + 12 : s_sector + 24;
                    s_fifo.assign(src, src + sz);
                    s_fifo_pos = 0;
                }
            } else {
                s_fifo.clear();
                s_fifo_pos = 0;
            }
            break;
        case 1:
            if (g_settings.log_level >= 3 && (s_iflag & 7)) plog("cd ack int%d at %llu (sr=%08X depth=%d)\n", s_iflag & 7, cpu_now(), g_cpu.cop0[12], g_exception_depth);
            s_iflag &= ~(v & 0x1F);
            if (v & 0x40) s_params.clear();
            if (!(s_iflag & 7)) schedule_delivery(); // next queued interrupt follows the acknowledge
            break;
        case 2: s_vol_lr = v; break;
        case 3:
            s_adpcm_mute = v & 1;
            if (v & 0x20) { s_pvol_ll = s_vol_ll; s_pvol_lr = s_vol_lr; s_pvol_rl = s_vol_rl; s_pvol_rr = s_vol_rr; }
            break;
        }
        return;
    }
}

u32 cd_fifo_remaining() { return s_fifo_pos < s_fifo.size() ? (u32)(s_fifo.size() - s_fifo_pos) : 0; }

u32 cd_dma_read() {
    u32 v = 0;
    for (int i = 0; i < 4; i++) {
        u8 b = s_fifo_pos < s_fifo.size() ? s_fifo[s_fifo_pos++] : 0;
        v |= (u32)b << (i * 8);
    }
    return v;
}

void cd_dma_read_block(u8* dst, u32 bytes) {
    for (u32 i = 0; i < bytes; i++) dst[i] = s_fifo_pos < s_fifo.size() ? s_fifo[s_fifo_pos++] : 0;
}
