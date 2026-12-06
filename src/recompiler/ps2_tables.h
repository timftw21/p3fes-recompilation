#pragma once
// PS2 facts the analysis names things with: EE kernel system call numbers (PS2SDK's
// ee/kernel/include/syscallnr.h) and the EE's hardware register map (ps2tek).

#include "common/bytes.h"

namespace p3fes::ps2 {

// The kernel call's name for a syscall number (negative: the interrupt-context form), or empty.
std::string_view syscall_name(s32 number);

struct HardwareRegister {
    std::string unit;  // "DMAC", "GS", "TIMER", ...
    std::string name;  // "D1_CHCR", "CSR", ...; empty inside a unit's range with no named register
};

// Names an EE hardware address (also through the kseg0/kseg1 mirrors), or nullopt when the address is not
// hardware.
std::optional<HardwareRegister> hardware_register(u32 address);

}  // namespace p3fes::ps2
