// PNG output for screenshots (stb_image_write, vendored at third_party/stb; DESIGN.txt section 9).

#include <cstdlib>
#include <limits>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#include "render/renderer.h"

namespace p3fes::render {

bool write_png(const fs::path& path, u32 width, u32 height, const u8* rgba, std::string& error) {
    // stb uses signed int for filtered row lengths, filter scores and its growing compression buffer.
    constexpr u32 max_int = std::numeric_limits<int>::max();
    if (!rgba || !width || !height || width > max_int / (4 * 128) ||
        (u64(width) * 4 + 1) * height > max_int / 4) {
        error = "invalid PNG pixels or dimensions";
        return false;
    }
    int length = 0;
    std::unique_ptr<u8, decltype(&std::free)> bytes(
        stbi_write_png_to_mem(rgba, 0, int(width), int(height), 4, &length), &std::free);
    if (!bytes) {
        error = "stb_image_write could not encode the image";
        return false;
    }
    try {
        write_file(path, {bytes.get(), size_t(length)});
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
    error.clear();
    return true;
}

} // namespace p3fes::render
