// cpu --mmi and cpu --model (DESIGN.txt section 6): reference checks, written from the definitions, for the
// R5900 instructions no Unicorn oracle and no float model covers: the quadword and COP1/COP2 memory accesses
// (LQ, SQ, LQC2, SQC2, LWC1, SWC1), the shift amount register (MTSAB and MTSAH with QFSRV), EI and DI with the
// Status bits they change, MFC0, the instructions that do nothing to the guest's state (CACHE, SYNC, SYNC.P, PREF)
// and the ones that stop by design. Each runs the generator's own test function for a reached form on a random
// machine state, applies the definition to a copy of the state, and compares the two whole contexts and the
// memory around the access.
//
// Integer LQ/SQ round down to a quadword boundary. LQC2/SQC2 require quadword alignment (VU User's Manual);
// LWC1/SWC1 require word alignment. MTSAB and MTSAH follow F-INT-SA. Addresses use the low 32 bits
// of base + offset (F-INT-EA), and EI and DI change Status.EIE only in kernel mode or at exception or error level
// or with EDI set (ps2tek, $12 COP0.Status).

#include <algorithm>
#include <print>
#include <set>

#include "cpu/arena.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "diagnostics/cpu_check.h"
#include "recompiler/r5900.h"

#if P3FES_HAVE_TESTS
#include "tests.h"
#endif

using namespace p3fes::cpu;

namespace p3fes {

#if P3FES_HAVE_TESTS

namespace {

using ee::Op;

constexpr u32 kMemory = 0x00B0'0000;  // RAM the checks fill with random bytes
constexpr u32 kMemorySize = 0x1000;

void randomize(Context& c, Rng& rng) {
    context_reset(c);
    for (unsigned r = 1; r < 32; ++r) {
        c.gpr[r].lo = rng.next();
        c.gpr[r].hi = rng.next();
    }
    c.hi = {rng.next(), rng.next()};
    c.lo = {rng.next(), rng.next()};
    c.sa = rng.below(16);
    c.fcr31 = static_cast<u32>(rng.next()) & fpu::fcr31::kWritable;
    c.fpu_acc = static_cast<u32>(rng.next());
    for (u32& f : c.fpr) f = static_cast<u32>(rng.next());
    for (unsigned r = 1; r < 32; ++r)
        for (u32& lane : c.vf[r]) lane = static_cast<u32>(rng.next());
    for (u32& lane : c.vu_acc) lane = static_cast<u32>(rng.next());
    c.vu_q = static_cast<u32>(rng.next());
    c.vu_i = static_cast<u32>(rng.next());
    for (unsigned r = 0; r < 32; ++r) c.cop0[r] = static_cast<u32>(rng.next());
}

// The first field in which two contexts differ, by name, or empty.
std::string context_difference(const Context& a, const Context& b) {
    const auto same = [](const auto& x, const auto& y) { return std::memcmp(&x, &y, sizeof x) == 0; };
    for (unsigned r = 0; r < 32; ++r) {
        if (a.gpr[r].lo != b.gpr[r].lo) return std::format("${} (low half)", ee::gpr_name(r));
        if (a.gpr[r].hi != b.gpr[r].hi) return std::format("${} (upper half)", ee::gpr_name(r));
    }
    if (a.hi.lo != b.hi.lo || a.hi.hi != b.hi.hi) return "HI";
    if (a.lo.lo != b.lo.lo || a.lo.hi != b.lo.hi) return "LO";
    if (a.sa != b.sa) return std::format("SA ({} vs {})", a.sa, b.sa);
    if (a.fcr31 != b.fcr31) return "FCR31";
    if (a.fpu_acc != b.fpu_acc) return "the FPU accumulator";
    for (unsigned r = 0; r < 32; ++r)
        if (a.fpr[r] != b.fpr[r]) return std::format("$f{}", r);
    for (unsigned r = 0; r < 32; ++r)
        if (!same(a.vf[r], b.vf[r])) return std::format("vf{}", r);
    if (!same(a.vu_acc, b.vu_acc)) return "the VU0 accumulator";
    if (a.vu_q != b.vu_q || a.vu_i != b.vu_i || a.vu_mac != b.vu_mac || a.vu_status != b.vu_status ||
        a.vu_clip != b.vu_clip)
        return "a VU0 register";
    for (unsigned r = 0; r < 32; ++r)
        if (a.cop0[r] != b.cop0[r]) return std::format("COP0 register {} ({:#x} vs {:#x})", r, a.cop0[r], b.cop0[r]);
    return {};
}

u64 sign_extend32(u32 v) { return static_cast<u64>(static_cast<s64>(static_cast<s32>(v))); }

// The state the check expects: what `before` becomes, or a stop.
struct Expected {
    Context after;
    std::vector<u8> memory;
    std::optional<StopReason> stop;
};

struct Case {
    Context before;
    std::vector<u8> memory_before;
};

// The address register holds a value whose low 32 bits plus the offset are `address`; its upper half is noise
// (an address is the low 32 bits of base + offset).
void aim(Context& c, const ee::Insn& in, u32 address, Rng& rng) {
    if (in.rs == 0) return;
    c.gpr[in.rs].lo = (rng.next() << 32) | static_cast<u32>(address - static_cast<u32>(in.imm));
}

u32 effective_address(const Context& c, const ee::Insn& in) {
    const u64 base = in.rs ? c.gpr[in.rs].lo : 0;
    return static_cast<u32>(base + static_cast<u64>(static_cast<s64>(in.imm)));
}

// The definition of each instruction applied to a copy of the machine. Returns false for an instruction this
// file has no definition for.
bool define(const ee::Insn& in, const Context& before, const std::vector<u8>& memory_before, Expected& e) {
    e.after = before;
    e.memory = memory_before;
    const u32 address = effective_address(before, in);
    const u32 aligned = address & ~15u;  // a quadword access ignores the low four bits
    const auto in_memory = [&](u32 a, u32 size) { return a >= kMemory && a - kMemory + size <= kMemorySize; };
    const auto word_at = [&](u32 a) {
        u32 v = 0;
        for (int k = 3; k >= 0; --k) v = v << 8 | e.memory[a - kMemory + k];
        return v;
    };
    const auto put_word = [&](u32 a, u32 v) {
        for (int k = 0; k < 4; ++k) e.memory[a - kMemory + k] = static_cast<u8>(v >> (8 * k));
    };
    switch (in.op) {
        case Op::LQ:
            if (!in_memory(aligned, 16)) return false;
            if (in.rt) {
                e.after.gpr[in.rt].lo = (static_cast<u64>(word_at(aligned + 4)) << 32) | word_at(aligned);
                e.after.gpr[in.rt].hi = (static_cast<u64>(word_at(aligned + 12)) << 32) | word_at(aligned + 8);
            }
            return true;
        case Op::SQ: {
            if (!in_memory(aligned, 16)) return false;
            const Gpr& r = in.rt ? before.gpr[in.rt] : Gpr{0, 0};
            put_word(aligned, static_cast<u32>(r.lo));
            put_word(aligned + 4, static_cast<u32>(r.lo >> 32));
            put_word(aligned + 8, static_cast<u32>(r.hi));
            put_word(aligned + 12, static_cast<u32>(r.hi >> 32));
            return true;
        }
        case Op::LQC2:
            if (address & 15) { e.stop = StopReason::AddressError; return true; }
            if (!in_memory(aligned, 16)) return false;
            if (in.rt)
                for (unsigned k = 0; k < 4; ++k) e.after.vf[in.rt][k] = word_at(aligned + 4 * k);
            return true;
        case Op::SQC2: {
            if (address & 15) { e.stop = StopReason::AddressError; return true; }
            if (!in_memory(aligned, 16)) return false;
            for (unsigned k = 0; k < 4; ++k) {
                // VF0 reads as (0, 0, 0, 1.0).
                const u32 word = in.rt ? before.vf[in.rt][k] : (k == 3 ? 0x3F80'0000u : 0u);
                put_word(aligned + 4 * k, word);
            }
            return true;
        }
        case Op::LWC1:
            if (!in_memory(address, 4)) return false;
            if (address & 3) e.stop = StopReason::AddressError;
            else e.after.fpr[in.rt] = word_at(address);
            return true;
        case Op::SWC1:
            if (!in_memory(address, 4)) return false;
            if (address & 3) e.stop = StopReason::AddressError;
            else put_word(address, before.fpr[in.rt]);
            return true;
        case Op::MTSAB:  // $zero is zero in the context
            e.after.sa = ((static_cast<u32>(before.gpr[in.rs].lo) & 15) ^ (in.uimm & 15));
            return true;
        case Op::MTSAH:
            e.after.sa = ((static_cast<u32>(before.gpr[in.rs].lo) & 7) ^ (in.uimm & 7)) * 2;
            return true;
        case Op::EI:
        case Op::DI: {
            const u32 status = before.cop0[cop0reg::Status];
            const bool exception_level = (status & 0x2) != 0, error_level = (status & 0x4) != 0;
            const bool edi = (status & (1u << 17)) != 0, kernel_mode = ((status >> 3) & 3) == 0;
            if (exception_level || error_level || edi || kernel_mode) {
                if (in.op == Op::EI) e.after.cop0[cop0reg::Status] = status | (1u << 16);
                else e.after.cop0[cop0reg::Status] = status & ~(1u << 16);
            }
            return true;
        }
        case Op::MFC0: {
            // The registers the game reads are plain; Count is a stub clock that runs 0x100 ahead on each read
            // (runtime.cpp) until the guest clock exists.
            if (in.rd == cop0reg::Count) e.after.cop0[in.rd] = before.cop0[in.rd] + 0x100;
            else if (in.rd != cop0reg::Status && in.rd != cop0reg::TagLo && in.rd != cop0reg::Wired) {
                e.stop = StopReason::UnsupportedInstruction;
                return true;
            }
            if (in.rt) e.after.gpr[in.rt].lo = sign_extend32(e.after.cop0[in.rd]);
            return true;
        }
        case Op::CACHE: case Op::SYNC: case Op::SYNC_P: case Op::PREF: return true;  // no architectural effect here
        case Op::MFSA:
            if (in.rd) e.after.gpr[in.rd].lo = before.sa;
            return true;
        case Op::MTSA: e.after.sa = before.gpr[in.rs].lo & 15; return true;
        case Op::MTC0: {
            const u32 value = static_cast<u32>(before.gpr[in.rt].lo);
            if (in.rd == cop0reg::Status && ((before.cop0[in.rd] ^ value) & 0x0FFF'FFFF) == 0)
                e.after.cop0[in.rd] = value;
            else if (in.rd == cop0reg::Wired && (value & 0x3f) <= 47) {
                e.after.cop0[in.rd] = value & 0x3f;
                e.after.cop0[cop0reg::Random] = 47;
            } else
                e.stop = StopReason::UnsupportedInstruction;
            return true;
        }
        case Op::ERET: case Op::TLBR: case Op::TLBWI: case Op::TLBWR: case Op::TLBP:
        case Op::VCALLMS: case Op::VCALLMSR: case Op::VILWR: case Op::VISWR: case Op::VLQI:
        case Op::VSQI: case Op::VLQD: case Op::VSQD: case Op::VRNEXT: case Op::VRGET: case Op::VRINIT: case Op::VRXOR:
            e.stop = StopReason::UnsupportedInstruction;  // no binding yet: the run stops, nothing changes
            return true;
        default: return false;
    }
}

// Whether a form's reference needs the access to land in the memory the check fills.
bool aims_at_memory(Op op) {
    switch (op) {
        case Op::LQ: case Op::SQ: case Op::LQC2: case Op::SQC2: case Op::LWC1: case Op::SWC1: return true;
        default: return false;
    }
}

// The instructions `define` has a definition for.
bool has_definition(Op op) {
    switch (op) {
        case Op::MTSAB: case Op::MTSAH: case Op::EI: case Op::DI: case Op::MFC0: case Op::CACHE: case Op::SYNC:
        case Op::SYNC_P: case Op::PREF: case Op::MTC0: case Op::ERET: case Op::TLBR: case Op::TLBWI: case Op::TLBWR:
        case Op::TLBP: case Op::MFSA: case Op::MTSA: case Op::VCALLMS: case Op::VCALLMSR: case Op::VILWR:
        case Op::VISWR: case Op::VLQI: case Op::VSQI: case Op::VLQD: case Op::VSQD: case Op::VRNEXT: case Op::VRGET:
        case Op::VRINIT: case Op::VRXOR:
            return true;
        default: return aims_at_memory(op);
    }
}

}  // namespace

#endif

u64 run_r5900_checks(const CpuOptions& options, JsonWriter& out) {
#if !P3FES_HAVE_TESTS
    (void)options;
    (void)out;
    fail("the CPU tests are not built: run p3fes-tool recompile --stage tests, then build again");
#else
    cpu::Arena arena;
    Findings findings;
    u64 forms = 0, cases = 0, stops = 0, qfsrv_cases = 0;
    std::map<std::string, u32> by_op;
    const guest_tests::FormTest* qfsrv_form = nullptr;
    for (u64 i = 0; i < guest_tests::kFormCount; ++i)
        if (ee::decode(guest_tests::kForms[i].word).op == Op::QFSRV) qfsrv_form = &guest_tests::kForms[i];

    for (u64 index = 0; index < guest_tests::kFormCount; ++index) {
        const guest_tests::FormTest& test = guest_tests::kForms[index];
        const ee::Insn in = ee::decode(test.word);
        if (!has_definition(in.op)) continue;
        ++forms;
        ++by_op[std::string(ee::op_name(in.op))];
        Rng rng(options.seed * 2147483647ull + index);
        for (u32 n = 0; n < std::max(options.cases, 20u); ++n) {
            Case input;
            randomize(input.before, rng);
            input.memory_before.resize(kMemorySize);
            for (u8& b : input.memory_before) b = static_cast<u8>(rng.next());
            if (aims_at_memory(in.op)) {
                // Mostly aligned, some misaligned (integer quadwords align silently, coprocessor transfers stop).
                const u32 offset = 0x100 + rng.below(0x600);
                aim(input.before, in, kMemory + (n % 4 == 3 ? offset : offset & ~3u), rng);
            }
            if (in.op == Op::EI || in.op == Op::DI) {
                // The Status bits the rule looks at, each equally likely.
                u32 status = static_cast<u32>(rng.next()) & ~(0x7u | (3u << 3) | (1u << 16) | (1u << 17));
                if (rng.below(2)) status |= 0x1;                 // IE
                if (rng.below(4) == 0) status |= 0x2;            // EXL
                if (rng.below(4) == 0) status |= 0x4;            // ERL
                status |= rng.below(4) << 3;                     // KSU
                if (rng.below(2)) status |= 1u << 16;            // EIE
                if (rng.below(3) == 0) status |= 1u << 17;       // EDI
                input.before.cop0[cop0reg::Status] = status;
            }
            if (in.op == Op::MTC0 && in.rd == cop0reg::Status && n % 2 == 0) {
                // Exercise permitted CU changes and identical writes as well as rejected Status writes.
                input.before.cop0[in.rd] = static_cast<u32>(input.before.gpr[in.rt].lo) ^ ((n / 2 % 16) << 28);
            }
            Expected expected;
            if (!define(in, input.before, input.memory_before, expected))
                fail("{}: the address left the test memory", test.name);

            Context actual = input.before;
            std::memcpy(layout::host_address(kMemory), input.memory_before.data(), kMemorySize);
            std::optional<StopReason> stop;
            try {
                run_guest(actual, test.function);
            } catch (const GuestStop& s) {
                stop = s.reason;
            }
            ++cases;
            std::string diff;
            if (stop != expected.stop) {
                diff = std::format("{} instead of {}", stop ? stop_reason_name(*stop) : "no stop",
                                   expected.stop ? stop_reason_name(*expected.stop) : "no stop");
            } else if (stop) {
                ++stops;  // a stop leaves the machine as it was
                diff = context_difference(actual, input.before);
            } else {
                diff = context_difference(actual, expected.after);
            }
            if (diff.empty() && !stop &&
                std::memcmp(layout::host_address(kMemory), expected.memory.data(), kMemorySize) != 0)
                diff = "memory";
            if (!diff.empty()) {
                findings.add({test.name, std::format("case {}", n), diff, "the definition"});
                continue;
            }

            // MTSAB and MTSAH set the shift amount that QFSRV uses: the funnel shift of rs over rt (rt in the low
            // 128 bits), bit by bit, on the state the move left.
            if ((in.op == Op::MTSAB || in.op == Op::MTSAH) && qfsrv_form) {
                const ee::Insn q = ee::decode(qfsrv_form->word);
                Context shifted = actual;
                run_guest(shifted, qfsrv_form->function);
                ++qfsrv_cases;
                // Bit j of the result is bit sa + j of rt, and bit sa + j - 128 of rs beyond rt's end.
                const auto bit = [&](unsigned r, unsigned k) {
                    const u64 half = k < 64 ? actual.gpr[r].lo : actual.gpr[r].hi;
                    return r ? (half >> (k % 64)) & 1 : u64{0};
                };
                const unsigned sa = expected.after.sa * 8;
                u64 want_lo = 0, want_hi = 0;
                for (unsigned j = 0; j < 128; ++j) {
                    const unsigned k = sa + j;
                    const u64 b = k < 128 ? bit(q.rt, k) : bit(q.rs, k - 128);
                    (j < 64 ? want_lo : want_hi) |= b << (j % 64);
                }
                if (q.rd && (shifted.gpr[q.rd].lo != want_lo || shifted.gpr[q.rd].hi != want_hi))
                    findings.add({"qfsrv after " + std::string(ee::op_name(in.op)), std::format("sa={}", sa),
                                  std::format("{:016x}_{:016x}", shifted.gpr[q.rd].hi, shifted.gpr[q.rd].lo),
                                  std::format("{:016x}_{:016x}", want_hi, want_lo)});
            }
        }
    }

    out.field("forms", forms).field("cases", cases).field("stops_as_defined", stops);
    out.field("qfsrv_after_mtsab_mtsah_cases", qfsrv_cases);
    out.key("instructions").begin_object();
    for (const auto& [op, count] : by_op) out.field(op, count);
    out.end_object();
    out.field("mismatches", findings.count());
    findings.write(out, "first_mismatches");
    return findings.count();
#endif
}

}  // namespace p3fes
