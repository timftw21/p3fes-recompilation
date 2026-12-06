#pragma once
// IOP modules (IRX) and IOP replacement images (ROMDIR). Nothing here runs them (DESIGN.txt section 3):
// they are read only as evidence of what each IOP service does.

#include "common/bytes.h"

namespace p3fes {

struct IopLibrary {
    std::string name;      // e.g. "sifcmd"
    u16 version = 0;       // major << 8 | minor
    std::vector<u16> functions;  // imports: the function numbers used; exports: one entry per slot
    u32 slots = 0;               // exports: entries in the table
};

struct IrxModule {
    std::string name;  // from .iopmod
    u16 version = 0;
    u32 entry = 0, gp = 0, text_size = 0, data_size = 0, bss_size = 0;
    std::vector<IopLibrary> imports;
    std::vector<IopLibrary> exports;
};

// Parses an IRX (ELF type 0xff80). Fails with a named reason when the bytes are not one.
IrxModule parse_irx(std::span<const u8> bytes, std::string_view label);
bool is_irx(std::span<const u8> bytes);

struct RomdirEntry {
    std::string name;
    u16 extinfo_size = 0;
    u32 size = 0;
    u32 offset = 0;
};

// The ROMDIR table of an IOP image (IOPRPxxx.IMG).
std::vector<RomdirEntry> parse_romdir(std::span<const u8> bytes, std::string_view label);

}  // namespace p3fes
