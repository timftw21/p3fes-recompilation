#pragma once

#include <atomic>
#include <map>

#include "common/file.h"

namespace p3fes::mods {

// PCSX2's file identity. The old TCC bit does not affect the pixels.
struct TextureKey {
    u32 format;
    u64 hash, palette;
    auto operator<=>(const TextureKey&) const = default;
};

struct Texture {
    u32 width, height, pitch, dxgi;
    std::vector<u8> pixels;
};

struct Textures {
    std::map<TextureKey, Texture> images;
    mutable std::atomic<u64> draws{0};
    void add(const fs::path& path, const TextureKey& key);
    bool uses(u32 format) const;
    const Texture* find(TextureKey key) const;
};

std::optional<TextureKey> texture_key(std::string_view stem);
u32 texture_format(u32 psm, u32 w, u32 h);
u64 texture_hash(u32 psm, u32 w, u32 h, std::span<const u8> pixels);
u64 palette_hash(const std::array<u32, 256>& words, u32 offset, bool four_bit);

} // namespace p3fes::mods
