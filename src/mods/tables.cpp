#include "mods/files.h"

#include "common/json_read.h"

namespace p3fes::mods {
namespace {

constexpr u32 kLimit = 16 * 1024 * 1024;
constexpr std::pair<std::string_view, std::string_view> kTables[] = {
    {"aic", "aicalc"}, {"aif", "aicalc_f"}, {"eff", "effect"}, {"enc", "encount"}, {"enf", "encount_f"},
    {"mdl", "model"}, {"msg", "msg"}, {"psa", "persona"}, {"psf", "persona_f"}, {"skl", "skill"},
    {"skf", "skill_f"}, {"unt", "unit"}, {"unf", "unit_f"}};

u32 number(const JsonValue& patch, std::string_view key) {
    const double value = patch.number_or(key, -1);
    if (!(value >= 0 && value <= kLimit) || value != u32(value)) fail("Invalid {}", key);
    return u32(value);
}

// FES tables store a little-endian byte length before each section. Padding
// aligns the next length word to 16 bytes and isn't included in that length.
void edit(std::vector<u8>& file, u32 section, u32 offset, std::span<const u8> data) {
    size_t start = 0;
    auto aligned = [](size_t end) { return (end + 15) & ~size_t{15}; };
    for (u32 i = 0; i < section; ++i) start = aligned(start + 4 + load<u32>(file, start));
    const size_t length = load<u32>(file, start);
    const size_t end = start + 4 + length;
    if (end > file.size() || data.empty()) fail("Invalid table section {}", section);
    const size_t new_end = start + 4 + offset + data.size();
    if (new_end > end) {
        const size_t next = std::min(file.size(), aligned(end));
        const size_t extra = aligned(new_end) - next;
        if (file.size() + extra > kLimit) fail("Table too large");
        file.insert(file.begin() + next, extra, 0);
        std::fill(file.begin() + end, file.begin() + aligned(new_end), 0);
        put32(file, start, narrow_size(new_end - start - 4));
    }
    std::ranges::copy(data, file.begin() + start + 4 + offset);
}

} // namespace

void apply_table_patch(const fs::path& path, const std::function<Source(const std::string&)>& current, Files& changes) {
    if (fs::file_size(path) > kLimit) fail("Table patch too large");
    const auto bytes = read_file(path);
    std::map<std::string, std::vector<u8>> edited;
    auto table = [&](const std::string& id, bool legacy) -> std::vector<u8>& {
        for (const auto& [code, name] : kTables) {
            if ((legacy ? code : name) != id) continue;
            const auto target = std::format("btl/battle/{}.tbl", name);
            auto [it, fresh] = edited.try_emplace(target);
            if (fresh) {
                const auto source = current(target);
                if (source->size() > kLimit) fail("Table too large");
                it->second = read_bytes(source, 0, source->size());
            }
            return it->second;
        }
        fail("Unknown FES table {}", id);
    };
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (lower(display(path.extension())) == ".tblpatch") {
        if (bytes.size() <= 11) fail("Truncated table patch");
        auto& file = table(lower(text.substr(0, 3)), true);
        const u64 offset = std::byteswap(load<u64>(bytes, 3));
        if (offset > file.size() || bytes.size() - 11 > file.size() - offset) fail("Patch exceeds table");
        std::copy(bytes.begin() + 11, bytes.end(), file.begin() + offset);
    } else {
        if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
        JsonValue doc;
        std::string error;
        if (!json_parse(text, doc, error)) fail("Invalid table patch | {}", error);
        const auto* patches = doc.find("Patches");
        if (doc.number_or("Version", 1) != 1 || !patches || patches->array.empty()) fail("Expected TBP version 1");
        for (const auto& patch : patches->array) {
            auto data = patch.string_or("data");
            std::erase_if(data, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
            const auto decoded = parse_hex(data);
            if (!decoded || decoded->empty()) fail("Invalid hex data");
            edit(table(lower(patch.string_or("tbl")), false), number(patch, "section"), number(patch, "offset"), *decoded);
        }
    }
    for (auto& [name, file] : edited) changes[name] = std::make_shared<Bytes>(std::move(file));
}

} // namespace p3fes::mods
