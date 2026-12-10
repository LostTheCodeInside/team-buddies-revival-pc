// tbmap.h - custom levels: the .tbmap package (a zip file) and what the port takes from it.
// The format's reference: docs/TBMAP_FORMAT.md.
//
// A package holds:
//   manifest.json   {"format": 1, "id": "author.map-name", "version": "1.0.0", "name": "...", "author": "...",
//                    "description": "...", "base": 6, "modes": ["deathmatch", "capture"]}
//                   base: the game's BATTLE SELECT map (0-45) whose world the level plays in: its crate contents,
//                   music, rules and player count; modes: the battle types offered (deathmatch, bombball,
//                   domination, capture), each one the base map has (none given: all of them).
//   level.bind      the level: the BIND of a BUDDIES.DAT level entry (TIM, TIM.BND, MDL.BND, PLD, PND, CL2, PTH),
//   or level/       the same files one by one, put together in that order (by their extensions).
//   textures/       <hash>.png: pictures drawn in place of the game's texels while the level is picked (texpack.h).
//   music.mp3       the level's own battle music, played in place of the game's track (cdrom.cpp, mp3.h).
// id: a-z 0-9 . - _, no dot first or last, not a Windows device name (con, nul, com1...): it names the file in maps/.
// Any other file is kept for later formats and the launcher (preview.png ...) and ignored here.
// No code from a package ever runs: it is data the game reads as one of its own levels.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tbmap {

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;

const int FORMAT = 2;                       // the newest manifest format this build reads (docs/TBMAP_FORMAT.md)
const u32 MAX_LEVEL_BYTES = 8u << 20;       // a level's BIND, at most (main RAM is 16 MB, rec.h)
const u32 MAX_PACKAGE_BYTES = 32u << 20;    // a .tbmap file, at most
// A PNG is small on disk and big once read (4 bytes a pixel): a picture is at most PNG_MAX_SIDE on each side, and the
// pictures of one level (its textures/ and loading.png) at most MAX_LEVEL_PIXELS together (4 such pictures, 64 MB
// read). parse() turns a package over either down (the game, the launcher, a level that came from the host);
// png_read reads no bigger picture.
const u32 PNG_MAX_SIDE = 2048;
const u64 MAX_LEVEL_PIXELS = 4ull * PNG_MAX_SIDE * PNG_MAX_SIDE;

enum Mode : u32 { DEATHMATCH = 1, BOMBBALL = 2, DOMINATION = 4, CAPTURE = 8 };

// format 2: one battle BATTLE SELECT offers on the level (a record of its map table, cdrom.cpp)
struct Battle {
    u32 mode = 0;              // one Mode
    int players = 4;           // the most players (2 to 6)
    int rules = -1;            // the game's map (0-45) whose battle of this type gives the rules (its mission script);
                               // -1: the base map's, else the first of the game's maps that has the type
};

struct Map {
    std::string file;          // where it was read from
    std::string id, version, name, author, description;
    int base = -1;             // BATTLE SELECT map the level stands in for
    int made_from = -1;        // the game's level it was made from (0-47; a story level, not base), -1 not said
    u32 modes = 0;             // Mode bits asked for (0: all the base map has); with battles, theirs
    std::vector<Battle> battles;   // format 2: the battles offered (empty: the base map's)
    std::vector<std::pair<int, int>> crates;   // format 2: the 6 crates' toys (normal, mega), 0-179 (TOYS.BIN); empty: the game's
    // format 2: the crate zones' settings, a row per zone in PLD block 3's order: [init0, init1, start0, start1, end0,
    // end1, rate0, rate1, max0, max1] (stream 0 normal crates, 1 mega; game ticks); has_zones false: the base map's
    std::vector<std::array<s32, 10>> zones;
    bool has_zones = false;
    std::vector<std::pair<u32, std::vector<u8>>> rules;          // format 2: rules/<type>.bin, a mission script per Mode
    std::vector<std::pair<std::string, std::vector<u8>>> units;  // format 2: units/ST*.BIN, unit stats by file name
    std::vector<u32> loading;  // format 2: loading.png's pixels (RGBA8), loading_w x loading_h; empty none
    int loading_w = 0, loading_h = 0;
    int music = -1;            // format 2: the battle music, one of the game's 8 tracks (TEAMBUDG.XA's channels); -1 the base map's
    std::vector<u8> song;      // music.mp3: the level's own battle music, in place of the track above; empty none
    std::vector<u8> level;     // the BIND
    std::vector<std::pair<u64, std::vector<u8>>> textures;   // textures/<16 hex digits>.png: texture pictures (texpack.h)
    u64 hash = 0;              // FNV-1a of the whole .tbmap file: the same package on every machine
};

// The files of a zip archive (stored or deflated), by name. False with err set for a damaged or unsupported archive.
bool unzip(const std::vector<u8>& zip, std::vector<std::pair<std::string, std::vector<u8>>>& files, std::string& err);

// Every file of a zip archive in turn: fn(name, mode, bytes), mode the Unix mode its maker stored (0: none, a
// Windows zip), bytes the file's (fn may take them); false from fn stops (err is then fn's). At most max_files
// entries, each at most max_bytes. False with err set for a damaged or unsupported archive.
bool unzip_each(const std::vector<u8>& zip, u32 max_files, u64 max_bytes,
                const std::function<bool(const std::string& name, u32 mode, std::vector<u8>& bytes)>& fn, std::string& err);

// A package from its bytes (file: its name, for messages). False with err set when it is not a usable package.
bool parse(const std::vector<u8>& bytes, const std::string& file, Map& out, std::string& err);

// The .tbmap files in a folder, sorted by name.
std::vector<std::string> list(const std::string& dir);

// A BIND from its files, in the order given, laid out as the game's own: names upper case, the first file right
// after the table, each next one 4-byte aligned after a 4-byte gap, the same
// gap at the end.
std::vector<u8> make_bind(const std::vector<std::pair<std::string, std::vector<u8>>>& files);

u64 fnv(const u8* p, size_t n, u64 h = 1469598103934665603ull);

// Raw deflate data (RFC 1951) into out, at most limit bytes. False for damaged data or more than limit.
bool inflate(const u8* in, size_t n, std::vector<u8>& out, size_t limit);
u32 crc32(const u8* p, size_t n, u32 c = 0);

struct Image { int w = 0, h = 0; std::vector<u32> rgba; };   // RGBA8 (r in the low byte), straight alpha
// pixels (RGBA8) scaled to w x h (nearest) as a 15-bit TIM, the game's loading pictures' kind (640 x 512 on the
// European discs, 640 x 480 on the USA one); black stays black (0 would be transparent)
std::vector<u8> make_tim(const std::vector<u32>& rgba, int pw, int ph, int w, int h);

// PNG (8-bit gray, gray+alpha, RGB, RGBA; palette of 1-8 bits; not interlaced) into img. False for another kind.
bool png_read(const u8* data, size_t n, Image& img);
// a PNG's size from its header, without reading the picture; false: not a PNG
bool png_size(const u8* data, size_t n, u32& w, u32& h);
// img as a PNG (RGBA8, stored without compression)
std::vector<u8> png_write(const Image& img);

}  // namespace tbmap
