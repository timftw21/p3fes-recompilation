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

PSIn VSMain(VSIn v)
{
    PSIn o;
    float2 xy = floor(v.pos.xy * 16.0) / 16.0 + 0.5;
    o.pos = float4(xy.x * 2.0 / g_targetw - 1.0, 1.0 - xy.y * 2.0 / g_targeth, 0.5, 1.0);
    o.zqf = float4(v.pos.z, v.pos.w, v.fog, 0.0);
    o.st = v.st;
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

int4 fetch(int x, int y, uint level)
{
    x = address(x, int(max(1u, g_texw >> level)), g_wms, g_minu >> level, g_maxu >> level);
    y = address(y, int(max(1u, g_texh >> level)), g_wmt, g_minv >> level, g_maxv >> level);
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

int4 sample_level(float2 st, uint level)
{
    float2 coord = st * float2(max(1u, g_texw >> level), max(1u, g_texh >> level)) * 16.0;
    bool linear_filter = (g_flags & F_BILINEAR) != 0u;
    int2 uv = int2(clamp(coord, -32767.0, 32767.0)) - (linear_filter ? 8 : 0);
    // The GS saturates each STQ coordinate before applying the filter offset.
    uv = coord >= 32768.0 ? int2(32767, 32767) : (coord <= -32768.0 ? int2(0, 0) : uv);
    int2 i = uv >> 4;
    int4 colour = fetch(i.x, i.y, level);
    if (linear_filter) {
        int2 f = uv & 15;
        int4 top = (colour * (16 - f.x) + fetch(i.x + 1, i.y, level) * f.x) >> 4;
        int4 bottom = (fetch(i.x, i.y + 1, level) * (16 - f.x) + fetch(i.x + 1, i.y + 1, level) * f.x) >> 4;
        colour = (top * (16 - f.y) + bottom * f.y) >> 4;
    }
    return colour;
}

int4 sample_texture(float2 st, float q)
{
    uint level = 0;
    int fraction = 0;
    if (g_max_level != 0 && g_mip_filter != 0) {
        float lod = clamp(g_lod_bias - g_lod_scale * log2(max(abs(q), 1.0e-30)), 0.0, float(g_max_level));
        level = uint(g_mip_filter == 1 ? lod + 0.5 : lod);
        if (g_mip_filter == 2) fraction = int(frac(lod) * 16.0);
    }
    int4 colour = sample_level(st, level);
    if (fraction != 0) colour = (colour * (16 - fraction) + sample_level(st, level + 1) * fraction) >> 4;
    return colour;
}

int3 limit3(int3 v)
{
    return ((g_flags & F_CLAMP) != 0u) ? clamp(v, 0, 255) : (v & 255);
}

void PSMain(PSIn i)
{
    uint2 p = uint2(i.pos.xy);
    float4 shade = ((g_flags & F_FLAT_MESH) != 0u) ? i.flat_col : i.col;
    int4 cf = int4(clamp(shade + 0.5, 0.0, 255.0));
    int4 c = cf;

    // Texture mapping: the texture function (TFX) and the texture colour component (TCC).
    if ((g_flags & F_TEXTURED) != 0u) {
        float q = i.zqf.y;
        float2 st = (q != 0.0) ? i.st / q : float2(0.0, 0.0);
        bool mesh = i.zflat.y < 0.0;
        float texture_q = i.zflat.y == -1.0 ? rcp(i.mesh_uvz.z) : q;
        int4 ct = sample_texture(mesh ? i.mesh_uvz.xy : st, texture_q);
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
    uint rows = (p.y & 2u) != 0u ? g_dimx_hi : g_dimx_lo;
    int entry = int((rows >> (16u * (p.y & 1u) + 4u * (p.x & 3u))) & 7u);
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

float4 PSPresent(float4 pos : SV_Position) : SV_Target0
{
    float2 scale = float2(float(p_source.z), float(p_source.w)) / p_output.xy;
    float2 sp = pos.xy * scale - 0.5 + float2(float(p_source.x), float(p_source.y));
    float2 fl = floor(sp);
    float2 w = sp - fl;
    int2 i = int2(fl);
    float4 c = lerp(lerp(PresentFetch(i.x, i.y), PresentFetch(i.x + 1, i.y), w.x),
                    lerp(PresentFetch(i.x, i.y + 1), PresentFetch(i.x + 1, i.y + 1), w.x), w.y);
    return float4(c.rgb, 1.0);
}
