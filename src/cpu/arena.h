#pragma once
// The guest window (DESIGN.txt section 2): 4 GiB of address space reserved at layout::kWindowBase, with
// main RAM mapped at every mirror, the scratchpad and VU0's memories committed, and everything else left
// inaccessible, hardware register pages included. All platform code lives in arena.cpp (Windows only).

#include "common/bytes.h"
#include "cpu/layout.h"
#include "recompiler/elf.h"

namespace p3fes::cpu {

class Arena {
public:
    // Reserves the window. Fails (Failure) when the address range is taken, naming what is in the way.
    Arena();
    ~Arena();
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    u8* host(u32 guest) const { return layout::host_address(guest); }

    // True when every byte of [guest, guest + size) is committed and readable and writable, so a load or a
    // store there cannot fault. Asks the operating system, so it also reports what the mapping really is.
    bool accessible(u32 guest, u64 size) const;

    // Copies bytes into guest memory. Fails when the range is not accessible.
    void write(u32 guest, std::span<const u8> bytes);

    // Loads the executable's LOAD segment at its address and zeroes the rest of its memory size.
    void load_image(const EeImage& image);

private:
    void* ram_ = nullptr;  // the pagefile-backed section behind every RAM mirror
};

}  // namespace p3fes::cpu
