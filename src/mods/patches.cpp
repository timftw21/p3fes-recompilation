#include "mods/patches.h"

#include <charconv>
#include <set>
#include <sstream>

#include "common/sha256.h"
#include "cpu/layout.h"
#include "recompiler/elf.h"

namespace p3fes::mods {
namespace {

// Bounds of reached instructions in the verified SLUS-21621 build, rounded up
// to the next page. Translation decides which writes below this boundary are code.
constexpr u32 kData = 0x005a2000;
constexpr u32 kImageEnd = 0x009acc80;

u64 parse(std::string_view text, size_t line) {
    if (text.starts_with("0x")) text.remove_prefix(2);
    u64 value;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (ec != std::errc{} || end != text.data() + text.size()) fail("Invalid hex value on line {}", line);
    return value;
}

u32 address(u64 value, size_t size) {
    u32 offset;
    if (value > UINT32_MAX || !layout::ram_offset(u32(value), offset) || offset < 0x80000 ||
        size > layout::kRamSize - offset) fail("Unsupported EE address 0x{:x}", value);
    return offset;
}

std::array<std::string_view, 5> fields(std::string_view line, size_t n) {
    std::array<std::string_view, 5> result;
    for (size_t i = 0; i < 4; ++i) {
        const auto comma = line.find(',');
        if (comma == line.npos) fail("Incomplete patch on line {}", n);
        result[i] = line.substr(0, comma);
        line.remove_prefix(comma + 1);
    }
    result[4] = line;
    return result;
}

// Every aligned word that a write fills.
template <class F>
void each_word(const Write& write, F&& visit) {
    for (u32 at = (write.address + 3) & ~3u; at + 4 <= write.address + write.bytes.size(); at += 4) visit(at);
}

} // namespace

u32 Patches::add(const fs::path& file) {
    if (fs::file_size(file) > 4 * 1024 * 1024) fail("Patch is too large");
    const auto data = read_file(file);
    std::istringstream input(std::string(reinterpret_cast<const char*>(data.data()), data.size()));
    std::vector<Write> parsed;
    Condition test;
    u32 remaining = 0, groups = 0;
    bool needs_code = false, labelled = false;
    size_t n = 0;
    for (std::string line; std::getline(input, line);) {
        ++n;
        if (line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
        if (const auto comment = line.find("//"); comment != line.npos) line.resize(comment);
        std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
        line = lower(line);
        // PCSX2 starts each labelled group afresh and ignores a condition's unused lines.
        if (line.size() > 2 && line.front() == '[' && line.back() == ']') {
            labelled = true;
            remaining = 0;
            continue;
        }
        if (!line.starts_with("patch=")) continue;
        const auto [place, cpu, target, kind, value] = fields(std::string_view(line).substr(6), n);
        if (value.empty() && !remaining) continue; // empty placeholders in published PNACH files
        if (cpu != "ee" || (place != "0" && place != "1" && place != "2")) fail("Unsupported patch on line {}", n);
        if (std::exchange(labelled, false)) ++groups;
        u64 location = parse(target, n);
        std::vector<u8> bytes;
        const bool conditional = remaining && kind == "extended"; // the only lines a condition covers
        if (kind == "bytes") {
            auto raw = parse_hex(value);
            if (!raw || raw->empty()) fail("Invalid byte string on line {}", n);
            bytes = std::move(*raw);
        } else {
            const u64 number = parse(value, n);
            u32 width = kind == "byte" ? 1 : kind == "short" ? 2 : kind == "word" ? 4 : kind == "double" ? 8 : 0;
            if (kind == "extended" && location <= UINT32_MAX && number <= UINT32_MAX) {
                const u32 op = u32(location >> 28);
                location &= 0x0fffffff;
                if (op == 13 || op == 14) {
                    if (remaining) fail("Nested conditions on line {}", n);
                    const u32 bits = op == 13 ? u32(number) :
                        u32((location & 0xffff) | ((location & 0xff0000) << 8) |
                            ((location & 0xf000000) >> 8) | ((number >> 8) & 0xf00000));
                    remaining = std::max(1u, bits >> 24);
                    test.op = (bits >> 20) & 15;
                    const u32 type = (bits >> 16) & 15;
                    if (type > 1 || test.op > 7) fail("Unsupported condition on line {}", n);
                    test.width = type ? 1 : 2;
                    test.value = bits & (type ? 255 : 65535);
                    test.address = address(op == 13 ? location : number & 0xfffffff, test.width);
                    test.block = ++blocks;
                    continue;
                }
                if (op <= 2) width = 1u << op;
            }
            if (!width) fail("Unsupported patch type on line {}", n);
            bytes.resize(width);
            std::memcpy(bytes.data(), &number, width);
        }
        const u32 at = address(location, bytes.size());
        if (at < kData && conditional) fail("Conditional instruction patch on line {}", n);
        if (at < kData || (at >= kImageEnd && at < 0x00b00000 && !conditional)) needs_code = true;
        parsed.push_back({at, std::move(bytes), place != "0", conditional ? test : Condition{}});
        if (conditional) --remaining;
    }
    if (parsed.empty()) fail("Missing patch data");
    writes.insert(writes.end(), std::make_move_iterator(parsed.begin()), std::make_move_iterator(parsed.end()));
    count = writes.size();
    code |= needs_code;
    return groups;
}

void Patches::split() {
    std::vector<Write> words;
    for (auto& write : writes) {
        if ((write.address & 3) + write.bytes.size() <= 4) {
            words.push_back(std::move(write));
            continue;
        }
        const std::span<const u8> bytes(write.bytes);
        for (size_t at = 0; at < bytes.size();) {
            const u32 address = write.address + u32(at);
            const auto part = bytes.subspan(at, std::min<size_t>(4 - (address & 3), bytes.size() - at));
            words.push_back({address, {part.begin(), part.end()}, write.repeat, write.test});
            at += part.size();
        }
    }
    writes = std::move(words);
}

void Patches::drop_code(std::span<const u8> instructions) {
    if (instructions.size() != writes.size()) fail("Invalid code mod cache");
    std::vector<Write> data;
    for (size_t i = 0; i < writes.size(); ++i) {
        auto& write = writes[i];
        if (instructions[i]) continue;
        if (!data.empty() && data.back().address + data.back().bytes.size() == write.address &&
            data.back().repeat == write.repeat && data.back().test.block == write.test.block)
            data.back().bytes.insert(data.back().bytes.end(), write.bytes.begin(), write.bytes.end());
        else data.push_back(std::move(write));
    }
    writes = std::move(data);
}

std::string Patches::id() const {
    if (!code) return {};
    Sha256 hash;
    for (const auto& write : writes) {
        const u32 header[] = {write.address, static_cast<u32>(write.bytes.size()), write.test.width};
        hash.update({reinterpret_cast<const u8*>(header), sizeof(header)});
        hash.update(write.bytes);
    }
    return hex(hash.finish());
}

std::vector<u32> Patches::prepare(EeImage& image) const {
    std::set<u32> supplied;
    std::set<u32> slots;
    for (const auto& write : writes) {
        each_word(write, [&](u32 at) {
            if (at < kData || !image.contains(at, 4)) return;
            const auto old = image.word(at);
            // Replacing an existing string pointer does not create a function.
            if (!old || (old >= 0x100000 && old < kData && !(old & 3))) slots.insert(at);
        });
    }
    for (const auto& write : writes) {
        if (write.test.width || write.address >= 0x00b00000) continue;
        image.overlay(write.address, write.bytes);
        each_word(write, [&](u32 at) { supplied.insert(at); });
    }
    // A new script command can fill an empty callback slot, far outside the
    // original executable's range of function pointers. Both the pointer
    // and its aligned destination must be present in this patch set.
    std::vector<u32> callbacks;
    for (u32 at : slots) {
        if (!supplied.contains(at)) continue;
        const u32 target = image.word(at);
        if (supplied.contains(target) && (target >= kData || target < 0x100000))
            callbacks.push_back(target);
    }
    return callbacks;
}

bool Condition::matches(const u8* ram) const {
    if (!width) return true;
    const u32 actual = width == 1 ? ram[address] : load<u16>(ram + address);
    switch (op) {
    case 0: return actual == value;
    case 1: return actual != value;
    case 2: return actual < value;
    case 3: return actual > value;
    case 4: return !(actual & value);
    case 5: return (actual & value) != 0;
    case 6: return !(actual | value);
    case 7: return (actual | value) != 0;
    }
    return false;
}

void Patches::apply_data(u8* ram, bool boot) const {
    u32 block = 0;
    bool run = false;
    for (const auto& write : writes) {
        if (!boot && !write.repeat) continue;
        if (write.test.width) {
            // Tested once, before the first line: a block may change the value it depends on.
            if (write.test.block != block) run = write.test.matches(ram);
            block = write.test.block;
            if (!run) continue;
        }
        std::memcpy(ram + write.address, write.bytes.data(), write.bytes.size());
    }
}

} // namespace p3fes::mods
