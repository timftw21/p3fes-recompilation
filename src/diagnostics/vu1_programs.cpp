// inspect --vu-programs. Exercise the original arithmetic directly, without
// booting a campaign or having to find a scene that happens to use an effect.
#include "diagnostics/vu1_programs.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#include "cpu/layout.h"
#include "diagnostics/vu1_machine.h"
#include "render/vu1_model.h"
#include "render/vu1_programs.h"

namespace p3fes {
namespace {
using Code = std::array<u64, 2048>;
std::string address(u32 a) { return std::format("0x{:08x}", a); }

// Inputs are the shader's attributes and matrices at a loop boundary. The
// reference machine receives them in each loop's own register and data layout.
struct Fixture : vu1check::Machine {
    explicit Fixture(const Code& instructions) { code() = instructions; }
    void put(unsigned q, float x, float y, float z, float w) {
        const float values[] = {x, y, z, w};
        std::memcpy(data().data() + 16*q, values, sizeof(values));
    }
    float get(unsigned q, unsigned k) { return load<float>(data().data() + 16*q + 4*k); }
};

// At ILWR.w vi3,(vi2) the program has already unpacked the vertices, blended
// the bones and converted the packed normals. Stop at the next light, before
// the separate material and projection loops. Check both lanes of the loop.
bool check_lights(const Code& code, u32 start, JsonWriter& out) {
    constexpr float positions[][3] = {{0,0,4}, {3,0,4}, {4,0,3}, {0,0,12}, {0,0,0}, {0,0,-3}};
    u32 compared = 0, failed = 0;
    std::string first;
    for (u32 kind : {0x80u, 0x81u, 0x82u}) {
        for (float scale : {0.5f, 1.0f, 2.0f}) {
            Fixture m(code);
            auto& r = m.registers();
            const auto word = [](float f) { return std::bit_cast<u32>(f); };
            r.vi[2] = 980;
            r.vi[4] = 1;
            r.vi[5] = 2;
            r.vi[10] = 4 * std::size(positions);
            r.vf[3][2] = word(255.0f);
            for (unsigned k = 0; k < 3; ++k) {
                r.vf[8+k][k] = r.vf[8+k][3] = word(1.0f / scale);
                r.vf[25][k] = word(1);
            }
            r.vf[11][3] = word(scale);
            m.put(980, 0.75f, 0.5f, 0.25f, std::bit_cast<float>(kind));
            m.put(981, 0, 0, 0, 10 * scale);
            m.put(982, 0, 0, 1, -0.7f);
            for (unsigned j = 0; j < std::size(positions); ++j) {
                const auto& p = positions[j];
                m.put(4*j, p[0], p[1], p[2], 1);
                m.put(4*j+2, 2, 3, 4, 128);
                m.put(4*j+3, 0, 0, -0.9921875f, 0);
            }
            m.run_program(start, start);
            if (m.next_pc() != start || !m.last_problem().empty()) {
                out.field("loop_error", std::format("stopped at {} {}", m.next_pc(), m.last_problem()));
                return false;
            }
            const graphics::LocalLight l{{0, 0, 0, 0.1f}, {0, 0, 1, -0.7f * scale},
                                         {0.75f, 0.5f, 0.25f, kind == 128 ? 0.0f : kind == 129 ? -1.0f : 1.0f/(0.3f * scale)}};
            for (unsigned j = 0; j < std::size(positions); ++j) {
                const float d = render::vu1::local_diffuse(l, positions[j], 0, 0, -0.9921875f);
                for (unsigned k = 0; k < 3; ++k) {
                    const float want = float(2 + k) + 255.0f * d * l.colour[k];
                    const float got = m.get(4*j+2, k);
                    ++compared;
                    if (!(std::abs(want - got) < 0.001f)) {
                        ++failed;
                        if (first.empty()) first = std::format("type {} scale {} vertex {} channel {} model {} VU {}", kind, scale, j, k, want, got);
                    }
                }
            }
        }
    }
    out.field("light_channels", compared).field("differences", failed);
    if (failed) out.field("first", first);
    return !failed;
}

// MatFX loads a fixed set of coefficients but writes a variable number of
// vertices. Check the arithmetic up to the return or kick, excluding packet
// processing. Non-symmetric transforms expose swapped axes and pass mixups.
bool check_material(const Code& code, u32 count, render::vu1::Path path, bool second, JsonWriter& out, bool bump = false) {
    using render::vu1::Path;
    const bool env = !bump && (path == Path::Environment || path == Path::BumpEnvironment);
    const u32 base = bump ? 956 : env ? (path == Path::Environment ? 962 : 971) : !second && path == Path::DualUV ? 963 : 956;
    const u32 dest = bump ? 27 : second ? 1 : 25, mask = bump ? 11 : second ? 7 : 12;
    u32 start = count, stop = count;
    for (u32 i = 0; i < count; ++i) {
        const auto p = vu::decode(u32(code[i]), u32(code[i] >> 32));
        if (p.lower == vu::Lower::LQ && p.lower_word == ((mask << 21) | (dest << 16) | base)) start = i;
        if (start < i && p.lower == (second ? vu::Lower::XGKICK : vu::Lower::JR)) {
            stop = i;
            break;
        }
    }
    out.field(bump ? "bump_entry" : env ? "env_entry" : second ? "second_entry" : "uv_entry", start);
    if (stop == count || stop - start > 64) return false;
    Fixture m(code);
    auto& r = m.registers();
    r.vi[7] = r.vi[11] = 16;
    r.vi[13] = 64;
    r.vi[14] = 96;
    graphics::MeshTransform t;
    if (env || bump) {
        const u32 matrix = bump ? (path == Path::Bump ? 963 : 965) : base + 1;
        t.env[1] = 1, t.env[4] = -1, t.env[10] = 1;
        t.pass = bump ? graphics::MeshPass::Bump : graphics::MeshPass::Environment;
        t.env[13] = 0.625f;
        m.put(matrix, 0, 1, 0, 0);
        m.put(matrix+1, -1, 0, 0, 0);
        m.put(matrix+2, 0, 0, 1, t.env[13]);
        if (bump) {
            t.env[14] = 0.25f, t.env[15] = 6;
            m.put(base, t.env[13], 0, t.env[14], t.env[15]);
        } else {
            m.put(matrix+3, 1, 1, 0.5f, 0.5f);
        }
    } else if (path != Path::Dual) {
        const u32 matrix = path == Path::DualUV ? 963 : 956;
        for (u32 j = 0; j < 3; ++j) {
            const float x = 0.125f * (j + 1), y = -0.25f * (j + 2);
            m.put(matrix + j, x, y, -y, x);
            t.uv[2*j] = second ? -y : x;
            t.uv[2*j+1] = second ? x : y;
        }
    }
    for (u32 i = 0; i < 4; ++i) {
        m.put(4*i + 1, 0.25f*i, 0.5f, 0.75f, -0.125f*i);
        m.put(4*i + 2, 72, 31, 109, 128);
        m.put(4*i + 3, 0.125f*i, 0.5f, -0.75f, 0);
        const float q = 0.125f * (i+1);
        // The third pass reuses the original kick buffer in place (0x6e0370-80).
        const u32 input = env && path == Path::BumpEnvironment ? 97 : 65;
        m.put(input + 3*i, 0.75f*q, -0.125f*i*q, q, 0);
    }
    m.run_program(start, stop);
    if (m.next_pc() != stop || !m.last_problem().empty()) return false;
    for (u32 i = 0; i < 4; ++i) {
        float u = second ? 0.75f : 0.25f*i, v = second ? -0.125f*i : 0.5f;
        const float q = second ? 0.125f*(i+1) : 1;
        if (env) render::vu1::ps2all_env_st(t, 0.125f*i, 0.5f, -0.75f, u, v);
        else if (bump) render::vu1::ps2all_bump_uv(t, 0.125f*i, 0.5f, -0.75f, q, u, v);
        else render::vu1::transform_uv(t, u, v);
        const u32 slot = second ? 97 + 3*i : 1 + 4*i;
        if (!(std::abs(m.get(slot, 0) - u*q) < 1e-6f && std::abs(m.get(slot, 1) - v*q) < 1e-6f)) {
            out.field("st_error", std::format("vertex {} model ({}, {}) VU ({}, {})", i, u*q, v*q, m.get(slot, 0), m.get(slot, 1)));
            return false;
        }
        if (env) {
            constexpr float colour[] = {72, 31, 109, 128};
            float expected[4];
            render::vu1::ps2all_colour(t, 0, 0, 0, colour, expected);
            for (u32 j = 0; j < 4; ++j)
                if (std::bit_cast<u32>(m.get(slot + 1, j)) != static_cast<u32>(expected[j])) return false;
        }
    }
    return true;
}

// Stop after the first complete brush sample, before projection and clipping.
// PS2font writes the two degenerate strip corners as well as the four visible ones.
bool check_brush(const Code& code, u32 count, render::vu1::Path path, JsonWriter& out) {
    using render::vu1::Path;
    const bool stroke = path == Path::Stroke, font = path == Path::Font;
    const u32 corners = font ? 6 : stroke ? 2 : 1;
    u32 start = count, stop = count, writes = 0;
    for (u32 i = 0; i < count; ++i) {
        const auto p = vu::decode(u32(code[i]), u32(code[i] >> 32));
        if (start == count && p.lower == vu::Lower::LQ && (p.lower_word & 0xffff) == 975) start = i;
        if (start < i && p.lower == (path == Path::Fill ? vu::Lower::SQ : vu::Lower::SQD) &&
            ++writes == corners*3) {
            stop = i+1;
            break;
        }
    }
    out.field("brush_entry", start);
    if (stop >= count || stop - start > 128) return false;
    Fixture m(code);
    auto& r = m.registers();
    r.vi[4] = stroke ? 34 : 32;
    r.vi[5] = 128;
    const graphics::FillBrush brush{{2, 0.5f, 0.125f, 0.25f},
        {{40, 64, 32, 32}, {32, 16, 16, 0}, {80, 96, 64, 48}, {16, 32, 32, 0}},
        {{0, 0}, {1, 0}, {0, 1}, {1, 0}}};
    m.put(975, 2, 0.5f, 10, 8);
    m.put(984, 2, 0.5f, 0.125f, 0.25f);
    for (u32 i = 0; i < 4; ++i) {
        const float* c = brush.colour[i];
        m.put(976+i, c[0], c[1], c[2], c[3]);
        m.put(980+i, brush.uv[i][0], brush.uv[i][1], 0, 0);
    }
    if (font) {
        m.put(980, 0.25f, 2, 0, 0);
        m.put(32, 0.125f, 0.25f, 4, 0);
        m.put(33, 0.625f, 0.75f, 0, 0);
    } else {
        m.put(32, 4, 3, 0, 0);
        m.put(33, 0, 1, 4, 0);
    }
    m.run_program(start, stop);
    if (m.next_pc() != stop || !m.last_problem().empty()) return false;
    for (u32 i = 0; i < corners; ++i) {
        graphics::Vertex v{4, 2.5f, 10};
        if (stroke) v.y = 3, v.g = 1, v.u = 4, v.v = float(1-i);
        if (font) {
            constexpr u32 order[] = {2,2,0,3,1,1};
            const u32 j = order[i];
            v.x = j >= 2 ? 6 : 2, v.y = float(j & 1);
            v.u = j >= 2 ? 0.625f : 0.125f, v.v = (j & 1) ? 0.25f : 0.75f;
        }
        const auto sample = render::vu1::ps2fill_vertex(brush, v, path);
        const u32 slot = stroke || font ? 128 - 3*(i+1) : 128;
        const float expected[] = {sample.x, sample.y, sample.z, 0, sample.u, sample.v, 0, 0,
                                  sample.r, sample.g, sample.b, sample.a};
        for (u32 k : {0u,1u,2u,4u,5u,8u,9u,10u,11u}) {
            const float got = m.get(slot+k/4, k%4);
            if (got != expected[k]) {
                out.field("brush_error", std::format("corner {} component {} model {} VU {}", i, k, expected[k], got));
                return false;
            }
        }
    }
    return true;
}

// PS2fill expands a batch in place, from its last vertex down to the first at TOP. The loop tests the output address in the pair
// after it is lowered, where a branch still sees the old one: a machine that shows it the new one leaves the first vertex.
bool check_fill_batch(const Code& code, u32 count, JsonWriter& out) {
    u32 start = count, stop = count;
    for (u32 i = 0; i < count && stop == count; ++i) {
        const auto p = vu::decode(u32(code[i]), u32(code[i] >> 32));
        if (start == count && p.lower == vu::Lower::LQ && (p.lower_word & 0xffff) == 975) start = i;
        if (start < i && p.lower == vu::Lower::JR) stop = i;
    }
    out.field("batch_entry", start);
    if (stop >= count || stop - start > 160) return false;
    constexpr u32 top = 512, vertices = 3;
    Fixture m(code);
    auto& r = m.registers();
    r.vi[2] = top, r.vi[3] = vertices, r.vi[4] = top + 2*(vertices-1), r.vi[5] = top + 3*(vertices-1);
    const graphics::FillBrush brush{{2, 0.5f, 0.125f, 0.25f},
        {{40, 64, 32, 32}, {32, 16, 16, 0}, {80, 96, 64, 48}, {16, 32, 32, 0}},
        {{0, 0}, {1, 0}, {0, 1}, {1, 0}}};
    m.put(975, 2, 0.5f, 10, 8);
    m.put(984, 2, 0.5f, 0.125f, 0.25f);
    for (u32 i = 0; i < 4; ++i) {
        const float* c = brush.colour[i];
        m.put(976+i, c[0], c[1], c[2], c[3]);
        m.put(980+i, brush.uv[i][0], brush.uv[i][1], 0, 0);
    }
    for (u32 i = 0; i < vertices; ++i) {
        m.put(top + 2*i, 4.0f + 2*i, 3 + 0.5f*i, 0, 0);
        m.put(top + 2*i + 1, 0, 1, 4, 0);
    }
    m.run_program(start, stop);
    if (m.next_pc() != stop || !m.last_problem().empty()) return false;
    for (u32 i = 0; i < vertices; ++i) {
        const auto v = render::vu1::ps2fill_vertex(brush, {4.0f + 2*i, 2.5f + 0.5f*i, 10}, render::vu1::Path::Fill);
        const float expected[] = {v.x, v.y, v.z, 0, v.u, v.v, 0, 0, v.r, v.g, v.b, v.a};
        for (u32 k : {0u,1u,2u,4u,5u,8u,9u,10u,11u}) {
            const float got = m.get(top + 3*i + k/4, k%4);
            if (!(std::abs(got - expected[k]) < 0.001f)) {
                out.field("batch_error", std::format("vertex {} component {} model {} VU {}", i, k, expected[k], got));
                return false;
            }
        }
    }
    return true;
}

// The perspective quad tanks start a corner's division before they multiply the last one's texture coordinates by Q: only a
// machine that stalls no longer than VU1 gives each corner its own 1 / w.
bool check_quad_st(const Code& code, u32 count, JsonWriter& out) {
    const auto decode = [&](u32 i) { return vu::decode(u32(code[i]), u32(code[i] >> 32)); };
    u32 start = 0, stop = 0, divisions = 0;
    while (start < count && !(decode(start).lower == vu::Lower::LQ && (decode(start).lower_word & 0x01ff'07ff) == 0x01cc'0001))
        ++start; // lq.xyz vf12, 1(vi): the first corner's position
    for (u32 i = start, scaled = 0; i < count && i < start + 40 && !stop; ++i) {
        divisions += decode(i).lower == vu::Lower::DIV;
        if (decode(i).upper == vu::Upper::MULq && ++scaled == 2) stop = i;
    }
    if (!stop || divisions != 2) return true; // the parallel programs divide nothing
    out.field("quad_entry", start);
    Fixture m(code);
    auto& r = m.registers();
    const auto set = [&](u32 reg, float x, float y, float z, float w) {
        const float v[] = {x, y, z, w};
        std::memcpy(r.vf[reg], v, sizeof(v));
    };
    // The matrix rows, in the registers vf12's fields are multiplied by: x and y as they are, w is z.
    for (u32 i = start; i < stop; ++i) {
        const auto p = decode(i);
        const u32 row = (p.upper_word >> 11) & 31;
        if (p.lower == vu::Lower::DIV && ((p.lower_word >> 11) & 31)) // a dividend of one from the constants
            r.vf[(p.lower_word >> 11) & 31][(p.lower_word >> 21) & 3] = std::bit_cast<u32>(1.0f);
        if (((p.upper_word >> 16) & 31) != 12) continue;
        if (p.upper == vu::Upper::MADDAbc && p.upper_bc == 0) set(row, 1, 0, 0, 0);
        if (p.upper == vu::Upper::MADDAbc && p.upper_bc == 1) set(row, 0, 1, 0, 0);
        if (p.upper == vu::Upper::MADDbc && p.upper_bc == 2) set(row, 0, 0, 1, 1);
    }
    r.vi[(decode(start).lower_word >> 11) & 15] = 100;
    m.put(101, 1, 1, 2, 0), m.put(104, 1, 1, 8, 0);
    m.put(102, 0.5f, 0.25f, 0, 0), m.put(105, 0.5f, 0.25f, 0, 0);
    m.run_program(start, stop + 1);
    const u32* st = r.vf[(decode(stop).upper_word >> 6) & 31];
    const float s = std::bit_cast<float>(st[0]), t = std::bit_cast<float>(st[1]), q = std::bit_cast<float>(st[2]);
    if (m.next_pc() == stop + 1 && m.last_problem().empty() && s == 0.25f && t == 0.125f && q == 0.5f) return true;
    out.field("quad_error", std::format("the first corner's STQ is {} {} {}, not 0.25 0.125 0.5", s, t, q));
    return false;
}

// The programs with face tests find a triangle's side in the MAC flags of an OPMSUB, read by an FMAND four pairs later: the
// first cycle they can be seen, and the last before the next operation's.
bool check_face_flags(const Code& code, u32 count, JsonWriter& out) {
    const auto decode = [&](u32 i) { return vu::decode(u32(code[i]), u32(code[i] >> 32)); };
    u32 sites = 0;
    u64 random = 0x9e37'79b9'7f4a'7c15ull;
    const auto next = [&] { return random ^= random << 13, random ^= random >> 7, random ^= random << 17, u32(random >> 32); };
    for (u32 i = 0; i + 4 < count; ++i) {
        const auto cross = decode(i), test = decode(i + 4);
        if (cross.upper != vu::Upper::OPMSUB || test.lower != vu::Lower::FMAND) continue;
        // Straight code up to here, for the stalls the pairs before it cause.
        u32 start = i;
        while (start && i - start < 16 && !vu::lower_is_branch(decode(start - 1).lower) &&
               !(start > 1 && vu::lower_is_branch(decode(start - 2).lower)))
            --start;
        ++sites;
        const u32 reg = (cross.upper_word >> 6) & 31, it = (test.lower_word >> 16) & 15, is = (test.lower_word >> 11) & 15;
        for (u32 n = 0; n < 8; ++n) {
            Fixture before(code);
            auto& r = before.registers();
            for (u32 v = 1; v < 32; ++v)
                for (u32& lane : r.vf[v]) lane = std::bit_cast<u32>((float(next() % 2000) + 0.5f) / 100 - 10);
            r.vu_q = std::bit_cast<u32>(0.5f);
            for (u32 v = 1; v < 16; ++v) r.vi[v] = u16(64 * v);
            r.vi[is] = 0x20; // the sign of z
            Fixture after = before;
            before.run_program(start, i + 1);
            after.run_program(start, i + 5);
            const u32 want = (before.registers().vf[reg][2] >> 31) * 0x20;
            if (after.next_pc() == i + 5 && after.registers().vi[it] == want) continue;
            out.field("face_error", std::format("pair {}: the test read {:#x}, the cross product's sign is {:#x}", i + 4,
                                                u32(after.registers().vi[it]), want));
            return false;
        }
    }
    out.field("face_flag_sites", sites);
    return true;
}

// Both line and triangle Im2D batches have an XY offset and a colour scale.
// Check the STQ and integer conversion common to the fogged and plain variants.
bool check_im2d(const Code& code, u32 count, JsonWriter& out) {
    u32 start = count, stop = count, vertices = 0;
    for (u32 i = 0; i < count; ++i) {
        const auto p = vu::decode(u32(code[i]), u32(code[i] >> 32));
        if (p.lower == vu::Lower::LQ && (p.lower_word & 0xffff) == 1019) start = i;
        if (p.lower == vu::Lower::IADDIU && ((p.lower_word >> 16) & 15) == 13) vertices = p.lower_word & 0x7ff;
        if (p.lower == vu::Lower::XGKICK) stop = i;
    }
    if (stop == count || start >= stop || (vertices != 2 && vertices != 3)) return false;
    out.field("im2d_entry", start);
    for (bool texture : {false, true}) {
        Fixture m(code);
        auto& r = m.registers();
        r.vi[10] = 32, r.vi[11] = 128, r.vi[12] = 1;
        constexpr float alpha = std::bit_cast<float>(0x3f008312u);
        const float rgb = texture ? alpha : std::bit_cast<float>(0x3f800149u);
        m.put(1019, rgb, rgb, rgb, alpha);
        m.put(1017, 8, 12, 0, 0);
        for (u32 i = 0; i < vertices; ++i) {
            m.put(32+4*i, i + 1.25f, 10.5f, 4, 1);
            m.put(33+4*i, 0.75f, 0.25f, 0.125f*(i+1), 0);
            m.put(34+4*i, 128, 200, 32, 255);
        }
        m.run_program(start, stop);
        if (m.next_pc() != stop || !m.last_problem().empty()) return false;
        for (u32 i = 0; i < vertices; ++i) {
            const u32 at = 129+3*i;
            const float q = 0.125f*(i+1);
            if (m.get(at,0) != 0.75f*q || m.get(at,1) != 0.25f*q || m.get(at,2) != q) return false;
            const float colour[] = {128*rgb, 200*rgb, 32*rgb, 255*alpha};
            const float xyz[] = {(i+9.25f)*16, 22.5f*16, 4*16};
            for (u32 k = 0; k < 4; ++k) {
                if (std::bit_cast<u32>(m.get(at+1,k)) != u32(colour[k])) return false;
                if (k < 3 && std::bit_cast<u32>(m.get(at+2,k)) != u32(xyz[k])) return false;
            }
        }
    }
    return true;
}

// Check the arithmetic that distinguishes the three tank pipelines. Input
// here is already at the vertex loop, after the EE cluster callbacks.
bool check_particle(const Code& code, u32 count, render::vu1::Program program, JsonWriter& out) {
    using render::vu1::Path;
    using vu::Upper;
    const auto decode = [&](u32 i) { return vu::decode(u32(code[i]), u32(code[i] >> 32)); };
    const auto bits = [](float f) { return std::bit_cast<u32>(f); };
    if (program.path == Path::RotatedSprite) {
        u32 start = count, stop = count;
        for (u32 i = 0; i < count; ++i) {
            const auto p = decode(i);
            if (start == count && p.i && p.lower_word == bits(-1.5707964f)) start = i;
            if (start < i && p.upper == Upper::MADD && ((p.upper_word >> 6) & 31) == 1) {
                stop = i+1;
                break;
            }
        }
        if (stop >= count || stop - start > 64) return false;
        out.field("rotation_entry", start);
        for (float angle : {0.0f, -0.75f, 1.5707964f, 3.1415927f, 5.0f, 8.25f}) {
            Fixture m(code);
            auto& r = m.registers();
            for (u32 k = 0; k < 4; ++k) r.vf[19][k] = bits(angle), r.vf[20][k] = bits(1);
            r.vi[14] = 256;
            m.run_program(start, stop);
            if (m.next_pc() != stop || !m.last_problem().empty()) return false;
            for (u32 k : {0u, 2u}) {
                const float model = render::vu1::particle_cos(angle - (k ? 1.5707964f : 0.0f));
                const float got = std::bit_cast<float>(r.vf[1][k]);
                if (!(std::abs(model - got) < 0.00001f)) {
                    out.field("rotation_error", std::format("angle {} lane {} model {} VU {}", angle, k, model, got));
                    return false;
                }
            }
        }
        return true;
    }
    for (u32 i = 0; i+1 < count; ++i) {
        const auto p = decode(i);
        if (p.upper == Upper::MSUB && ((p.upper_word >> 11) & 31) == 26 && decode(i+1).upper == Upper::MADD) {
            // The axis-aligned versions form two opposite corners in the accumulator.
            out.field("corner_entry", i);
            Fixture m(code);
            auto& r = m.registers();
            const u32 size = (p.upper_word >> 16) & 31;
            r.vu_acc[0] = bits(2), r.vu_acc[1] = bits(2);
            r.vf[26][0] = r.vf[26][1] = bits(-0.25f);
            r.vf[size][0] = bits(4), r.vf[size][1] = bits(2);
            m.run_program(i, i+2);
            return m.next_pc() == i+2 && m.last_problem().empty() &&
                   r.vf[2][0] == bits(3) && r.vf[2][1] == bits(2.5f) &&
                   r.vf[3][0] == bits(1) && r.vf[3][1] == bits(1.5f);
        }
        if (p.upper != Upper::ITOF0) continue;
        // The material bridges convert packed integer channels, multiply by
        // the material modulation in vf5, then truncate back to integer.
        u32 stop = i+1;
        while (stop < count && decode(stop).upper != Upper::FTOI0) ++stop;
        if (stop == count || stop - i > 64) return false;
        out.field("modulation_entry", i);
        Fixture m(code);
        auto& r = m.registers();
        const u32 src = (p.upper_word >> 11) & 31, dst = (decode(stop).upper_word >> 16) & 31;
        constexpr u32 colour[]{71, 142, 203, 255};
        constexpr float scale[]{0.5f, 0.375f, 0.75f, 0.5f};
        for (u32 k = 0; k < 4; ++k) r.vf[src][k] = colour[k], r.vf[5][k] = bits(scale[k]);
        m.run_program(i, stop+1);
        if (m.next_pc() != stop+1 || !m.last_problem().empty()) return false;
        for (u32 k = 0; k < 4; ++k) {
            if (r.vf[dst][k] != u32(colour[k]*scale[k])) return false;
        }
        return true;
    }
    return false;
}

// Record the shader sequence for each path separately from the scope of its
// checks. Identity-only entries must not count as arithmetic comparisons.
void describe(render::vu1::Program program, JsonWriter& out) {
    using render::vu1::Path;
    const auto path = program.path;
    out.key("shaders").begin_array();
    if (program.ps2all()) {
        const auto stage = [&](std::string name) {
            if (program.parallel) name += "Parallel";
            if (program.skin) name += "Skin";
            out.value(name);
        };
        stage(path == Path::UV || path == Path::DualUV ? "VSTransformUV" : "VSMesh");
        if (path == Path::Dual || path == Path::DualUV) stage(path == Path::Dual ? "VSMesh" : "VSTransformUV");
        if (path == Path::Bump || path == Path::BumpEnvironment) stage("VSBump");
        if (path == Path::Environment || path == Path::BumpEnvironment) stage("VSEnvironment");
    } else if (path == Path::Fill) {
        out.value(program.parallel ? "VSFillParallel" : "VSFill");
    } else if (path == Path::Stroke) {
        out.value(program.parallel ? "VSStrokeParallel" : "VSStroke");
    } else if (path == Path::Font) {
        out.value(program.parallel ? "VSFontParallel" : "VSFont");
    } else if (path == Path::Im2D) {
        out.value("VSMain");
    } else if (path == Path::Particle) {
        out.value("VSParticle");
    } else if (path == Path::Sprite) {
        out.value("VSParticleSprite");
    } else if (path == Path::RotatedSprite) {
        out.value("VSParticleRotated");
    }
    out.end_array();
    const char* checks = "identity";
    if (program.ps2all()) checks = program.effect() ? "identity, lights, material" : "identity, lights";
    if (program.ps2all() && program.face_tests) checks = program.effect() ? "identity, lights, material, face flags" : "identity, lights, face flags";
    if (program.brush()) checks = path == Path::Fill ? "identity, brush, batch" : "identity, brush";
    if (path == Path::Im2D) checks = "identity, Im2D";
    if (path == Path::Particle || path == Path::Sprite || path == Path::RotatedSprite) checks = "identity, particle";
    out.field("checks", checks);
}
} // namespace

bool inspect_vu_programs(const ee::Analysis& a, const fs::path& knowledge, JsonWriter& out) {
    std::ifstream lines(knowledge / "vu_code.tsv");
    if (!lines) fail("run census first");
    // Compare the known callback slots with an independent index of data words.
    // A list of known tables alone cannot establish that an upload is unreferenced.
    const auto& img = a.image();
    std::map<u32, std::vector<u32>> refs;
    u32 slots = 0, verified_slots = 0, unreferenced = 0;
    const auto table = [&](u32 base, u32 size) {
        slots += size;
        for (u32 i = 0; i < size; ++i) refs[img.word(base + 4*i)].push_back(base + 4*i);
    };
    table(0x6b4f00, 8);
    table(0x6b5170, 28);
    table(0x6b5380, 8);
    table(0x6b5450, 16);
    table(0x6b5490, 28);
    table(0x6b5d40, 12);
    for (u32 addr : {0x7cdb78u, 0x7cdb88u, 0x7cdb98u, 0x7bcf74u, 0x7bcf84u}) table(addr, 2);
    for (u32 i = 0; i < 8; ++i) table(0x77ac5c + 0xa0*i, 2);
    table(0x77b1e0, 8);
    table(0x77f130, 32);

    // Include address constants and direct memory accesses anywhere in a packet,
    // including its later chunks. Strip the same RAM aliases as the data index.
    std::multimap<u32, u32> code_refs;
    for (const auto& ref : a.constants()) {
        u32 target;
        if (layout::ram_offset(ref.value, target) && img.contains(target))
            code_refs.emplace(target, ref.pc);
    }

    u32 total = 0, selected = 0, checked = 0, passes = 0, brushes = 0, im2d = 0, particles = 0, failures = 0;
    std::string line;
    std::set<u32> seen;
    out.key("programs").begin_array();
    while (std::getline(lines, line)) {
        if (!line.starts_with("0x")) continue;
        std::istringstream fields(line);
        std::string chunks, tags, sha;
        u32 header, count, start, end;
        if (!(fields >> std::hex >> header >> chunks >> tags >> std::dec >> count >> std::hex >> start >> end >> sha)
            || start != 0 || end != count * 8 || count == 0 || count > 2048 || !seen.insert(header).second)
            fail("invalid VU census record");
        Code code{};
        const bool hash_ok = read_vu_program(a, header, std::span(code).first(count)) == sha;
        const auto path = render::vu1::program(header);
        ++total;
        if (!refs[header].empty()) ++selected;
        u32 clips = 0, cross = 0, rsqrt = 0, kicks = 0, loop = 0;
        for (u32 i = 0; i < count; ++i) {
            const auto p = vu::decode(u32(code[i]), u32(code[i] >> 32));
            clips += p.upper == vu::Upper::CLIP;
            cross += p.upper == vu::Upper::OPMSUB;
            rsqrt += p.lower == vu::Lower::RSQRT;
            kicks += p.lower == vu::Lower::XGKICK;
            if (p.lower == vu::Lower::ILWR && p.lower_word == 0x802313fe) loop = i;
        }
        out.begin_object().field("header", address(header)).field("path", path.name()).field("hash_ok", hash_ok);
        describe(path, out);
        out.field("skin", path.skin).field("parallel", path.parallel);
        out.field("kicks", kicks).field("clips", clips).field("cross", cross).field("rsqrt", rsqrt);
        out.key("table_slots").begin_array();
        for (const u32 pc : refs[header]) out.value(address(pc));
        out.end_array();
        const u32 tag = img.word(header);
        const u32 packet_end = header + 16 + (tag & 0xffff) * 16;
        const bool returns = ((tag >> 28) & 7) == 6;
        out.field("returns", returns).key("other_references").begin_array();
        u32 matches = 0, other = 0;
        for (const auto& [pc, target] : a.image_pointers()) {
            // DMA ignores the bottom four bits. Check both the tag and the first instruction.
            if (target - header >= 32) continue;
            if (target == header && std::ranges::contains(refs[header], pc)) ++matches;
            else {
                out.value(address(pc));
                ++other;
            }
        }
        for (auto it = code_refs.lower_bound(header); it != code_refs.end() && it->first < packet_end; ++it) {
            out.value(address(it->second));
            ++other;
        }
        out.end_array();
        verified_slots += matches;
        const bool unused = returns && !matches && !other && refs[header].empty();
        unreferenced += unused;
        out.field("unreferenced", unused);
        bool ok = hash_ok && returns && !other && matches == refs[header].size() &&
                  (unused == (path.path == render::vu1::Path::Unknown));
        if (!ok) {
            ++failures;
            out.field("ok", false).end_object();
            continue;
        }
        if (path.ps2all()) {
            out.field("face_tests", path.face_tests);
            if (path.face_tests != (cross != 0)) ok = false;
            ++checked;
            out.field("lighting_entry", loop);
            if (!loop || !check_lights(code, loop, out)) ok = false;
            if (path.face_tests && !check_face_flags(code, count, out)) ok = false;
        }
        using render::vu1::Path;
        if (path.path == Path::UV || path.path == Path::DualUV) {
            ++passes;
            if (!check_material(code, count, path.path, false, out)) ok = false;
        }
        if (path.path == Path::Bump || path.path == Path::BumpEnvironment) {
            ++passes;
            if (!check_material(code, count, path.path, true, out, true)) ok = false;
        }
        if (path.path == Path::Environment || path.path == Path::BumpEnvironment ||
            path.path == Path::Dual || path.path == Path::DualUV) {
            ++passes;
            if (!check_material(code, count, path.path, true, out)) ok = false;
        }
        if (path.brush()) {
            ++brushes;
            if (!check_brush(code, count, path.path, out)) ok = false;
            if (path.path == Path::Fill && !check_fill_batch(code, count, out)) ok = false;
        }
        if (path.path == Path::Im2D) {
            ++im2d;
            if (!check_im2d(code, count, out)) ok = false;
        }
        if (path.path == Path::Particle || path.path == Path::Sprite || path.path == Path::RotatedSprite) {
            ++particles;
            if (!check_particle(code, count, path, out)) ok = false;
            if (path.path == Path::Particle && !check_quad_st(code, count, out)) ok = false;
        }
        failures += !ok;
        out.field("ok", ok).end_object();
    }
    out.end_array().field("uploads", total).field("in_tables", selected).field("lighting_programs", checked);
    out.field("material_passes", passes).field("brush_programs", brushes).field("im2d_programs", im2d);
    out.field("particle_programs", particles).field("failed", failures);
    out.field("verified_slots", verified_slots).field("unreferenced", unreferenced);
    const bool complete = total == 118 && selected == 90 && checked == 62 && verified_slots == slots && selected + unreferenced == total;
    out.field("complete_census", complete);
    return complete && !failures;
}
} // namespace p3fes
