#include "mods/files.h"

namespace p3fes::mods {

bool is_archive(std::string_view name) {
    return name.ends_with(".pak") || name.ends_with(".pac") || name.ends_with(".bin") ||
           name.ends_with(".arc") || name.ends_with(".spr");
}

namespace {

// A name in an Atlus archive is a key, never a host path. Some original keys
// start with "../" (for example the status sprites in FACILITY/PSS_BOOK.PAK).
std::string key(std::string_view name) {
    std::string result = lower(name);
    std::ranges::replace(result, '\\', '/');
    while (result.starts_with("../") || result.starts_with("./") || result.starts_with("/"))
        result.erase(0, result.find('/') + 1);
    return result;
}

struct Member {
    std::string name;
    u64 header, size;
};

std::vector<Member> directory(const Source& archive) {
    std::vector<Member> entries;
    for (u64 pos = 0; pos + 256 <= archive->size();) {
        std::array<u8, 256> header;
        archive->read(pos, header);
        const auto name = c_string(std::span(header).first(252));
        if (name.empty()) break;
        const u32 size = load<u32>(header, 252);
        if (name.size() == 252 || size > archive->size() - pos - 256 || entries.size() >= 65536)
            fail("Invalid Atlus archive directory");
        entries.push_back({key(name), pos, size});
        pos += 256 + ((u64(size) + 63) & ~u64{63});
    }
    if (entries.empty()) fail("Expected an Atlus archive");
    return entries;
}

// SPR0 has a table of texture offsets. The fixed-length names are in the
// corresponding TMX headers. Preserve the sprite definitions and inter-file gaps.
std::vector<Member> sprites(const Source& spr) {
    const auto header = read_bytes(spr, 0, 32);
    if (std::memcmp(header.data() + 8, "SPR0", 4)) fail("Expected an SPR0 sprite");
    const u32 count = load<u16>(header, 20), start = load<u32>(header, 24);
    if (start < 32 || start > 1024 * 1024) fail("Invalid sprite table offset");
    const auto table = read_bytes(spr, start, count * 8);
    std::vector<Member> entries;
    std::map<std::string, int> occurrences;
    u64 end = u64(start) + table.size();
    for (u32 i = 0; i < count; ++i) {
        const u32 offset = load<u32>(table, 8 * i + 4);
        const auto tmx = read_bytes(spr, offset, 64);
        const u32 size = load<u32>(tmx, 4);
        if (std::memcmp(tmx.data() + 8, "TMX0", 4) || offset < end || size < 64 || size > spr->size() - offset)
            fail("Invalid sprite texture directory");
        auto name = key(c_string(std::span(tmx).subspan(36)));
        const int index = occurrences[name]++;
        if (index) name += std::format("({})", index);
        entries.push_back({name + ".tmx", offset, size});
        end = u64(offset) + size;
    }
    return entries;
}

Source merge_sprite(const Source& spr, const Files& replacements) {
    const auto entries = sprites(spr);
    if (entries.empty()) fail("Sprite contains no textures");
    const auto header = read_bytes(spr, 0, 32);
    const u32 start = load<u32>(header, 24);
    auto index = std::make_shared<Bytes>(read_bytes(spr, 0, start + entries.size() * 8));
    auto result = std::make_shared<Layout>();
    result->append(index);
    u64 pos = index->size();
    size_t replaced = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& item = entries[i];
        result->append(spr, pos, item.header - pos);
        put32(index->data, start + 8 * i + 4, narrow_size(result->size()));
        if (const auto it = replacements.find(item.name); it != replacements.end()) {
            const auto& texture = it->second;
            const auto h = read_bytes(texture, 0, 64);
            if (std::memcmp(h.data() + 8, "TMX0", 4) || load<u32>(h, 4) > texture->size())
                fail("Invalid TMX texture {}", item.name);
            result->append(texture);
            ++replaced;
        } else {
            result->append(spr, item.header, item.size);
        }
        pos = item.header + item.size;
    }
    if (replaced != replacements.size()) fail("Texture not found in sprite");
    result->append(spr, pos, spr->size() - pos);
    put32(index->data, 16, narrow_size(result->size() - 4));
    return result;
}

} // namespace

Source merge_archive(const Source& archive, const std::string& name, const Files& members) {
    if (name.ends_with(".spr")) return merge_sprite(archive, members);
    const auto entries = directory(archive);
    std::map<std::string, Files> nested;
    for (auto& [path, replacement] : members) {
        const auto direct = std::ranges::find(entries, path, &Member::name);
        if (direct != entries.end()) {
            nested[path][""] = replacement;
            continue;
        }
        const Member* parent = nullptr;
        for (const auto& entry : entries) {
            if (!is_archive(entry.name)) continue;
            const auto stem = entry.name.substr(0, entry.name.rfind('.'));
            if (path.starts_with(stem + "/") || path.starts_with(entry.name + "/")) {
                if (parent) fail("Ambiguous archive member {}", path);
                parent = &entry;
            }
        }
        // Some packages spell the sprite folder differently from the archive.
        // Resolve a TMX by name only when exactly one sprite contains it.
        if (!parent && path.ends_with(".tmx")) {
            const auto texture = path.substr(path.rfind('/') + 1);
            for (const auto& item : entries) {
                if (!item.name.ends_with(".spr")) continue;
                const auto textures = sprites(region(archive, item.header + 256, item.size));
                if (std::ranges::find(textures, texture, &Member::name) == textures.end()) continue;
                if (parent) fail("Ambiguous sprite texture {}", path);
                parent = &item;
            }
            if (parent) {
                nested[parent->name][texture] = replacement;
                continue;
            }
        }
        if (!parent) fail("No member {} in {}", path, name);
        const size_t prefix = path.starts_with(parent->name + "/") ? parent->name.size() : parent->name.rfind('.');
        nested[parent->name][path.substr(prefix + 1)] = replacement;
    }
    auto result = std::make_shared<Layout>();
    u64 pos = 0;
    for (const auto& item : entries) {
        const auto it = nested.find(item.name);
        if (it == nested.end()) continue;
        auto& children = it->second;
        auto file = region(archive, item.header + 256, item.size);
        if (auto direct = children.extract("")) file = std::move(direct.mapped());
        if (!children.empty()) file = merge_archive(file, item.name, children);
        result->append(archive, pos, item.header + 252 - pos);
        std::vector<u8> length(4);
        put32(length, 0, narrow_size(file->size()));
        result->append(std::move(length));
        result->append(file);
        result->pad(64);
        pos = item.header + 256 + ((item.size + 63) & ~u64{63});
    }
    if (pos < archive->size()) result->append(archive, pos, archive->size() - pos);
    return result;
}

} // namespace p3fes::mods
