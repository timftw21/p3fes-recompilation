#pragma once
// The C++ model of the VU1 equivalent in src/render/shaders/vu1_ps2all.hlsl (DESIGN.txt section 4: each HLSL program is
// checked against a model, tool only). It follows the shader's arithmetic in float, step by step, so that
// `run --selftest render` can compare the pixels the GPU draws with the position, depth and perspective divisor it gives.
// knowledge/vu1_programs.md V-PS2ALL-TRANSFORM has the rules and what is UNVERIFIED.

#include <algorithm>

#include "system/draw_list.h"

namespace p3fes::render::vu1 {

struct ScreenVertex {
    float x = 0, y = 0; // window pixels
    float z = 0;        // the GS's depth
    float q = 0;        // the perspective divisor (1 / camera-space z)
    float camera_z = 0;
};

// One model-space position through the PS2All transform of a mesh.
inline ScreenVertex ps2all_transform(const graphics::MeshTransform& t, float px, float py, float pz) {
    const float* m = t.model_view;
    const float x = px * m[0] + py * m[4] + pz * m[8] + m[12];
    const float y = px * m[1] + py * m[5] + pz * m[9] + m[13];
    const float z = px * m[2] + py * m[6] + pz * m[10] + m[14];
    ScreenVertex o;
    o.camera_z = z;
    const float zc = std::max(z, 1.0e-4f);
    const float nx = (x / zc + t.view_offset[0]) * t.recip_view_window[0];
    const float ny = (y / zc + t.view_offset[1]) * t.recip_view_window[1];
    o.x = (nx * 0.5f + 0.5f) * t.raster_w;
    o.y = (0.5f + ny * 0.5f) * t.raster_h; // the game's view matrix already flips y
    o.z = std::clamp(t.z_scale / zc + t.z_shift, 0.0f, 65535.0f);
    o.q = 1.0f / zc;
    return o;
}

} // namespace p3fes::render::vu1
