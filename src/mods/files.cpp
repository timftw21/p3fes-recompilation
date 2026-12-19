#include "mods/files.h"

namespace p3fes::mods {
namespace {

void check_range(u64 total, u64 offset, u64 count) {
    if (offset > total || count > total - offset) fail("File range is outside the source");
}

} // namespace

u32 narrow_size(u64 size) {
    if (size > UINT32_MAX) fail("File exceeds the game's 32-bit size limit");
    return static_cast<u32>(size);
}

void put32(std::span<u8> bytes, u64 offset, u32 value) {
    check_range(bytes.size(), offset, 4);
    std::memcpy(bytes.data() + offset, &value, 4);
}

void Bytes::read(u64 offset, std::span<u8> out) const {
    check_range(size(), offset, out.size());
    std::memcpy(out.data(), data.data() + offset, out.size());
}

std::vector<u8> read_bytes(const Source& file, u64 offset, u64 length) {
    check_range(file->size(), offset, length);
    std::vector<u8> result(length);
    file->read(offset, result);
    return result;
}

Source region(const Source& file, u64 offset, u64 length) {
    auto result = std::make_shared<Layout>();
    result->append(file, offset, length);
    return result;
}

void Layout::append(Source file, u64 offset, u64 length) {
    if (!length) return;
    if (file) check_range(file->size(), offset, length);
    if (size_ > UINT64_MAX - length) fail("Invalid file size");
    if (file && !parts_.empty() && parts_.back().file == file &&
        parts_.back().offset + (size_ - parts_.back().start) == offset) {
        size_ += length;
        return;
    }
    parts_.push_back({size_, offset, std::move(file)});
    size_ += length;
}

void Layout::pad(u64 alignment) {
    if (size_ % alignment) append({}, 0, alignment - size_ % alignment);
}

void Layout::read(u64 offset, std::span<u8> out) const {
    check_range(size_, offset, out.size());
    if (out.empty()) return;
    auto next = std::ranges::upper_bound(parts_, offset, {}, &Part::start);
    while (!out.empty()) {
        const auto& part = *std::prev(next);
        const u64 end = next == parts_.end() ? size_ : next->start;
        const auto n = std::min(out.size(), size_t(end - offset));
        if (part.file) part.file->read(part.offset + offset - part.start, out.first(n));
        else std::memset(out.data(), 0, n);
        out = out.subspan(n);
        offset += n;
        if (!out.empty()) ++next;
    }
}

} // namespace p3fes::mods
