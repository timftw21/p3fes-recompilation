#pragma once
// The project icon as pixels, for the overlay to draw (DESIGN.txt section 11). It is the executable's own first icon:
// resources/p3fes.rc builds resources/p3fes.ico (rendered from p3fes.svg, 256 down to 16 px) into p3fes.exe, the
// same icon SDL gives the window and the taskbar. Its images are 32-bit BMPs with straight alpha.

#include <vector>

#include "common/bytes.h"

namespace p3fes::ui {

// The icon at size x size pixels, as straight-alpha RGBA8 rows top down: the smallest of its images at least that
// large (else the largest), averaged down by area. Empty when the executable has no such icon.
std::vector<u8> app_icon_rgba(u32 size);

} // namespace p3fes::ui
