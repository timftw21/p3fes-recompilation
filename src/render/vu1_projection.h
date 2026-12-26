#pragma once
// The per-draw constants for the PS2All projection loops. The calculations
// depend on the order of the VU's products, even multiplication by one.
// See knowledge/vu1_programs.md, V-PS2ALL-TRANSFORM and V-PS2ALL-FOG.

#include <bit>

#include "cpu/fpfast.h"
#include "render/vu1_programs.h"
#include "system/draw_list.h"

namespace p3fes::render::vu1 {

inline float vu_mul(float a, float b) {
    return std::bit_cast<float>(cpu::fpu::mul_v(std::bit_cast<u32>(a), std::bit_cast<u32>(b)));
}
inline float vu_add(float a, float b) {
    return std::bit_cast<float>(cpu::fpu::add_v(std::bit_cast<u32>(a), std::bit_cast<u32>(b)));
}

inline float vu_div(float a, float b) {
    return std::bit_cast<float>(cpu::fpu::div_v(std::bit_cast<u32>(a), std::bit_cast<u32>(b)));
}

struct Projection {
    float w[4]; // denominator, also the input to the fog calculation
    float z[4]; // parallel depth axis
    float numerator, depth_scale, depth_shift, fog_origin;
};

inline Projection projection(const graphics::MeshTransform& t) {
    const auto path = program(t.program);
    const bool parallel = path.ps2all() ? path.parallel : t.projection == 2;
    const bool scaled = !t.clip && t.colour_unit[1] != 0.0f;
    const float scale = t.colour_unit[3];
    Projection p{};
    p.fog_origin = vu_mul(t.colour_unit[2], scale);
    p.numerator = scaled ? scale : 1.0f;
    p.depth_shift = t.z_shift;
    for (unsigned i = 0; i < 4; ++i) {
        const float c = t.model_view[i * 4 + 2];
        p.w[i] = scaled ? vu_mul(c, scale) : c;
        if (parallel) p.z[i] = vu_mul(c, t.z_scale);
    }
    if (parallel) {
        // In the direct parallel loop (0x006f69a8) the constant terms are
        // already in the translation before the position is transformed.
        if (!t.clip) {
            p.z[3] = vu_add(p.z[3], t.z_shift);
            p.depth_shift = 0;
            if (scaled) {
                p.w[3] = vu_add(p.w[3], -p.fog_origin);
                p.fog_origin = 0;
            }
        }
    } else {
        // 0x006b8d68 / 0x006b8dd0. VF31.z starts at one and is the left operand.
        p.depth_scale = vu_mul(1.0f, t.z_scale);
    }
    return p;
}

struct MeshConstants {
    graphics::MeshTransform mesh;
    Projection projection;
};
static_assert(sizeof(MeshConstants) == 496);

} // namespace p3fes::render::vu1
