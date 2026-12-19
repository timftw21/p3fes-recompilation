#include "recompiler/elf.h"

namespace p3fes {

void EeImage::overlay(u32 va, std::span<const u8> data) {
    overlaid_ = true;
    if (va > 0x02000000 || data.size() > 0x02000000 - va) fail("Patch is outside EE RAM");
    if (!contains(va, u32(data.size()))) {
        const u32 first = std::min(base_, va & ~0xffffu);
        const u32 last = std::max(end(), (va + u32(data.size()) + 0xffffu) & ~0xffffu);
        std::vector<u8> expanded(last - first);
        std::ranges::copy(image(), expanded.begin() + (base_ - first));
        bytes_ = std::move(expanded);
        base_ = first;
        size_ = last - first;
        offset_ = 0;
    }
    std::ranges::copy(data, bytes_.begin() + offset_ + (va - base_));
}

EeImage::EeImage(std::vector<u8> elf_bytes) : bytes_(std::move(elf_bytes)) {
    const std::span<const u8> b(bytes_);
    if (b.size() < 52 || std::memcmp(b.data(), "\x7f" "ELF", 4) != 0) fail("the EE executable is not an ELF file");
    if (b[4] != 1 || b[5] != 1) fail("the EE executable is not ELF32 little-endian");
    if (b[6] != 1 || load<u32>(b, 20) != 1 || load<u16>(b, 40) != 52) fail("unsupported ELF header version or size");
    if (load<u16>(b, 16) != 2 || load<u16>(b, 18) != 8) fail("the EE executable is not a MIPS executable");
    entry_ = load<u32>(b, 24);
    const u32 phoff = load<u32>(b, 28);
    const u32 shoff = load<u32>(b, 32);
    flags_ = load<u32>(b, 36);
    const u16 phentsize = load<u16>(b, 42), phnum = load<u16>(b, 44);
    const u16 shentsize = load<u16>(b, 46), shnum = load<u16>(b, 48), shstrndx = load<u16>(b, 50);
    if (phentsize != 32 || (shnum && shentsize != 40)) fail("the EE executable has unexpected header sizes");
    slice(b, phoff, u64{phnum} * phentsize);
    if (shnum) {
        slice(b, shoff, u64{shnum} * shentsize);
        if (shstrndx >= shnum) fail("invalid ELF section-name table index");
    }

    for (u32 i = 0; i < phnum; ++i) {
        const u64 p = phoff + u64{i} * 32;
        ElfSegment s{load<u32>(b, p), load<u32>(b, p + 4), load<u32>(b, p + 8), load<u32>(b, p + 12),
                     load<u32>(b, p + 16), load<u32>(b, p + 20), load<u32>(b, p + 24), load<u32>(b, p + 28)};
        if (s.type == 1) {
            if (s.filesz > s.memsz || u64{s.vaddr} + s.memsz > (u64{1} << 32))
                fail("invalid ELF LOAD size at 0x{:08x}", s.vaddr);
            if (s.filesz) slice(b, s.offset, s.filesz);
        }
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
    offset_ = load_segment->offset;
    size_ = load_segment->filesz;
    if ((base_ & 3) || u64{base_} + size_ > UINT32_MAX) fail("invalid EE image address range");

    if (shnum) {
        const u64 strtab_header = shoff + u64{shstrndx} * 40;
        const auto strtab = shstrndx ? slice(b, load<u32>(b, strtab_header + 16), load<u32>(b, strtab_header + 20))
                                     : std::span<const u8>{};
        if (shstrndx && load<u32>(b, strtab_header + 4) != 3) fail("invalid ELF section-name table type");
        for (u32 i = 0; i < shnum; ++i) {
            const u64 h = shoff + u64{i} * 40;
            ElfSection s;
            const u32 name = load<u32>(b, h);
            if (name) {
                if (name >= strtab.size()) fail("invalid ELF section name offset {}", name);
                s.name = c_string(strtab.subspan(name));
                if (s.name.size() == strtab.size() - name) fail("unterminated ELF section name");
            }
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
            if (s.type == 0x70000006) gp_ = load<u32>(slice(b, s.offset, s.size), 20);  // SHT_MIPS_REGINFO
            sections_.push_back(std::move(s));
        }
    }
}

std::string_view EeImage::text_at(u32 va, size_t max_length) const {
    if (!contains(va)) return {};
    const auto rest = image().subspan(va - base_);
    size_t n = 0;
    while (n < rest.size() && n < max_length && rest[n] != 0) {
        const u8 c = rest[n];
        if (c < 0x20 && c != '\n' && c != '\t' && c != '\r') return {};
        if (c >= 0x7f) return {};
        ++n;
    }
    if (n == 0 || n == rest.size() || rest[n] != 0) return {};
    return {reinterpret_cast<const char*>(rest.data()), n};
}

}  // namespace p3fes
