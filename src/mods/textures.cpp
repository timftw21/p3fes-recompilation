#include "mods/textures.h"

#include <charconv>
#include <dxgiformat.h>

#define XXH_INLINE_ALL
#include "xxhash.h"

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_MAX_DIMENSIONS 8192
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "render/gs.h"
#include "render/gs_layout.h"

namespace p3fes::mods {
namespace {

template<class T>
bool parse(std::string_view s, T& value) {
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value, 16);
    return ec == std::errc{} && end == s.data() + s.size();
}

// Read the base mip into a D3D-ready buffer before play. BC textures remain
// compressed. Interpret colour as UNORM, even if an editor tagged it as sRGB.
Texture dds(const InputFile& file) {
    std::array<u8, 128> header;
    file.read(0, header);
    auto word = [&](size_t at) { return load<u32>(header, at); };
    if (word(0) != 0x20534444 || word(4) != 124 || word(76) != 32 || word(112))
        fail("Expected a 2D DDS image");
    Texture t{};
    t.width = word(16);
    t.height = word(12);
    if (!t.width || !t.height || t.width > 8192 || t.height > 8192) fail("Invalid DDS dimensions");
    u64 offset = 128;
    const u32 code = word(84);
    if (code == 0x30315844) { // DX10
        std::array<u8, 20> dx;
        file.read(offset, dx);
        if (load<u32>(dx, 4) != 3 || load<u32>(dx, 12) != 1) fail("Unsupported DDS array");
        t.dxgi = load<u32>(dx, 0);
        offset += dx.size();
    } else if (code == 0x31545844) t.dxgi = DXGI_FORMAT_BC1_UNORM;
    else if (code == 0x33545844) t.dxgi = DXGI_FORMAT_BC2_UNORM;
    else if (code == 0x35545844) t.dxgi = DXGI_FORMAT_BC3_UNORM;
    else if (!code && word(88) == 32 && word(96) == 0xff00 && word(104) == 0xff000000) {
        if (word(92) == 0xff && word(100) == 0xff0000) t.dxgi = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (word(92) == 0xff0000 && word(100) == 0xff) t.dxgi = DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    u32 block = 0;
    switch (t.dxgi) {
    case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: t.dxgi = DXGI_FORMAT_BC1_UNORM; block = 8; break;
    case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB: t.dxgi = DXGI_FORMAT_BC2_UNORM; block = 16; break;
    case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB: t.dxgi = DXGI_FORMAT_BC3_UNORM; block = 16; break;
    case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB: t.dxgi = DXGI_FORMAT_BC7_UNORM; block = 16; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: t.dxgi = DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: t.dxgi = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    default: fail("Unsupported DDS pixel format");
    }
    if (block && (t.width % 4 || t.height % 4)) fail("DDS block dimensions must be multiples of four");
    t.pitch = block ? t.width / 4 * block : t.width * 4;
    const size_t length = t.pitch * (block ? t.height / 4 : t.height);
    if (file.size() < offset + length) fail("Truncated DDS image");
    t.pixels.resize(length);
    file.read(offset, t.pixels);
    return t;
}

Texture png(const fs::path& path) {
    if (fs::file_size(path) > 128 * 1024 * 1024) fail("PNG file too large");
    const auto data = read_file(path);
    int w, h, channels;
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &channels, STBI_rgb_alpha), stbi_image_free);
    if (!pixels) fail("Invalid PNG image");
    return {u32(w), u32(h), u32(w) * 4, DXGI_FORMAT_R8G8B8A8_UNORM, {pixels.get(), pixels.get() + w * h * 4}};
}

} // namespace

std::optional<TextureKey> texture_key(std::string_view stem) {
    TextureKey key{};
    const auto first = stem.find('-'), last = stem.rfind('-');
    if (first < 12 || first > 16 || stem.size() - last != 9 || !parse(stem.substr(0, first), key.hash) ||
        !parse(stem.substr(last + 1), key.format)) return {};
    if (first != last && !parse(stem.substr(first + 1, last - first - 1), key.palette)) return {};
    key.format &= ~(1u << 14);
    // A PSMCT24 name also holds TEXA. The game never changes it, so only the format and size identify the texture.
    if ((key.format & 63) == render::psm::CT24) key.format &= 0x3fff;
    return key;
}

void Textures::add(const fs::path& path, const TextureKey& key) {
    auto image = lower(display(path.extension())) == ".dds" ? dds(InputFile(path)) : png(path);
    const u32 width = 1u << ((key.format >> 6) & 15), height = 1u << ((key.format >> 10) & 15);
    if (image.width % width || image.height % height) fail("Expected a whole-number texture scale");
    images.insert_or_assign(key, std::move(image));
}

bool Textures::uses(u32 format) const {
    const auto it = images.lower_bound({format, 0, 0});
    return it != images.end() && it->first.format == format;
}

const Texture* Textures::find(TextureKey key) const {
    auto it = images.find(key);
    if (it == images.end() && key.palette) it = images.find({key.format, key.hash, 0});
    return it == images.end() ? nullptr : &it->second;
}

u32 texture_format(u32 psm, u32 w, u32 h) {
    if (!std::has_single_bit(w) || !std::has_single_bit(h)) return UINT32_MAX;
    return psm | (std::countr_zero(w) << 6) | (std::countr_zero(h) << 10);
}

// Hash the same 256-byte blocks as a PCSX2 dump, in row-major block order.
// Our source is already linear, so recover only the order within one block.
// Small images use the expanded pixels instead.
u64 texture_hash(u32 psm, u32 w, u32 h, std::span<const u8> pixels) {
    using namespace render;
    const bool t4 = psm == psm::T4, t8 = psm == psm::T8;
    const u32 bw = t4 ? 32 : t8 ? 16 : 8, bh = (t4 || t8) ? 16 : 8;
    const size_t size = size_t(w) * h * (psm::indexed(psm) ? 1 : 4);
    if (pixels.size() < size) return 0;
    if ((!t4 && !t8 && psm != psm::CT32) || w % bw || h % bh) return XXH3_64bits(pixels.data(), size);
    XXH3_state_t state;
    XXH3_64bits_reset(&state);
    for (u32 by = 0; by < h; by += bh) {
        for (u32 bx = 0; bx < w; bx += bw) {
            std::array<u8, 256> block{};
            for (u32 y = 0; y < bh; ++y) {
                const auto* row = pixels.data() + ((by + y) * w + bx) * (t4 || t8 ? 1 : 4);
                for (u32 x = 0; x < bw; ++x) {
                    if (t4) {
                        const u32 n = gs_layout::t4_nibble(x, y, 1);
                        block[n / 2] |= (row[x] & 15) << (4 * (n % 2));
                    } else if (t8) block[gs_layout::t8_byte(x, y, 1)] = row[x];
                    else {
                        const u32 word = y / 2 * 16 + gs_layout::kColumnWords[y % 2][x];
                        std::memcpy(block.data() + word * 4, row + 4 * x, 4);
                    }
                }
            }
            XXH3_64bits_update(&state, block.data(), block.size());
        }
    }
    return XXH3_64bits_digest(&state);
}

u64 palette_hash(std::span<const u32> words, u32 offset, bool four_bit) {
    const u32 count = four_bit ? 16 : 256;
    if (words.empty()) return 0;
    offset %= static_cast<u32>(words.size());
    if (offset + count <= words.size()) return XXH3_64bits(words.data() + offset, count * 4);
    std::array<u32, 256> rotated;
    for (u32 i = 0; i < count; ++i) rotated[i] = words[(offset + i) % words.size()];
    return XXH3_64bits(rotated.data(), count * 4);
}

} // namespace p3fes::mods
