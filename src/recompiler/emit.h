#pragma once
// The C++ generator (DESIGN.txt sections 2 and 8): one native function per guest function, written into
// address-ordered shards of a static library. Nothing in the output decodes or interprets guest instructions;
// the generator only turns each reached instruction into the C++ that does what it does.

#include "common/file.h"
#include "recompiler/bindings.h"
#include "recompiler/ee_analysis.h"

namespace p3fes::ee {

struct EmitOptions {
    // The guest functions native code stands in for (knowledge/platform-bindings.tsv): each becomes a thunk. Null
    // translates every function.
    const Bindings* bindings = nullptr;
    u32 shard_kib = 32;  // guest code per shard, in KiB (a function is never split across shards)
    // Register promotion (emit_state.h): each function keeps the registers it uses in locals. Off, every
    // register access is a load or store of the context, which is what the first generator did.
    bool promote = true;
    // Compute every arithmetic flag the hardware keeps (FCR31's cause and sticky bits, VU0's MAC, status and clip
    // flags). Off, only the flags reached code reads are computed (flags.h); FCR31's condition bit is always
    // exact.
    bool exact_flags = false;
    // Run the safe point's slow path at the start of every basic block (`recompile --safe-points blocks`), to expose
    // code that depends on the exact point where an interrupt is delivered.
    bool block_safe_points = false;
};

// An instruction form counted in reached code, with the first place it occurs.
struct FormCount {
    std::string mnemonic;
    u32 count = 0;
    u32 first_pc = 0;
};

// A function body the generator emitted: a guest function, or a copy of one entered at an address inside it.
struct GeneratedFunction {
    u32 address = 0;      // the entry address; the C++ function is f_<address>
    u32 container = 0;    // the guest function whose code this is (the same as `address` for a guest function)
    u32 end = 0;          // exclusive bound of the owning function, zero on an extra entry
    u32 instructions = 0; // guest instructions in the body
    std::string text;
};

struct Landing {
    u32 pc = 0, target = 0, container = 0;  // a branch, jump or call at pc reaches target inside another function
};

struct FallThrough {
    u32 function = 0, next = 0;
    bool next_is_function_start = false;
};

// What the generator found out while emitting.
struct EmitReport {
    std::vector<FormCount> unsupported;      // reached forms with no translation (must stay empty)
    std::vector<FormCount> stops_by_design;  // reached forms whose translation is a stop or a runtime hook
    std::vector<Landing> landings;           // targets inside another function's body (each has an extra entry)
    std::vector<u32> extra_entries;          // the addresses that got a function of their own
    std::vector<FallThrough> fall_throughs;  // functions whose code runs into the next function's start
    std::vector<u32> unknown_targets;        // targets that are not code (the generated code stops there)
    u32 return_sites = 0;                    // JR $ra sites that carry the ReturnMismatch check
    u32 jump_table_switches = 0;
    u32 indirect_dispatches = 0;             // JR through a pointer or an unresolved register
    u32 indirect_calls = 0;                  // JALR
    u32 link_register_calls = 0;             // JALR with a link register other than $ra (tail dispatch)
    u32 hardware_sites = 0;                  // loads and stores that stop with HardwareAccess
    u32 back_edges = 0;                      // safe points at loop back-edges
    u32 bound_functions = 0;                 // functions replaced by a thunk to native code
    u64 bound_instructions = 0;              // the guest instructions those functions held (not translated)
    std::vector<Landing> landings_in_bound;  // branches that land inside a bound function's range (kept translated)
    std::vector<u32> bindings_not_functions;  // rows whose address is not the start of a function (must stay empty)
    u64 context_loads = 0;                   // static estimate: reads of context fields in the generated text
    u64 context_stores = 0;                  // and writes
    u32 most_context_accesses = 0;           // the most loads plus stores any one function has
};

struct Program {
    std::vector<GeneratedFunction> functions;  // by entry address
    EmitReport report;
};

Program emit_program(const Analysis& analysis, const EmitOptions& options = {});

struct WriteStats {
    u32 shards = 0;
    u32 files_written = 0;
    u32 files_unchanged = 0;
    u32 files_removed = 0;
    u64 source_bytes = 0;   // everything under the output directory
    u64 guest_instructions = 0;
};

// Writes shard_NNNN.cpp, functions.h, function_table.cpp and sources.cmake into `dir`, rewriting only files
// whose contents changed and removing shards that no longer exist.
WriteStats write_program(const Program& program, const fs::path& dir, const EmitOptions& options);

struct TestStats {
    u32 forms = 0;          // instruction-form tests written
    u32 reached_forms = 0;  // of them, forms found in reached code (the rest are the MMI instructions it never uses)
    u32 branch_tests = 0;   // branch-group tests written
    u64 bytes = 0;
};

// Writes the generated CPU tests (forms.cpp, branches.cpp, tests.h and sources.cmake) into `dir`.
TestStats write_tests(const Analysis& analysis, const fs::path& dir, const EmitOptions& options = {});

}  // namespace p3fes::ee
