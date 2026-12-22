#pragma once
// The C++ model of the VU1 equivalent in src/render/shaders/vu1_ps2all.hlsl (DESIGN.txt section 4: each HLSL program is
// checked against a model, tool only). It follows the shader's arithmetic in float, step by step, so that
// `run --selftest render` can compare the pixels the GPU draws with the position, depth and perspective divisor it gives.
// knowledge/vu1_programs.md V-PS2ALL-TRANSFORM has the rules and what is UNVERIFIED.

#include <algorithm>
#include <cmath>

#include "system/draw_list.h"
#include "render/vu1_programs.h"

namespace p3fes::render::vu1 {

struct ScreenVertex {
    float x = 0, y = 0; // window pixels
    float z = 0;        // the GS's depth
    float q = 0;        // the perspective divisor (1 / camera-space z)
    float camera_z = 0;
};

// 0x77b400..0x77b4e8. Fold the phase to a quarter turn about zero,
// then evaluate the odd polynomial. The second lane starts a quarter turn earlier.
inline float particle_cos(float angle) {
    const float x = std::abs(std::abs(angle) * 0.15915494f - std::floor(std::abs(angle) * 0.15915494f) - 0.5f) - 0.25f;
    const float x2 = x*x, x4 = x2*x2;
    const float correction = -41.3417f*x2 + 81.60525f*x4 - 76.70586f*(x4*x2) + 42.058693f*(x4*x4);
    return 6.2831855f*x + x*correction;
}

// One model-space position through the PS2All transform of a mesh.
inline ScreenVertex ps2all_transform(const graphics::MeshTransform& t, float px, float py, float pz,
                                     const float* corner = nullptr) {
    const float* m = t.model_view;
    float x = px * m[0] + py * m[4] + pz * m[8] + m[12];
    float y = px * m[1] + py * m[5] + pz * m[9] + m[13];
    const float z = px * m[2] + py * m[6] + pz * m[10] + m[14];
    ScreenVertex o;
    o.camera_z = z;
    // RenderWare's view matrix maps the view window to x / z and y / z from 0 to 1 (V-PS2ALL-TRANSFORM); a parallel
    // camera has no divide and a linear depth.
    const auto path = program(t.program);
    const bool sprite = path.path == Path::Sprite || path.path == Path::RotatedSprite;
    if (sprite && corner) {
        const float angle = path.path == Path::RotatedSprite ? corner[2] : 0;
        const float cs = path.path == Path::RotatedSprite ? particle_cos(angle) : 1;
        const float sn = path.path == Path::RotatedSprite ? particle_cos(angle - 1.5707964f) : 0;
        x += (corner[0]*cs - corner[1]*sn) * t.recip_view_window[0] * 0.25f;
        y += (corner[0]*sn + corner[1]*cs) * t.recip_view_window[1] * 0.25f;
    }
    const bool parallel = sprite || path.ps2all() || path.brush() ? path.parallel : t.projection == 2.0f;
    const float zc = parallel ? 1.0f : z;
    if (zc == 0.0f) return o; // no screen projection on the eye plane
    o.x = x / zc * t.raster_w;
    o.y = y / zc * t.raster_h;
    o.z = std::clamp(parallel ? t.z_scale * z + t.z_shift : t.z_scale / zc + t.z_shift, 0.0f, 65535.0f);
    o.q = 1.0f / zc;
    return o;
}

// PS2fill parameterizes by the bounds, PS2stroke by path distance and edge,
// PS2font by the pen position with texture coordinates from the glyph itself.
inline graphics::Vertex ps2fill_vertex(const graphics::FillBrush& brush, graphics::Vertex v, Path path = Path::Fill) {
    float x = (v.x - brush.bounds[0]) * brush.bounds[2], y = (v.y - brush.bounds[1]) * brush.bounds[3];
    if (path == Path::Stroke) {
        const float d = (v.v != 0 ? -brush.bounds[0] : brush.bounds[0]) - brush.bounds[1];
        v.x += d * v.r, v.y += d * v.g;
        x = v.u * brush.bounds[2], y = v.v;
    } else if (path == Path::Font) {
        x = v.x * brush.bounds[2], y = v.y;
    }
    const auto sample = [&](const auto& edges, unsigned k) {
        const float top = edges[0][k] + x * edges[1][k], bottom = edges[2][k] + x * edges[3][k];
        return bottom + y * (top - bottom);
    };
    const auto colour = [&](unsigned k) { return std::trunc(std::clamp(sample(brush.colour, k), 0.0f, 255.0f)); };
    v.r = colour(0), v.g = colour(1), v.b = colour(2), v.a = colour(3);
    if (path != Path::Font) v.u = sample(brush.uv, 0), v.v = sample(brush.uv, 1);
    return v;
}

inline void transform_uv(const graphics::MeshTransform& t, float& u, float& v) {
    const float x = t.uv[4] + u * t.uv[0] + v * t.uv[2];
    v = t.uv[5] + u * t.uv[1] + v * t.uv[3];
    u = x;
}

// One vertex through RenderWare's skin (V-PS2ALL-SKIN), modelled here for comparison with VSMeshSkin: the weighted sum of
// the bind-pose position (and normal) through up to four bone matrices. `bones` holds each bone's matrix from the skin
// matrix cache as 12 floats (the right, up, at and pos rows, x y z each: p' = p.x right + p.y up + p.z at + pos);
// `indices` packs the four bone numbers a byte each (the first in the low byte, RpSkin's vertexBoneIndices) and
// `weights` are RpSkin's vertexBoneWeights. A weight of 0 or a bone past the count adds nothing; a vertex with no weight
// at all keeps its bind pose (UNVERIFIED: what the microprogram gives it).
inline void ps2all_skin(const float* bones, unsigned bone_count, unsigned indices, const float weights[4], const float p[3],
                        const float* n, float out_p[3], float* out_n) {
    float sum = 0;
    out_p[0] = out_p[1] = out_p[2] = 0;
    if (out_n) out_n[0] = out_n[1] = out_n[2] = 0;
    for (unsigned k = 0; k < 4; ++k) {
        const float w = weights[k];
        const unsigned b = (indices >> (8 * k)) & 255u;
        if (w == 0.0f || b >= bone_count) continue;
        const float* m = bones + 12 * b;
        sum += w;
        for (unsigned j = 0; j < 3; ++j) {
            out_p[j] += w * (p[0] * m[j] + p[1] * m[3 + j] + p[2] * m[6 + j] + m[9 + j]);
            if (out_n && n) out_n[j] += w * (n[0] * m[j] + n[1] * m[3 + j] + n[2] * m[6 + j]);
        }
    }
    if (sum == 0.0f) {
        for (unsigned j = 0; j < 3; ++j) out_p[j] = p[j];
        if (out_n && n)
            for (unsigned j = 0; j < 3; ++j) out_n[j] = n[j];
    }
}

// The fog value F the PS2All program gives the GS for a camera-space z (V-PS2ALL-FOG): `vertex_fog` (255) when the draw
// is not fogged, else RenderWare's linear fog from the camera's constants, clamped and truncated to the GS's 8 bits.
inline float ps2all_fog(const graphics::MeshTransform& t, float camera_z, float vertex_fog = 255.0f) {
    if (t.colour_unit[1] == 0.0f) return vertex_fog;
    return std::trunc(std::clamp((camera_z - t.colour_unit[2]) * t.colour_unit[3], 0.0f, 255.0f));
}

// V-PS2ALL-LOCAL. The VU multiplies the unnormalised dot by (1 / distance - 1 / radius).
inline float local_diffuse(const graphics::LocalLight& l, const float p[3], float nx, float ny, float nz) {
    const float x = l.position[0] - p[0], y = l.position[1] - p[1], z = l.position[2] - p[2];
    const float d2 = x*x + y*y + z*z;
    if (!(d2 > 0)) return 0;
    const float inv = 1.0f / std::sqrt(d2);
    const float facing = std::max(0.0f, x*nx + y*ny + z*nz);
    const float radial = facing * std::max(0.0f, inv - l.position[3]);
    if (l.colour[3] == 0) return radial;
    const float cone = l.axis[3] - (x*l.axis[0] + y*l.axis[1] + z*l.axis[2]) * inv;
    if (cone < 0) return 0;
    return l.colour[3] < 0 ? radial : radial * cone * l.colour[3];
}

// The bridges scale every material alpha by 0x3b011b50, 128.1 / 255 / 255 (0x0049cab0), where the vertex alpha is in 1 / 128.
inline constexpr float kAlphaUnit = 128.1f / 128.0f;

// The colour the PS2All program gives the GS (V-PS2ALL-LIGHTING), the shader's arithmetic in float: `colour` is the
// draw list's vertex colour (0x80 is 1.0: the prelit colour, or 0 without one) and `nx, ny, nz` its
// model-space normal; the result is in the GS's units.
// The normal is used as it is, not renormalized (V-PS2ALL-NORMALS); `normalize` true gives the earlier rule, for comparison.
inline void ps2all_colour(const graphics::MeshTransform& t, float nx, float ny, float nz, const float colour[4], float out[4],
                          const float* position = nullptr, const graphics::LocalLights* lights = nullptr, bool normalize = false) {
    float c[3] = {colour[0] / 128.0f, colour[1] / 128.0f, colour[2] / 128.0f};
    if (t.lit != 0.0f) {
        const float* m = t.normal_matrix;
        float n[3] = {nx * m[0] + ny * m[4] + nz * m[8], nx * m[1] + ny * m[5] + nz * m[9], nx * m[2] + ny * m[6] + nz * m[10]};
        const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (len > 0.0f && normalize)
            for (float& k : n) k /= len;
        for (int k = 0; k < 3; ++k) c[k] += t.ambient[k];
        for (int i = 0; i < 4; ++i) {
            if (float(i) >= t.ambient[3]) break;
            const float* d = t.light_direction[i];
            const float cosine = std::max(0.0f, -(n[0] * d[0] + n[1] * d[1] + n[2] * d[2]));
            for (int k = 0; k < 3; ++k) c[k] += t.light_colour[i][k] * cosine;
        }
        for (u32 i = 0; lights && position && i < t.local_count; ++i) {
            const auto& l = (*lights)[i];
            const float intensity = local_diffuse(l, position, nx, ny, nz);
            for (int k = 0; k < 3; ++k) c[k] += intensity * l.colour[k];
        }
    }
    // The environment map pass multiplies the colour by the coefficient before the clamp (V-PS2ALL-ENVMAP).
    const float env = t.pass == graphics::MeshPass::Environment ? t.env[13] : 1.0f;
    for (int k = 0; k < 3; ++k)
        out[k] = std::trunc(std::clamp(std::min(c[k], 1.0f) * t.colour_scale[k] * t.colour_unit[0] * env, 0.0f, 255.0f));
    out[3] = std::trunc(std::clamp(colour[3] * t.colour_scale[3] * kAlphaUnit, 0.0f, 255.0f)); // FTOI0 truncates
}

// The texture coordinates of the environment map pass (V-PS2ALL-ENVMAP), before the perspective divisor: the model-space
// normal through the environment matrix (rows 0 to 2 of MeshTransform::env), s = (1 - n'.x) / 2, t = (1 - n'.y) / 2.
inline void ps2all_env_st(const graphics::MeshTransform& t, float nx, float ny, float nz, float& s, float& tt) {
    const float* m = t.env;
    const float ex = nx * m[0] + ny * m[4] + nz * m[8], ey = nx * m[1] + ny * m[5] + nz * m[9];
    s = (1.0f - ex) * 0.5f, tt = (1.0f - ey) * 0.5f;
}

inline void ps2all_bump_uv(const graphics::MeshTransform& t, float nx, float ny, float nz, float q, float& u, float& v) {
    const float* m = t.env;
    const float offset = m[13] * m[14] * std::min(1.0f - m[15] * q, 0.0f) / q;
    u += (nx * m[0] + ny * m[4] + nz * m[8]) * offset;
    v += (nx * m[1] + ny * m[5] + nz * m[9]) * offset;
}
} // namespace p3fes::render::vu1
