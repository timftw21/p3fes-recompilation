// The GS's pixel pipeline as a Direct3D 11 pixel shader (DESIGN.txt section 4, "GS semantics").
//
// The frame buffer and the depth buffer are R32_UINT textures (the GS's own 8-bit-per-channel words: R in the low
// byte, A in the high byte; Z as the integer the GS keeps) bound as rasterizer-ordered views, so that overlapping
// primitives blend and test in submission order exactly as the GS does it, in integer arithmetic. Nothing here reads a
// packet or a register: a draw's state arrives in the constant buffer below, from the renderer's mapping of the draw
// list's GsState (src/render/gs.h, which has the same layout and bit assignments).
//
// Pipeline order (knowledge/render_rules.md): texture fetch and function, fog, alpha test (with its fail modes),
// destination alpha test, depth test, alpha blend, colour clamp, frame mask, write.

#define F_TEXTURED (1u << 0)
#define F_TCC      (1u << 1)
#define F_BILINEAR (1u << 2)
#define F_BLEND    (1u << 3)
#define F_ATEST    (1u << 4)
#define F_DATE     (1u << 5)
#define F_DATM     (1u << 6)
#define F_ZTEST    (1u << 7)
#define F_ZWRITE   (1u << 8)
#define F_CLAMP    (1u << 9)
#define F_PABE     (1u << 10)
#define F_FBA      (1u << 11)
#define F_HASZ     (1u << 12)
#define F_INDEXED  (1u << 13)
#define F_PAL4     (1u << 14)
#define F_FOG      (1u << 15)
#define F_EXACT_Z  (1u << 16)
#define F_FLAT_MESH (1u << 17)
#define F_PACKED16  (1u << 18)
#define F_PIXEL_GRID (1u << 19)
#define F_REPLACEMENT (1u << 20)
#define F_SPRITE   (1u << 21)

cbuffer Draw : register(b0)
{
    uint g_flags, g_tfx, g_wms, g_wmt;
    uint g_amethod, g_afail, g_aref, g_zmethod;
    uint g_fbmask, g_blend, g_fix, g_fogcol;
    uint g_texw, g_texh, g_texfmt, g_palfmt;
    uint g_ta0, g_ta1, g_aem, g_cluto;
    uint g_minu, g_maxu, g_minv, g_maxv;
    uint g_targetw, g_targeth, g_zbits, g_fbfmt;
    uint g_constant_depth, g_dimx_lo, g_dimx_hi, g_index_shift;
    uint g_max_level, g_mip_filter;
    float g_lod_bias, g_lod_scale;
    float g_sx, g_sy, g_ox; uint g_tsy;       // the GS's pixels to the target's (R-SCALE, R-WIDE), the texture's down
    uint g_pw, g_ph, g_tnum, g_tden;          // the target as allocated; the texture's across (tnum / tden)
    float g_edge_lo, g_edge_hi; uint g_edges; float g_oy; // R-WIDE: edge extension and vertical offset
    float2 g_grid_xy, g_grid_st, g_grid_dx, g_grid_dy;
    uint g_anisotropy, g_samples;
};

Texture2D<uint> tex : register(t0);
Texture2D<uint> pal : register(t1);
Texture2D<float4> replacement : register(t3);
RasterizerOrderedTexture2D<uint> fb : register(u0);
RasterizerOrderedTexture2D<uint> zb : register(u1);
RasterizerOrderedTexture2DArray<uint> ms_fb : register(u2);
RasterizerOrderedTexture2DArray<uint> ms_zb : register(u3);

struct VSIn
{
    float4 pos : POSITION;   // x, y in window pixels, z, q
    float2 st : TEXCOORD0;   // s, t (multiplied by q for a perspective texture)
    float4 col : COLOR0;     // r, g, b, a in the GS's units (0 to 255, alpha 0x80 = 1.0)
    float fog : TEXCOORD1;   // 0 to 255
    float zconst : TEXCOORD2; // 1 for a constant depth, or the texture unit for a sprite
    float4 sprite : NORMAL;   // starting X/Y in sixteenths and S/T steps per pixel
};

struct PSIn
{
    float4 pos : SV_Position;
    noperspective float4 zqf : TEXCOORD0; // z, q, fog
    noperspective float2 st : TEXCOORD1;
    noperspective float4 col : COLOR0;
    nointerpolation float4 sprite : TEXCOORD3;
    nointerpolation float4 flat_col : COLOR1;
    nointerpolation float4 zflat : TEXCOORD2; // first Z, flat depth flag or sprite unit, sprite's first S/T
};

float2 grid_origin()
{
    return floor(g_grid_xy * g_sy + 0.5) + float2(g_ox, 0.0);
}

PSIn VSMain(VSIn v)
{
    PSIn o;
    // The GS's sixteenths of a pixel, then the scale (R-SCALE: a GS pixel's sample point is the top left of its
    // scale x scale block) and D3D's half-pixel centre. At scale 1 this is the GS's own position.
    float2 xy = floor(v.pos.xy * 16.0) / 16.0 * float2(g_sx, g_sy) + float2(g_ox, g_oy) + 0.5;
    if ((g_flags & F_PIXEL_GRID) != 0u) {
        // Move the whole quad in output pixels, keeping each texel block intact.
        xy = grid_origin() + round(v.pos.xy - g_grid_xy) * g_sy + 0.5;
    }
    [branch] if (g_edges != 0u) {
        if (v.pos.x <= g_edge_lo) xy.x = 0.5;
        else if (v.pos.x >= g_edge_hi) xy.x = float(g_pw) + 0.5;
    }
    o.pos = float4(xy.x * 2.0 / float(g_pw) - 1.0, 1.0 - xy.y * 2.0 / float(g_ph), 0.5, 1.0);
    // The GS discards the low eight mantissa bits of each STQ input before interpolation.
    o.zqf = float4(trunc(v.pos.z), asfloat(asuint(v.pos.w) & 0xffffff00u), v.fog, 0.0);
    o.st = asfloat(asuint(v.st) & 0xffffff00u);
    o.col = v.col;
    o.zflat = float4(o.zqf.x, v.zconst, v.st);
    o.sprite = v.sprite;
    o.flat_col = v.col;
    return o;
}

int4 unpack(uint v)
{
    return int4(int(v & 255u), int((v >> 8) & 255u), int((v >> 16) & 255u), int(v >> 24));
}

uint pack(int4 c)
{
    return uint(c.x & 255) | (uint(c.y & 255) << 8) | (uint(c.z & 255) << 16) | (uint(c.w & 255) << 24);
}

bool compare(uint method, int a, int b)
{
    // NEVER 0, ALWAYS 1, LESS 2, LEQUAL 3, EQUAL 4, GEQUAL 5, GREATER 6, NOTEQUAL 7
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

int address(int v, int size, uint mode, uint mn, uint mx)
{
    if (mode == 0u) { // REPEAT
        if ((size & (size - 1)) == 0) return v & (size - 1);
        v = v % size;
        if (v < 0) v += size;
        return v;
    }
    if (mode == 1u) return clamp(v, 0, size - 1);       // CLAMP
    if (mode == 2u) return v < int(mn) ? int(mn) : min(v, int(mx));  // REGION_CLAMP
    return int((uint(v) & mn) | mx);                    // REGION_REPEAT
}

// Integer division rounded down and up (b > 0).
int floor_div(int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); }
int ceil_div(int a, int b) { return -floor_div(-a, b); }

// The same for a render target sampled as a texture through the enhancements' mapping (R-SCALE, R-WIDE): num / den of its
// texels for each of the GS's, so that GS texel l is its texels ceil(l num / den) up to ceil((l + 1) num / den); v is one
// of its texels, size and the region are the GS's. The mode applies to the GS's texel; REGION_REPEAT keeps the position
// inside it.
int address_scaled(int v, int size, uint mode, uint mn, uint mx, int num, int den)
{
    int n = ceil_div(size * num, den);
    if (mode == 0u) {
        v = v % n;
        if (v < 0) v += n;
        return v;
    }
    if (mode == 1u) return clamp(v, 0, n - 1);
    if (mode == 2u) {
        int lo = ceil_div(int(mn) * num, den), hi = ceil_div((int(mx) + 1) * num, den) - 1;
        return v < lo ? lo : min(v, hi);
    }
    int l = floor_div(v * den, num);
    int t = int((uint(l) & mn) | mx);
    // A widescreen column can have one more sample than the column it wraps to.
    int offset = v - ceil_div(l * num, den);
    return min(ceil_div(t * num, den) + offset, ceil_div((t + 1) * num, den) - 1);
}

// Address each row and column once, including the neighbours of a bilinear sample.
int2 texel_address(int2 v, uint level, bool scaled)
{
    int2 size = int2(max(1u, g_texw >> level), max(1u, g_texh >> level));
    int2 result;
    [branch] if (!scaled || (g_tnum == 1u && g_tden == 1u && g_tsy == 1u)) {
        result.x = address(v.x, size.x, g_wms, g_minu >> level, g_maxu >> level);
        result.y = address(v.y, size.y, g_wmt, g_minv >> level, g_maxv >> level);
    } else {
        result.x = address_scaled(v.x, size.x, g_wms, g_minu >> level, g_maxu >> level, int(g_tnum), int(g_tden));
        result.y = address_scaled(v.y, size.y, g_wmt, g_minv >> level, g_maxv >> level, int(g_tsy), 1);
    }
    return result;
}

int4 fetch(int x, int y, uint level)
{
    uint raw = tex.Load(int3(x, y, level)).x;
    uint format = g_texfmt;
    if ((g_flags & F_PACKED16) != 0u) {
        raw = ((raw & 0x1fu) << 3) | ((raw & 0x3e0u) << 6) |
              ((raw & 0x7c00u) << 9) | ((raw & 0x8000u) << 16);
    }
    if ((g_flags & F_INDEXED) != 0u) {
        uint index = (raw >> g_index_shift) & (((g_flags & F_PAL4) != 0u) ? 15u : 255u);
        uint clut_mask = g_palfmt == 2u ? 511u : 255u;
        raw = pal.Load(int3(int((index + g_cluto) & clut_mask), 0, 0)).x;
        format = g_palfmt;
    }
    int4 c = unpack(raw);
    bool black = (raw & 0xFFFFFFu) == 0u;
    if (format == 1u) {          // PSMCT24: the alpha is TEXA's TA0
        c.w = (g_aem != 0u && black) ? 0 : int(g_ta0);
    } else if (format == 2u) {   // PSMCT16: the alpha bit chooses TA1 or TA0
        c.w = ((raw >> 24) & 0x80u) != 0u ? int(g_ta1) : int(g_ta0);
        if (g_aem != 0u && raw == 0u) c.w = 0;
    }
    [branch] if ((g_flags & F_REPLACEMENT) != 0u)
        c = int4(round(replacement.Load(int3(x, y, 0)) * 255.0));
    return c;
}

int4 sample_level(float2 st, uint level, bool scaled)
{
    float2 coord = st * float2(max(1u, g_texw >> level), max(1u, g_texh >> level)) * 16.0;
    bool linear_filter = (g_flags & F_BILINEAR) != 0u;
    // Unscaled axes use the GS's signed truncation, even when drawing to a larger destination.
    int2 uv = int2(clamp(coord, -32767.0, 32767.0)) - (linear_filter ? 8 : 0);
    uv = coord >= 32768.0 ? int2(32767, 32767) : (coord <= -32768.0 ? int2(0, 0) : uv);
    if (scaled && (g_tnum != g_tden || g_tsy != 1u)) {
        // A scaled render target (R-SCALE, R-WIDE) is sampled at its own resolution: the coordinate in sixteenths of its
        // texels, with the filter's half-texel offset and the saturation still the GS's (a half GS texel is ts / 2 of its
        // texels). Where a GS texel edge is not a whole number of its texels (x / 3) the interpolated coordinate can fall a
        // rounding error short of it: a 128th of a texel is added, far below the filter's sixteenths.
        float2 ts = float2(float(g_tnum) / float(g_tden), float(g_tsy));
        float2 bias = float2(ts.x != 1.0 ? 0.125 : 0.0, ts.y != 1.0 ? 0.125 : 0.0);
        float2 half_texel = (g_flags & F_REPLACEMENT) != 0u ? float2(8, 8) : 8.0 * ts;
        float2 sc = clamp(coord * ts + bias, -32767.0 * ts, 32767.0 * ts) - (linear_filter ? half_texel : 0.0);
        int2 mapped = coord >= 32768.0 ? int2(floor(32767.0 * ts)) : (coord <= -32768.0 ? int2(0, 0) : int2(floor(sc)));
        uv = ts == 1.0 ? uv : mapped;
    }
    int2 i = uv >> 4;
    int2 a = texel_address(i, level, scaled);
    int4 colour = fetch(a.x, a.y, level);
    [branch] if (linear_filter) {
        int2 b = texel_address(i + 1, level, scaled);
        int2 f = uv & 15;
        int4 top = (colour * (16 - f.x) + fetch(b.x, a.y, level) * f.x) >> 4;
        int4 bottom = (fetch(a.x, b.y, level) * (16 - f.x) + fetch(b.x, b.y, level) * f.x) >> 4;
        colour = (top * (16 - f.y) + bottom * f.y) >> 4;
    }
    return colour;
}

int4 sample_mips(float2 st, uint level, int fraction, bool scaled)
{
    int4 colour = sample_level(st, level, scaled);
    [branch] if (fraction != 0) colour = (colour * (16 - fraction) + sample_level(st, level + 1, scaled) * fraction) >> 4;
    return colour;
}

int4 sample_texture(float2 st, float q, bool scaled, bool enhanced)
{
    // The integer textures (including palette indices) require the GS fetch and alpha rules at every tap.
    // Find the major axis of the pixel footprint in texels from the eigenvectors of J * transpose(J),
    // where J maps one screen pixel to texture space. The area divided by its length gives the minor axis.
    uint taps = 1;
    float2 stride = 0;
    float width = 1.0;
    [branch] if (enhanced && g_anisotropy > 1) {
        float2 size = float2(g_texw, g_texh);
        float2 dx = ddx_fine(st) * size, dy = ddy_fine(st) * size;
        float2 diagonal = dx * dx + dy * dy;
        float cross_term = dx.x * dx.y + dy.x * dy.y;
        float delta = diagonal.x - diagonal.y;
        float spread = length(float2(delta, 2.0 * cross_term));
        float major = sqrt(0.5 * (diagonal.x + diagonal.y + spread));
        float minor = abs(dx.x * dy.y - dx.y * dy.x) / max(major, 1.0);
        width = max(max(minor, 1.0), major / float(g_anisotropy));
        if (major > width && spread > 0.0) {
            float2 axis = delta >= 0 ? float2(spread + delta, 2.0 * cross_term)
                                     : float2(2.0 * cross_term, spread - delta);
            taps = min(uint(ceil(major / width)), g_anisotropy);
            stride = normalize(axis) * (major / float(taps)) / size;
        }
    }
    uint level = 0;
    int fraction = 0;
    if (g_max_level != 0 && g_mip_filter != 0) {
        float lod = enhanced && g_anisotropy > 1 ? log2(width) : g_lod_bias - g_lod_scale * log2(max(abs(q), 1.0e-30));
        lod = clamp(lod, 0.0, float(g_max_level));
        level = uint(g_mip_filter == 1 ? lod + 0.5 : lod);
        if (g_mip_filter == 2) fraction = int(frac(lod) * 16.0);
    }
    if (!enhanced) return sample_mips(st, level, fraction, scaled);
    uint4 sum = 0;
    for (uint tap = 0; tap < taps; ++tap) {
        float2 uv = st + (float(tap) - 0.5 * float(taps - 1)) * stride;
        sum += uint4(sample_mips(uv, level, fraction, scaled));
    }
    return int4((sum + taps / 2) / taps);
}

int3 limit3(int3 v)
{
    return ((g_flags & F_CLAMP) != 0u) ? clamp(v, 0, 255) : (v & 255);
}

// Recover the GS interpolator's ten fractional bits before dropping them.
// In particular a D3D interpolation just below an exactly representable step
// must not lose a whole colour or fog unit. A 1/128 ramp keeps all its steps.
int4 interpolated(float4 v) { return int4(round(clamp(v, 0.0, 255.0) * 1024.0)) >> 10; }

int4 shade_pixel(PSIn i, bool scaled, bool enhanced)
{
    uint2 p = uint2(i.pos.xy);
    float4 shade = ((g_flags & (F_FLAT_MESH | F_SPRITE)) != 0u) ? i.flat_col : i.col;
    int4 cf = interpolated(shade);
    int4 c = cf;

    // Texture mapping: the texture function (TFX) and the texture colour component (TCC).
    if ((g_flags & F_TEXTURED) != 0u) {
        bool mesh = i.zflat.y < 0.0;
        float3 stq = float3(i.st, i.zqf.y);
        // Nearest-filtered 2D art uses the native pixel's texel throughout its enlarged block.
        // Sampling between native pixels can expose a tile's transparent border when it is flipped.
        if ((g_flags & F_SPRITE) != 0u) {
            float2 xy = (float2(p) - float2(g_ox, g_oy)) / float2(g_sx, g_sy);
            if (scaled && g_sy > 1.0 && g_tsy == 1u && (g_flags & F_BILINEAR) == 0u) xy = floor(xy);
            // Deltas are relative to the same corner on both triangles. The GS passes
            // two of the slope accumulator's ten fractional bits on to the divider.
            float2 delta = xy * 16.0 - i.sprite.xy;
            stq.xy = (i.zflat.zw + floor(delta * i.sprite.zw / 4096.0) * 0.25) * i.zflat.y;
        } else if ((g_flags & F_PIXEL_GRID) != 0u) {
            // Reconstruct from the same corner on both triangles. A derivative of an interpolated ST
            // can round across a texel boundary when a tile moves by one output pixel.
            int2 cell = (int2(p) - int2(grid_origin())) / int(g_sy);
            stq.xy = g_grid_st + cell.x * g_grid_dx + cell.y * g_grid_dy;
        } else if (scaled && !mesh && g_sy > 1.0 && g_tsy == 1u && (g_flags & F_BILINEAR) == 0u) {
            float2 scale = float2(g_sx, g_sy);
            float2 xy = float2(p) - float2(g_ox, g_oy);
            float2 offset = xy - floor(xy / scale) * scale;
            stq -= ddx_fine(stq) * offset.x + ddy_fine(stq) * offset.y;
        }
        float q = stq.z;
        // The texture divider multiplies by a reciprocal with a 16-bit significand.
        float inv_q = q != 0.0 ? asfloat(asuint(rcp(q)) & 0xffffff00u) : 0.0;
        float2 st = stq.xy * inv_q;
        int4 ct = sample_texture(st, q, scaled, enhanced);
        bool tcc = (g_flags & F_TCC) != 0u;
        if (g_tfx == 0u) {         // MODULATE
            c.xyz = min((ct.xyz * cf.xyz) >> 7, 255);
            c.w = tcc ? min((ct.w * cf.w) >> 7, 255) : cf.w;
        } else if (g_tfx == 1u) {  // DECAL
            c.xyz = ct.xyz;
            c.w = tcc ? ct.w : cf.w;
        } else if (g_tfx == 2u) {  // HIGHLIGHT
            c.xyz = min(((ct.xyz * cf.xyz) >> 7) + cf.w, 255);
            c.w = tcc ? min(ct.w + cf.w, 255) : cf.w;
        } else {                   // HIGHLIGHT2
            c.xyz = min(((ct.xyz * cf.xyz) >> 7) + cf.w, 255);
            c.w = tcc ? ct.w : cf.w;
        }
    }

    // The GS uses a denominator of 256 (R-FOG).
    if ((g_flags & F_FOG) != 0u) {
        int f = interpolated(i.zqf.z).x;
        int3 fogcol = int3(int(g_fogcol & 255u), int((g_fogcol >> 8) & 255u), int((g_fogcol >> 16) & 255u));
        c.xyz = (f * c.xyz + (256 - f) * fogcol) >> 8;
    }

    return c;
}

// Alpha is shaded once. Reject transparent pixels before accessing any ordered views.
static const uint WRITE_RGB = 1, WRITE_ALPHA = 2, WRITE_Z = 4;
uint alpha_test(int a)
{
    if ((g_flags & F_ATEST) == 0u || compare(g_amethod, a, int(g_aref))) return WRITE_RGB | WRITE_ALPHA | WRITE_Z;
    if (g_afail == 1u) return WRITE_RGB | WRITE_ALPHA;
    if (g_afail == 2u) return WRITE_Z;
    if (g_afail == 3u) return g_fbfmt == 0u ? WRITE_RGB : WRITE_RGB | WRITE_ALPHA;
    return 0;
}

// Coverage, depth, destination alpha, blending and masks apply separately to each covered sample.
void write_sample(uint2 p, float zf, int4 c, uint writes, bool scaled, bool ms, uint index)
{
    uint3 location = uint3(p, index);
    bool write_rgb = (writes & WRITE_RGB) != 0;
    bool write_a = (writes & WRITE_ALPHA) != 0;
    bool write_z = (writes & WRITE_Z) != 0;
    uint mask = g_fbmask | ((!write_a || g_fbfmt == 1u) ? 0xff000000u : 0u);
    uint old_fb = 0, old_z = 0;
    [branch] if (mask || (g_flags & (F_DATE | F_BLEND)))
        old_fb = ms ? ms_fb[location] : fb[p];
    bool has_z = (g_flags & F_HASZ) != 0u;
    [branch] if (has_z && (g_zbits == 24u || ((g_flags & F_ZTEST) && g_zmethod >= 2u)))
        old_z = ms ? ms_zb[location] : zb[p];
    uint z = (g_flags & F_EXACT_Z) != 0u ? g_constant_depth :
             zf >= 4294967296.0 ? 0xffffffffu : uint(max(zf, 0.0));
    uint zmask = g_zbits == 32u ? ~0u : ((1u << g_zbits) - 1u);
    z = min(z, zmask);

    // Destination alpha test.
    if ((g_flags & F_DATE) != 0u && g_fbfmt != 1u) {
        uint ad = (old_fb >> 31) & 1u;
        uint want = ((g_flags & F_DATM) != 0u) ? 1u : 0u;
        if (ad != want) return;
    }

    // Depth test (ZTST: NEVER 0, ALWAYS 1, GEQUAL 2, GREATER 3).
    if (has_z && (g_flags & F_ZTEST) != 0u) {
        bool zok;
        if (g_zmethod == 0u) zok = false;
        else if (g_zmethod == 1u) zok = true;
        else if (g_zmethod == 2u) zok = z >= (old_z & zmask);
        else zok = z > (old_z & zmask);
        if (!zok) return;
    }

    // Alpha blend: Cv = (((A - B) * C) >> 7) + D, with A, B, D from {Cs, Cd, 0} and C from {As, Ad, FIX}.
    if ((g_flags & F_BLEND) != 0u && write_rgb && (((g_flags & F_PABE) == 0u) || (c.w & 128) != 0)) {
        int4 d = unpack(old_fb);
        if (g_fbfmt == 1u) d.w = 128;
        int3 cs = c.xyz, cd = d.xyz;
        uint sa = g_blend & 3u, sb = (g_blend >> 2) & 3u, sc = (g_blend >> 4) & 3u, sd = (g_blend >> 6) & 3u;
        int3 a = (sa == 0u) ? cs : ((sa == 1u) ? cd : int3(0, 0, 0));
        int3 b = (sb == 0u) ? cs : ((sb == 1u) ? cd : int3(0, 0, 0));
        int3 dd = (sd == 0u) ? cs : ((sd == 1u) ? cd : int3(0, 0, 0));
        int cc = (sc == 0u) ? c.w : ((sc == 1u) ? d.w : int(g_fix));
        c.xyz = (((a - b) * cc) >> 7) + dd;
    }
    // The dither matrix is the GS pixel's (R-SCALE). An entry of 0 adds nothing: a draw without dithering skips the lookup.
    int entry = 0;
    [branch] if ((g_dimx_lo | g_dimx_hi) != 0u) {
        uint2 dp = scaled ? uint2(max(float2(p) - float2(g_ox, g_oy), 0.0) / float2(g_sx, g_sy)) : p;
        uint rows = (dp.y & 2u) != 0u ? g_dimx_hi : g_dimx_lo;
        entry = int((rows >> (16u * (dp.y & 1u) + 4u * (dp.x & 3u))) & 7u);
    }
    c.xyz = limit3(c.xyz + ((entry ^ 4) - 4));

    if ((g_flags & F_FBA) != 0u) c.w |= 128;
    if (g_fbfmt == 2u) { // a 16-bit frame buffer keeps the high 5 bits of each colour and one bit of alpha
        c.xyz = c.xyz & 0xF8;
        c.w = c.w & 0x80;
    }

    uint new_fb = pack(int4(c.xyz, c.w));
    new_fb = (new_fb & ~mask) | (old_fb & mask);
    if (write_rgb || write_a) {
        if (ms) ms_fb[location] = new_fb;
        else fb[p] = new_fb;
    }
    if (has_z && write_z && (g_flags & F_ZWRITE) != 0u) {
        uint new_z = (z & zmask) | (g_zbits == 24u ? old_z & ~zmask : 0u);
        if (ms) ms_zb[location] = new_z;
        else zb[p] = new_z;
    }
}

float depth(float4 zflat, float z)
{
    return zflat.y > 0.0 ? zflat.x : z;
}

void pixel(PSIn i, bool scaled, bool anisotropic)
{
    // Anisotropic draws only sample ordinary mesh textures, even at a higher internal resolution.
    int4 c = shade_pixel(i, scaled && !anisotropic, anisotropic);
    uint writes = alpha_test(c.a);
    if (writes) write_sample(uint2(i.pos.xy), depth(i.zflat, i.zqf.x), c, writes, scaled, false, 0);
}

void PSMain(PSIn i) { pixel(i, false, false); }
void PSMainScaled(PSIn i) { pixel(i, true, false); }
void PSAnisotropic(PSIn i) { pixel(i, true, true); }

// ForcedSampleCount gives mesh coverage even with only UAVs bound. Shade once per pixel. Sprites and clears
// keep their original rasterization and touch every sample of their pixels, including at tile boundaries.
void multisample(PSIn i, uint coverage, bool scaled_fetch)
{
    bool mesh = i.zflat.y < 0.0;
    int4 c = shade_pixel(i, scaled_fetch, !scaled_fetch);
    uint writes = alpha_test(c.a);
    if (!writes) return;
    uint mask = mesh ? coverage : (1u << g_samples) - 1u;
    [unroll] for (uint index = 0; index < 8; ++index) {
        if (!(mask & (1u << index))) continue;
        float z = i.zqf.x;
        [branch] if (mesh) z = EvaluateAttributeAtSample(i.zqf.x, index);
        write_sample(uint2(i.pos.xy), depth(i.zflat, z), c, writes, true, true, index);
    }
}

void PSMSAA(PSIn i, uint coverage : SV_Coverage) { multisample(i, coverage, false); }
void PSMSAAScaled(PSIn i, uint coverage : SV_Coverage) { multisample(i, coverage, true); }

Texture2DArray<uint> colour_samples : register(t2);
RWTexture2D<uint> result : register(u4);

// Resolve colour only. The high byte is also used as an index and a bit mask, so keep the first sample's
// byte intact, just as for depth. The samples themselves stay live for subsequent draws.
[numthreads(8, 8, 1)]
void CSResolve(uint3 id : SV_DispatchThreadID)
{
    uint w, h, count;
    colour_samples.GetDimensions(w, h, count);
    if (id.x >= w || id.y >= h) return;
    uint4 sum = uint4(unpack(colour_samples[id]));
    uint alpha = sum.w;
    for (uint n = 1; n < count; ++n) sum += uint4(unpack(colour_samples[uint3(id.xy, n)]));
    result[id.xy] = pack(int4((sum.rgb + count / 2) / count, alpha));
}

// A texture view of a live target in another layout (GS §8.3). Map a texel
// to its page, block and word, then invert the producing surface's layout.
// This pass runs only for a layout or pitch change, before palette lookup.
cbuffer TargetView : register(b4)
{
    uint source_layout, view_layout, source_pitch, view_pitch; // pitches in pages
    uint source_num, source_den, source_scale, view_pad;
};

uint block16(uint2 b, bool alternate)
{
    uint block = (b.y & 1) | ((b.x & 1) << 1);
    if (alternate) return block | (b.y & 4) | ((b.y & 2) << 2) | ((b.x & 2) << 3);
    return block | ((b.y & 2) << 1) | ((b.x & 2) << 2) | ((b.y & 4) << 2);
}

uint2 unpack_block16(uint block, bool alternate)
{
    uint x = (block >> 1) & 1, y = block & 1;
    if (alternate) return uint2(x | ((block >> 3) & 2), y | ((block >> 2) & 2) | (block & 4));
    return uint2(x | ((block >> 2) & 2), y | ((block >> 1) & 2) | ((block >> 2) & 4));
}

uint2 unpack_block32(uint block)
{
    return uint2((block & 1) | ((block >> 1) & 2) | ((block >> 2) & 4),
                 ((block >> 1) & 1) | ((block >> 2) & 2));
}

uint source_pixel(uint2 pixel)
{
    uint2 p = uint2((pixel.x * source_num + source_den - 1) / source_den, pixel.y * source_scale);
    uint v = tex.Load(int3(p, 0));
    if (source_layout == 2 || source_layout == 10) // expanded CT16 colour, unlike packed Z16
        v = ((v >> 3) & 31) | ((v >> 6) & 0x3e0) | ((v >> 9) & 0x7c00) | ((v >> 16) & 0x8000);
    return v;
}

[numthreads(8, 8, 1)]
void CSTargetView(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    result.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;

    bool four = view_layout == 0x14, eight = view_layout == 0x13;
    bool indexed = four || eight;
    bool half_view = !indexed && (view_layout & 2) != 0;
    bool tall = half_view || four;
    uint2 xy = indexed ? id.xy >> 1 : id.xy;
    uint page = (xy.y / (tall ? 64u : 32u)) * view_pitch + xy.x / 64;
    uint2 b = uint2((xy.x & 63) / (tall ? 16u : 8u), (xy.y & (tall ? 63u : 31u)) / 8);
    uint block = tall ? block16(b, (view_layout & 8) != 0) :
        (b.x & 1) | ((b.y & 1) << 1) | ((b.x & 2) << 1) | ((b.y & 2) << 2) | ((b.x & 4) << 2);
    if ((view_layout >= 0x30) != (source_layout >= 0x30)) block ^= 24;

    // Position in the 8 x 8 array of words of a block. Indexed formats
    // alternate the halves of successive columns and select a byte or nibble.
    uint wx = id.x & 7, wy = xy.y & 7;
    uint shift = half_view ? ((id.x & 8) << 1) : 0;
    if (indexed) {
        wx ^= ((id.y << 1) ^ id.y) & 4;
        wy = (wy & 6) | (id.y & 1);
        shift = four ? (id.x & 24) | ((id.y & 2) << 1) : ((id.x & 8) << 1) | ((id.y & 2) << 2);
    }
    bool half_source = (source_layout & 2) != 0;
    uint2 base = uint2(page % source_pitch, page / source_pitch) * uint2(64, half_source ? 64 : 32);
    uint word;
    if (half_source) {
        uint2 p = base + unpack_block16(block, (source_layout & 8) != 0) * uint2(16, 8) + uint2(wx, wy);
        word = source_pixel(p) | (source_pixel(p + uint2(8, 0)) << 16);
    } else {
        word = source_pixel(base + unpack_block32(block) * 8 + uint2(wx, wy));
    }
    result[id.xy] = (word >> shift) & (four ? 15u : eight ? 255u : half_view ? 65535u : ~0u);
}

// ---- the presentation pass: a display buffer to an RGBA8 image, stretched to the output size ----

cbuffer Present : register(b1)
{
    uint4 p_source;  // x, y: where the display area starts in the buffer; z, w: its width and height
    float4 p_output; // output width, output height, the buffer's width and height
    uint4 p_mix;     // second read's x, y, height (zero for a single read), background RGB and first weight
};

// Keep the display numerator intact across filtering. The mixer has unity at
// 255, unlike the drawing blend. Outside the second rectangle it uses BGCOLOR.
uint3 display_rgb(uint2 offset)
{
    uint3 rgb = uint3(unpack(tex.Load(int3(p_source.xy + offset, 0))).rgb);
    if (p_mix.z == 0u) return rgb * 255u;
    uint other = offset.y < p_mix.z ? tex.Load(int3(p_mix.xy + offset, 0)) : p_mix.w;
    uint a = p_mix.w >> 24;
    return rgb * a + uint3(unpack(other).rgb) * (255u - a);
}

float4 PresentFetch(int x, int y)
{
    x = clamp(x, int(p_source.x), int(p_source.x + p_source.z) - 1);
    y = clamp(y, int(p_source.y), int(p_source.y + p_source.w) - 1);
    return float4(display_rgb(uint2(x, y) - p_source.xy) / 65025.0, 1.0);
}

void VSFull(uint id : SV_VertexID, out float4 pos : SV_Position)
{
    float2 uv = float2(float((id << 1) & 2u), float(id & 2u));
    pos = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    pos.y = -pos.y;
}

float4 PresentBilinear(float2 sp)
{
    float2 fl = floor(sp);
    float2 w = sp - fl;
    int2 i = int2(fl);
    return lerp(lerp(PresentFetch(i.x, i.y), PresentFetch(i.x + 1, i.y), w.x),
                lerp(PresentFetch(i.x, i.y + 1), PresentFetch(i.x + 1, i.y + 1), w.x), w.y);
}

float luma(float3 rgb) { return dot(rgb, float3(0.299, 0.587, 0.114)); }

// FXAA at the internal resolution, before the display stretch. PresentFetch clamps every tap to the
// visible rectangle, including for a display area offset inside a larger buffer.
[numthreads(8, 8, 1)]
void CSFXAA(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= p_source.zw)) return;
    int2 p = int2(p_source.xy + id.xy);
    float3 centre = PresentFetch(p.x, p.y).rgb;
    float nw = luma(PresentFetch(p.x - 1, p.y - 1).rgb);
    float ne = luma(PresentFetch(p.x + 1, p.y - 1).rgb);
    float sw = luma(PresentFetch(p.x - 1, p.y + 1).rgb);
    float se = luma(PresentFetch(p.x + 1, p.y + 1).rgb);
    float low = min(luma(centre), min(min(nw, ne), min(sw, se)));
    float high = max(luma(centre), max(max(nw, ne), max(sw, se)));
    [branch] if (high - low >= max(1.0 / 24.0, high / 8.0)) {
        // Follow the edge tangent. Keep the shorter span when the longer filter crosses another edge.
        float2 tangent = float2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
        float reduce = max((nw + ne + sw + se) / 32.0, 1.0 / 128.0);
        float2 span = clamp(tangent / (min(abs(tangent.x), abs(tangent.y)) + reduce), -8.0, 8.0);
        float3 inner = 0.5 * (PresentBilinear(p - span / 6.0).rgb + PresentBilinear(p + span / 6.0).rgb);
        float3 outer = 0.5 * (PresentBilinear(p - span / 2.0).rgb + PresentBilinear(p + span / 2.0).rgb);
        float3 wide = 0.5 * (inner + outer);
        centre = luma(wide) < low || luma(wide) > high ? inner : wide;
    }
    result[p] = pack(int4(round(centre * 255.0), 255));
}

float4 PSPresent(float4 pos : SV_Position) : SV_Target0
{
    // With no horizontal resize the aspect correction needs at most two
    // adjacent rows. Use exact centre-to-centre weights and round once to
    // bytes, so a half-step cannot land on opposite sides on different GPUs.
    uint height = uint(p_output.y);
    if (uint(p_output.x) == p_source.z && height >= p_source.w) {
        uint span = 2u * height;
        uint y = uint(max(0, int((2u * uint(pos.y) + 1u) * p_source.w) - int(height)));
        uint2 p = uint2(uint(pos.x), y / span);
        uint f = y % span;
        uint3 a = display_rgb(p);
        uint3 b = display_rgb(uint2(p.x, min(p.y + 1, p_source.w - 1)));
        uint3 rgb = (a * (span - f) + b * f + span * 127u + height) / (255u * span);
        return float4(rgb / 255.0, 1.0);
    }
    float2 scale = float2(float(p_source.z), float(p_source.w)) / p_output.xy;
    float2 origin = float2(float(p_source.x), float(p_source.y));
    if (scale.x <= 1.0 && scale.y <= 1.0) {
        float4 c = PresentBilinear(pos.xy * scale - 0.5 + origin);
        return float4(c.rgb, 1.0);
    }
    // A display area larger than the output (a scaled render target shown in a smaller window, R-SCALE): the mean of a
    // grid of bilinear taps over the output pixel's footprint, up to 4 x 4.
    int2 n = int2(clamp(ceil(scale - 0.001), 1.0, 4.0));
    float4 sum = 0.0;
    for (int y = 0; y < n.y; ++y)
        for (int x = 0; x < n.x; ++x)
            sum += PresentBilinear((floor(pos.xy) + (float2(x, y) + 0.5) / float2(n)) * scale - 0.5 + origin);
    return float4(sum.rgb / float(n.x * n.y), 1.0);
}
