#pragma once

#include <functional>

#include "mods/mods.h"

namespace p3fes::mods {

using Source = std::shared_ptr<const FileSource>;

// Expand only potential mod inputs into a new, private staging directory.
bool mod_input(const fs::path& relative);
void unpack_zip(const fs::path& path, const fs::path& destination);

class Bytes final : public FileSource {
public:
    explicit Bytes(std::vector<u8> data) : data(std::move(data)) {}
    u64 size() const override { return data.size(); }
    void read(u64 offset, std::span<u8> out) const override;
    std::vector<u8> data;
};

// Immutable once published. A sector read may span original data, new directory records,
// multiple replacement files and padding. Only the small records need to live in memory.
class Layout final : public FileSource {
public:
    u64 size() const override { return size_; }
    void read(u64 offset, std::span<u8> out) const override;
    void append(Source file, u64 offset, u64 length);
    void append(const Source& file) { append(file, 0, file->size()); }
    void append(std::vector<u8> data) { append(std::make_shared<Bytes>(std::move(data))); }
    void pad(u64 alignment);

private:
    struct Part {
        u64 start, offset;
        Source file;
    };
    std::vector<Part> parts_;
    u64 size_ = 0;
};

Source region(const Source& file, u64 offset, u64 length);
std::vector<u8> read_bytes(const Source& file, u64 offset, u64 length);
void put32(std::span<u8> bytes, u64 offset, u32 value);
u32 narrow_size(u64 size);

// An Aemulus loose member uses the parent archive's name without its extension.
using Files = std::map<std::string, Source>;
bool is_archive(std::string_view path);
// The member a loose path names, or null when the archive has none.
Source read_member(const Source& archive, const std::string& name, const std::string& path);
Source merge_archive(const Source& archive, const std::string& name, const Files& members);
void apply_table_patch(const fs::path& path, const std::function<Source(const std::string&)>& current, Files& changes);

} // namespace p3fes::mods
