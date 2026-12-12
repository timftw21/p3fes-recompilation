#pragma once
// Guest memory as the native bindings see it: plain host accesses into the window (DESIGN.txt section 2). A
// binding reads and writes the same bytes the translated code does, so nothing needs flushing.

#include <cstring>

#include "common/bytes.h"
#include "cpu/context.h"
#include "cpu/layout.h"
#include "cpu/runtime.h"

namespace p3fes::system {

inline u8* guest_ptr(u32 address) { return layout::host_address(address); }

inline bool guest_ram_range(u32 address, u64 bytes) {
    u32 offset;
    return layout::ram_offset(address, offset) && bytes <= layout::kRamSize - offset;
}

template <class T> inline T guest_read(u32 address) {
    T value;
    std::memcpy(&value, guest_ptr(address), sizeof(T));
    return value;
}
template <class T> inline void guest_write(u32 address, T value) {
    if (__builtin_expect(cpu::g_frame_fraction != 0, 0)) cpu::g_store_hook(address, sizeof(T), 0, 0);
    std::memcpy(guest_ptr(address), &value, sizeof(T));
}

inline u32 rd32(u32 address) { return guest_read<u32>(address); }
inline u64 rd64(u32 address) { return guest_read<u64>(address); }
inline void wr32(u32 address, u32 value) { guest_write<u32>(address, value); }
inline void wr64(u32 address, u64 value) { guest_write<u64>(address, value); }

// A NUL-terminated string at `address`, at most `limit` bytes.
inline std::string guest_string(u32 address, size_t limit = 256) {
    std::string text;
    for (size_t i = 0; i < limit; ++i) {
        const char ch = static_cast<char>(*guest_ptr(address + static_cast<u32>(i)));
        if (!ch) break;
        text += ch;
    }
    return text;
}

// Arguments and results: the first four arguments are $a0-$a3 (r4-r7), the next four $t0-$t3 (r8-r11) under the
// EABI the game uses; a result goes in $v0 sign-extended.
inline u32 arg32(const cpu::Context& c, unsigned index) { return static_cast<u32>(c.gpr[4 + index].lo); }
inline u64 arg64(const cpu::Context& c, unsigned index) { return c.gpr[4 + index].lo; }
inline void set_result(cpu::Context& c, s32 value) { c.gpr[2].lo = static_cast<u64>(static_cast<s64>(value)); }
inline void set_result64(cpu::Context& c, u64 value) { c.gpr[2].lo = value; }

} // namespace p3fes::system
