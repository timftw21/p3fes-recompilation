#pragma once
// knowledge/platform-bindings.tsv: the hand-written list of guest functions and kernel calls that native code
// stands in for (DESIGN.txt section 3). The file is never generated: `extract` and `census` do not touch it.
//
// Columns (tab separated, a header line, lines starting with # ignored):
//   target    a guest function's address (0x0050cc78), or `syscall:N` for a kernel call by its number
//   name      what the function is (the PS2SDK or CRI name where there is one)
//   library   the library it belongs to
//   kind      native    a thunk calls the native implementation named in `native` (src/system/natives.h)
//             empty     intentionally empty: the thunk does nothing; `evidence` says why that is the meaning
//             iop       like native, for a function of the SIF layer whose native stops with IopReached
//             unbound   identified, reaches the hardware or the IOP, no binding yet: the thunk stops
//             observe   the function stays translated; the native named in `native` runs first, with the registers
//                       the function was called with, and changes none of them (it records the call: the RenderWare
//                       driver's device functions, whose guest-side bookkeeping stays exact)
//                       (UnboundFunction) naming the function, its caller and the thread
//   native    the native's name for kind native and iop; for a kernel call `kernel` (src/system/kernel_calls.cpp)
//   writes    the registers the native writes: `all`, `none`, or a comma list (v0,v1,a0,hi,lo,f0). A call to
//             a bound function changes every register unless the row declares what it writes.
//   evidence  what identifies the function: strings, call patterns, data structures (there are no symbols)

#include <bitset>
#include <map>

#include "common/file.h"
#include "recompiler/emit_state.h"

namespace p3fes {

struct BindingRow {
    int line = 0;
    std::string target;
    bool is_kernel_call = false;
    s32 call_number = 0;
    u32 address = 0;
    std::string name, library, kind, native, writes_text, evidence;
    bool writes_all = true;
    ee::RegSet writes; // when not writes_all
};

struct Bindings {
    Bindings() = default;
    Bindings(Bindings&&) noexcept = default;
    Bindings& operator=(Bindings&&) noexcept = default;
    std::vector<BindingRow> rows;
    std::map<u32, const BindingRow*> by_address;
    std::map<s32, const BindingRow*> by_call;
    bool empty() const { return rows.empty(); }
    const BindingRow* function(u32 address) const {
        const auto it = by_address.find(address);
        return it == by_address.end() ? nullptr : it->second;
    }
    const BindingRow* kernel_call(s32 number) const {
        const auto it = by_call.find(number);
        return it == by_call.end() ? nullptr : it->second;
    }
};

inline constexpr std::string_view kBindingKinds[] = {"native", "empty", "iop", "unbound", "observe"};

// Reads and checks the file (Failure with the line number on a malformed row: unknown kind, a native that does
// not exist, an address twice, a bad register name).
Bindings load_bindings(const fs::path& file);

// Registers by the names the writes column uses; false when `name` is not one.
bool register_by_name(std::string_view name, unsigned& resource);

} // namespace p3fes
