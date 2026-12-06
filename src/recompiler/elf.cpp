#include "recompiler/elf.h"

namespace p3fes {

EeImage::EeImage(std::vector<u8> elf_bytes) : bytes_(std::move(elf_bytes)) {
    const std::span<const u8> b(bytes_);
    if (b.size() < 52 || std::memcmp(b.data(), "\x7f" "ELF", 4) != 0) fail("the EE executable is not an ELF file");
    if (b[4] != 1 || b[5] != 1) fail("the EE executable is not ELF32 little-endian");
    if (load<u16>(b, 16) != 2 || load<u16>(b, 18) != 8) fail("the EE executable is not a MIPS executable");
    entry_ = load<u32>(b, 24);
    const u32 phoff = load<u32>(b, 28);
    const u32 shoff = load<u32>(b, 32);
    flags_ = load<u32>(b, 36);
    const u16 phentsize = load<u16>(b, 42), phnum = load<u16>(b, 44);
    const u16 shentsize = load<u16>(b, 46), shnum = load<u16>(b, 48), shstrndx = load<u16>(b, 50);
    if (phentsize != 32 || (shnum && shentsize != 40)) fail("the EE executable has unexpected header sizes");

    for (u32 i = 0; i < phnum; ++i) {
        const u64 p = phoff + u64{i} * 32;
        ElfSegment s{load<u32>(b, p), load<u32>(b, p + 4), load<u32>(b, p + 8), load<u32>(b, p + 12),
                     load<u32>(b, p + 16), load<u32>(b, p + 20), load<u32>(b, p + 24), load<u32>(b, p + 28)};
        segments_.push_back(s);
    }
    const ElfSegment* load_segment = nullptr;
    for (const ElfSegment& s : segments_)
        if (s.type == 1 && s.filesz > 0) {
            if (load_segment) fail("the EE executable has more than one LOAD segment with data");
            load_segment = &s;
        }
    if (!load_segment) fail("the EE executable has no LOAD segment");
    base_ = load_segment->vaddr;
    image_ = slice(b, load_segment->offset, load_segment->filesz);

    if (shnum) {
        const u64 strtab_header = shoff + u64{shstrndx} * 40;
        const auto strtab = slice(b, load<u32>(b, strtab_header + 16), load<u32>(b, strtab_header + 20));
        for (u32 i = 0; i < shnum; ++i) {
            const u64 h = shoff + u64{i} * 40;
            ElfSection s;
            s.name = std::string(c_string(strtab.subspan(std::min<u64>(load<u32>(b, h), strtab.size()))));
            s.type = load<u32>(b, h + 4);
            s.flags = load<u32>(b, h + 8);
            s.addr = load<u32>(b, h + 12);
            s.offset = load<u32>(b, h + 16);
            s.size = load<u32>(b, h + 20);
            if (s.name == ".comment" && s.type != 8) {
                const auto c = slice(b, s.offset, s.size);
                std::string text;
                for (const u8 ch : c) text += ch ? static_cast<char>(ch) : '|';
                while (!text.empty() && text.back() == '|') text.pop_back();
                comment_ = text;
            }
            if (s.name == ".reginfo" && s.size >= 24) gp_ = load<u32>(b, s.offset + 20);
            sections_.push_back(std::move(s));
        }
    }
}

std::string_view EeImage::text_at(u32 va, size_t max_length) const {
    if (!contains(va)) return {};
    const auto rest = image_.subspan(va - base_);
    size_t n = 0;
    while (n < rest.size() && n < max_length && rest[n] != 0) {
        const u8 c = rest[n];
        if (c < 0x20 && c != '\n' && c != '\t' && c != '\r') return {};
        if (c >= 0x7f) return {};
        ++n;
    }
    if (n == 0 || n == rest.size() || n == max_length) return {};
    return {reinterpret_cast<const char*>(rest.data()), n};
}

}  // namespace p3fes
