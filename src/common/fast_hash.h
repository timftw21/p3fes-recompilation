#pragma once
// A fast 64-bit hash of a byte range, for noticing that memory changed (the decoded-mesh cache's key, the raster
// residency check). Not cryptographic, and not stored anywhere: it may change between builds.
//
// The range is read 32 bytes at a time as four 64-bit lanes (AVX2; the build targets x86-64-v3). Each lane of a block
// adds `lo32(x ^ key) * hi32(x ^ key) + swap32(x)` to its accumulator, where the key is an odd constant per lane plus
// the block's number times another (so the sum is not the same when two blocks change places). Four accumulators take
// every fourth block (their dependency chains overlap; they are summed at the end, which is the same total as one
// accumulator would reach). The tail is zero padded into one last block, and the length, the seed and the four lanes go
// through a multiplicative mix and a final avalanche. run --selftest graphics (run_selftest_graphics.cpp) checks it against
// the same function in plain scalar code at every length, and for sensitivity to every bit.

#include <immintrin.h>

#include "common/bytes.h"

namespace p3fes {

namespace fast_hash {

inline constexpr u64 kLaneKey[4] = {0x243F6A8885A308D3ull, 0x13198A2E03707344ull, 0xA4093822299F31D0ull, 0x082EFA98EC4E6C89ull};
inline constexpr u64 kLaneStep[4] = {0x9E3779B97F4A7C15ull, 0xBF58476D1CE4E5B9ull, 0x94D049BB133111EBull, 0xD6E8FEB86659FD93ull};
inline constexpr u64 kLength = 0x9E3779B185EBCA87ull, kLaneMix = 0xC2B2AE3D27D4EB4Full;

// The last mix: the lanes and the length folded into one word, then an avalanche (the splitmix64 finaliser).
constexpr u64 finish(u64 seed, u64 size, const u64 lanes[4]) {
    u64 h = (seed ^ (size * kLength)) + kLength;
    for (u32 i = 0; i < 4; ++i) {
        h = (h ^ lanes[i]) * kLaneMix;
        h ^= h >> 29;
    }
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBull;
    h ^= h >> 31;
    return h;
}

inline __m256i lanes_of(const u64 v[4]) {
    return _mm256_set_epi64x(static_cast<long long>(v[3]), static_cast<long long>(v[2]), static_cast<long long>(v[1]),
                             static_cast<long long>(v[0]));
}

inline __m256i block(__m256i acc, const u8* p, __m256i key) {
    const __m256i x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    const __m256i t = _mm256_xor_si256(x, key);
    const __m256i product = _mm256_mul_epu32(t, _mm256_srli_epi64(t, 32)); // low half times high half of each lane
    const __m256i swapped = _mm256_shuffle_epi32(x, _MM_SHUFFLE(2, 3, 0, 1)); // the two halves of each lane swapped
    return _mm256_add_epi64(acc, _mm256_add_epi64(product, swapped));
}

} // namespace fast_hash

inline u64 hash_wide(const void* data, size_t size, u64 seed = 0) {
    using namespace fast_hash;
    const u8* p = static_cast<const u8*>(data);
    const __m256i step = lanes_of(kLaneStep), step4 = _mm256_slli_epi64(step, 2);
    __m256i key0 = lanes_of(kLaneKey);
    __m256i key1 = _mm256_add_epi64(key0, step), key2 = _mm256_add_epi64(key1, step), key3 = _mm256_add_epi64(key2, step);
    __m256i a0 = _mm256_setzero_si256(), a1 = a0, a2 = a0, a3 = a0;
    size_t left = size;
    for (; left >= 128; left -= 128, p += 128) {
        a0 = block(a0, p, key0), a1 = block(a1, p + 32, key1), a2 = block(a2, p + 64, key2), a3 = block(a3, p + 96, key3);
        key0 = _mm256_add_epi64(key0, step4), key1 = _mm256_add_epi64(key1, step4);
        key2 = _mm256_add_epi64(key2, step4), key3 = _mm256_add_epi64(key3, step4);
    }
    for (; left >= 32; left -= 32, p += 32) {
        a0 = block(a0, p, key0);
        key0 = _mm256_add_epi64(key0, step);
    }
    if (left) {
        alignas(32) u8 tail[32] = {};
        std::memcpy(tail, p, left);
        a1 = block(a1, tail, key0);
    }
    alignas(32) u64 lanes[4];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), _mm256_add_epi64(_mm256_add_epi64(a0, a1), _mm256_add_epi64(a2, a3)));
    return finish(seed, size, lanes);
}

} // namespace p3fes
