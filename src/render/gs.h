#pragma once
// The GS's pixel semantics, in one place (DESIGN.txt section 4, "GS semantics"; knowledge/render_rules.md has every
// rule, its source and what is UNVERIFIED):
//  - the pixel formats the draw list names (the GS's own PSM codes);
//  - the constants a draw's GsState becomes for the pixel shader (src/render/shaders/gs.hlsl declares the same layout);
//  - an exact C++ model of the pixel pipeline that the shader is checked against (`run --selftest render`). The model
//    is arithmetic on one fragment: it is a test oracle, never part of drawing, and it reads no packet or register.
//
// The GS works on 8-bit integers: colours and alpha are 0 to 255 with 0x80 meaning 1.0 where they are factors, blends
// are ((A - B) * C >> 7) + D, and the frame buffer word has R in the low byte and A in the high byte.

#include <algorithm>

#include "common/bytes.h"
#include "system/draw_list.h"

namespace p3fes::render {

// The GS's pixel storage format codes (GS manual, TEX0.PSM and FRAME.PSM).
namespace psm {
constexpr u32 CT32 = 0x00, CT24 = 0x01, CT16 = 0x02, CT16S = 0x0A, T8 = 0x13, T4 = 0x14, T8H = 0x1B, T4HL = 0x24,
              T4HH = 0x2C, Z32 = 0x30, Z24 = 0x31, Z16 = 0x32, Z16S = 0x3A;
constexpr bool indexed(u32 p) { return p == T8 || p == T4 || p == T8H || p == T4HL || p == T4HH; }
constexpr bool surface(u32 p) {
    return p == CT32 || p == CT24 || p == CT16 || p == CT16S || p == Z32 || p == Z24 || p == Z16 || p == Z16S;
}
// The code the shader uses for the frame buffer's format and for a texel's alpha rule: 0 PSMCT32, 1 PSMCT24, 2 PSMCT16.
constexpr u32 class_of(u32 p) {
    return p == CT24 || p == Z24 ? 1 : (p == CT16 || p == CT16S || p == Z16 || p == Z16S) ? 2 : 0;
}
constexpr u32 z_bits(u32 p) { return p == Z24 ? 24 : (p == Z16 || p == Z16S) ? 16 : 32; }
} // namespace psm

// The flag bits of DrawConstants::flags (the same values as F_* in gs.hlsl).
namespace flag {
constexpr u32 Textured = 1u << 0, Tcc = 1u << 1, Bilinear = 1u << 2, Blend = 1u << 3, AlphaTest = 1u << 4,
              DestAlphaTest = 1u << 5, DestAlphaOne = 1u << 6, DepthTest = 1u << 7, DepthWrite = 1u << 8,
              Clamp = 1u << 9, PerPixelAlpha = 1u << 10, ForceAlpha = 1u << 11, HasDepth = 1u << 12, Indexed = 1u << 13,
              Palette4 = 1u << 14, Fog = 1u << 15, ExactDepth = 1u << 16,
              FlatMesh = 1u << 17, Packed16 = 1u << 18, PixelGrid = 1u << 19, Replacement = 1u << 20,
              Sprite = 1u << 21;
}

// The constant buffer of a draw (cbuffer Draw in both vertex shaders and the pixel shader).
struct DrawConstants {
    u32 flags = 0, tfx = 0, wms = 0, wmt = 0;
    u32 amethod = 1, afail = 0, aref = 0, zmethod = 1;
    u32 fbmask = 0, blend = 0, fix = 0x80, fogcol = 0;
    u32 texw = 1, texh = 1, texfmt = 0, palfmt = 0;
    u32 ta0 = 0x80, ta1 = 0x80, aem = 0, cluto = 0;
    u32 minu = 0, maxu = 0, minv = 0, maxv = 0;
    u32 targetw = 1, targeth = 1, zbits = 32, fbfmt = 0;
    u32 constant_depth = 0, dimx_lo = 0, dimx_hi = 0, index_shift = 0;
    u32 max_level = 0, mip_filter = 0;
    float lod_bias = 0, lod_scale = 1;
    // The enhancements' mapping of the GS's pixels to the target's (render_rules.md R-SCALE and R-WIDE; at the reference
    // sx = sy = 1, ox = 0 and pw x ph is targetw x targeth): a GS position x lands at x * sx + ox target pixels. targetw and
    // targeth stay the GS's sizes; pw and ph are the target as allocated. A render target read as a texture has tnum / tden
    // of its pixels across for each of the GS's texels and tsy down (a texture has 1 / 1 and 1).
    float sx = 1, sy = 1, ox = 0;
    u32 tsy = 1;
    u32 pw = 1, ph = 1, tnum = 1, tden = 1;
    // With `edges` (R-WIDE: an untextured 2D draw kept in the 4:3 area), a vertex at or left of edge_lo goes to the target's
    // left edge and one at or right of edge_hi to its right edge.
    float edge_lo = 0, edge_hi = 0;
    u32 edges = 0;
    float oy = 0; // vertical offset for a centred, uniformly scaled image
    // Nearest-filtered rectangular art. Top left in GS pixels, its ST, and the change in ST per pixel.
    float grid_xy[2] = {}, grid_st[2] = {}, grid_dx[2] = {}, grid_dy[2] = {};
    u32 anisotropy = 1, samples = 1, padding[2] = {};
};
static_assert(sizeof(DrawConstants) == 240);

// What the renderer knows about the texture and palette a draw samples.
struct TextureInfo {
    u32 width = 0, height = 0;
    u32 format = 0; // 0 PSMCT32, 1 PSMCT24, 2 PSMCT16 (the alpha rule of the texels, or of the palette's entries)
    bool indexed = false, palette4 = false, packed16 = false;
    u32 index_shift = 0; // high-byte and high-nibble views of word targets
    u32 levels = 1;
};

inline DrawConstants make_constants(const graphics::GsState& s, const TextureInfo* texture, u32 palette_format,
                                    u32 target_w, u32 target_h, u32 frame_psm, u32 depth_psm, bool has_depth) {
    DrawConstants k;
    u32 f = 0;
    if (texture && s.textured) {
        f |= flag::Textured;
        if (s.tcc) f |= flag::Tcc;
        if (s.bilinear) f |= flag::Bilinear;
        if (texture->indexed) f |= flag::Indexed;
        if (texture->palette4) f |= flag::Palette4;
        if (texture->packed16) f |= flag::Packed16;
        k.texw = texture->width, k.texh = texture->height;
        k.texfmt = texture->format;
        k.palfmt = palette_format;
        k.index_shift = texture->index_shift;
        k.max_level = std::max(1u, std::min<u32>(texture->levels, s.mip_levels)) - 1;
        k.mip_filter = s.mip_filter;
        k.lod_bias = s.lod_bias, k.lod_scale = s.lod_scale;
    }
    if (s.blend) f |= flag::Blend;
    if (s.alpha_test) f |= flag::AlphaTest;
    if (s.dest_alpha_test) f |= flag::DestAlphaTest;
    if (s.dest_alpha_method) f |= flag::DestAlphaOne;
    if (s.depth_test) f |= flag::DepthTest;
    // Without TEST.ZTE the GS writes no depth either; the renderer's own clears give an exact depth instead (R-ZTEST).
    if (!s.depth_mask && (s.depth_test || s.exact_depth)) f |= flag::DepthWrite;
    if (s.colour_clamp) f |= flag::Clamp;
    if (s.alpha_blend_per_pixel) f |= flag::PerPixelAlpha;
    if (s.fba) f |= flag::ForceAlpha;
    if (has_depth) f |= flag::HasDepth;
    if (s.fog) f |= flag::Fog;
    if (s.exact_depth) {
        f |= flag::ExactDepth;
        k.constant_depth = *s.exact_depth;
    }
    if (s.dither && psm::class_of(frame_psm) == 2) {
        k.dimx_lo = u32(s.dimx);
        k.dimx_hi = u32(s.dimx >> 32);
    }
    k.flags = f;
    k.tfx = s.function;
    k.wms = s.wrap_s, k.wmt = s.wrap_t;
    k.amethod = s.alpha_method, k.afail = s.alpha_fail, k.aref = s.alpha_ref;
    k.zmethod = s.depth_method;
    k.fbmask = s.frame_mask;
    k.blend = u32(s.blend_a) | u32(s.blend_b) << 2 | u32(s.blend_c) << 4 | u32(s.blend_d) << 6;
    k.fix = s.blend_fix;
    k.fogcol = u32(s.fog_colour[0]) | u32(s.fog_colour[1]) << 8 | u32(s.fog_colour[2]) << 16;
    k.ta0 = s.ta0, k.ta1 = s.ta1, k.aem = s.aem ? 1 : 0, k.cluto = s.clut_offset;
    k.minu = s.region[0], k.maxu = s.region[1], k.minv = s.region[2], k.maxv = s.region[3];
    k.targetw = target_w, k.targeth = target_h;
    k.zbits = psm::z_bits(depth_psm);
    k.fbfmt = psm::class_of(frame_psm);
    return k;
}

// ---- the exact model (a test oracle: one fragment, integer arithmetic) ----

namespace model {

struct Rgba {
    int r = 0, g = 0, b = 0, a = 0;
    bool operator==(const Rgba&) const = default;
};

inline Rgba unpack(u32 v) { return {int(v & 255), int((v >> 8) & 255), int((v >> 16) & 255), int(v >> 24)}; }
inline u32 pack(Rgba c) { return u32(c.r & 255) | u32(c.g & 255) << 8 | u32(c.b & 255) << 16 | u32(c.a & 255) << 24; }

inline bool compare(u32 method, int a, int b) {
    switch (method) {
    case 0: return false;
    case 1: return true;
    case 2: return a < b;
    case 3: return a <= b;
    case 4: return a == b;
    case 5: return a >= b;
    case 6: return a > b;
    default: return a != b;
    }
}

inline int limit(const DrawConstants& k, int v) { return (k.flags & flag::Clamp) ? std::clamp(v, 0, 255) : (v & 255); }

// Texture coordinate wrapping (CLAMP.WMS and WMT: REPEAT 0, CLAMP 1, REGION_CLAMP 2, REGION_REPEAT 3).
inline int address(int v, int size, u32 mode, u32 mn, u32 mx) {
    if (size <= 0) return 0;
    if (mode == 0) {
        v %= size;
        return v < 0 ? v + size : v;
    }
    if (mode == 1) return std::clamp(v, 0, size - 1);
    if (mode == 2) return v < int(mn) ? int(mn) : std::min(v, int(mx));
    return int((u32(v) & mn) | mx);
}

// The texture function: the texel `t` and the vertex colour `cf` give the fragment's colour (TFX and TCC).
inline Rgba texture_function(const DrawConstants& k, Rgba ct, Rgba cf) {
    const auto saturate = [](int v) { return std::min(v, 255); };
    Rgba c = cf;
    const bool tcc = (k.flags & flag::Tcc) != 0;
    switch (k.tfx) {
    case 0:
        c.r = saturate((ct.r * cf.r) >> 7), c.g = saturate((ct.g * cf.g) >> 7), c.b = saturate((ct.b * cf.b) >> 7);
        c.a = tcc ? saturate((ct.a * cf.a) >> 7) : cf.a;
        break;
    case 1:
        c.r = ct.r, c.g = ct.g, c.b = ct.b;
        c.a = tcc ? ct.a : cf.a;
        break;
    case 2:
        c.r = saturate(((ct.r * cf.r) >> 7) + cf.a), c.g = saturate(((ct.g * cf.g) >> 7) + cf.a),
        c.b = saturate(((ct.b * cf.b) >> 7) + cf.a);
        c.a = tcc ? saturate(ct.a + cf.a) : cf.a;
        break;
    default:
        c.r = saturate(((ct.r * cf.r) >> 7) + cf.a), c.g = saturate(((ct.g * cf.g) >> 7) + cf.a),
        c.b = saturate(((ct.b * cf.b) >> 7) + cf.a);
        c.a = tcc ? ct.a : cf.a;
        break;
    }
    return c;
}

inline Rgba fog(Rgba c, int f, u32 fogcol) {
    const int fr = int(fogcol & 255), fg = int((fogcol >> 8) & 255), fbl = int((fogcol >> 16) & 255);
    c.r = (f * c.r + (256 - f) * fr) >> 8;
    c.g = (f * c.g + (256 - f) * fg) >> 8;
    c.b = (f * c.b + (256 - f) * fbl) >> 8;
    return c;
}

struct Result {
    u32 fb = 0, z = 0;
    bool wrote_fb = false, wrote_z = false;
};

// The pixel stage after the texture function and fog: alpha test, destination alpha test, depth test, blend, clamp,
// mask and write, for the fragment colour `c` and depth `z` on the buffer words `old_fb` and `old_z`.
inline Result pixel(const DrawConstants& k, Rgba c, u32 z, u32 old_fb, u32 old_z, u32 x = 0, u32 y = 0) {
    Result r;
    r.fb = old_fb, r.z = old_z;
    const bool has_z = (k.flags & flag::HasDepth) != 0;
    const u32 zmask = k.zbits >= 32 ? ~0u : (1u << k.zbits) - 1;
    z = std::min((k.flags & flag::ExactDepth) ? k.constant_depth : z, zmask);
    bool write_rgb = true, write_a = true, write_z = true;
    if ((k.flags & flag::AlphaTest) && !compare(k.amethod, c.a, int(k.aref))) {
        if (k.afail == 0) return r;
        write_rgb = k.afail == 1 || k.afail == 3;
        write_a = k.afail == 1 || (k.afail == 3 && k.fbfmt != 0);
        write_z = k.afail == 2;
    }
    if ((k.flags & flag::DestAlphaTest) && k.fbfmt != 1) {
        u32 ad = (old_fb >> 31) & 1;
        const u32 want = (k.flags & flag::DestAlphaOne) ? 1 : 0;
        if (ad != want) return r;
    }
    if (has_z && (k.flags & flag::DepthTest)) {
        bool pass;
        if (k.zmethod == 0)
            pass = false;
        else if (k.zmethod == 1)
            pass = true;
        else if (k.zmethod == 2)
            pass = z >= (old_z & zmask);
        else
            pass = z > (old_z & zmask);
        if (!pass) return r;
    }
    if ((k.flags & flag::Blend) && write_rgb && (!(k.flags & flag::PerPixelAlpha) || (c.a & 128))) {
        Rgba d = unpack(old_fb);
        if (k.fbfmt == 1) d.a = 128;
        const int cs[3] = {c.r, c.g, c.b}, cd[3] = {d.r, d.g, d.b};
        const u32 sa = k.blend & 3, sb = (k.blend >> 2) & 3, sc = (k.blend >> 4) & 3, sd = (k.blend >> 6) & 3;
        const auto select = [&](u32 which, int i) { return which == 0 ? cs[i] : which == 1 ? cd[i] : 0; };
        const int cc = sc == 0 ? c.a : sc == 1 ? d.a : int(k.fix);
        int out[3];
        for (int i = 0; i < 3; ++i) out[i] = (((select(sa, i) - select(sb, i)) * cc) >> 7) + select(sd, i);
        c.r = out[0], c.g = out[1], c.b = out[2];
    }
    const u32 row_pair = (y & 2) ? k.dimx_hi : k.dimx_lo;
    const u32 entry = (row_pair >> (16 * (y & 1) + 4 * (x & 3))) & 7;
    const int dither = int(entry ^ 4) - 4;
    c.r = limit(k, c.r + dither), c.g = limit(k, c.g + dither), c.b = limit(k, c.b + dither);
    if (k.flags & flag::ForceAlpha) c.a |= 128;
    if (k.fbfmt == 2) {
        c.r &= 0xF8, c.g &= 0xF8, c.b &= 0xF8;
        c.a &= 0x80;
    }
    u32 word = pack(c);
    if (!write_a || k.fbfmt == 1) word = (word & 0x00FFFFFFu) | (old_fb & 0xFF000000u);
    word = (word & ~k.fbmask) | (old_fb & k.fbmask);
    if (write_rgb || write_a) r.fb = word, r.wrote_fb = true;
    if (has_z && write_z && (k.flags & flag::DepthWrite)) {
        r.z = (z & zmask) | (k.zbits == 24 ? old_z & ~zmask : 0u);
        r.wrote_z = true;
    }
    return r;
}

} // namespace model

} // namespace p3fes::render
