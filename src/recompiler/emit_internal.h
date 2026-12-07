#pragma once
// Shared by the generator's three parts: instruction translation (emit_insn.cpp), control flow and function
// bodies (emit_function.cpp), and shards, tables and files (emit_program.cpp).

#include <map>
#include <optional>
#include <set>

#include "recompiler/emit.h"
#include "recompiler/emit_state.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/r5900.h"

namespace p3fes::ee {

// What a function does to the machine state its callers can see, found by translating it once before the real
// pass (emit_function.cpp).
struct FunctionSummary {
    RegSet writes;                // the registers its text writes
    RegSet split;                 // the 128-bit registers it keeps as two halves (EmitContext::split)
    std::vector<u32> callees;     // the functions it calls or tail-calls directly
    bool opaque = false;          // it calls through a register or makes a system call: anything may change
};

// Program-wide facts the translation needs, looked up by address.
struct ProgramInfo {
    ProgramInfo(const Analysis& a, const EmitOptions& options);

    const Analysis& analysis;
    std::map<u32, const BindingRow*> bound;      // guest functions replaced by a thunk, by start
    std::map<u32, const BindingRow*> observed;   // guest functions that stay translated and call a native first
    EmitContext ctx;                             // register promotion and flags: how the text spells state
    std::map<u32, FunctionSummary> summaries;    // by function start; filled in by summarize_functions
    std::map<u32, RegSet> callee_writes;         // every register a call to the function may change, callees included
    // The registers a call to `target` can change in the context (all of them when it is not known).
    RegSet writes_of_call(u32 target) const;
    std::map<u32, const ConstantRef*> mem_refs;  // loads and stores whose address the analysis knows, by pc
    std::map<u32, const JumpTable*> tables;      // by the pc of the jr
    std::set<u32> pointer_jumps;                 // pcs of jr through a pointer
    std::set<u32> starts;                        // function starts
};

// What the whole program's emission collects, shared by every function body.
struct ExtraRef {
    u32 container = 0;  // the guest function whose body holds the address
    u32 first_pc = 0;   // the first instruction found that reaches it
};
struct ProgramState {
    EmitReport report;
    std::map<u32, ExtraRef> extras;                // addresses inside function bodies that get a function of their own
    std::map<std::string, FormCount> unsupported;  // by mnemonic
    std::map<std::string, FormCount> by_design;
    std::set<std::pair<u32, u32>> landing_seen;
};

// Translates every function once, without keeping the text, to fill `info.summaries` and `info.callee_writes`.
void summarize_functions(ProgramInfo& info);

// One C++ function for the guest function `f`, entered at its start or, for an extra entry, at `entry` inside
// it (a copy of the whole body that begins with a jump to that address). Counts are added to `state` only for
// the copy entered at the start.
GeneratedFunction emit_function(const ProgramInfo& info, ProgramState& state, const Function& f, u32 entry);

// ---- instruction translation ----

struct InsnText {
    std::string text;       // C++ statements, possibly none (a nop); register tokens and marks (emit_state.h)
    bool hardware = false;  // the instruction carries a proven hardware register address
    Effects fx;             // the registers the text reads and writes
    // The text calls into the runtime and goes on at the next instruction (SYSCALL): everything is written back
    // before and loaded again after.
    bool unconditional_sync = false;
};

// Translates an instruction that is not a branch or a jump. nullopt: there is no translation.
std::optional<InsnText> emit_insn(const EmitContext& ctx, const Insn& in, u32 pc, const ConstantRef* mem_ref);

// True for instructions whose translation always stops the run or calls a hook that does.
bool stop_by_design(Op op);

// The general-purpose register the instruction writes, or -1.
int gpr_dest(const Insn& in);
// True when the instruction can change FCR31's condition bit.
bool writes_fp_condition(const Insn& in);

// The condition of a conditional branch (BEQ, BC1T and the others, with the link and likely forms). `reads`
// receives the GPRs it reads (the registers it names are also recorded in `s`); `reads_fp_condition` is set for
// BC1F and BC1T; `through_hook` for the COP0 and COP2 conditions, which call the runtime.
struct Condition {
    std::string expr;
    std::vector<unsigned> reads;
    bool reads_fp_condition = false;
    bool through_hook = false;
};
Condition branch_condition(const Insn& in, u32 pc, Spell& s);

// Formatting helpers.
std::string hex32(u32 v);    // 0x1234u
std::string hex64(u64 v);    // 0x1234ull
std::string label_name(u32 address);
std::string function_name(u32 address);

}  // namespace p3fes::ee
