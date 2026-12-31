#pragma once
// Guest address layout (DESIGN.txt section 2), shared by the recompiler and the runtime.
//
// The EE sees a 32-bit address space. The runtime reserves all 4 GiB of it at one fixed host address, so
// a guest address is the window base plus the 32-bit address and generated code folds that into x64
// addressing. Only the memories the game can reach are committed; every other page, hardware register
// pages included, stays inaccessible.
//
// Why this base: Windows places images, heaps and stacks of a process that is not high-entropy aware in
// the lowest 8 TiB (below 0x0000'0800'0000'0000), and the system DLLs and the shared user data sit in the
// top of the 128 TiB user range (0x0000'7FF0'0000'0000 and above). 16 TiB leaves both sides free, so the
// reservation succeeds without retries. p3fes and p3fes-tool link with /HIGHENTROPYVA:NO to keep it so.

#include "common/bytes.h"

namespace p3fes::layout {

inline constexpr u64 kWindowBase = 0x0000'1000'0000'0000;
inline constexpr u64 kWindowSize = u64{1} << 32;

// Windows hands out address space in 64 KiB blocks and protects it in 4 KiB pages.
inline constexpr u32 kAllocationGranularity = 0x1'0000;
inline constexpr u32 kPageSize = 0x1000;

// Main RAM is 32 MiB of physical memory seen at five virtual addresses: the TLB-mapped address the game's
// own pointers use, the uncached and uncached-accelerated mirrors, and kseg0 and kseg1 (DESIGN.txt section 2).
// All of them are the same pages.
inline constexpr u32 kRamSize = 0x200'0000;
inline constexpr u32 kRamMirrors[] = {0x0000'0000, 0x2000'0000, 0x3000'0000, 0x8000'0000, 0xA000'0000};

// The 16 KiB scratchpad is plain memory.
inline constexpr u32 kScratchpad = 0x7000'0000;
inline constexpr u32 kScratchpadSize = 0x4000;

// Map VU0 micro memory and data memory (4 KiB each). The EE also addresses VU1 at 0x11008000
// and 0x1100C000 on hardware. Native draws replace it here, so both VU1 ranges stay protected.
inline constexpr u32 kVu0Micro = 0x1100'0000;
inline constexpr u32 kVu0MicroSize = 0x1000;
inline constexpr u32 kVu0Data = 0x1100'4000;
inline constexpr u32 kVu0DataSize = 0x1000;

// The first hardware register page (timers, IPU, GIF, VIF, DMAC: 0x10000000-0x1000FFFF) and the GS's
// privileged registers (0x12000000) are never mapped. They are named here for reports and tests.
inline constexpr u32 kHardwareRegisters = 0x1000'0000;
inline constexpr u32 kVu1Micro = 0x1100'8000;
inline constexpr u32 kGsRegisters = 0x1200'0000;

inline u8* host_address(u32 guest) { return reinterpret_cast<u8*>(kWindowBase + guest); }

// True when `guest` is in a mirror of main RAM; `offset` receives the byte offset into RAM.
constexpr bool ram_offset(u32 guest, u32& offset) {
    for (const u32 mirror : kRamMirrors)
        if (guest - mirror < kRamSize) {
            offset = guest - mirror;
            return true;
        }
    return false;
}

}  // namespace p3fes::layout
