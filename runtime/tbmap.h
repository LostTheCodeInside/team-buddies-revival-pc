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
// Any other file is kept for later formats and the launcher (preview.png ...) and ignored here.
// No code from a package ever runs: it is data the game reads as one of its own levels.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tbmap {

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

const int FORMAT = 1;                       // the newest manifest format this build reads
const u32 MAX_LEVEL_BYTES = 8u << 20;       // a level's BIND, at most (main RAM is 16 MB, rec.h)
const u32 MAX_PACKAGE_BYTES = 32u << 20;    // a .tbmap file, at most

enum Mode : u32 { DEATHMATCH = 1, BOMBBALL = 2, DOMINATION = 4, CAPTURE = 8 };

struct Map {
    std::string file;          // where it was read from
    std::string id, version, name, author, description;
    int base = -1;             // BATTLE SELECT map the level stands in for
    u32 modes = 0;             // Mode bits asked for (0: all the base map has)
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
// PNG (8-bit gray, gray+alpha, RGB, RGBA; palette of 1-8 bits; not interlaced) into img. False for another kind.
bool png_read(const u8* data, size_t n, Image& img);
// img as a PNG (RGBA8, stored without compression)
std::vector<u8> png_write(const Image& img);

}  // namespace tbmap
