#pragma once
// Positional file reads, buffered writes and whole-file helpers.

#include <cstdio>
#include <filesystem>
#include <memory>

#include "common/bytes.h"

namespace p3fes {

namespace fs = std::filesystem;

std::string display(const fs::path& path);  // UTF-8 text for messages and JSON
fs::path utf8_path(std::string_view text);  // path from UTF-8 text

// Read-only, thread-safe positional reads. A modded disc can be assembled from
// slices of the original image and the player's files without copying either.
class FileSource {
public:
    virtual ~FileSource() = default;
    virtual u64 size() const = 0;
    virtual void read(u64 offset, std::span<u8> out) const = 0;
};

class InputFile final : public FileSource {
public:
    explicit InputFile(const fs::path& path);
    ~InputFile() override;
    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;

    const fs::path& path() const { return path_; }
    u64 size() const override { return size_; }
    void read(u64 offset, std::span<u8> out) const override;

private:
    fs::path path_;
    u64 size_ = 0;
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// Buffered sequential writer. Creates parent directories.
class OutputFile {
public:
    explicit OutputFile(const fs::path& path);
    ~OutputFile();
    OutputFile(const OutputFile&) = delete;
    OutputFile& operator=(const OutputFile&) = delete;

    void write(std::span<const u8> bytes);
    void close();

private:
    fs::path path_;
    std::FILE* file_ = nullptr;
};

std::vector<u8> read_file(const fs::path& path);
void write_file(const fs::path& path, std::span<const u8> bytes);
void write_text(const fs::path& path, std::string_view text);

}  // namespace p3fes
