#pragma once

// Hand-written draw paths, indexed by the address RenderWare selects from the
// callback's program table. These are identities, never pointers to instructions.
// See knowledge/vu1_programs.md. Slots in each row are in the driver's order.
#include <string_view>

#include "common/bytes.h"

namespace p3fes::render::vu1 {

// The mesh paths follow the indices of the MatFX bridge table at 0x006b4ee4.
enum class Path { Unknown, Mesh, Bump, Environment, BumpEnvironment, Dual, UV, DualUV, Stroke, Font, Fill, Particle, Sprite, RotatedSprite, Im2D, End };
struct Program {
    Path path = Path::Unknown;
    bool skin = false;
    bool parallel = false;
    bool face_tests = false;
    constexpr std::string_view name() const {
        constexpr std::string_view names[]{"unassigned", "mesh", "bump", "environment", "bump_environment", "dual",
                                          "uv", "dual_uv", "stroke", "font", "fill", "particle", "sprite", "rotated_sprite", "im2d", "end"};
        return names[static_cast<size_t>(path)];
    }
    constexpr bool ps2all() const { return path >= Path::Mesh && path <= Path::DualUV; }
    constexpr bool brush() const { return path == Path::Stroke || path == Path::Font || path == Path::Fill; }
    constexpr u32 effect() const { return static_cast<u32>(path) - static_cast<u32>(Path::Mesh); }
};

// The four triangle variants are perspective, perspective with face tests,
// parallel, parallel with face tests. The line variants have two slots per projection.
struct Group {
    Path path;
    bool skin;
    u32 header[4];
};
inline constexpr Group groups[]{
    {Path::Mesh, false, {0x6c2940, 0x6b8d40, 0x6bfee0, 0x6b5e90}},
    {Path::Mesh, false, {0x6be190, 0, 0x6bc700}},
    {Path::Bump, false, {0x6c5430, 0x6caa60, 0x6c8060, 0x6ce620}},
    {Path::Environment, false, {0x6d16d0, 0x6d6c00, 0x6d4280, 0x6da720}},
    {Path::BumpEnvironment, false, {0x6dd750, 0x6e3010, 0x6e04c0, 0x6e6d20}},
    {Path::Dual, false, {0x6e9f20, 0x6ef130, 0x6ec940, 0x6f2ae0}},
    {Path::UV, false, {0x745a70, 0x74b110, 0x748610, 0x74eb80}},
    {Path::DualUV, false, {0x751ae0, 0x756e80, 0x7545c0, 0x75a900}},
    {Path::Mesh, true, {0x703250, 0x6f8b10, 0x700520, 0x6f5980}},
    {Path::Mesh, true, {0x6fe500, 0, 0x6fc7a0}},
    {Path::Bump, true, {0x706010, 0x70bb00, 0x708ea0, 0x70f920}},
    {Path::Environment, true, {0x712c30, 0x718620, 0x715a40, 0x71c3a0}},
    {Path::BumpEnvironment, true, {0x71f630, 0x7253b0, 0x722600, 0x729320}},
    {Path::Dual, true, {0x72c780, 0x731f30, 0x72f470, 0x735bb0}},
    {Path::UV, true, {0x75d860, 0x7634a0, 0x7606d0, 0x7671e0}},
    {Path::UV, true, {0x76a410, 0, 0x76c4e0}},
    {Path::DualUV, true, {0x76e2f0, 0x773c30, 0x7710a0, 0x777980}},
    {Path::Stroke, false, {0x738d20, 0, 0x73ae90}},
    {Path::Font, false, {0x73cf60, 0, 0x73f230}},
    {Path::Fill, false, {0x741470, 0, 0x7437c0}},
};

constexpr Program program(u32 header) {
    if (!header) return {};
    for (const auto& group : groups)
        for (unsigned i = 0; i < 4; ++i)
            if (group.header[i] == header) return {group.path, group.skin, i >= 2, (i & 1) != 0};
    switch (header) {
    case 0x5cc190: case 0x5ccb60: case 0x5cae60: case 0x5cb8e0:
        return {Path::Particle};
    case 0x5ca720: case 0x5cab00: case 0x5c9f30: case 0x5ca360:
    case 0x77cb40: case 0x77cee0: case 0x77d200: case 0x77d590: case 0x77d910:
        return {Path::Sprite};
    case 0x77b260: case 0x77b880: case 0x77bed0: case 0x77c4f0:
        return {Path::RotatedSprite};
    case 0x5cd3b0: case 0x5cd5b0: case 0x5cd820: case 0x5cd980: return {Path::Im2D};
    case 0x5cdb10: return {Path::End};
    default: return {};
    }
}
} // namespace p3fes::render::vu1
