// cpu --unicorn and cpu --unicorn-functions (DESIGN.txt sections 6 and 8): the translated code against Unicorn
// running the same machine words, for the instructions the R5900 shares with MIPS III and IV.

#include <algorithm>
#include <array>
#include <print>

#include "cpu/arena.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "diagnostics/cpu_check.h"
#include "diagnostics/unicorn_oracle.h"
#include "recompiler/bindings.h"
#include "recompiler/branch_tests.h"
#include "recompiler/ee_analysis.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/r5900.h"
#include "recompiler/recompile.h"

#if P3FES_HAVE_TESTS
#include "tests.h"
#endif
#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

using namespace p3fes::cpu;

namespace p3fes {

namespace {

using ee::Op;

#if P3FES_HAVE_TESTS || P3FES_HAVE_GUEST

u64 sx(u32 v) { return static_cast<u64>(static_cast<s64>(static_cast<s32>(v))); }

// ---- what each instruction is, for choosing inputs ----

enum class Kind {
    Alu3, ShiftImm, AluImm, Lui, MoveFromHiLo, MoveToHiLo, Mul, Div, Load, Store, TrapReg, TrapImm, AlwaysStops, Nop,
};

struct FormClass {
    Kind kind;
    bool r2;           // needs the MIPS64R2 model (MOVZ, MOVN, MADD, MADDU, PREF)
    bool canonical32;  // the data operands are sign-extended 32-bit values (MIPS III leaves anything else undefined)
    bool traps;        // can raise an exception
};

std::optional<FormClass> classify(Op op) {
    switch (op) {
        case Op::ADD: case Op::SUB: return FormClass{Kind::Alu3, false, true, true};
        case Op::ADDU: case Op::SUBU: return FormClass{Kind::Alu3, false, true, false};
        case Op::SLLV: case Op::SRLV: case Op::SRAV: return FormClass{Kind::Alu3, false, true, false};
        case Op::DADD: case Op::DSUB: return FormClass{Kind::Alu3, false, false, true};
        case Op::AND: case Op::OR: case Op::XOR: case Op::NOR: case Op::SLT: case Op::SLTU: case Op::DADDU:
        case Op::DSUBU: case Op::DSLLV: case Op::DSRLV: case Op::DSRAV:
            return FormClass{Kind::Alu3, false, false, false};
        case Op::MOVZ: case Op::MOVN: return FormClass{Kind::Alu3, true, false, false};
        case Op::SLL: case Op::SRL: case Op::SRA: return FormClass{Kind::ShiftImm, false, true, false};
        case Op::DSLL: case Op::DSRL: case Op::DSRA: case Op::DSLL32: case Op::DSRL32: case Op::DSRA32:
            return FormClass{Kind::ShiftImm, false, false, false};
        case Op::ADDI: return FormClass{Kind::AluImm, false, true, true};
        case Op::ADDIU: return FormClass{Kind::AluImm, false, true, false};
        case Op::DADDI: return FormClass{Kind::AluImm, false, false, true};
        case Op::DADDIU: case Op::SLTI: case Op::SLTIU: case Op::ANDI: case Op::ORI: case Op::XORI:
            return FormClass{Kind::AluImm, false, false, false};
        case Op::LUI: return FormClass{Kind::Lui, false, false, false};
        case Op::MFHI: case Op::MFLO: return FormClass{Kind::MoveFromHiLo, false, false, false};
        case Op::MTHI: case Op::MTLO: return FormClass{Kind::MoveToHiLo, false, false, false};
        case Op::MULT: case Op::MULTU: return FormClass{Kind::Mul, false, true, false};
        case Op::MADD: case Op::MADDU: return FormClass{Kind::Mul, true, true, false};
        case Op::DIV: case Op::DIVU: return FormClass{Kind::Div, false, true, false};
        case Op::LB: case Op::LBU: case Op::LH: case Op::LHU: case Op::LW: case Op::LWU: case Op::LD: case Op::LWL:
        case Op::LWR: case Op::LDL: case Op::LDR:
            return FormClass{Kind::Load, false, false, true};
        case Op::SB: case Op::SH: case Op::SW: case Op::SD: case Op::SWL: case Op::SWR: case Op::SDL: case Op::SDR:
            return FormClass{Kind::Store, false, false, true};
        case Op::TGE: case Op::TGEU: case Op::TLT: case Op::TLTU: case Op::TEQ: case Op::TNE:
            return FormClass{Kind::TrapReg, false, false, true};
        case Op::TGEI: case Op::TGEIU: case Op::TLTI: case Op::TLTIU: case Op::TEQI: case Op::TNEI:
            return FormClass{Kind::TrapImm, false, false, true};
        case Op::BREAK: case Op::SYSCALL: return FormClass{Kind::AlwaysStops, false, false, true};
        case Op::SYNC: return FormClass{Kind::Nop, false, false, false};
        case Op::PREF: return FormClass{Kind::Nop, true, false, false};
        default: return std::nullopt;
    }
}

// ---- one engine pair ----

struct Engines {
    Oracle r4000, r2;
    explicit Engines(const fs::path& library)
        : r4000(library, uc::kCpuMips64R4000), r2(library, uc::kCpuMips64R2Generic) {}
    Oracle& pick(bool needs_r2) { return needs_r2 ? r2 : r4000; }
};

// The translated state against the oracle's 64-bit registers, and the upper halves (the oracle has none), HI1 and LO1 against
// what the run started with: the shared instructions leave them alone (F-INT-UPPER).
std::string state_diff(const Context& c, const Context& start, const MipsState& o) {
    for (unsigned r = 1; r < 32; ++r) {
        if (c.gpr[r].lo != o.gpr[r])
            return std::format("${}: translated {} oracle {}", ee::gpr_name(r), h64(c.gpr[r].lo), h64(o.gpr[r]));
        if (c.gpr[r].hi != start.gpr[r].hi)
            return std::format("${} (upper half): translated {} before {}", ee::gpr_name(r), h64(c.gpr[r].hi), h64(start.gpr[r].hi));
    }
    if (c.hi.lo != o.hi) return std::format("HI: translated {} oracle {}", h64(c.hi.lo), h64(o.hi));
    if (c.lo.lo != o.lo) return std::format("LO: translated {} oracle {}", h64(c.lo.lo), h64(o.lo));
    if (c.hi.hi != start.hi.hi) return std::format("HI1: translated {} before {}", h64(c.hi.hi), h64(start.hi.hi));
    if (c.lo.hi != start.lo.hi) return std::format("LO1: translated {} before {}", h64(c.lo.hi), h64(start.lo.hi));
    return {};
}

MipsState to_state(const Context& c) {
    MipsState s;
    for (unsigned r = 0; r < 32; ++r) s.gpr[r] = c.gpr[r].lo;
    s.hi = c.hi.lo;
    s.lo = c.lo.lo;
    return s;
}

void seed_registers(Context& c, Rng& rng) {
    context_reset(c);
    for (unsigned r = 1; r < 32; ++r) c.gpr[r] = {rng.next(), rng.next()};
    c.hi = {rng.next(), rng.next()};
    c.lo = {rng.next(), rng.next()};
}

#endif

#if P3FES_HAVE_TESTS

constexpr std::array<u64, 20> kEdge64 = {
    0, 1, 2, 3, 0x7FFF'FFFFull, 0x8000'0000ull, 0xFFFF'FFFFull, 0x1'0000'0000ull, 0x7FFF'FFFF'FFFF'FFFFull,
    0x8000'0000'0000'0000ull, 0xFFFF'FFFF'FFFF'FFFFull, 0xFFFF'FFFF'8000'0000ull, 0xFFFF'FFFF'FFFF'FFFEull, 0xFFFFull,
    0xFFFF'0000ull, 0x0F0F'0F0F'0F0F'0F0Full, 0x1234'5678'9ABC'DEF0ull, 0x8000'0001ull, 0x7FFF'FFFE'0000'0000ull, 31};
constexpr std::array<u32, 14> kEdge32 = {0, 1, 2, 3, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'FFFF, 0xFFFF'FFFE, 0xFFFF,
                                         0xFFFF'0000, 0x1234'5678, 0x8000'0001, 0x7FFF'FFFE, 31};

const char* no_oracle_reason(Op op) {
    switch (op) {
        case Op::MULT1: case Op::MULTU1: case Op::DIV1: case Op::DIVU1: case Op::MADD1: case Op::MADDU1:
        case Op::MFHI1: case Op::MFLO1: case Op::MTHI1: case Op::MTLO1:
            return "the second multiply pipeline (HI1, LO1) is R5900-only";
        case Op::LQ: case Op::SQ:
            return "128-bit loads and stores are R5900-only; checked against their definition (cpu --mmi)";
        case Op::LWC1: case Op::SWC1: case Op::LQC2: case Op::SQC2:
            return "COP1 and COP2 memory accesses have no MIPS III counterpart here; checked against their definition "
                   "(cpu --mmi)";
        case Op::SYNC_P:
            return "SYNC.P is R5900-only and has no architectural effect here; checked as a no-op (cpu --mmi)";
        case Op::MFSA: case Op::MTSA: case Op::MTSAB: case Op::MTSAH:
            return "the SA register is R5900-only (F-INT-SA); MTSAB and MTSAH are checked with QFSRV (cpu --mmi)";
        case Op::CACHE:
            return "cache operations are privileged and have no architectural effect here; checked as a no-op (cpu "
                   "--mmi)";
        case Op::MFC0: case Op::MTC0: case Op::EI: case Op::DI: case Op::ERET: case Op::TLBR: case Op::TLBWI:
        case Op::TLBWR: case Op::TLBP:
            return "the R5900's COP0 is not MIPS III's; MFC0, EI and DI are checked against their definitions and the "
                   "others as stops (cpu --mmi)";
        default: break;
    }
    switch (ee::op_class(op)) {
        case ee::Class::Mmi: return "MMI is R5900-only; checked against a scalar reference (cpu --mmi)";
        case ee::Class::Fpu: return "the R5900 FPU is not IEEE 754; checked against the exact model (cpu --model)";
        case ee::Class::Vu0Macro: return "VU0 has no MIPS counterpart; checked against the exact model (cpu --model)";
        default: return "no MIPS III or IV oracle";
    }
}

// The EA alignment a load or store requires (misalignment is an address error), and whether the access is
// one of the unaligned pairs.
unsigned required_alignment(Op op) {
    switch (op) {
        case Op::LH: case Op::LHU: case Op::SH: return 2;
        case Op::LW: case Op::LWU: case Op::SW: return 4;
        case Op::LD: case Op::SD: return 8;
        default: return 1;
    }
}

std::string reg_names(const ee::Insn& in) {
    return std::format("rs={} rt={} rd={}", ee::gpr_name(in.rs), ee::gpr_name(in.rt), ee::gpr_name(in.rd));
}

// ---- instruction forms ----

struct Inputs {
    u64 a = 0, b = 0;  // the data operands (rs and rt)
    u32 ea = 0;        // load and store: the effective address
};

u64 pick_value(Rng& rng, bool canonical32, u32 i, u32 slot) {
    // The first cases are the edge pairs, the rest mix an edge value with a random one and two random ones.
    u64 v;
    if (i < kEdge64.size() * kEdge64.size() && i % 3 != 2) {
        // The pairs in an order (167 has no factor in common with their number) in which a few cases reach every value.
        constexpr u32 values = static_cast<u32>(kEdge64.size());
        const u32 at = i * 167 % (values * values);
        const u32 pair = slot == 0 ? at / values : at % values;
        v = canonical32 ? sx(kEdge32[pair % kEdge32.size()]) : kEdge64[pair];
    } else {
        v = rng.next();
        if (rng.below(4) == 0)
            v = canonical32 ? sx(kEdge32[rng.below(kEdge32.size())]) : kEdge64[rng.below(kEdge64.size())];
    }
    return canonical32 ? sx(static_cast<u32>(v)) : v;
}

// Sets the operands the instruction reads, in the registers its word names.
void apply_inputs(Context& c, const ee::Insn& in, const FormClass& cls, const Inputs& x) {
    switch (cls.kind) {
        case Kind::Alu3: case Kind::Mul: case Kind::Div: case Kind::TrapReg:
            if (in.rt) c.gpr[in.rt].lo = x.b;
            if (in.rs) c.gpr[in.rs].lo = x.a;
            break;
        case Kind::ShiftImm: case Kind::MoveToHiLo:
            if (in.op == Op::MTHI || in.op == Op::MTLO) { if (in.rs) c.gpr[in.rs].lo = x.a; }
            else if (in.rt) c.gpr[in.rt].lo = x.b;
            break;
        case Kind::AluImm: case Kind::TrapImm:
            if (in.rs) c.gpr[in.rs].lo = x.a;
            break;
        case Kind::Load:
            if (in.rt) c.gpr[in.rt].lo = x.b;  // LWL, LWR, LDL and LDR merge into it
            if (in.rs) c.gpr[in.rs].lo = static_cast<u64>(static_cast<s64>(x.ea) - in.imm) & 0xFFFF'FFFFull;
            break;
        case Kind::Store:
            if (in.rt) c.gpr[in.rt].lo = x.b;
            if (in.rs) c.gpr[in.rs].lo = static_cast<u64>(static_cast<s64>(x.ea) - in.imm) & 0xFFFF'FFFFull;
            break;
        default: break;
    }
}

bool is_division_edge(const ee::Insn& in, const Inputs& x) {
    const u32 divisor = static_cast<u32>(x.b);
    if (divisor == 0) return true;
    return in.op == Op::DIV && divisor == 0xFFFF'FFFFu && static_cast<u32>(x.a) == 0x8000'0000u;
}

// What F-INT-DIV says DIV and DIVU leave for a zero divisor and for INT_MIN / -1.
struct Division {
    u64 lo, hi;
};
Division division_rule(Op op, u32 a, u32 b) {
    if (op == Op::DIV) {
        if (b == 0) return {a >= 0x8000'0000u ? 1u : ~0ull, sx(a)};
        return {sx(0x8000'0000u), 0};  // INT_MIN / -1
    }
    return {~0ull, sx(a)};  // DIVU by zero
}

// The one stop an instruction of the shared subset can raise.
StopReason stop_of(const ee::Insn& in, const FormClass& cls) {
    switch (cls.kind) {
        case Kind::Load: case Kind::Store: return StopReason::AddressError;
        case Kind::TrapReg: case Kind::TrapImm: return StopReason::Trap;
        case Kind::AlwaysStops: return in.op == Op::BREAK ? StopReason::Break : StopReason::UnboundKernelCall;
        default: return StopReason::IntegerOverflow;
    }
}

struct FormsReport {
    u64 forms = 0, cases = 0, branch_tests = 0, branch_cases = 0, stop_cases = 0;
    std::map<std::string, u64> explained;
};

// Runs one case of an instruction form; returns false and reports when the translated code and Unicorn differ.
bool check_form_case(Engines& engines, const guest_tests::FormTest& test, const ee::Insn& in, const FormClass& cls,
                     const Inputs& x, Rng& rng, const std::array<u8, ee::kTestScratchSize>& memory, Findings& findings,
                     FormsReport& report) {
    Context c;
    seed_registers(c, rng);
    apply_inputs(c, in, cls, x);
    const Context start = c;
    const MipsState before = to_state(c);
    std::memcpy(layout::host_address(ee::kTestScratch), memory.data(), memory.size());

    std::optional<GuestStop> stop;
    try {
        run_guest(c, test.function);
    } catch (const GuestStop& s) {
        stop = s;
    }

    // The oracle runs the same word. MULT and MADD with a destination register are R5900 three-operand forms
    // that MIPS reserves: it gets the word with rd cleared and rd is compared with LO.
    u32 word = test.word;
    const bool three_operand = cls.kind == Kind::Mul && in.rd != 0;
    if (three_operand) word &= ~(31u << 11);
    Oracle& oracle = engines.pick(cls.r2);
    oracle.write_state(before);
    oracle.write(ee::kTestScratch, memory.data(), memory.size());
    const u32 words[2] = {word, 0};
    oracle.write(ee::kTestCodeBase, words, sizeof words);
    const int error = oracle.run(ee::kTestCodeBase, ee::kTestCodeBase + 4, 1);
    ++report.cases;

    const auto describe = [&] {
        return std::format("{} a={} b={} ea={}", reg_names(in), h64(x.a), h64(x.b), h64(x.ea));
    };
    if (stop || error != uc::kErrOk) {
        ++report.stop_cases;
        const bool memory = cls.kind == Kind::Load || cls.kind == Kind::Store;
        if (stop && stop->reason == stop_of(in, cls) && (memory ? Oracle::is_unaligned(error) : Oracle::is_exception(error)))
            return true;  // the same exception
        findings.add({test.name, describe(), stop ? std::format("stopped: {}", stop_reason_name(stop->reason)) : "ran",
                      error != uc::kErrOk ? std::format("stopped: {}", oracle.error_text(error)) : "ran"});
        return false;
    }
    MipsState after = oracle.read_state();
    if (three_operand) after.gpr[in.rd] = after.lo;
    std::array<u8, ee::kTestScratchSize> oracle_memory{};
    oracle.read(ee::kTestScratch, oracle_memory.data(), oracle_memory.size());
    std::string diff = state_diff(c, start, after);
    if (diff.empty() &&
        std::memcmp(oracle_memory.data(), layout::host_address(ee::kTestScratch), oracle_memory.size()) != 0) {
        size_t at = 0;
        while (oracle_memory[at] == *layout::host_address(ee::kTestScratch + static_cast<u32>(at))) ++at;
        diff = std::format("memory 0x{:08x}: translated {:02x} oracle {:02x}", ee::kTestScratch + at,
                           *layout::host_address(ee::kTestScratch + static_cast<u32>(at)), oracle_memory[at]);
    }
    if (diff.empty()) return true;
    // LWR and LDR: the manual's rule for the register's other bits (F-INT-LWR) is the R5900's; the low 32 bits
    // must still agree.
    if (in.op == Op::LWR && (x.ea & 3) != 0 && in.rt != 0 && c.gpr[in.rt].lo != after.gpr[in.rt] &&
        static_cast<u32>(c.gpr[in.rt].lo) == static_cast<u32>(after.gpr[in.rt])) {
        MipsState expect = after;
        expect.gpr[in.rt] = c.gpr[in.rt].lo;
        if (state_diff(c, start, expect).empty()) {
            ++report.explained["F-INT-LWR (LWR leaves bits 63:32 of rt, the oracle sign-extends)"];
            return true;
        }
    }
    findings.add({test.name, describe(), diff, "see the difference"});
    return false;
}

// DIV and DIVU by zero and DIV INT_MIN / -1: no MIPS oracle (MIPS leaves them undefined); F-INT-DIV says what
// the R5900 leaves.
void check_division_edges(const guest_tests::FormTest& test, const ee::Insn& in, Findings& findings,
                          FormsReport& report) {
    const u32 numerators[] = {0, 1, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'FFFF, 0x1234'5678};
    for (const u32 a : numerators) {
        for (const u32 b : {0u, 0xFFFF'FFFFu}) {
            if (b != 0 && !(in.op == Op::DIV && a == 0x8000'0000u)) continue;
            Context c;
            Rng rng(a * 31 + b);
            seed_registers(c, rng);
            if (in.rs) c.gpr[in.rs].lo = sx(a);
            if (in.rt) c.gpr[in.rt].lo = sx(b);
            const Context start = c;
            run_guest(c, test.function);
            // A register that is $zero reads 0 whatever the case says (a form such as divu zero, zero, a0).
            const Division want = division_rule(in.op, in.rs ? a : 0, in.rt ? b : 0);
            ++report.cases;
            MipsState expect = to_state(start);
            expect.lo = want.lo, expect.hi = want.hi;
            if (const std::string diff = state_diff(c, start, expect); !diff.empty())
                findings.add({test.name, std::format("a={} b={}", h64(a), h64(b)), diff, "F-INT-DIV"});
        }
    }
}

// ---- branch groups ----

struct BranchCase {
    u64 a0 = 0, a1 = 0, a2 = 0;
    u32 fcr31 = 0;
    u32 f1 = 0, f2 = 0;
    u32 condition = 0;  // BC0: the word that stands for CPCOND0
};

bool is_bc0(ee::BranchKind k) { return k == ee::BranchKind::Bc0f || k == ee::BranchKind::Bc0t; }
bool is_bc1(ee::BranchKind k) {
    return k == ee::BranchKind::Bc1f || k == ee::BranchKind::Bc1t || k == ee::BranchKind::Bc1fl || k == ee::BranchKind::Bc1tl;
}
u32 condition_word() {
    u32 v;
    std::memcpy(&v, layout::host_address(ee::kTestCondition), 4);
    return v;
}

bool signed_negative(u64 v) { return static_cast<s64>(v) < 0; }

// What the branch's definition says, independent of the generator: whether it is taken and whether the slot runs.
struct Expected {
    bool taken = false;
    bool slot_ran = true;
};

Expected expectation(ee::BranchKind kind, const BranchCase& in) {
    using K = ee::BranchKind;
    const u64 a = in.a0, b = in.a1;
    Expected e;
    switch (kind) {
        case K::Beq: case K::Beql: e.taken = a == b; break;
        case K::Bne: case K::Bnel: e.taken = a != b; break;
        case K::Blez: case K::Blezl: e.taken = static_cast<s64>(a) <= 0; break;
        case K::Bgtz: case K::Bgtzl: e.taken = static_cast<s64>(a) > 0; break;
        case K::Bltz: case K::Bltzl: case K::Bltzal: case K::Bltzall: e.taken = signed_negative(a); break;
        case K::Bgez: case K::Bgezl: case K::Bgezal: case K::Bgezall: e.taken = !signed_negative(a); break;
        case K::Bc1f: case K::Bc1fl: e.taken = (in.fcr31 & fpu::fcr31::C) == 0; break;
        case K::Bc1t: case K::Bc1tl: e.taken = (in.fcr31 & fpu::fcr31::C) != 0; break;
        case K::Bc0f: e.taken = in.condition == 0; break;
        case K::Bc0t: e.taken = in.condition != 0; break;
        default: e.taken = true; break;
    }
    switch (kind) {
        case K::Beql: case K::Bnel: case K::Blezl: case K::Bgtzl: case K::Bltzl: case K::Bgezl: case K::Bltzall:
        case K::Bgezall: case K::Bc1fl: case K::Bc1tl:
            e.slot_ran = e.taken;
            break;
        default: break;
    }
    return e;
}

std::vector<BranchCase> branch_cases(ee::BranchKind kind, Rng& rng, u32 count, u32 callee) {
    using K = ee::BranchKind;
    std::vector<BranchCase> cases;
    const u64 values[] = {0, 1, 2, 0xFFFF'FFFF'FFFF'FFFFull, 0x8000'0000'0000'0000ull, 0x7FFF'FFFF'FFFF'FFFFull,
                          0x1'0000'0000ull, 0xFFFF'FFFFull, 0x8000'0000ull};
    const auto add = [&](BranchCase c) {
        if (cases.size() < count) cases.push_back(c);
    };
    switch (kind) {
        case K::Jalr: case K::JalrOtherLink: case K::JrRegister: case K::J: case K::Jal:
            for (u32 i = 0; i < std::min(count, 4u); ++i) add({rng.next(), rng.next(), callee, 0, 0, 0});
            break;
        case K::JrTable:
            for (const u64 index :
                 {0ull, 1ull, 2ull, 3ull, 4ull, 100ull, 0xFFFF'FFFFull, 0x1'0000'0000ull, 0x8000'0000'0000'0002ull})
                add({index, rng.next(), 0, 0, 0, 0});
            break;
        case K::Bc1f: case K::Bc1t: case K::Bc1fl: case K::Bc1tl:
            for (const u32 c_bit : {0u, fpu::fcr31::C})
                add({rng.next(), rng.next(), 0, c_bit | (static_cast<u32>(rng.next()) & 0x3C078u), 0x3F80'0000,
                     0x3F80'0000});
            break;
        case K::Bc0f: case K::Bc0t:  // the slot of variant 1 stores $a1, the opposite condition
            for (const u32 condition : {0u, 1u}) add({rng.next(), 1 - condition, ee::kTestCondition, 0, 0, 0, condition});
            break;
        default:
            for (const u64 a : values)
                for (const u64 b : values) add({a, b, callee, 0, 0, 0});
            while (cases.size() < count) add({rng.next(), rng.next(), callee, 0, 0, 0});
            // Equal operands matter for BEQ and BNE.
            for (u32 i = 0; i < 4; ++i) {
                const u64 v = rng.next();
                cases.push_back({v, v, callee, 0, 0, 0});
            }
            break;
    }
    return cases;
}

void check_branch_tests(Engines& engines, const CpuOptions& options, Findings& findings, FormsReport& report) {
    using K = ee::BranchKind;
    set_cop0_condition_handler([](Context&, u32) { return condition_word() != 0; });
    for (u64 index = 0; index < guest_tests::kBranchCount; ++index) {
        const guest_tests::BranchTest& test = guest_tests::kBranches[index];
        const K kind = static_cast<K>(test.kind);
        const bool uses_unicorn = !is_bc1(kind) && !is_bc0(kind);
        Rng rng(options.seed * 1000 + index);
        ++report.branch_tests;
        for (const BranchCase& in : branch_cases(kind, rng, options.cases, test.callee)) {
            Context c;
            seed_registers(c, rng);
            c.gpr[ee::kRegA0].lo = in.a0;
            c.gpr[ee::kRegA1].lo = in.a1;
            c.gpr[ee::kRegA2].lo = in.a2;
            for (const unsigned r : {ee::kRegT0, ee::kRegT1, ee::kRegT2, ee::kRegT3, 12u, ee::kRegS7}) c.gpr[r].lo = 0;
            c.gpr[ee::kRegRa].lo = ee::kTestExit;
            c.fcr31 = in.fcr31;
            c.fpr[1] = in.f1;
            c.fpr[2] = in.f2;
            std::memcpy(layout::host_address(ee::kTestCondition), &in.condition, 4);
            const Context start = c;
            const MipsState before = to_state(c);
            // The code is in guest memory too: a jump table's entries are read from it.
            std::memcpy(layout::host_address(test.base), test.code, test.words * 4);

            std::optional<GuestStop> stop;
            try {
                run_guest(c, test.function);
            } catch (const GuestStop& s) {
                stop = s;
            }
            ++report.branch_cases;
            const auto describe = [&] {
                return std::format("a0={} a1={} a2={} fcr31={} cpcond0={}", h64(in.a0), h64(in.a1), h64(in.a2), h64(in.fcr31),
                                   in.condition);
            };
            if (stop) {
                findings.add(
                    {test.name, describe(), std::format("stopped: {}", stop_reason_name(stop->reason)), "ran"});
                continue;
            }

            // What the branch's definition says.
            Expected e = expectation(kind, in);
            // The jump table's slot belongs to the JR, which an out-of-range index never reaches (the BEQ before
            // it skips both).
            if (kind == K::JrTable) e.slot_ran = in.a0 < 3;
            const bool call = kind >= K::Bltzal && kind <= K::Bgezall;
            const u64 base = test.base;
            u64 t0 = 0, t1 = 0, t2 = 0, t3 = 0, t4 = 0;
            u64 a0 = in.a0, a2 = in.a2;
            if (e.slot_ran && test.variant == 0) t0 = 1;
            if (e.slot_ran && test.variant == 1) {
                if (kind == K::Jalr || kind == K::JalrOtherLink || kind == K::JrRegister) a2 = 0;
                else if (kind != K::JrTable && !is_bc1(kind) && !is_bc0(kind))
                    a0 = sx(static_cast<u32>(in.a0) + 1);
            }
            switch (kind) {
                case K::Jal: case K::Jalr: t1 = 2; t2 = 1; t3 = base + (kind == K::Jal ? 12 : 20); break;
                case K::JalrOtherLink:
                    t1 = 2; t4 = base + 20;
                    if (test.variant == 1) { t2 = 1; t3 = ee::kTestExit; }
                    break;
                case K::JrRegister: t1 = 2; break;
                case K::J: t1 = 2; break;
                case K::JrTable: t1 = in.a0 < 3 ? 3 + in.a0 : 9; break;
                default:
                    if (call) {
                        t1 = e.taken ? 2 : 0;
                        t2 = 1;
                        t3 = base + 12;
                    } else {
                        t1 = e.taken ? 2 : 1;
                    }
                    break;
            }
            std::string diff;
            const auto expect = [&](const char* name, u64 want, u64 got) {
                if (diff.empty() && want != got)
                    diff = std::format("{}: translated {} expected {}", name, h64(got), h64(want));
            };
            expect("t0", t0, c.gpr[ee::kRegT0].lo);
            expect("t1", t1, c.gpr[ee::kRegT1].lo);
            expect("t2", t2, c.gpr[ee::kRegT2].lo);
            expect("t3", t3, c.gpr[ee::kRegT3].lo);
            expect("t4", t4, c.gpr[12].lo);
            expect("a0", a0, c.gpr[ee::kRegA0].lo);
            expect("a2", a2, c.gpr[ee::kRegA2].lo);
            expect("ra", ee::kTestExit, c.gpr[ee::kRegRa].lo);
            if (is_bc0(kind)) expect("CPCOND0", test.variant == 1 ? in.a1 : in.condition, condition_word());
            if (is_bc1(kind)) {
                const bool c_after = test.variant == 1 && e.slot_ran ? true : (in.fcr31 & fpu::fcr31::C) != 0;
                expect("fcr31.C", c_after, (c.fcr31 & fpu::fcr31::C) != 0);
            }
            if (!diff.empty()) findings.add({test.name, describe(), diff, "the branch's definition"});

            // Unicorn runs the same words.
            if (uses_unicorn) {
                Oracle& oracle = engines.pick(false);
                oracle.write_state(before);
                oracle.write(test.base, test.code, test.words * 4);
                const int error = oracle.run(test.entry, ee::kTestExit, 10000);
                if (error != uc::kErrOk) {
                    findings.add({test.name, describe(), "ran", std::format("stopped: {}", oracle.error_text(error))});
                    continue;
                }
                const std::string d = state_diff(c, start, oracle.read_state());
                if (!d.empty()) findings.add({test.name, describe(), d, "Unicorn"});
            }
        }
        set_function_table(nullptr, 0);
    }
    set_cop0_condition_handler(nullptr);
}

// The branches and jumps of the game's reached code that no branch group holds, and their sites.
std::map<std::string, u32> untested_branches(const Paths& paths) {
    std::set<Op> tested;
    for (u64 index = 0; index < guest_tests::kBranchCount; ++index) {
        const guest_tests::BranchTest& test = guest_tests::kBranches[index];
        for (u64 w = 0; w < test.words; ++w)
            if (const Op op = ee::decode(test.code[w]).op; ee::has_delay_slot(op)) tested.insert(op);
    }
    const EeImage image = load_executable(paths);
    const ee::Analysis analysis(image);
    std::map<std::string, u32> out;
    for (u32 a = analysis.code_start(); a < analysis.code_end(); a += 4) {
        if (!analysis.is_code(a)) continue;
        const Op op = ee::decode(image.word(a)).op;
        if (ee::has_delay_slot(op) && !tested.contains(op)) ++out[std::string(ee::op_name(op))];
    }
    return out;
}

#endif

}  // namespace

u64 run_unicorn_forms(const Paths& paths, const CpuOptions& options, JsonWriter& out) {
#if !P3FES_HAVE_TESTS
    (void)paths;
    (void)options;
    (void)out;
    fail("the CPU tests are not built: run p3fes-tool recompile --stage tests, then build again");
#else
    Engines engines(uc::library_path(paths.local));
    for (Oracle* o : {&engines.r4000, &engines.r2}) {
        o->map(ee::kTestCodeBase, 0x1000);
        o->map(ee::kTestScratch, ee::kTestScratchSize);
        o->map(ee::kBranchBase, 0x20000);
        o->map(ee::kTestExit, 0x1000);
    }
    cpu::Arena arena;
    Findings findings;
    FormsReport report;

    struct Uncovered {
        u32 forms = 0, sites = 0;
        const char* reason = "";
    };
    std::map<std::string, Uncovered> uncovered;
    u64 covered_sites = 0, uncovered_sites = 0;

    for (u64 i = 0; i < guest_tests::kFormCount; ++i) {
        const guest_tests::FormTest& test = guest_tests::kForms[i];
        const ee::Insn in = ee::decode(test.word);
        const auto cls = classify(in.op);
        if (!cls) {
            Uncovered& u = uncovered[std::string(ee::op_name(in.op))];
            ++u.forms;
            u.sites += test.sites;
            u.reason = no_oracle_reason(in.op);
            uncovered_sites += test.sites;
            continue;
        }
        covered_sites += test.sites;
        ++report.forms;
        Rng rng(options.seed * 7919 + i);
        if (cls->kind == Kind::Div) check_division_edges(test, in, findings, report);
        for (u32 n = 0; n < options.cases; ++n) {
            Inputs x;
            x.a = pick_value(rng, cls->canonical32, n, 0);
            x.b = pick_value(rng, cls->canonical32, n, 1);
            if (in.op == Op::SLLV || in.op == Op::SRLV || in.op == Op::SRAV) x.a = rng.next();  // the shift count
            if (cls->kind == Kind::Load || cls->kind == Kind::Store) {
                const unsigned align = required_alignment(in.op);
                u32 ea = ee::kTestScratch + 0x400 + rng.below(0x800);
                ea &= ~(align - 1);
                if (align > 1 && n % 8 == 7) ea += 1 + rng.below(align - 1);  // a misaligned access stops
                x.ea = ea;
            }
            std::array<u8, ee::kTestScratchSize> memory{};
            for (u8& byte : memory) byte = static_cast<u8>(rng.next());
            if (cls->kind == Kind::Div && is_division_edge(in, x)) {
                x.b = sx(0x1234'5678);  // the edges are checked separately
            }
            check_form_case(engines, test, in, *cls, x, rng, memory, findings, report);
        }
    }
    check_branch_tests(engines, options, findings, report);

    out.field("unicorn", engines.r4000.version_text());
    out.key("models").begin_array();
    out.value("MIPS64 R4000 (MIPS III): every form except MOVZ, MOVN, MADD, MADDU and PREF; the branch groups");
    out.value("MIPS64R2-generic: MOVZ, MOVN, MADD, MADDU and PREF, which the R4000 model rejects as reserved");
    out.end_array();
    out.key("forms").begin_object();
    out.field("with_an_oracle", report.forms).field("cases", report.cases);
    out.field("cases_where_both_stopped", report.stop_cases);
    out.field("reached_sites_covered", covered_sites).field("reached_sites_without_an_oracle", uncovered_sites);
    out.end_object();
    out.key("branch_groups").begin_object();
    out.field("tests", report.branch_tests).field("cases", report.branch_cases);
    out.field("oracles", "Unicorn (R4000) for every form but BC0 and BC1, and the branch's definition for all, including those");
    out.key("reached_branches_without_a_test").begin_object();
    for (const auto& [op, sites] : untested_branches(paths)) out.field(op, sites);
    out.end_object();
    out.end_object();
    out.key("explained_differences").begin_array();
    for (const auto& [what, count] : report.explained)
        out.begin_object().field("difference", what).field("cases", count).end_object();
    out.end_array();
    out.key("exclusions").begin_array();
    const auto exclusion = [&](std::string_view what, std::string_view reason) {
        out.begin_object().field("what", what).field("reason", reason).end_object();
    };
    exclusion("DIV and DIVU by zero, DIV INT_MIN / -1",
              "MIPS leaves them undefined; checked against the F-INT-DIV rule instead");
    exclusion("MULT, MULTU, MADD and MADDU with a destination register",
              "the R5900's three-operand forms: Unicorn runs the word with rd cleared; HI and LO are compared with it "
              "and rd with LO");
    exclusion("ADD, ADDI, SUB, DADD, DADDI, DSUB overflow, the trap instructions, BREAK and SYSCALL",
              "Unicorn raises an exception and the translated code stops for the matching reason; nothing else is compared");
    exclusion("misaligned LH, LHU, LW, LWU, LD, SH, SW, SD", "both raise an address error; compared as stops");
    exclusion("32-bit operations (ADD..SRAV, MULT, DIV, MADD) with operands that are not sign-extended words",
              "MIPS III leaves the result undefined; the inputs are canonical sign-extended words");
    exclusion("LWR with a misaligned address, the bits above bit 31 of rt",
              "F-INT-LWR: the R5900 keeps them (ps2autotests, ee/lsu.expected), the oracle sign-extends; the low 32 bits are "
              "compared");
    exclusion("LQ, SQ, MULT1 and the other pipeline-1 forms, MFSA, MTSA, MTSAB, MTSAH, CACHE, COP0",
              "R5900-only or privileged; listed below with their reached sites");
    out.end_array();
    out.key("forms_without_an_oracle").begin_array();
    for (const auto& [op, u] : uncovered)
        out.begin_object()
            .field("op", op)
            .field("forms", u.forms)
            .field("reached_sites", u.sites)
            .field("why", u.reason)
            .end_object();
    out.end_array();
    out.field("mismatches", findings.count());
    findings.write(out, "first_mismatches");
    return findings.count();
#endif
}

// ---- whole functions ----

namespace {

#if P3FES_HAVE_GUEST

constexpr u32 kFunctionScratch = 0x00B0'0000;
constexpr u32 kFunctionScratchSize = 0x2'0000;
constexpr u32 kFunctionStackTop = kFunctionScratch + kFunctionScratchSize - 0x100;
constexpr u32 kSentinel = 0x01F0'0000;

// A leaf: nothing but the shared integer instructions, branches inside the function and `jr ra` (or a jump
// table inside the function). Returns why not, or an empty string.
std::string not_a_candidate(const ee::Analysis& a, const ee::Function& f,
                            const std::map<u32, const ee::ConstantRef*>& refs,
                            const std::map<u32, const ee::JumpTable*>& tables, bool& needs_r2) {
    needs_r2 = false;
    bool returns = false;
    for (u32 pc = f.start; pc < f.end; pc += 4) {
        if (!a.is_code(pc)) continue;
        const ee::Insn in = ee::decode(a.image().word(pc));
        if (const auto ref = refs.find(pc); ref != refs.end() && ps2::hardware_register(ref->second->value))
            return "hardware access";
        switch (in.op) {
            case Op::JR: {
                if (in.rs == 31) {
                    returns = true;
                    break;
                }
                const auto table = tables.find(pc);
                if (table == tables.end()) return "indirect jump";
                for (const u32 target : table->second->targets)
                    if (target < f.start || target >= f.end) return "jump table leaves";
                break;
            }
            case Op::J: {
                const u32 target = ee::jump_target(in, pc);
                if (target < f.start || target >= f.end || target == f.start) return "tail jump";
                break;
            }
            case Op::BEQ: case Op::BNE: case Op::BLEZ: case Op::BGTZ: case Op::BLTZ: case Op::BGEZ: case Op::BEQL:
            case Op::BNEL: case Op::BLEZL: case Op::BGTZL: case Op::BLTZL: case Op::BGEZL: {
                const u32 target = ee::branch_target(in, pc);
                if (target < f.start || target >= f.end) return "branch leaves";
                break;
            }
            case Op::MULT: case Op::MULTU: case Op::MADD: case Op::MADDU:
                if (in.rd != 0) return "three-operand multiply";
                needs_r2 = needs_r2 || in.op == Op::MADD || in.op == Op::MADDU;
                break;
            case Op::MOVZ: case Op::MOVN: needs_r2 = true; break;
            case Op::DIV: case Op::DIVU: return "division";
            default: {
                if (ee::has_delay_slot(in.op)) return "call or other jump";
                const auto cls = classify(in.op);
                if (!cls || cls->kind == Kind::TrapReg || cls->kind == Kind::TrapImm || cls->kind == Kind::AlwaysStops)
                    return "instruction outside the shared subset";
                if (in.op == Op::PREF) return "pref";
                break;
            }
        }
    }
    return returns ? std::string() : "no return";
}

// Whether a stop of the translated code is what the oracle's error stands for in a function of the shared subset.
bool same_stop(StopReason reason, int error) {
    if (Oracle::is_unaligned(error)) return reason == StopReason::AddressError;
    switch (error) {
        case uc::kErrReadUnmapped: case uc::kErrWriteUnmapped:
            return reason == StopReason::MemoryFault || reason == StopReason::HardwareReached;
        case uc::kErrException: return reason == StopReason::IntegerOverflow;
        default: return false;
    }
}

// Whether the oracle stopped on a load or store whose address base + offset is not a sign-extended 32-bit
// number. MIPS64 raises an address error for it; the R5900 has 32-bit addresses and uses the low 32 bits
// (F-INT-EA), so the translated function runs on. The case is replayed one instruction at a time on `oracle`
// (freshly loaded by the caller): the instruction that raised is the one that was started last, or the delay slot
// of that one.
bool stopped_on_wide_address(Oracle& oracle, const EeImage& image, u32 start) {
    u64 pc = start;
    for (u32 step = 0; step < 200000 && pc != kSentinel; ++step) {
        const MipsState before = oracle.read_state();
        if (oracle.run(pc, kSentinel, 1) == uc::kErrOk) {
            pc = oracle.read_pc();
            continue;
        }
        // A branch runs together with its delay slot: the slot is the instruction that raised.
        ee::Insn in = ee::decode(image.word(static_cast<u32>(pc)));
        if (ee::has_delay_slot(in.op)) in = ee::decode(image.word(static_cast<u32>(pc) + 4));
        const auto cls = classify(in.op);
        if (!cls || (cls->kind != Kind::Load && cls->kind != Kind::Store)) return false;
        const u64 address = before.gpr[in.rs] + static_cast<u64>(static_cast<s64>(in.imm));
        return address != sx(static_cast<u32>(address));
    }
    return false;
}

#endif

}  // namespace

std::set<u32> bound_function_addresses(const Paths& paths) {
    std::set<u32> out;
    const Bindings bindings = load_bindings(paths.knowledge / "platform-bindings.tsv");
    for (const auto& [address, row] : bindings.by_address) out.insert(address);
    return out;
}

std::vector<LeafCandidate> leaf_candidates(const ee::Analysis& analysis, std::map<std::string, u32>& rejected,
                                           const std::set<u32>& bound) {
    std::vector<LeafCandidate> candidates;
#if P3FES_HAVE_GUEST
    std::map<u32, const ee::ConstantRef*> refs;
    for (const ee::ConstantRef& c : analysis.constants())
        if (c.kind != ee::RefKind::Address) refs.emplace(c.pc, &c);
    std::map<u32, const ee::JumpTable*> tables;
    for (const ee::JumpTable& t : analysis.jump_tables()) tables.emplace(t.jr_pc, &t);
    for (const auto& [start, f] : analysis.functions()) {
        if (bound.contains(start)) {
            ++rejected["bound to native code (platform-bindings.tsv)"];
            continue;
        }
        bool r2 = false;
        const std::string why = not_a_candidate(analysis, f, refs, tables, r2);
        if (why.empty()) candidates.push_back({start, r2});
        else ++rejected[why];
    }
#else
    (void)analysis;
    (void)rejected;
    (void)bound;
#endif
    return candidates;
}

u64 run_unicorn_functions(const Paths& paths, const CpuOptions& options, JsonWriter& out) {
#if !P3FES_HAVE_GUEST
    (void)paths;
    (void)options;
    (void)out;
    fail("the guest code is not built: run p3fes-tool recompile --stage all, then build again");
#else
    const EeImage image = load_executable(paths);
    const ee::Analysis analysis(image);
    using Candidate = LeafCandidate;
    std::map<std::string, u32> rejected;
    const std::vector<Candidate> candidates = leaf_candidates(analysis, rejected, bound_function_addresses(paths));
    std::vector<Candidate> chosen;
    if (options.only) {
        for (const Candidate& c : candidates)
            if (c.start == *options.only) chosen.push_back(c);
        if (chosen.empty()) fail("0x{:08x} is not a leaf function this check can run", *options.only);
    } else {
        Rng pick(options.seed * 31 + 7);
        std::vector<Candidate> pool = candidates;
        for (size_t i = pool.size(); i > 1; --i) std::swap(pool[i - 1], pool[pick.below(static_cast<u32>(i))]);
        chosen.assign(pool.begin(), pool.begin() + std::min<size_t>(options.sample, pool.size()));
        std::ranges::sort(chosen, [](const Candidate& l, const Candidate& r) { return l.start < r.start; });
    }

    cpu::Arena arena;
    set_function_table(guest::kFunctionTable, guest::kFunctionTableSize);
    Engines engines(uc::library_path(paths.local));
    // Unicorn's RAM is one host buffer at the mirrors the translated code sees as the same pages (the 0x20000000 and
    // 0x30000000 aliases, which Unicorn does not know; its kseg0 and kseg1 reach the first 512 MiB by themselves).
    std::vector<u8> oracle_ram(layout::kRamSize);
    for (Oracle* o : {&engines.r4000, &engines.r2})
        for (const u32 mirror : {0x0000'0000u, 0x2000'0000u, 0x3000'0000u})
            o->map_host(mirror, layout::kRamSize, oracle_ram.data());
    const std::span<const u8> bytes = image.image();

    Findings findings;
    u64 functions_compared = 0, cases = 0, both_stopped = 0, skipped_limit = 0, wide_address = 0;
    const u32 per_function = std::max(1u, options.cases / 25);
    for (const Candidate& cand : chosen) {
        Rng rng(options.seed * 104729 + cand.start);
        ++functions_compared;
        for (u32 n = 0; n < per_function; ++n) {
            // The same memory on both sides, from nothing each time (a function may store anywhere, and a store the
            // checks do not compare must not reach the next case): zeros, the image, a scratch area with the stack.
            // Half of its words are pointers into itself, so a function that follows a pointer it loads gets somewhere.
            std::vector<u8> scratch(kFunctionScratchSize);
            for (size_t at = 0; at < scratch.size(); at += 4) {
                const u32 word = rng.below(2) ? kFunctionScratch + 0x1000 + (rng.below(0x4000) & ~15u)
                                              : static_cast<u32>(rng.next());
                std::memcpy(&scratch[at], &word, 4);
            }
            const auto fill_ram = [&](u8* ram) {
                std::memset(ram, 0, layout::kRamSize);
                std::memcpy(ram + image.base(), bytes.data(), bytes.size());
                std::memcpy(ram + kFunctionScratch, scratch.data(), scratch.size());
            };
            fill_ram(layout::host_address(0));

            Context c;
            seed_registers(c, rng);
            // Every register holds a sign-extended word: the 32-bit instructions are defined only for those, and
            // Unicorn's SRA, for one, shifts bit 32 into bit 31 of its result when the input is not.
            for (unsigned r = 1; r < 32; ++r) c.gpr[r].lo = sx(static_cast<u32>(c.gpr[r].lo));  // the upper halves stay
            c.hi.lo = sx(static_cast<u32>(c.hi.lo));
            c.lo.lo = sx(static_cast<u32>(c.lo.lo));
            // Pointers into the scratch area, and small and extreme integers as sign-extended words.
            static constexpr u64 kPlain[] = {0,
                                             1,
                                             2,
                                             4,
                                             8,
                                             16,
                                             0xFF,
                                             0x100,
                                             0x1000,
                                             0xFFFF'FFFF'FFFF'FFFFull,
                                             0xFFFF'FFFF'FFFF'FFFEull,
                                             0x7FFF'FFFFull,
                                             0x1234'5678ull,
                                             0xFFFF'FFFF'8000'0000ull};
            for (unsigned r = 4; r < 8; ++r)
                c.gpr[r].lo =
                    rng.below(2) ? kFunctionScratch + 0x1000 + (rng.below(0x4000) & ~15u) : kPlain[rng.below(14)];
            c.gpr[29].lo = kFunctionStackTop;
            c.gpr[28].lo = image.gp();
            c.gpr[31].lo = kSentinel;
            const Context start = c;
            const MipsState before = to_state(c);

            Oracle& oracle = engines.pick(cand.r2);
            const auto load_oracle = [&] {
                oracle.restart();
                fill_ram(oracle_ram.data());
                oracle.write_state(before);
            };
            load_oracle();
            const int error = oracle.run(cand.start, kSentinel, 200000);
            // The count limit also ends a run without an error: the pc tells. Such a case loops for these inputs.
            if (error == uc::kErrOk && oracle.read_pc() != kSentinel) {
                ++skipped_limit;
                continue;
            }
            ++cases;

            std::optional<GuestStop> stop;
            try {
                run_guest(c, lookup_function(cand.start));
            } catch (const GuestStop& s) {
                stop = s;
            }
            const std::string name = std::format("function 0x{:08x}", cand.start);
            const auto describe = [&] {
                return std::format("a0={} a1={} a2={} a3={}", h64(before.gpr[4]), h64(before.gpr[5]),
                                   h64(before.gpr[6]), h64(before.gpr[7]));
            };
            if (stop || error != uc::kErrOk) {
                if (stop && same_stop(stop->reason, error)) {
                    ++both_stopped;
                    continue;
                }
                if (Oracle::is_exception(error)) {
                    load_oracle();
                    if (stopped_on_wide_address(oracle, image, cand.start)) {
                        ++wide_address;
                        continue;
                    }
                }
                findings.add({name, describe(),
                              stop ? std::format("stopped: {}", stop_reason_name(stop->reason)) : "returned",
                              error != uc::kErrOk ? std::format("stopped: {}", oracle.error_text(error)) : "returned"});
                continue;
            }
            std::string diff = state_diff(c, start, oracle.read_state());
            // All of RAM, so a store anywhere shows.
            if (const u8* mine = layout::host_address(0);
                diff.empty() && std::memcmp(mine, oracle_ram.data(), layout::kRamSize) != 0) {
                size_t at = 0;
                while (mine[at] == oracle_ram[at]) ++at;
                diff = std::format("memory 0x{:08x}: translated {:02x} oracle {:02x}", at, mine[at], oracle_ram[at]);
            }
            if (!diff.empty()) findings.add({name, describe(), diff, "Unicorn"});
        }
    }

    out.field("unicorn", engines.r4000.version_text());
    out.field("leaf_candidates", candidates.size())
        .field("functions_compared", functions_compared)
        .field("cases", cases);
    out.field("cases_where_both_stopped", both_stopped)
        .field("cases_skipped_because_the_original_loops", skipped_limit);
    out.key("explained_differences").begin_array();
    out.begin_object()
        .field("difference",
               "F-INT-EA (a load or store at base + offset outside the sign-extended 32-bit range: MIPS64 raises "
               "an address error, the R5900 uses the low 32 bits and goes on; the case is not compared further)")
        .field("cases", wide_address)
        .end_object();
    out.end_array();
    out.key("rejected_functions").begin_object();
    for (const auto& [why, count] : rejected) out.field(why, count);
    out.end_object();
    out.field("mismatches", findings.count());
    findings.write(out, "first_mismatches");
    return findings.count();
#endif
}

}  // namespace p3fes
