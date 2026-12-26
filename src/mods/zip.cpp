#include "mods/files.h"

#include <cstdlib>
#include "miniz.h"

namespace p3fes::mods {
namespace {

// miniz reads the directory up front, then streams each entry through a small buffer.
// Keep a malformed directory from requesting gigabytes before we can inspect it.
struct ZipReader {
    mz_zip_archive zip{};

    explicit ZipReader(InputFile& file) {
        zip.m_pIO_opaque = &file;
        zip.m_pRead = [](void* context, mz_uint64 offset, void* data, size_t n) -> size_t {
            try {
                static_cast<InputFile*>(context)->read(offset, {static_cast<u8*>(data), n});
                return n;
            } catch (...) {
                return 0;
            }
        };
        zip.m_pRealloc = [](void*, void* data, size_t size, size_t count) -> void* {
            if (size && count > (64 * 1024 * 1024) / size) return nullptr;
            return std::realloc(data, size * count);
        };
        if (!mz_zip_reader_init(&zip, file.size(), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
            fail("Cannot read ZIP | {}", mz_zip_get_error_string(zip.m_last_error));
    }

    ~ZipReader() { mz_zip_reader_end(&zip); }
};

// Treat both slashes as separators. Reject absolute paths, parent references,
// Windows device names and NTFS streams before constructing any host path.
fs::path zip_path(std::string name) {
    std::ranges::replace(name, '\\', '/');
    if (name.empty() || name.front() == '/' || name.find_first_of(":<>\"|?*") != name.npos ||
        std::ranges::any_of(name, [](unsigned char c) { return c < 32; }))
        fail("Invalid ZIP path");
    fs::path result;
    size_t depth = 0;
    for (const auto& part : utf8_path(name)) {
        if (part.empty() || part == ".") continue;
        const auto component = lower(display(part));
        if (part == ".." || component.ends_with('.') || component.ends_with(' ') || ++depth > 34)
            fail("Invalid ZIP path {}", name);
        if (component.starts_with('.') || component == "__macosx") return {};
        const auto base = component.substr(0, component.find('.'));
        if (base == "con" || base == "aux" || base == "nul" || base == "prn" ||
            (base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) &&
             base[3] >= '0' && base[3] <= '9'))
            fail("Invalid ZIP path {}", name);
        result /= part;
    }
    return result;
}

struct ZipOutput {
    OutputFile file;
    u64 remaining;

    static size_t write(void* context, mz_uint64, const void* data, size_t count) {
        auto& out = *static_cast<ZipOutput*>(context);
        if (count > out.remaining) return 0;
        try {
            out.file.write({static_cast<const u8*>(data), count});
            out.remaining -= count;
            return count;
        } catch (...) {
            return 0;
        }
    }
};

} // namespace

void unpack_zip(const fs::path& path, const fs::path& destination) {
    InputFile input(path);
    ZipReader reader(input);
    auto& zip = reader.zip;
    const auto count = mz_zip_reader_get_num_files(&zip);
    if (count > 200'000) fail("Too many files in ZIP");
    u64 remaining = std::min<u64>(16ull << 30, fs::space(destination).available);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat entry{};
        if (!mz_zip_reader_file_stat(&zip, i, &entry)) fail("Invalid ZIP entry");
        if ((entry.m_external_attr >> 16 & 0170000) == 0120000 || (entry.m_external_attr & 0x400))
            fail("Links are not supported in ZIP mods");
        const auto length = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        if (length < 2 || length > 4096) fail("Invalid ZIP filename length");
        std::string name(length, '\0');
        mz_zip_reader_get_filename(&zip, i, name.data(), length);
        name.pop_back();
        const auto relative = zip_path(name);
        if (relative.empty() || entry.m_is_directory || !mod_input(relative)) continue;
        if (!entry.m_is_supported) fail("Encrypted or unsupported ZIP entry | {}", name);
        if (entry.m_uncomp_size > UINT32_MAX || entry.m_uncomp_size > remaining)
            fail("ZIP contents exceed the size limit or available temporary space");
        remaining -= entry.m_uncomp_size;
        const auto target = destination / relative;
        if (fs::exists(target)) fail("Duplicate ZIP entry | {}", name);
        ZipOutput out{OutputFile(target), entry.m_uncomp_size};
        if (!mz_zip_reader_extract_to_callback(&zip, i, ZipOutput::write, &out, 0) || out.remaining)
            fail("Cannot unpack {} | {}", name, mz_zip_get_error_string(zip.m_last_error));
        out.file.close();
    }
}

} // namespace p3fes::mods
