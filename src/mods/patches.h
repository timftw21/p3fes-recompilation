#pragma once

#include "common/file.h"

namespace p3fes {
class EeImage;
namespace mods {

struct Condition {
    u32 address = 0, value = 0, op = 0, width = 0;
    bool matches(const u8* ram) const;
};

struct Write {
    u32 address;
    std::vector<u8> bytes;
    bool repeat;
    Condition test;
};

struct Patches {
    std::vector<Write> writes;
    size_t count = 0;
    bool code = false;
    void add(const fs::path& file);
    std::string id() const;
    std::vector<u32> prepare(EeImage& image) const; // compiler input only
    void apply_data(u8* ram, bool boot) const;
};

} // namespace mods
} // namespace p3fes
