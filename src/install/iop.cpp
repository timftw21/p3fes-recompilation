#include "install/iop.h"

#include <map>
#include <set>

namespace p3fes {

namespace {

constexpr u32 kImportMagic = 0x41e00000;
constexpr u32 kExportMagic = 0x41c00000;
constexpr u32 kIopmodSection = 0x70000080;

std::string stub_name(std::span<const u8> bytes, u64 offset) {
    return std::string(c_string(slice(bytes, offset, 8)));
}

}  // namespace

bool is_irx(std::span<const u8> bytes) {
    return bytes.size() >= 52 && std::memcmp(bytes.data(), "\x7f" "ELF", 4) == 0 && bytes[4] == 1 && bytes[5] == 1 &&
           load<u16>(bytes, 16) == 0xff80 && load<u16>(bytes, 18) == 8;
}

IrxModule parse_irx(std::span<const u8> bytes, std::string_view label) {
    if (!is_irx(bytes)) fail("{}: not an IRX module (ELF type 0xff80, MIPS)", label);
    IrxModule mod;
    const u32 shoff = load<u32>(bytes, 32);
    const u16 shentsize = load<u16>(bytes, 46);
    const u16 shnum = load<u16>(bytes, 48);
    if (shentsize != 40) fail("{}: unexpected section header size {}", label, shentsize);
    bool have_iopmod = false;
    // Export tables hold module-relative addresses, filled in by R_MIPS_32 relocations: collect the
    // relocated offsets of each section.
    std::map<u32, std::set<u32>> relocated;  // section index -> offsets
    for (u32 i = 0; i < shnum; ++i) {
        const u64 sh = shoff + u64{i} * 40;
        if (load<u32>(bytes, sh + 4) != 9 /* SHT_REL */) continue;
        const auto rel = slice(bytes, load<u32>(bytes, sh + 16), load<u32>(bytes, sh + 20));
        const u32 target = load<u32>(bytes, sh + 28);  // sh_info
        for (u64 r = 0; r + 8 <= rel.size(); r += 8)
            if ((load<u32>(rel, r + 4) & 0xff) == 2 /* R_MIPS_32 */) relocated[target].insert(load<u32>(rel, r));
    }
    for (u32 i = 0; i < shnum; ++i) {
        const u64 sh = shoff + u64{i} * 40;
        const u32 type = load<u32>(bytes, sh + 4);
        const u32 offset = load<u32>(bytes, sh + 16);
        const u32 size = load<u32>(bytes, sh + 20);
        const u32 section_addr = load<u32>(bytes, sh + 12);
        if (type == kIopmodSection) {
            const auto m = slice(bytes, offset, size);
            mod.entry = load<u32>(m, 4);
            mod.gp = load<u32>(m, 8);
            mod.text_size = load<u32>(m, 12);
            mod.data_size = load<u32>(m, 16);
            mod.bss_size = load<u32>(m, 20);
            mod.version = load<u16>(m, 24);
            mod.name = std::string(c_string(m.subspan(26)));
            have_iopmod = true;
        } else if (type == 1 /* SHT_PROGBITS */ && (load<u32>(bytes, sh + 8) & 4) /* SHF_EXECINSTR */) {
            const auto text = slice(bytes, offset, size);
            for (u64 at = 0; at + 20 <= text.size(); at += 4) {
                const u32 w = load<u32>(text, at);
                if ((w != kImportMagic && w != kExportMagic) || load<u32>(text, at + 4) != 0) continue;
                IopLibrary lib;
                lib.version = static_cast<u16>(load<u32>(text, at + 8));
                lib.name = stub_name(text, at + 12);
                if (lib.name.empty()) continue;
                u64 p = at + 20;
                if (w == kImportMagic) {
                    // Pairs of "jr ra" and "addiu zero, zero, <function number>", ended by two zero words.
                    while (p + 8 <= text.size() && load<u32>(text, p) == 0x03e00008) {
                        const u32 li = load<u32>(text, p + 4);
                        if ((li & 0xffff0000) != 0x24000000) break;
                        lib.functions.push_back(static_cast<u16>(li & 0xffff));
                        p += 8;
                    }
                    mod.imports.push_back(std::move(lib));
                } else {
                    // Each slot is a relocated word; the table ends at the first word without one.
                    const std::set<u32>& rel = relocated[i];
                    while (p + 4 <= text.size() &&
                           (rel.contains(static_cast<u32>(p)) || rel.contains(section_addr + static_cast<u32>(p)))) {
                        ++lib.slots;
                        p += 4;
                    }
                    p += 4;  // the terminating zero
                    mod.exports.push_back(std::move(lib));
                }
                at = p - 4;
            }
        }
    }
    if (!have_iopmod) fail("{}: IRX has no .iopmod section", label);
    return mod;
}

std::vector<RomdirEntry> parse_romdir(std::span<const u8> bytes, std::string_view label) {
    std::vector<RomdirEntry> entries;
    u32 offset = 0;
    for (u64 at = 0; at + 16 <= bytes.size(); at += 16) {
        RomdirEntry e;
        e.name = std::string(c_string(bytes.subspan(at, 10)));
        if (e.name.empty()) break;
        e.extinfo_size = load<u16>(bytes, at + 10);
        e.size = load<u32>(bytes, at + 12);
        e.offset = offset;
        offset += (e.size + 15) & ~15u;
        entries.push_back(std::move(e));
    }
    if (entries.size() < 3 || entries[0].name != "RESET" || entries[1].name != "ROMDIR")
        fail("{}: not an IOP image (no RESET and ROMDIR entries)", label);
    if (offset > ((bytes.size() + 15) & ~u64{15}))
        fail("{}: ROMDIR describes {} bytes, the image has {}", label, offset, bytes.size());
    return entries;
}

}  // namespace p3fes
