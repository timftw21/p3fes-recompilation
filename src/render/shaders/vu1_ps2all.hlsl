// The vertex shader that stands for the transform, lighting and fog part of RenderWare's PS2All pipeline (DESIGN.txt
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
};

cbuffer Mesh : register(b1)
{
    row_major float4x4 m_model_view;
    float4 m_projection; // recip_view_window.xy, view_offset.xy (for the record: the view matrix holds them)
    float4 m_depth;      // z_scale, z_shift, near, far
    float4 m_raster;     // raster width, raster height, projection type (1 perspective, 2 parallel), lit (1: light it)
    float4 m_colour;     // the material colour as a factor
    float4 m_normal[3];  // the atomic's LTM rows (right, up, at): a model-space normal to world space
    float4 m_ambient;    // rgb: the ambient lights times the surface's ambient coefficient; w: directional lights
    float4 m_light_dir[4]; // xyz: the world direction each directional light travels
    float4 m_light_col[4]; // rgb: its colour times the surface's diffuse coefficient
    float4 m_unit;         // x: the GS colour of 1.0 (128 textured, 255 untextured)
};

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
    nointerpolation float2 zflat : TEXCOORD2;
};

PSIn VSMesh(VSIn v)
{
    PSIn o;
    float3 p = mul(float4(v.pos.xyz, 1.0), m_model_view).xyz;
    // The homogeneous position D3D11 clips, linear in the camera-space position so that a triangle that crosses the
    // camera plane is clipped properly (the divide by w is the rasteriser's). With w = z' (1 for a parallel camera):
    //   x_ndc * w = 2 * x' * (raster_w / target_w) - w,   y_ndc * w = w - 2 * y' * (raster_h / target_h)
    // which is the window position of the formulas above. The depth makes z / w 0 at the near plane and 1 at the far one.
    bool parallel = m_raster.z == 2.0;
    float w = parallel ? 1.0 : p.z;
    float sx = m_raster.x / float(g_targetw), sy = m_raster.y / float(g_targeth);
    float cx = 2.0 * sx * p.x - w;
    float cy = w - 2.0 * sy * p.y;
    float range = max(m_depth.w - m_depth.z, 1.0e-6);
    float cz = parallel ? (p.z - m_depth.z) / range : (p.z - m_depth.z) * m_depth.w / range;
    o.pos = float4(cx, cy, cz, w);
    float z = parallel ? 1.0 : max(p.z, 1.0e-4);
    float zgs = clamp(parallel ? m_depth.x * p.z + m_depth.y : m_depth.x / z + m_depth.y, 0.0, 65535.0);
    float q = 1.0 / z;
    o.zqf = float4(zgs, q, v.fog, 0.0);
    o.st = v.st * q;
    // The colour the program gives the GS (V-PS2ALL-LIGHTING): the vertex colour as a factor (the prelit colour, white, or 0
    // for a lit mesh without prelit colours) plus, for a lit mesh, the ambient lights and each directional light's colour
    // times the cosine between the normal and the way back to the light; times the material colour and the GS's unit
    // (128 when textured, 255 when not), clamped only by the GS's 8 bits. Alpha is not lit: 0x80 is 1.0.
    float3 c = v.col.rgb / 128.0;
    if (m_raster.w != 0.0)
    {
        float3 n = v.nrm.x * m_normal[0].xyz + v.nrm.y * m_normal[1].xyz + v.nrm.z * m_normal[2].xyz;
        float len = length(n);
        n = len > 0.0 ? n / len : n;
        c += m_ambient.rgb;
        [unroll] for (int i = 0; i < 4; ++i)
            if (float(i) < m_ambient.w)
                c += m_light_col[i].rgb * max(0.0, -dot(n, m_light_dir[i].xyz));
    }
    o.col = float4(min(c * m_colour.rgb * m_unit.x, 255.0), v.col.a * m_colour.a);
    o.zflat = float2(zgs, 0.0);
    return o;
}