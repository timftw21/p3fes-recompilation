#pragma once
// The EE executable (SLUS_216.21): an ELF32 little-endian MIPS executable built by CodeWarrior. Its one
// LOAD segment is the whole image; it has no symbols or relocations.

#include "common/bytes.h"

namespace p3fes {

struct ElfSegment {
    u32 type = 0, offset = 0, vaddr = 0, paddr = 0, filesz = 0, memsz = 0, flags = 0, align = 0;
};

struct ElfSection {
    std::string name;
    u32 type = 0, flags = 0, addr = 0, offset = 0, size = 0;
};

class EeImage {
public:
    explicit EeImage(std::vector<u8> elf_bytes);

    const std::vector<u8>& bytes() const { return bytes_; }
    u32 entry() const { return entry_; }
    u32 flags() const { return flags_; }
    u32 gp() const { return gp_; }
    const std::string& comment() const { return comment_; }
    const std::vector<ElfSegment>& segments() const { return segments_; }
    const std::vector<ElfSection>& sections() const { return sections_; }

    // The loaded image (the LOAD segment with file data).
    u32 base() const { return base_; }
    u32 end() const { return base_ + static_cast<u32>(image_.size()); }
    bool contains(u32 va, u32 size = 1) const {
        return va >= base_ && va - base_ <= image_.size() && image_.size() - (va - base_) >= size;
    }
    std::span<const u8> image() const { return image_; }
    u32 word(u32 va) const { return load<u32>(image_, va - base_); }
    // NUL-terminated printable text at va, or empty.
    std::string_view text_at(u32 va, size_t max_length = 512) const;

private:
    std::vector<u8> bytes_;
    std::span<const u8> image_;
    u32 base_ = 0, entry_ = 0, flags_ = 0, gp_ = 0;
    std::string comment_;
    std::vector<ElfSegment> segments_;
    std::vector<ElfSection> sections_;
};

}  // namespace p3fes
