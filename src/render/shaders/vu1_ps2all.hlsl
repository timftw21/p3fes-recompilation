// The vertex shader that stands for the transform, lighting and fog part of RenderWare's PS2All pipeline (DESIGN.txt
// section 4, "Transform and lighting"; knowledge/vu1_programs.md V-PS2ALL-TRANSFORM). It reads a mesh's model-space
// vertices as data (the draw list's DrawMesh: positions from the geometry's morph target, texture coordinates, the
// vertex colour) and gives what the VU1 program's XGKICK would give the GS: the screen position, the GS depth, the
// perspective divisor q with s and t multiplied by it, the colour in the GS's units (0x80 is 1.0) and the fog value.
// They feed the pixel shader of gs.hlsl unchanged. Nothing here reads a VIF code or a packet.
//
// The camera is RenderWare's (row-vector matrices, a left-handed view space with z forward):
//   p'    = (model position, 1) * model_view
//   ndc   = (x' / z' + view_offset.x) * recip_view_window.x   (and y, with the sign flipped for the raster)
//   x_win = (ndc_x * 0.5 + 0.5) * raster_w,  y_win = (0.5 + ndc_y * 0.5) * raster_h  (the game's view matrix already flips y: up.y = -1)
//   z_gs  = z_scale / z' + z_shift   (RenderWare's PS2 camera: zBufferNear 65535 at the near plane, zBufferFar 0)
// UNVERIFIED against the microprogram; the clip test is D3D11's (the guard band replaces the program's own clip).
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
    float4 m_projection; // recip_view_window.xy, view_offset.xy
    float4 m_depth;      // z_scale, z_shift, near, far
    float4 m_raster;     // raster width, raster height
    float4 m_colour;     // the material colour as a factor
};

struct VSIn
{
    float4 pos : POSITION;    // model-space x, y, z
    float2 st : TEXCOORD0;    // s, t
    float4 col : COLOR0;      // r, g, b, a in the GS's units
    float fog : TEXCOORD1;
    float zconst : TEXCOORD2;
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
    // camera plane is clipped properly (the divide by p.z is the rasteriser's): with w = p.z,
    //   x_ndc * w = (x + view_offset.x * z) * recip_view_window.x * (raster_w / target_w) + (raster_w / target_w - 1) * z
    //   y_ndc * w = (1 - raster_h / target_h) * z - (y + view_offset.y * z) * recip_view_window.y * (raster_h / target_h)
    // which is the window position of the formulas above. The depth is (z - near) * far / (far - near), so that z / w is
    // 0 at the near plane and 1 at the far plane (the rasteriser's depth clip is off: only the pixel shader's depth counts).
    float sx = m_raster.x / float(g_targetw), sy = m_raster.y / float(g_targeth);
    float cx = (p.x + m_projection.z * p.z) * m_projection.x * sx + (sx - 1.0) * p.z;
    float cy = (1.0 - sy) * p.z - (p.y + m_projection.w * p.z) * m_projection.y * sy;
    float cz = (p.z - m_depth.z) * m_depth.w / max(m_depth.w - m_depth.z, 1.0);
    o.pos = float4(cx, cy, cz, p.z);
    float z = max(p.z, 1.0e-4);
    float zgs = clamp(m_depth.x / z + m_depth.y, 0.0, 65535.0);
    float q = 1.0 / z;
    o.zqf = float4(zgs, q, v.fog, 0.0);
    o.st = v.st * q;
    o.col = v.col * m_colour;
    o.zflat = float2(zgs, 0.0);
    return o;
}