// PNG output for screenshots (stb_image_write, vendored at third_party/stb; DESIGN.txt section 9).

#include <cstring>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#include "render/renderer.h"

namespace p3fes::render {

namespace {
void collect(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<u8>*>(context);
    const auto* p = static_cast<const u8*>(data);
    out->insert(out->end(), p, p + size);
}
} // namespace

bool write_png(const fs::path& path, u32 width, u32 height, const u8* rgba, std::string& error) {
    std::vector<u8> bytes;
    if (!stbi_write_png_to_func(&collect, &bytes, int(width), int(height), 4, rgba, int(width) * 4) || bytes.empty()) {
        error = "stb_image_write could not encode the image";
        return false;
    }
    try {
        write_file(path, bytes);
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
    return true;
}

} // namespace p3fes::render
