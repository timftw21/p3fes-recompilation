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
    float g_edge_lo, g_edge_hi; uint g_edges, g_pad0; // R-WIDE: vertices on the display's edges go to the target's
    float2 g_grid_xy, g_grid_st, g_grid_dx, g_grid_dy;
};

Texture2D<uint> tex : register(t0);
Texture2D<uint> pal : register(t1);
RasterizerOrderedTexture2D<uint> fb : register(u0);
RasterizerOrderedTexture2D<uint> zb : register(u1);

struct VSIn
{
    float4 pos : POSITION;   // x, y in window pixels, z, q
    float2 st : TEXCOORD0;   // s, t (multiplied by q for a perspective texture)
    float4 col : COLOR0;     // r, g, b, a in the GS's units (0 to 255, alpha 0x80 = 1.0)
    float fog : TEXCOORD1;   // 0 to 255
    float zconst : TEXCOORD2; // 1: all three vertices of the triangle have this depth
};

struct PSIn
{
    float4 pos : SV_Position;
    noperspective float4 zqf : TEXCOORD0; // z, q, fog
    noperspective float2 st : TEXCOORD1;
    noperspective float4 col : COLOR0;
    float3 mesh_uvz : TEXCOORD3; // perspective-correct UV and camera depth
    nointerpolation float4 flat_col : COLOR1;
    nointerpolation float3 zflat : TEXCOORD2; // the first vertex's depth, and whether it holds for the triangle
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
    float2 xy = floor(v.pos.xy * 16.0) / 16.0 * float2(g_sx, g_sy) + float2(g_ox, 0.0) + 0.5;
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
    o.zqf = float4(v.pos.z, asfloat(asuint(v.pos.w) & 0xffffff00u), v.fog, 0.0);
    o.st = asfloat(asuint(v.st) & 0xffffff00u);
    o.col = v.col;
    o.zflat = float3(v.pos.z, v.zconst, 0.0);
    o.mesh_uvz = 0.0;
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

// `scaled` is a compile-time constant: PSMain (1x) leaves every scaled path out, PSMainScaled (R-SCALE) has them.
int4 fetch(int x, int y, uint level, bool scaled)
{
    [branch] if (!scaled || (g_tnum == 1u && g_tden == 1u && g_tsy == 1u)) {
        x = address(x, int(max(1u, g_texw >> level)), g_wms, g_minu >> level, g_maxu >> level);
        y = address(y, int(max(1u, g_texh >> level)), g_wmt, g_minv >> level, g_maxv >> level);
    } else {
        x = address_scaled(x, int(max(1u, g_texw >> level)), g_wms, g_minu >> level, g_maxu >> level, int(g_tnum), int(g_tden));
        y = address_scaled(y, int(max(1u, g_texh >> level)), g_wmt, g_minv >> level, g_maxv >> level, int(g_tsy), 1);
    }
    uint raw = tex.Load(int3(x, y, level)).x;
    uint format = g_texfmt;
    if ((g_flags & F_PACKED16) != 0u) {
        raw = ((raw & 0x1fu) << 3) | ((raw & 0x3e0u) << 6) |
              ((raw & 0x7c00u) << 9) | ((raw & 0x8000u) << 16);
    }
    if ((g_flags & F_INDEXED) != 0u) {
        uint index = (raw >> g_index_shift) & (((g_flags & F_PAL4) != 0u) ? 15u : 255u);
        raw = pal.Load(int3(int((index + g_cluto) & 255u), 0, 0)).x;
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
        float2 sc = clamp(coord * ts + bias, -32767.0 * ts, 32767.0 * ts) - (linear_filter ? 8.0 * ts : 0.0);
        int2 mapped = coord >= 32768.0 ? int2(floor(32767.0 * ts)) : (coord <= -32768.0 ? int2(0, 0) : int2(floor(sc)));
        uv = ts == 1.0 ? uv : mapped;
    }
    int2 i = uv >> 4;
    int4 colour = fetch(i.x, i.y, level, scaled);
    if (linear_filter) {
        int2 f = uv & 15;
        int4 top = (colour * (16 - f.x) + fetch(i.x + 1, i.y, level, scaled) * f.x) >> 4;
        int4 bottom = (fetch(i.x, i.y + 1, level, scaled) * (16 - f.x) + fetch(i.x + 1, i.y + 1, level, scaled) * f.x) >> 4;
        colour = (top * (16 - f.y) + bottom * f.y) >> 4;
    }
    return colour;
}

int4 sample_texture(float2 st, float q, bool scaled)
{
    uint level = 0;
    int fraction = 0;
    if (g_max_level != 0 && g_mip_filter != 0) {
        float lod = clamp(g_lod_bias - g_lod_scale * log2(max(abs(q), 1.0e-30)), 0.0, float(g_max_level));
        level = uint(g_mip_filter == 1 ? lod + 0.5 : lod);
        if (g_mip_filter == 2) fraction = int(frac(lod) * 16.0);
    }
    int4 colour = sample_level(st, level, scaled);
    if (fraction != 0) colour = (colour * (16 - fraction) + sample_level(st, level + 1, scaled) * fraction) >> 4;
    return colour;
}

int3 limit3(int3 v)
{
    return ((g_flags & F_CLAMP) != 0u) ? clamp(v, 0, 255) : (v & 255);
}

void pixel(PSIn i, bool scaled)
{
    uint2 p = uint2(i.pos.xy);
    float4 shade = ((g_flags & F_FLAT_MESH) != 0u) ? i.flat_col : i.col;
    int4 cf = int4(clamp(shade + 0.5, 0.0, 255.0));
    int4 c = cf;

    // Texture mapping: the texture function (TFX) and the texture colour component (TCC).
    if ((g_flags & F_TEXTURED) != 0u) {
        bool mesh = i.zflat.y < 0.0;
        float3 stq = float3(i.st, i.zqf.y);
        // Nearest-filtered 2D art uses the native pixel's texel throughout its enlarged block.
        // Sampling between native pixels can expose a tile's transparent border when it is flipped.
        if ((g_flags & F_PIXEL_GRID) != 0u) {
            // Reconstruct from the same corner on both triangles. A derivative of an interpolated ST
            // can round across a texel boundary when a tile moves by one output pixel.
            int2 cell = (int2(p) - int2(grid_origin())) / int(g_sy);
            stq.xy = g_grid_st + cell.x * g_grid_dx + cell.y * g_grid_dy;
        } else if (scaled && !mesh && g_sy > 1.0 && g_tsy == 1u && (g_flags & F_BILINEAR) == 0u) {
            float2 scale = float2(g_sx, g_sy);
            float2 xy = float2(p) - float2(g_ox, 0.0);
            float2 offset = xy - floor(xy / scale) * scale;
            stq -= ddx_fine(stq) * offset.x + ddy_fine(stq) * offset.y;
        }
        float q = stq.z;
        // The texture divider multiplies by a reciprocal with a 16-bit significand.
        float inv_q = q != 0.0 ? asfloat(asuint(rcp(q)) & 0xffffff00u) : 0.0;
        float2 st = stq.xy * inv_q;
        float texture_q = i.zflat.y == -1.0 ? rcp(i.mesh_uvz.z) : q;
        int4 ct = sample_texture(mesh ? i.mesh_uvz.xy : st, texture_q, scaled);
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
        int f = int(clamp(i.zqf.z + 0.5, 0.0, 255.0));
        int3 fogcol = int3(int(g_fogcol & 255u), int((g_fogcol >> 8) & 255u), int((g_fogcol >> 16) & 255u));
        c.xyz = (f * c.xyz + (256 - f) * fogcol) >> 8;
    }

    uint old_fb = fb[p];
    bool has_z = (g_flags & F_HASZ) != 0u;
    uint old_z = has_z ? zb[p] : 0u;
    float zf = (i.zflat.y > 0.0) ? i.zflat.x : i.zqf.x;
    if (i.zflat.y == -1.0) zf = i.zflat.x / i.mesh_uvz.z + i.zflat.z;
    if (i.zflat.y < 0.0) zf = clamp(zf, 0.0, 65535.0);
    uint z = (g_flags & F_EXACT_Z) != 0u ? g_constant_depth :
             zf >= 4294967296.0 ? 0xffffffffu : uint(round(max(zf, 0.0)));
    uint zmask = g_zbits == 32u ? ~0u : ((1u << g_zbits) - 1u);
    z = min(z, zmask);

    bool write_rgb = true, write_a = true, write_z = true;

    // Alpha test and what a failure still writes (AFAIL: KEEP 0, FB_ONLY 1, ZB_ONLY 2, RGB_ONLY 3).
    if ((g_flags & F_ATEST) != 0u && !compare(g_amethod, c.w, int(g_aref))) {
        if (g_afail == 0u) return;
        write_rgb = (g_afail == 1u) || (g_afail == 3u);
        write_a = g_afail == 1u || (g_afail == 3u && g_fbfmt != 0u);
        write_z = (g_afail == 2u);
    }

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
        uint2 dp = scaled ? uint2(max(float2(p) - float2(g_ox, 0.0), 0.0) / float2(g_sx, g_sy)) : p;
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
    if (!write_a || g_fbfmt == 1u) new_fb = (new_fb & 0x00FFFFFFu) | (old_fb & 0xFF000000u);
    new_fb = (new_fb & ~g_fbmask) | (old_fb & g_fbmask);
    if (write_rgb || write_a) fb[p] = new_fb;
    if (has_z && write_z && (g_flags & F_ZWRITE) != 0u) {
        zb[p] = (z & zmask) | (g_zbits == 24u ? old_z & ~zmask : 0u);
    }
}

// The pixel shader at 1x, and the permutation the renderer binds above 1x (R-SCALE).
void PSMain(PSIn i) { pixel(i, false); }
void PSMainScaled(PSIn i) { pixel(i, true); }

// ---- the presentation pass: a display buffer to an RGBA8 image, stretched to the output size ----

cbuffer Present : register(b1)
{
    uint4 p_source;  // x, y: where the display area starts in the buffer; z, w: its width and height
    float4 p_output; // output width, output height, the buffer's width and height
};

float4 PresentFetch(int x, int y)
{
    x = clamp(x, int(p_source.x), int(p_source.x + p_source.z) - 1);
    y = clamp(y, int(p_source.y), int(p_source.y + p_source.w) - 1);
    uint raw = tex.Load(int3(x, y, 0)).x;
    return float4(float(raw & 255u), float((raw >> 8) & 255u), float((raw >> 16) & 255u), 255.0) / 255.0;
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

float4 PSPresent(float4 pos : SV_Position) : SV_Target0
{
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
