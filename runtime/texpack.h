// texpack.h - texture replacement (hardware renderer): pictures that are drawn in place of the game's own texels.
//
// The renderer finds the texels a primitive draws (its texture page, CLUT and box; gpu_hw.h, the xBR cache) by a
// hash of their colours, the same wherever they sit in VRAM: the 64 x 64 texel square of the page that holds the
// box, or the box itself when it crosses one, with ai_up::PAD texels of its edge around (ai_upscale.h: hash). A PNG
// named after that hash (16 hex digits, "0123456789abcdef.png") is drawn instead, at any size: it covers the same
// square, scaled to the internal resolution.
// Pictures come from the textures/ folder next to the game (TB_TEXTURES: another folder) and, while a custom level
// is picked, from the textures/ folder in its .tbmap (cdrom.cpp); the level's win. TB_TEXTURE_DUMP=<folder> writes
// every square the renderer meets as such a PNG (once per hash): the pictures to redraw.
// Presentation only: nothing here touches the emulated machine, so online play does not depend on it.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace texpack {

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

struct Image { int w = 0, h = 0; std::vector<u32> rgba; };   // straight RGBA8, alpha 0 = transparent

// PNG (8-bit gray, gray+alpha, RGB, RGBA; palette of 1-8 bits; not interlaced) into img. False for another kind.
bool png_read(const u8* data, size_t n, Image& img);
// img as a PNG (RGBA8, stored without compression)
std::vector<u8> png_write(const Image& img);

// main thread, at start: the textures/ folder's pictures (names only; read when first used)
void init(const std::string& base_dir);
// the custom level's pictures (its .tbmap's textures/*.png, by hash), or none (empty)
void set_level(std::vector<std::pair<u64, std::vector<u8>>> pngs);
// anything to look up or dump? (false: the renderer does nothing more than before)
bool active();
// bumped whenever the pictures change (a custom level picked or left): the renderer's cells are drawn again
u32 generation();
// the picture for this hash, nullptr none (a bad PNG counts as none, said once in the log)
const Image* find(u64 hash);
// TB_TEXTURE_DUMP: the square's texels (w x h, straight RGBA8) as <hash>.png, once per hash
void dump(u64 hash, const u32* rgba, int w, int h);

}  // namespace texpack
