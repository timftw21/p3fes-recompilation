#pragma once

#include "common/file.h"

namespace p3fes {
class EeImage;
namespace mods {

struct Condition {
    u32 address = 0, value = 0, op = 0, width = 0;
    u32 block = 0; // the lines one condition covers share a number, from 1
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
    u32 blocks = 0;
    bool code = false;
    u32 add(const fs::path& file); // returns how many labelled groups the file has
    std::string id() const;
    // One byte string can hold a helper routine and the data it reads. Translation judges each write as a
    // whole, so split() cuts them at word boundaries first. drop_code() then removes the translated words (one
    // byte per write, nonzero for an instruction) and rejoins the rest. The original executable is what gets
    // loaded, so everything left must reach guest memory.
    void split();
    void drop_code(std::span<const u8> instructions);
    std::vector<u32> prepare(EeImage& image) const; // compiler input only
    void apply_data(u8* ram, bool boot) const;
};

} // namespace mods
} // namespace p3fes
