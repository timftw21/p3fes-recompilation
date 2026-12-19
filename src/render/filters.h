#pragma once

#include <array>

#include "common/bytes.h"

namespace p3fes::render {

// One snapshot for the render thread. A single tap or coverage sample keeps the original pipeline.
struct Filters {
    u16 anisotropy = 1;
    u8 msaa = 1;
    bool fxaa = false;
    bool operator==(const Filters&) const = default;
};

inline constexpr std::array kAnisotropy{1, 2, 4, 8, 16};
// D3D11 UAV-only rasterization supports the standard 4- and 8-sample patterns on both feature levels.
inline constexpr std::array kMsaa{1, 4, 8};

} // namespace p3fes::render
