#include "ui/app_icon.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include <windows.h>

namespace p3fes::ui {

namespace {

// One RT_ICON image: a BITMAPINFOHEADER (its height counts the AND mask too), then size x size BGRA rows bottom up,
// then the AND mask, which a 32-bit image does not need (its alpha is the shape). PNG-compressed and paletted images
// are not read.
bool decode(const u8* data, size_t bytes, u32 size, std::vector<u8>& rgba) {
    BITMAPINFOHEADER h;
    if (bytes < sizeof h) return false;
    std::memcpy(&h, data, sizeof h);
    if (h.biSize < sizeof h || h.biWidth != static_cast<LONG>(size) || h.biHeight != static_cast<LONG>(size) * 2 ||
        h.biBitCount != 32 || h.biCompression != BI_RGB)
        return false;
    const size_t row = static_cast<size_t>(size) * 4;
    if (bytes < h.biSize + row * size) return false;
    rgba.resize(row * size);
    for (u32 y = 0; y < size; ++y) {
        const u8* src = data + h.biSize + (size - 1 - y) * row;
        u8* dst = rgba.data() + y * row;
        for (u32 x = 0; x < size; ++x, src += 4, dst += 4) dst[0] = src[2], dst[1] = src[1], dst[2] = src[0], dst[3] = src[3];
    }
    return true;
}

// A square straight-alpha image averaged down from `from` to `to` pixels: each output pixel is the area-weighted mean of
// the from/to source pixels under it (fractional at its edges), colours weighted by their alpha so the transparent
// pixels around the glow add no dark fringe.
std::vector<u8> shrink(const std::vector<u8>& src, u32 from, u32 to) {
    if (from == to) return src;
    std::vector<u8> out(static_cast<size_t>(to) * to * 4);
    const double step = static_cast<double>(from) / to;
    for (u32 oy = 0; oy < to; ++oy) {
        const double y0 = oy * step, y1 = (oy + 1) * step;
        for (u32 ox = 0; ox < to; ++ox) {
            const double x0 = ox * step, x1 = (ox + 1) * step;
            double r = 0, g = 0, b = 0, a = 0, area = 0;
            for (u32 sy = static_cast<u32>(y0); sy < from && sy < y1; ++sy) {
                const double wy = std::min(sy + 1.0, y1) - std::max(static_cast<double>(sy), y0);
                for (u32 sx = static_cast<u32>(x0); sx < from && sx < x1; ++sx) {
                    const double w = wy * (std::min(sx + 1.0, x1) - std::max(static_cast<double>(sx), x0));
                    const u8* p = &src[(static_cast<size_t>(sy) * from + sx) * 4];
                    const double wa = w * p[3];
                    r += wa * p[0], g += wa * p[1], b += wa * p[2], a += wa, area += w;
                }
            }
            u8* o = &out[(static_cast<size_t>(oy) * to + ox) * 4];
            if (a > 0) {
                o[0] = static_cast<u8>(r / a + 0.5);
                o[1] = static_cast<u8>(g / a + 0.5);
                o[2] = static_cast<u8>(b / a + 0.5);
            }
            o[3] = area > 0 ? static_cast<u8>(a / area + 0.5) : 0;
        }
    }
    return out;
}

} // namespace

std::vector<u8> app_icon_rgba(u32 size) {
    if (size == 0) return {};
    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC group = FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(14)); // RT_GROUP_ICON
    const HGLOBAL group_data = group ? LoadResource(module, group) : nullptr;
    const auto* dir = group_data ? static_cast<const u8*>(LockResource(group_data)) : nullptr;
    const size_t dir_bytes = group ? SizeofResource(module, group) : 0;
    if (!dir || dir_bytes < 6) return {};
    // GRPICONDIR: reserved, type, count (2 bytes each), then 14-byte entries: width, height (0 for 256), colours,
    // reserved, planes (2), bits per pixel (2), bytes (4), the RT_ICON resource's id (2).
    u16 count = 0;
    std::memcpy(&count, dir + 4, 2);
    std::vector<std::pair<u32, u16>> images; // size, id
    for (size_t i = 0; i < count && 6 + 14 * (i + 1) <= dir_bytes; ++i) {
        const u8* e = dir + 6 + 14 * i;
        u16 bits = 0, id = 0;
        std::memcpy(&bits, e + 6, 2);
        std::memcpy(&id, e + 12, 2);
        const u32 w = e[0] ? e[0] : 256, h = e[1] ? e[1] : 256;
        if (w == h && bits == 32) images.emplace_back(w, id);
    }
    // The sizes at least `size`, smallest first, then the smaller ones, largest first.
    std::ranges::sort(images, [size](const auto& l, const auto& r) {
        const bool lb = l.first >= size, rb = r.first >= size;
        if (lb != rb) return lb;
        return lb ? l.first < r.first : l.first > r.first;
    });
    for (const auto& [w, id] : images) {
        const HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(3)); // RT_ICON
        const HGLOBAL res_data = res ? LoadResource(module, res) : nullptr;
        const auto* bytes = res_data ? static_cast<const u8*>(LockResource(res_data)) : nullptr;
        std::vector<u8> rgba;
        if (bytes && decode(bytes, SizeofResource(module, res), w, rgba)) return shrink(rgba, w, size);
    }
    return {};
}

} // namespace p3fes::ui
