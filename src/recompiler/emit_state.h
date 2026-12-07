#pragma once
// How generated code spells the guest machine state (DESIGN.txt section 2: "each function promotes the registers
// it uses to locals and computes flags only where they are consumed").
//
// Without promotion every register is a field of the context, `c.gpr[5].lo`. With it, a function declares a
// local for each register it uses, loads them when it starts, and writes the ones it changed back to the context
// before anything that can read the context: a call, a system call, a tail call, a return, and the slow path of
// a safe point. After a call it loads them again. The locals' addresses are never taken (a vector register is a
// four-word array passed to helpers that cannot keep the pointer), so stores through guest memory pointers
// cannot change them and the compiler keeps them in machine registers.
//
// The instruction translator writes text that names registers through a Spell, which also records which state an
// instruction reads and writes. A register's local is one 64-bit integer, or a 128-bit vector when the function
// uses its upper half (MMI, LQ, SQ) or, for HI and LO, the pipeline-1 halves. The text carries placeholder tokens
// until the whole function is known; resolve_tokens turns them into names.

#include <array>
#include <bitset>
#include <string>
#include <string_view>

#include "common/bytes.h"

#include "recompiler/flags.h"

namespace p3fes::ee {

// The pieces of guest state that can live in locals.
inline constexpr unsigned kResGpr = 0;  // 0..31; $zero is never one
inline constexpr unsigned kResHi = 32, kResLo = 33;
inline constexpr unsigned kResFpr = 34;  // 34..65
inline constexpr unsigned kResFpuAcc = 66, kResFcr = 67;
inline constexpr unsigned kResVf = 68;  // 68..99; VF0 is the constant (0, 0, 0, 1)
inline constexpr unsigned kResVuAcc = 100, kResVuQ = 101, kResVuI = 102;
inline constexpr unsigned kResCount = 103;

using RegSet = std::bitset<kResCount>;

// What translated text reads and writes. `wide` marks the registers used as 128-bit values.
struct Effects {
    RegSet reads, writes, wide;
    void merge(const Effects& other) {
        reads |= other.reads;
        writes |= other.writes;
        wide |= other.wide;
    }
};

// The generate options that change the text of an instruction.
struct EmitContext {
    bool promoted = true;
    bool exact_flags = false;  // compute every flag, whatever reads them
    // A diagnostic build: the safe point's slow path (which delivers interrupts and preempts) runs at the start of
    // every basic block, not only at loop back-edges and function entries (DESIGN.txt section 3).
    bool block_safe_points = false;
    FlagPlan plan;             // the flag classes reached code reads (used when exact_flags is off)
    // The registers of the function being translated that are kept as two 64-bit locals (`r5` and `r5h`) rather
    // than one 128-bit vector: the ones whose halves the code mostly uses one at a time (a callee-saved register
    // that is stored and restored with SQ and LQ but computed with as a 64-bit value). Chosen by a first pass over
    // the function (FunctionEmitter), empty until then.
    RegSet split;

    bool fpu_flags() const { return exact_flags || plan.fpu_exceptions; }
    bool vu_mac_status() const { return exact_flags || plan.vu_mac || plan.vu_status; }
    bool vu_clip() const { return exact_flags || plan.vu_clip; }
};

// Marks inside the text of a chunk: where promoted registers are written back to the context, and where they
// are loaded again.
inline constexpr std::string_view kWriteBack = "\x01<\x02";
inline constexpr std::string_view kReload = "\x01>\x02";

class Spell {
public:
    explicit Spell(const EmitContext& ctx) : ctx_(ctx) {}
    const EmitContext& ctx() const { return ctx_; }
    Effects fx;

    // A general register, HI or LO (`res` is the register number, kResHi or kResLo): lane 0 is the low 64 bits
    // (HI and LO themselves), lane 1 the upper 64 bits (HI1 and LO1).
    std::string lane(unsigned res, unsigned lane);
    std::string put_lane(unsigned res, unsigned lane, const std::string& value, bool effects = false);
    std::string whole(unsigned res);  // the 128 bits, a V128
    std::string put_whole(unsigned res, const std::string& value);
    std::string gpr(unsigned r) { return lane(r, 0); }
    std::string put_gpr(unsigned r, const std::string& value, bool effects = false) {
        return put_lane(r, 0, value, effects);
    }

    // A 32-bit register: kResFpr + n, kResFpuAcc, kResFcr (FCR31), kResVuQ and kResVuI.
    std::string scalar(unsigned res);
    std::string put_scalar(unsigned res, const std::string& value);
    // A four-word vector (kResVf + n, kResVuAcc) as a pointer. `vector_out` is for a destination, which keeps
    // the lanes outside the write mask; a destination of VF0 is a null pointer.
    std::string vector(unsigned res);
    std::string vector_out(unsigned res);

private:
    std::string token(char kind, unsigned res) const;
    const EmitContext& ctx_;
};

// How the locals of a function are represented: a general register, HI or LO is one 64-bit local, a 128-bit
// vector when the function uses both halves together, or two 64-bit locals when it mostly uses them apart.
struct Layout {
    RegSet wide;   // the registers that need both halves
    RegSet split;  // of those, the ones kept as two locals
    bool is_pair(unsigned res) const { return wide.test(res) && split.test(res); }
    bool is_vector(unsigned res) const { return wide.test(res) && !split.test(res); }
};

// Names and statements for the locals.
std::string local_name(unsigned res);
std::string declare_local(unsigned res, const Layout& layout);    // the declaration with its load from the context
std::string reload_local(unsigned res, const Layout& layout);     // the load alone
std::string writeback_local(unsigned res, const Layout& layout);  // the store to the context

// Replaces the tokens in `text` with the locals' names (the 64-bit lanes of a vector become `name[0]` and
// `name[1]`, the halves of a pair `name` and `nameh`) and each write-back or reload mark with `writeback` and
// `reload` (empty when not promoted).
std::string resolve_tokens(std::string_view text, const Layout& layout, std::string_view writeback = {},
                           std::string_view reload = {});

// How many times the text uses each general register's 64-bit halves and its 128 bits: what decides which
// registers are split.
void count_register_uses(std::string_view text, std::array<u32, kResCount>& halves, std::array<u32, kResCount>& wholes);

// An estimate of the context loads and stores in generated text: every `c.field` that is assigned to, or is the
// destination of write128 or copy_vector, is a store; every other is a load. (Static sites, not executions.)
void count_context_accesses(std::string_view text, u64& loads, u64& stores);

}  // namespace p3fes::ee
