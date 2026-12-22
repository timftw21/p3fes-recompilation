// The vertex shaders for RenderWare's PS2All, brush and particle programs (DESIGN.txt
// section 4, "Transform and lighting"; knowledge/vu1_programs.md V-PS2ALL-TRANSFORM). It reads a mesh's model-space
// vertices as data (the draw list's DrawMesh: positions from the geometry's morph target, texture coordinates, the
// vertex colour) and gives what the VU1 program's XGKICK would give the GS: the screen position, the GS depth, the
// perspective divisor q with s and t multiplied by it, the colour in the GS's units (0x80 is 1.0) and the fog value.
// They feed the pixel shader of gs.hlsl unchanged. Nothing here reads a VIF code or a packet.
//
// The camera is RenderWare's (row-vector matrices, z forward). RenderWare's view matrix already holds the projection: it
// maps the view window (its size and offset) to x' / z' and y' / z' from 0 to 1, top left to bottom right (for a parallel
// camera, x' and y' themselves), so:
//   p'    = (model position, 1) * model_view          (the atomic's LTM times RwCamera::viewMatrix)
//   x_win = x' / z' * raster_w,  y_win = y' / z' * raster_h
//   z_gs  = z_scale / z' + z_shift   (perspective: zBufferNear 65535 at the near plane, zBufferFar 0 at the far one)
//   z_gs  = z_scale * z' + z_shift   (parallel)
// The first rule applied the view window a second time, which magnified the picture about 2.4 x 3.2 times around the
// view's top left corner. UNVERIFIED against the microprogram; the clip test is D3D11's (the guard band replaces the
// program's own clip).
//
// The structures below repeat gs.hlsl's (a vertex shader and a pixel shader meet by semantic).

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
    float g_edge_lo, g_edge_hi; uint g_edges; float g_oy; // same layout as gs.hlsl
    float2 g_grid_xy, g_grid_st, g_grid_dx, g_grid_dy;
    uint g_anisotropy, g_samples;
};

cbuffer Mesh : register(b1)
{
    row_major float4x4 m_model_view;
    float4 m_projection; // recip_view_window.xy, view_offset.xy (for the record: the view matrix holds them)
    float4 m_depth;      // z_scale, z_shift, near, far
    float4 m_raster;     // raster width, raster height, projection type (1 perspective, 2 parallel), lit (1: light it)
    float4 m_colour;     // the material colour as a factor
    float4 m_normal[3];  // takes a model-space normal to where its dot with a world light direction is the program's
    float4 m_ambient;    // rgb: the ambient lights times the surface's ambient coefficient; w: directional lights
    float4 m_light_dir[4]; // xyz: the world direction each directional light travels
    float4 m_light_col[4]; // rgb: its colour times the surface's diffuse coefficient
    float4 m_unit;         // x: the GS colour of 1.0 (128.1 textured, 255 untextured); y: fogged; z: fog end; w: fog scale
    float4 m_env[4];       // effect frame, coefficient and bump depth constants
    uint m_local_count, m_local_index, m_program, m_pass;
    float4 m_uv_basis, m_uv_offset;
};

struct LocalLight {
    float4 position, axis, colour;
};
cbuffer LocalLights : register(b4)
{
    LocalLight m_lights[60];
};

// 0x006b64e8, 0x006b6660 and 0x006b6850. Both the position and the normal
// are in model space after skinning. The spot axis points away from the lamp.
float3 local_light(LocalLight light, float3 p, float3 n)
{
    float3 delta = light.position.xyz - p;
    float d2 = dot(delta, delta);
    if (d2 <= 0.0) return 0.0;
    float inv = rsqrt(d2);
    float intensity = max(0.0, dot(n, delta)) * max(0.0, inv - light.position.w);
    if (light.colour.w != 0.0)
    {
        float cone = light.axis.w - dot(light.axis.xyz, delta) * inv;
        intensity *= light.colour.w < 0.0 ? step(0.0, cone) : max(0.0, cone) * light.colour.w;
    }
    return intensity * light.colour.rgb;
}

struct VSIn
{
    float4 pos : POSITION;    // model-space x, y, z
    float2 st : TEXCOORD0;    // s, t
    float4 col : COLOR0;      // r, g, b, a in the GS's units
    float fog : TEXCOORD1;
    float zconst : TEXCOORD2;
    float3 nrm : NORMAL;      // model-space normal (0 when the mesh has none)
};

struct PSIn
{
    float4 pos : SV_Position;
    noperspective float4 zqf : TEXCOORD0; // z, q, fog
    noperspective float2 st : TEXCOORD1;
    noperspective float4 col : COLOR0;
    float3 mesh_uvz : TEXCOORD3; // perspective-correct UV and camera depth
    nointerpolation float4 flat_col : COLOR1;
    nointerpolation float3 zflat : TEXCOORD2;
};

// The bone matrices of a skinned mesh (V-PS2ALL-SKIN): x of the first vector is the count, then three rows a bone, the
// transposed 3 x 4 matrix (right, up, at, pos as columns), so that a row's dot product with (p, 1) is one coordinate.
cbuffer Bones : register(b2)
{
    float4 m_bone_count;
    float4 m_bones[768];
};

struct VSInSkin
{
    float4 pos : POSITION;
    float2 st : TEXCOORD0;
    float4 col : COLOR0;
    float fog : TEXCOORD1;
    float zconst : TEXCOORD2;
    float3 nrm : NORMAL;
    uint bones : BLENDINDICES; // four bone numbers a byte each, the first in the low byte
    float4 weights : BLENDWEIGHT;
};

// The bridges scale every material alpha by 0x3b011b50, 128.1 / 255 / 255 (0x0049cab0), where the vertex alpha is in 1 / 128.
static const float ALPHA_UNIT = 128.1 / 128.0;

// Each entry supplies constant projection and material operations. FXC removes
// the other programs' arithmetic, including the whole light loop for particles.
static const int BASE = 0, UV = 1, ENVIRONMENT = 2, BUMP = 3, UNLIT = 4, SPRITE = 5, ROTATED = 6;
PSIn mesh_vertex(float3 model_pos, float3 model_nrm, VSIn v, bool parallel, int effect)
{
    PSIn o;
    float3 p = mul(float4(model_pos, 1.0), m_model_view).xyz;
    // The sprite tank gives the VU a centre and a size (0x478684, 0x5ca8f0).
    // v.nrm carries the signed corner size in view space and the in-plane angle.
    if (effect == SPRITE || effect == ROTATED)
    {
        float2 corner = v.nrm.xy;
        if (effect == ROTATED)
        {
            // 0x77b400..0x77b4e8 works in turns. The two lanes yield cos and sin.
            float2 phase = abs(v.nrm.z - float2(0.0, 1.5707964)) * 0.15915494;
            float2 x = abs(frac(phase) - 0.5) - 0.25;
            float2 x2 = x*x, x4 = x2*x2;
            float2 correction = -41.3417*x2 + 81.60525*x4 - 76.70586*(x4*x2) + 42.058693*(x4*x4);
            float2 wave = 6.2831855*x + x*correction;
            float cs = wave.x, sn = wave.y;
            corner = float2(corner.x * cs - corner.y * sn, corner.x * sn + corner.y * cs);
        }
        p.xy += corner * m_projection.xy * 0.25;
    }
    // The homogeneous position D3D11 clips, linear in the camera-space position so that a triangle that crosses the
    // camera plane is clipped properly (the divide by w is the rasteriser's). With w = z' (1 for a parallel camera):
    //   x_ndc * w = 2 * x' * (raster_w / target_w) - w,   y_ndc * w = w - 2 * y' * (raster_h / target_h)
    // which is the window position of the formulas above. The depth makes z / w 0 at the near plane and 1 at the far one.
    float w = parallel ? 1.0 : p.z;
    // The raster over the target as allocated, through the enhancements' mapping (R-SCALE, R-WIDE: sx and sy are 1 and pw x
    // ph the GS's target at the reference). The half-pixel term is a pixel of the target as allocated.
    float sx = m_raster.x * g_sx / float(g_pw), sy = m_raster.y * g_sy / float(g_ph);
    // A menu panel can share the horizontal offset of its controls. Scene meshes always have zero offset.
    float cx = 2.0 * sx * p.x - w + (1.0 + 2.0 * g_ox) * w / float(g_pw);
    float cy = w - 2.0 * sy * p.y - w / float(g_ph);
    float range = max(m_depth.w - m_depth.z, 1.0e-6);
    float cz = parallel ? (p.z - m_depth.z) / range : (p.z - m_depth.z) * m_depth.w / range;
    o.pos = float4(cx, cy, cz, w);
    // Perspective interpolation of UV and camera-space depth remain valid through near-plane clipping.
    float zgs = m_depth.x * p.z + m_depth.y;
    // The fog (V-PS2ALL-FOG): RenderWare's linear fog from the camera's constants, F = (z - end) * -255 / (end - fogPlane),
    // 255 (no fog) up to the fog plane and 0 (the fog colour) at the end, which is the far plane unless the driver's own
    // fog distance replaces it.
    // The programs truncate it to the GS's integer (FTOI4 and XYZF2's F).
    float fog = m_unit.y != 0.0 ? trunc(clamp((p.z - m_unit.z) * m_unit.w, 0.0, 255.0)) : v.fog;
    o.zqf = float4(zgs, 1.0, fog, 0.0);
    o.st = 0.0;
    // 0x75b668 and 0x75d790 accumulate the translation first, then right
    // and up. The dual draw has its own matrix and its own coordinate stream.
    float2 st = v.st;
    if (effect == UV)
        st = m_uv_offset.xy + m_uv_basis.xy * v.st.x + m_uv_basis.zw * v.st.y;
    o.mesh_uvz = float3(st, p.z);
    // The colour the program gives the GS (V-PS2ALL-LIGHTING): the vertex colour as a factor (the prelit colour, or 0
    // without one) plus, for a lit mesh, the ambient lights and each directional light's colour
    // times the cosine between the normal and the way back to the light. The VU caps that sum at 255 (1.0 here)
    // before multiplying by the material colour and the GS unit. Alpha passes through unlit.
    float3 c = v.col.rgb / 128.0;
    if (effect < UNLIT && m_raster.w != 0.0)
    {
        // Not renormalized (V-PS2ALL-NORMALS): the programs light with the instance data's quantized normal, blended by the
        // skin's weights, as it is.
        float3 n = model_nrm.x * m_normal[0].xyz + model_nrm.y * m_normal[1].xyz + model_nrm.z * m_normal[2].xyz;
        c += m_ambient.rgb;
        [unroll] for (int i = 0; i < 4; ++i)
            if (float(i) < m_ambient.w)
                c += m_light_col[i].rgb * max(0.0, -dot(n, m_light_dir[i].xyz));
        [loop] for (uint j = 0; j < m_local_count; ++j)
            c += local_light(m_lights[j], model_pos, model_nrm);
    }
    // The environment map pass (V-PS2ALL-ENVMAP, the program group at 0x006d16d0): the normal through the environment
    // matrix gives s = (1 - n'.x) * 0.5 and t = (1 - n'.y) * 0.5 (the constants {1, 1, 0.5, 0.5} at 0x006b5150), times
    // q like any texture coordinate, and the colour is the first pass's times the coefficient, clamped by the GS's 8
    // bits; alpha stays.
    float3 lit = min(c, 1.0) * m_colour.rgb * m_unit.x;
    if (effect == ENVIRONMENT || effect == BUMP)
    {
        float3 ne = model_nrm.x * m_env[0].xyz + model_nrm.y * m_env[1].xyz + model_nrm.z * m_env[2].xyz;
        if (effect == ENVIRONMENT)
        {
            o.mesh_uvz.xy = (1.0 - ne.xy) * 0.5;
            lit *= m_env[3].y;
        }
        else
        {
            // 0x6c7f08 adds N.xy * coefficient / range * min(1 - far*q, 0)
            // to ST. Our pixel shader gets UV, before multiplication by q.
            o.mesh_uvz.xy += ne.xy * (m_env[3].y * m_env[3].z * min(w - m_env[3].w, 0.0));
        }
    }
    // The programs convert the colour with FTOI0, which truncates.
    o.col = trunc(clamp(float4(lit, v.col.a * m_colour.a * ALPHA_UNIT), 0.0, 255.0));
    o.flat_col = o.col;
    o.zflat = float3(m_depth.x, parallel ? -2.0 : -1.0, m_depth.y);
    return o;
}

cbuffer FillBrush : register(b3)
{
    float4 f_bounds;
    float4 f_colour[4];
    float4 f_uv[2]; // base.xy and delta.zw on each edge
};

// Brush shaders share the colour gradient. A stroke displaces the point in
// the direction of its path normal. A glyph keeps its own atlas coordinates.
static const int FILL = 0, STROKE = 1, FONT = 2;
PSIn brush_vertex(VSIn v, bool parallel, int kind)
{
    float2 t = (v.pos.xy - f_bounds.xy) * f_bounds.zw;
    if (kind == STROKE)
    {
        v.pos.xy += v.col.xy * ((v.st.y != 0 ? -f_bounds.x : f_bounds.x) - f_bounds.y);
        t = float2(v.st.x * f_bounds.z, v.st.y);
    }
    if (kind == FONT) t = float2(v.pos.x * f_bounds.z, v.pos.y);
    float4 top = f_colour[0] + t.x * f_colour[1];
    float4 bottom = f_colour[2] + t.x * f_colour[3];
    if (kind != FONT) v.st = lerp(f_uv[1].xy + t.x * f_uv[1].zw, f_uv[0].xy + t.x * f_uv[0].zw, t.y);
    PSIn o = mesh_vertex(v.pos.xyz, 0.0, v, parallel, UNLIT);
    o.col = trunc(clamp(lerp(bottom, top, t.y), 0.0, 255.0));
    o.flat_col = o.col;
    return o;
}

// RenderWare's skin (V-PS2ALL-SKIN; the model is vu1_model.h's ps2all_skin): the bind-pose position and normal weighted
// through up to four bone matrices; a weight of 0 or a bone past the count adds nothing, and a vertex with no weight at
// all keeps its bind pose. The matrices take the vertex to the atomic's own space, so mesh_vertex is unchanged.
PSIn skin_vertex(VSInSkin s, bool parallel, int effect)
{
    VSIn v;
    v.pos = s.pos, v.st = s.st, v.col = s.col, v.fog = s.fog, v.zconst = s.zconst, v.nrm = s.nrm;
    float3 p = float3(0.0, 0.0, 0.0), n = float3(0.0, 0.0, 0.0);
    float sum = 0.0;
    uint count = (uint)m_bone_count.x;
    [unroll] for (uint k = 0; k < 4; ++k)
    {
        float w = s.weights[k];
        uint b = (s.bones >> (8 * k)) & 255;
        if (w != 0.0 && b < count)
        {
            float4 r0 = m_bones[3 * b], r1 = m_bones[3 * b + 1], r2 = m_bones[3 * b + 2];
            float4 q = float4(s.pos.xyz, 1.0);
            p += w * float3(dot(r0, q), dot(r1, q), dot(r2, q));
            n += w * float3(dot(r0.xyz, s.nrm), dot(r1.xyz, s.nrm), dot(r2.xyz, s.nrm));
            sum += w;
        }
    }
    if (sum == 0.0)
    {
        p = s.pos.xyz;
        n = s.nrm;
    }
    return mesh_vertex(p, n, v, parallel, effect);
}

// The stock and dual programs share a colour calculation. Dual's second
// kick replaces only ST (0x6ec870). It uses the second vertex stream.
#define MESH_ENTRIES(name, effect) \
    PSIn VS##name(VSIn v) { return mesh_vertex(v.pos.xyz, v.nrm, v, false, effect); } \
    PSIn VS##name##Skin(VSInSkin v) { return skin_vertex(v, false, effect); } \
    PSIn VS##name##Parallel(VSIn v) { return mesh_vertex(v.pos.xyz, v.nrm, v, true, effect); } \
    PSIn VS##name##ParallelSkin(VSInSkin v) { return skin_vertex(v, true, effect); }

MESH_ENTRIES(Mesh, BASE)
MESH_ENTRIES(TransformUV, UV)
MESH_ENTRIES(Environment, ENVIRONMENT)
MESH_ENTRIES(Bump, BUMP)

PSIn VSFill(VSIn v) { return brush_vertex(v, false, FILL); }
PSIn VSFillParallel(VSIn v) { return brush_vertex(v, true, FILL); }
PSIn VSStroke(VSIn v) { return brush_vertex(v, false, STROKE); }
PSIn VSStrokeParallel(VSIn v) { return brush_vertex(v, true, STROKE); }
PSIn VSFont(VSIn v) { return brush_vertex(v, false, FONT); }
PSIn VSFontParallel(VSIn v) { return brush_vertex(v, true, FONT); }
PSIn VSParticle(VSIn v) { return mesh_vertex(v.pos.xyz, 0.0, v, false, UNLIT); }
PSIn VSParticleSprite(VSIn v) { return mesh_vertex(v.pos.xyz, 0.0, v, false, SPRITE); }
PSIn VSParticleRotated(VSIn v) { return mesh_vertex(v.pos.xyz, 0.0, v, false, ROTATED); }
