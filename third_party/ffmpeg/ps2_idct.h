/*
 * PS2 MPEG-1/2 inverse transform for the project's FFmpeg build (LGPL-2.1-or-later).
 * Measured rules and verification: knowledge/movies.md M-IDCT.
 *
 * Each vector processes eight columns (then eight rows) together. The PS2
 * rounds the SUM of the selected cosine weights to 14 fractional bits for
 * each input bit plane. A plain matrix product loses the shared low bits.
 *
 * For each group of four even or odd inputs we evaluated the 16 subsets
 * of cos((2*x+1)*u*pi/16)/sqrt(2), with 1/2 at u=0. Subtracting the sum
 * of individually rounded weights gives corrections of -1, 0 or +1. The
 * masks below apply those corrections in parallel to every bit plane,
 * including the negative weight of the sign bit. E.g. at x=0 the weights
 * for u=2 and 6 sum to 15137, so add the bits they share to 10703+4433.
 */
#pragma clang attribute push(__attribute__((target("avx2"))), apply_to = function)

typedef int32_t PS2Lanes __attribute__((vector_size(32)));
typedef int16_t PS2Words __attribute__((vector_size(16)));

static av_always_inline void ps2_pass(PS2Lanes v[8], int vertical)
{
    const PS2Lanes a = v[1], b = v[3], c = v[5], d = v[7];
    const PS2Lanes sum = (v[0] + v[4]) * 8192;
    const PS2Lanes diff = (v[0] - v[4]) * 8192;
    const PS2Lanes r = v[2] * 10703 + v[6] * 4433 + (v[2] & v[6]);
    const PS2Lanes s = v[2] * 4433 - v[6] * 10703;
    const PS2Lanes even[] = { sum + r, diff + s, diff - s, sum - r };
    const PS2Lanes odd[] = {
         a * 11363 + b * 9633  + c * 6436  + d * 2260  - (a & b & ~(c | d)) + (c & d & ~(a | b)),
        -a * 9633  + b * 2260  + c * 11363 + d * 6436  + ((a | b) & ~c & d),
         a * 6436  - b * 11363 + c * 2260  + d * 9633  + ((a & b) | ((a ^ b) & c & ~d)),
        -a * 2260  + b * 6436  - c * 9633  + d * 11363 + (b & c & ~(a | d)) - (a & d & ~(b | c))
    };

    /* Keep six fractional bits in each sum separately. Odd sums 1 and 3
       use negated weights before truncation, so reverse their signs here. */
    const int shift = vertical ? 8 : 12;
    for (int i = 0; i < 4; ++i) {
        const PS2Lanes e = even[i] >> shift, o = odd[i] >> shift;
        v[i]     = (i & 1) ? e - o : e + o;
        v[7 - i] = (i & 1) ? e + o : e - o;
    }

    /* Columns round to four fractional bits. Rows divide by two, then
       round to integers. Both stages wrap before saturating. */
    const int sign = vertical ? 65536 : 512, limit = vertical ? 32768 : 256;
    for (int i = 0; i < 8; ++i) {
        PS2Lanes z = vertical ? (v[i] + 2) >> 2 : (v[i] + 64) >> 7;
        z = ((z + sign) & (2 * sign - 1)) - sign;
        z = __builtin_elementwise_max(z, (PS2Lanes){0} - limit);
        v[i] = __builtin_elementwise_min(z, (PS2Lanes){0} + (limit - 1));
    }
}

static void ps2_idct(int16_t *block)
{
    PS2Lanes cols[8], rows[8];
    for (int i = 0; i < 8; ++i) {
        PS2Words src;
        memcpy(&src, block + 8 * i, sizeof(src));
        cols[i] = __builtin_convertvector(src, PS2Lanes);
    }
    ps2_pass(cols, 1);
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j)
            rows[i][j] = cols[j][i];
    ps2_pass(rows, 0);
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j)
            block[8 * i + j] = (int16_t)rows[j][i];
}

static void ps2_put(uint8_t *dest, ptrdiff_t stride, int16_t *block)
{
    ps2_idct(block);
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j)
            dest[i * stride + j] = av_clip_uint8(block[i * 8 + j]);
}

static void ps2_add(uint8_t *dest, ptrdiff_t stride, int16_t *block)
{
    ps2_idct(block);
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j)
            dest[i * stride + j] = av_clip_uint8(dest[i * stride + j] + block[i * 8 + j]);
}

#pragma clang attribute pop
