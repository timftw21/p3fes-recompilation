#pragma once
// The GS's memory layouts of PSMT4, PSMT8, PSMCT16 and PSMCT32 as a pure function (DESIGN.txt section 4,
// "Reinterpretation"; knowledge/render_rules.md R-REINTERPRET-T4 and R-REINTERPRET-T8 have the rule and its evidence).
//
// RenderWare's PS2 driver keeps a 4-bit or 8-bit raster's pixels in the order the GS stores them after the raster is
// uploaded as a 16-bit (PSMT4) or 32-bit (PSMT8) image of half the width and half the height and then sampled as
// PSMT4 or PSMT8. There is no GS memory here: this function maps each texel of the sampled image to the byte of the
// uploaded image that holds it, once, when the raster's pixels reach the renderer. The renderer's textures stay linear.
//
// Sources: the GS manual's local memory chapter and ps2tek (page, block and column layouts: page 64 x 32 PSMCT32, 64 x 64
// PSMCT16, 128 x 64 PSMT8, 128 x 128 PSMT4; blocks of 256 bytes numbered in the page by the two tables below; four
// columns of 64 bytes in a block; the odd columns swap the two halves of their words). Checked against the game's own
// font code (0x003b3f90 writes a glyph through a table of exactly this layout: `run --selftest render`).

#include <algorithm>
#include <cstddef>
#include <limits>
#include <vector>

#include "common/bytes.h"

namespace p3fes::render::gs_layout {

// Block numbers of a page: PSMCT16 and PSMT4 (4 blocks wide, 8 high), PSMCT32 and PSMT8 (8 wide, 4 high).
inline constexpr u8 kBlocks16[8][4] = {{0, 2, 8, 10},  {1, 3, 9, 11},  {4, 6, 12, 14},  {5, 7, 13, 15},
                                        {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
inline constexpr u8 kBlocks32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21},
                                       {2, 3, 6, 7, 18, 19, 22, 23},
                                       {8, 9, 12, 13, 24, 25, 28, 29},
                                       {10, 11, 14, 15, 26, 27, 30, 31}};
// The words of a column (8 pixels by 2 rows of PSMCT32; 16 bytes by 4 rows of PSMT8), by row parity and pixel pair.
inline constexpr u8 kColumnWords[2][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}};

// The byte of a PSMT4 image (its address in the GS's memory, relative to its base page) that holds texel (x, y), and
// which nibble of it (the even texel is the low nibble). `pages_per_row` is the image's width in 128-pixel pages.
inline u32 t4_nibble(u32 x, u32 y, u32 pages_per_row) {
    static constexpr u32 kFirst[8] = {0, 8, 32, 40, 64, 72, 96, 104};
    const u32 page = (y / 128) * pages_per_row + x / 128;
    const u32 block = kBlocks16[(y % 128) / 16][(x % 128) / 32];
    const u32 cx = x % 32, cy = y % 16, column = cy / 4, row = cy % 4;
    const u32 swapped = (column & 1) ? cx ^ 4 : cx;
    u32 v = kFirst[swapped % 8] + 2 * (swapped / 8);
    if (row & 1) v += 16;
    if (row & 2) v = (v ^ 64) + 1;
    return page * 16384 + block * 512 + column * 128 + v;
}

// The same for PSMT8: the byte address of texel (x, y) of an image `pages_per_row` 128-pixel pages wide.
inline u32 t8_byte(u32 x, u32 y, u32 pages_per_row) {
    const u32 page = (y / 64) * pages_per_row + x / 128;
    const u32 block = kBlocks32[(y % 64) / 16][(x % 128) / 16];
    const u32 cx = x % 16, cy = y % 16, column = cy / 4, row = cy % 4;
    const u32 swap = (((row >> 1) ^ column) & 1) ? 4 : 0;
    const u32 word = kColumnWords[row & 1][(cx & 7) ^ swap];
    return page * 8192 + block * 256 + column * 64 + word * 4 + ((row >> 1) & 1) + 2 * (cx >> 3);
}

// The pixel (x, y) of an image uploaded as PSMCT16 (`width` pixels wide) and the byte of it that holds byte address A.
inline size_t ct16_offset(u32 address, u32 width) {
    if (!width) return std::numeric_limits<size_t>::max();
    const u32 pages_per_row = 1 + (width - 1) / 64;
    const u32 page = address / 8192, in_page = address % 8192;
    const u32 block = in_page / 256, in_block = in_page % 256, column = in_block / 64, in_column = in_block % 64;
    const u32 half_word = in_column / 2, word = half_word / 2;
    const u32 yy = (word >> 1) & 1, xx = ((word >> 2) << 1 | (word & 1)) + 8 * (half_word & 1);
    u32 bx = 0, by = 0;
    for (u32 r = 0; r < 8; ++r)
        for (u32 c = 0; c < 4; ++c)
            if (kBlocks16[r][c] == block) bx = c, by = r;
    const u32 px = (page % pages_per_row) * 64 + bx * 16 + xx;
    const u32 py = (page / pages_per_row) * 64 + by * 8 + column * 2 + yy;
    if (px >= width) return std::numeric_limits<size_t>::max();
    return (size_t{py} * width + px) * 2 + (address & 1);
}

// The same for PSMCT32 (page 64 x 32).
inline size_t ct32_offset(u32 address, u32 width) {
    if (!width) return std::numeric_limits<size_t>::max();
    const u32 pages_per_row = 1 + (width - 1) / 64;
    const u32 page = address / 8192, in_page = address % 8192;
    const u32 block = in_page / 256, in_block = in_page % 256, column = in_block / 64, in_column = in_block % 64;
    const u32 word = in_column / 4;
    const u32 yy = (word >> 1) & 1, xx = (word >> 2) << 1 | (word & 1);
    u32 bx = 0, by = 0;
    for (u32 r = 0; r < 4; ++r)
        for (u32 c = 0; c < 8; ++c)
            if (kBlocks32[r][c] == block) bx = c, by = r;
    const u32 px = (page % pages_per_row) * 64 + bx * 8 + xx;
    const u32 py = (page / pages_per_row) * 32 + by * 8 + column * 2 + yy;
    if (px >= width) return std::numeric_limits<size_t>::max();
    return (size_t{py} * width + px) * 4 + (address & 3);
}

// R-REINTERPRET-T4 and -T8. `src` holds the raster's pixels as the driver uploads them: a PSMCT16 (psm 0x14) or PSMCT32
// (psm 0x13) image. The level-zero transfer at 0x004efd70 or 0x004f01d8 halves both raster dimensions.
// The output holds the linear texels. An index outside the uploaded rectangle reads as zero.
inline void unswizzle(u32 psm, u32 width, u32 height, const u8* src, size_t src_bytes, std::vector<u8>& out) {
    const bool t4 = psm == 0x14;
    const u32 upload_w = width / 2;
    const u32 pages_per_row = width ? 1 + (width - 1) / 128 : 0;
    src_bytes = std::min(src_bytes, size_t(upload_w) * (height / 2) * (t4 ? 2 : 4));
    out.assign(t4 ? (size_t{width} * height + 1) / 2 : size_t{width} * height, 0);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            if (t4) {
                const u32 nibble = t4_nibble(x, y, pages_per_row);
                const size_t at = ct16_offset(nibble >> 1, upload_w);
                const u8 v = at < src_bytes ? static_cast<u8>((src[at] >> ((nibble & 1) * 4)) & 15) : 0;
                const size_t i = size_t{y} * width + x;
                out[i / 2] = static_cast<u8>(out[i / 2] | v << ((i & 1) * 4));
            } else {
                const size_t at = ct32_offset(t8_byte(x, y, pages_per_row), upload_w);
                out[size_t{y} * width + x] = at < src_bytes ? src[at] : 0;
            }
        }
    }
}

} // namespace p3fes::render::gs_layout
