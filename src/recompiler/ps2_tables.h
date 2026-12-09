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

// True when a load or store of `size` bytes (4 or 8) at this register goes to the native services instead of stopping
// the run (cpu/runtime.h hw_load32 and the others): the INTC status and mask (the kernel's interrupt state), the VIF
// error masks (VIF0_ERR and VIF1_ERR: nothing raises the errors they mask), the
// DMAC's status, control and enable registers and the channels 8 and 9 (the scratchpad transfers: CHCR, MADR, QWC,
// SADR, and channel 9's TADR), as words; every named GS privileged register, as words or doublewords. Other channels and
// the VIF, GIF and IPU registers, stay stops.
bool hardware_hooked(const HardwareRegister& reg, u32 size);

}  // namespace p3fes::ps2
