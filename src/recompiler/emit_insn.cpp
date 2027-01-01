#include <functional>

#include "recompiler/emit_internal.h"

namespace p3fes::ee {

std::string hex32(u32 v) { return std::format("0x{:x}u", v); }
std::string hex64(u64 v) { return std::format("0x{:x}ull", v); }
std::string label_name(u32 address) { return std::format("L_{:x}", address); }
std::string function_name(u32 address) { return std::format("f_{:08x}", address); }

namespace {

std::string pc_text(u32 pc) { return hex32(pc); }

std::string sign_extended(s32 v) { return hex64(static_cast<u64>(static_cast<s64>(v))); }

// The effective address of a load or store.
std::string address(Spell& s, const Insn& in) {
    if (in.rs == 0) return hex32(static_cast<u32>(in.imm));
    return std::format("ea({}, {})", s.gpr(in.rs), in.imm);
}

// A load or store: `body` spells the access given the address expression. When the analysis proved the address
// is a hardware register, the generated code stops with HardwareAccess if it really is that address.
//
// An EE timer register (T0-T3: COUNT, MODE, COMP, HOLD) is not a stop when the access is a word load or store
// (`timer` is given): the runtime reads the guest clock for the counter or records the write, and itself stops with
// HardwareReached for what it does not model (system/timers.cpp, knowledge/kernel_semantics.md K-TIMER).
//
// The registers the native services answer themselves (ps2::hardware_hooked: the DMAC's status and control registers,
// the scratchpad channels 8 and 9, and the GS's privileged registers) go through the runtime the same way when the
// access is a word (DMAC) or doubleword (GS) load or store (`hooked` is given): src/system/graphics.cpp decides what
// each one does and stops with HardwareReached for what it does not model.
std::string memory_access(Spell& s, const Insn& in, u32 pc, const ConstantRef* ref, bool store, bool& hardware,
                          const std::function<std::string(const std::string&)>& body,
                          const std::function<std::string(const std::string&)>& timer = nullptr,
                          const std::function<std::string(const std::string&)>& hooked = nullptr) {
    // An unaligned prediction must still use the instruction-specific alignment and fault rules.
    if (ref && !(ref->value & (access_size(in.op) - 1))) {
        if (const auto reg = ps2::hardware_register(ref->value)) {
            if (reg->unit == "VU0") return body(address(s, in));  // Micro and data RAM are mapped in the arena.
            if (timer && reg->unit == "TIMER" && !reg->name.empty())
                return std::format("{{ const u32 a = {}; if (a == {}) {{ {} }} else {{ {} }} }}", address(s, in),
                                   hex32(ref->value), timer("a"), body("a"));
            if (hooked && ps2::hardware_hooked(*reg, access_size(in.op)))
                return std::format("{{ const u32 a = {}; if (a == {}) {{ {} }} else {{ {} }} }}", address(s, in),
                                   hex32(ref->value), hooked("a"), body("a"));
            hardware = true;
            return std::format("{{ const u32 a = {}; if (a == {}) hardware_access({}, a, {}, {}); {} }}",
                               address(s, in), hex32(ref->value), pc_text(pc), access_size(in.op),
                               store ? "true" : "false", body("a"));
        }
    }
    return body(address(s, in));
}

// ---- VU0 ----

struct VuArith {
    const char* op;    // vu0::Fmac, or "max" / "mini"
    char operand;      // 'v' vector, 'b' broadcast field, 'q', 'i'
    bool accumulator;  // the result goes to ACC
};

std::optional<VuArith> vu_arith(Op op) {
    switch (op) {
        case Op::VADD: return VuArith{"Add", 'v', false};
        case Op::VADDbc: return VuArith{"Add", 'b', false};
        case Op::VADDq: return VuArith{"Add", 'q', false};
        case Op::VADDi: return VuArith{"Add", 'i', false};
        case Op::VADDA: return VuArith{"Add", 'v', true};
        case Op::VADDAbc: return VuArith{"Add", 'b', true};
        case Op::VADDAq: return VuArith{"Add", 'q', true};
        case Op::VADDAi: return VuArith{"Add", 'i', true};
        case Op::VSUB: return VuArith{"Sub", 'v', false};
        case Op::VSUBbc: return VuArith{"Sub", 'b', false};
        case Op::VSUBq: return VuArith{"Sub", 'q', false};
        case Op::VSUBi: return VuArith{"Sub", 'i', false};
        case Op::VSUBA: return VuArith{"Sub", 'v', true};
        case Op::VSUBAbc: return VuArith{"Sub", 'b', true};
        case Op::VSUBAq: return VuArith{"Sub", 'q', true};
        case Op::VSUBAi: return VuArith{"Sub", 'i', true};
        case Op::VMUL: return VuArith{"Mul", 'v', false};
        case Op::VMULbc: return VuArith{"Mul", 'b', false};
        case Op::VMULq: return VuArith{"Mul", 'q', false};
        case Op::VMULi: return VuArith{"Mul", 'i', false};
        case Op::VMULA: return VuArith{"Mul", 'v', true};
        case Op::VMULAbc: return VuArith{"Mul", 'b', true};
        case Op::VMULAq: return VuArith{"Mul", 'q', true};
        case Op::VMULAi: return VuArith{"Mul", 'i', true};
        case Op::VMADD: return VuArith{"Madd", 'v', false};
        case Op::VMADDbc: return VuArith{"Madd", 'b', false};
        case Op::VMADDq: return VuArith{"Madd", 'q', false};
        case Op::VMADDi: return VuArith{"Madd", 'i', false};
        case Op::VMADDA: return VuArith{"Madd", 'v', true};
        case Op::VMADDAbc: return VuArith{"Madd", 'b', true};
        case Op::VMADDAq: return VuArith{"Madd", 'q', true};
        case Op::VMADDAi: return VuArith{"Madd", 'i', true};
        case Op::VMSUB: return VuArith{"Msub", 'v', false};
        case Op::VMSUBbc: return VuArith{"Msub", 'b', false};
        case Op::VMSUBq: return VuArith{"Msub", 'q', false};
        case Op::VMSUBi: return VuArith{"Msub", 'i', false};
        case Op::VMSUBA: return VuArith{"Msub", 'v', true};
        case Op::VMSUBAbc: return VuArith{"Msub", 'b', true};
        case Op::VMSUBAq: return VuArith{"Msub", 'q', true};
        case Op::VMSUBAi: return VuArith{"Msub", 'i', true};
        case Op::VMAX: return VuArith{"max", 'v', false};
        case Op::VMAXbc: return VuArith{"max", 'b', false};
        case Op::VMAXi: return VuArith{"max", 'i', false};
        case Op::VMINI: return VuArith{"mini", 'v', false};
        case Op::VMINIbc: return VuArith{"mini", 'b', false};
        case Op::VMINIi: return VuArith{"mini", 'i', false};
        default: return std::nullopt;
    }
}

std::string dest_mask(u8 dest) { return std::format("0x{:x}", dest); }

// Without promotion and with every flag computed, the text is what the first generator wrote: the context's own
// accumulator and Q and the calls that take the context. That keeps the old output reproducible for comparison.
bool context_form(const Spell& s) { return !s.ctx().promoted && s.ctx().exact_flags; }

std::optional<std::string> emit_vu(Spell& s, const Insn& in, u32 pc) {
    const unsigned fd = in.sa, fs = in.rd, ft = in.rt;
    const unsigned id = fd & 15, is = fs & 15, it = ft & 15;
    const std::string dest = dest_mask(in.dest);
    const EmitContext& ctx = s.ctx();
    if (const auto arith = vu_arith(in.op)) {
        const std::string_view op = arith->op;
        const std::string out = arith->accumulator ? s.vector_out(kResVuAcc) : s.vector_out(kResVf + fd);
        if (op == "max" || op == "mini") {
            const std::string name = op == "max" ? "vu0::vmax" : "vu0::vmini";
            switch (arith->operand) {
                case 'v':
                    return std::format("{}({}, {}, {}, {});", name, out, s.vector(kResVf + fs), s.vector(kResVf + ft),
                                       dest);
                case 'b':
                    return std::format("{}_scalar({}, {}, {}[{}], {});", name, out, s.vector(kResVf + fs),
                                       s.vector(kResVf + ft), in.bc, dest);
                default:
                    return std::format("{}_scalar({}, {}, {}, {});", name, out, s.vector(kResVf + fs),
                                       s.scalar(kResVuI), dest);
            }
        }
        const bool reads_acc = op == "Madd" || op == "Msub";
        const std::string acc = arith->accumulator ? out : reads_acc ? s.vector(kResVuAcc) : "nullptr";
        const std::string source = s.vector(kResVf + fs);
        std::string t;  // the second operand: a vector for 'v', a scalar otherwise
        switch (arith->operand) {
            case 'v': t = s.vector(kResVf + ft); break;
            case 'b': t = std::format("{}[{}]", s.vector(kResVf + ft), in.bc); break;
            case 'q': t = s.scalar(kResVuQ); break;
            default: t = s.scalar(kResVuI); break;
        }
        const bool scalar = arith->operand != 'v';
        if (context_form(s)) {
            return std::format("vu0::fmac{}(c, vu0::Fmac::{}, {}, {}, {}, {});", scalar ? "_scalar" : "", op, out,
                               source, t, dest);
        }
        const bool flags = ctx.vu_mac_status();
        if (flags)
            return std::format("vu0::fmac{}_flags(c, vu0::Fmac::{}, {}, {}, {}, {}, {});", scalar ? "_scalar" : "", op,
                               out, acc, source, t, dest);
        // Nothing reads the flags: a destination of VF0 does nothing, and the rest is the inline form whose
        // operation, mask and accumulator write are known when it compiles (vu0_fast.h).
        if (out == "nullptr") return std::string();
        return std::format("vu0::fmac{}_inline<vu0::Fmac::{}, {}, {}>(c.vu_acc_overflow, {}, {}, {}, {});",
                           scalar ? "_scalar" : "", op, dest, arith->accumulator ? "true" : "false", out, acc, source, t);
    }
    const u32 fsf = (in.word >> 21) & 3, ftf = (in.word >> 23) & 3;
    const auto convert = [&](const char* helper, unsigned bits) {
        return std::format("vu0::{}({}, {}, {}, {});", helper, s.vector_out(kResVf + ft), s.vector(kResVf + fs), bits,
                           dest);
    };
    const auto unary = [&](const char* helper) {
        return std::format("vu0::{}({}, {}, {});", helper, s.vector_out(kResVf + ft), s.vector(kResVf + fs), dest);
    };
    switch (in.op) {
        case Op::VOPMULA: {
            const std::string acc = s.vector_out(kResVuAcc);
            const std::string source = s.vector(kResVf + fs), t = s.vector(kResVf + ft);
            if (context_form(s)) return std::format("vu0::opmula(c, {}, {});", source, t);
            return ctx.vu_mac_status() ? std::format("vu0::opmula_flags(c, {}, {}, {});", acc, source, t)
                                       : std::format("vu0::opmula(c.vu_acc_overflow, {}, {}, {});", acc, source, t);
        }
        case Op::VOPMSUB: {
            const std::string out = s.vector_out(kResVf + fd), acc = s.vector(kResVuAcc);
            const std::string source = s.vector(kResVf + fs), t = s.vector(kResVf + ft);
            if (context_form(s)) return std::format("vu0::opmsub(c, {}, {}, {});", out, source, t);
            return ctx.vu_mac_status() ? std::format("vu0::opmsub_flags(c, {}, {}, {}, {});", out, acc, source, t)
                                       : std::format("vu0::opmsub(c.vu_acc_overflow, {}, {}, {}, {});", out, acc, source, t);
        }
        case Op::VITOF0: return convert("vitof", 0);
        case Op::VITOF4: return convert("vitof", 4);
        case Op::VITOF12: return convert("vitof", 12);
        case Op::VITOF15: return convert("vitof", 15);
        case Op::VFTOI0: return convert("vftoi", 0);
        case Op::VFTOI4: return convert("vftoi", 4);
        case Op::VFTOI12: return convert("vftoi", 12);
        case Op::VFTOI15: return convert("vftoi", 15);
        case Op::VABS: return unary("vabs");
        case Op::VMOVE: return unary("vmove");
        case Op::VMR32: return unary("vmr32");
        case Op::VCLIPw:
            if (!ctx.vu_clip()) return std::string();  // nothing reads the clip flag
            return std::format("vu0::vclip(c, {}, {}[3]);", s.vector(kResVf + fs), s.vector(kResVf + ft));
        case Op::VDIV:
        case Op::VSQRT:
        case Op::VRSQRT: {
            const bool two = in.op != Op::VSQRT;  // SQRT reads only ft
            const std::string a = two ? std::format("{}[{}]", s.vector(kResVf + fs), fsf) : std::string();
            const std::string b = std::format("{}[{}]", s.vector(kResVf + ft), ftf);
            const char* name = in.op == Op::VDIV ? "vdiv" : in.op == Op::VSQRT ? "vsqrt" : "vrsqrt";
            if (context_form(s)) return std::format("vu0::{}(c, {});", name, two ? a + ", " + b : b);
            const bool flags = ctx.vu_mac_status();
            const std::string call = std::format("vu0::{}_{}({}{})", name, flags ? "flags" : "value",
                                                 flags ? "c, " : "", two ? a + ", " + b : b);
            return s.put_scalar(kResVuQ, call);
        }
        case Op::VWAITQ:  // Q is available at once
        case Op::VNOP: return std::string();
        case Op::VIADD: return id ? std::format("c.vi[{}] = static_cast<u16>(c.vi[{}] + c.vi[{}]);", id, is, it) : "";
        case Op::VISUB: return id ? std::format("c.vi[{}] = static_cast<u16>(c.vi[{}] - c.vi[{}]);", id, is, it) : "";
        case Op::VIAND: return id ? std::format("c.vi[{}] = static_cast<u16>(c.vi[{}] & c.vi[{}]);", id, is, it) : "";
        case Op::VIOR: return id ? std::format("c.vi[{}] = static_cast<u16>(c.vi[{}] | c.vi[{}]);", id, is, it) : "";
        case Op::VIADDI:
            return it ? std::format("c.vi[{}] = static_cast<u16>(c.vi[{}] + ({}));", it, is, in.imm) : "";
        case Op::VMTIR:
            return it ? std::format("c.vi[{}] = static_cast<u16>({}[{}]);", it, s.vector(kResVf + fs), fsf) : "";
        case Op::VMFIR:
            return std::format(
                "vu0::vbroadcast({}, static_cast<u32>(static_cast<s32>(static_cast<s16>(c.vi[{}]))), {});",
                s.vector_out(kResVf + ft), is, dest);
        default: break;
    }
    (void)pc;
    return std::nullopt;
}

// ---- MMI ----

std::string with_hi_lo_stores(const std::string& call, const std::string& result_stores) {
    return std::format("{{ const auto m = {}; {} }}", call, result_stores);
}

std::optional<std::string> emit_mmi(Spell& s, const Insn& in) {
    const unsigned rs = in.rs, rt = in.rt, rd = in.rd;
    const std::string name = [&] {
        std::string n(op_name(in.op));
        for (char& ch : n)
            if (ch == '.') ch = '_';
        return n;
    }();
    const auto RS = [&] { return s.whole(rs); };
    const auto RT = [&] { return s.whole(rt); };
    const auto hi_lo_results = [&](bool with_rd) {
        std::string text = s.put_whole(kResHi, "m.hi") + " " + s.put_whole(kResLo, "m.lo");
        if (with_rd) text += " " + (rd ? s.put_whole(rd, "m.rd") : std::string());
        return text;
    };
    switch (in.op) {
        // rd = f(rs, rt)
        case Op::PADDW: case Op::PSUBW: case Op::PCGTW: case Op::PMAXW: case Op::PADDH: case Op::PSUBH:
        case Op::PCGTH: case Op::PMAXH: case Op::PADDB: case Op::PSUBB: case Op::PCGTB: case Op::PADDSW:
        case Op::PSUBSW: case Op::PEXTLW: case Op::PPACW: case Op::PADDSH: case Op::PSUBSH: case Op::PEXTLH:
        case Op::PPACH: case Op::PADDSB: case Op::PSUBSB: case Op::PEXTLB: case Op::PPACB: case Op::PCEQW:
        case Op::PMINW: case Op::PADSBH: case Op::PCEQH: case Op::PMINH: case Op::PCEQB: case Op::PADDUW:
        case Op::PSUBUW: case Op::PEXTUW: case Op::PADDUH: case Op::PSUBUH: case Op::PEXTUH: case Op::PADDUB:
        case Op::PSUBUB: case Op::PEXTUB: case Op::PSLLVW: case Op::PSRLVW: case Op::PSRAVW: case Op::PINTH:
        case Op::PCPYLD: case Op::PAND: case Op::PXOR: case Op::PINTEH: case Op::PCPYUD: case Op::POR:
        case Op::PNOR:
            return s.put_whole(rd, std::format("{}({}, {})", name, RS(), RT()));
        case Op::QFSRV: return s.put_whole(rd, std::format("qfsrv({}, {}, c.sa)", RS(), RT()));
        // rd = f(rt)
        case Op::PABSW: case Op::PABSH: case Op::PEXEH: case Op::PREVH: case Op::PEXEW: case Op::PROT3W:
        case Op::PEXCH: case Op::PCPYH: case Op::PEXCW: case Op::PEXT5: case Op::PPAC5:
            return s.put_whole(rd, std::format("{}({})", name, RT()));
        // rd = f(rt, sa)
        case Op::PSLLH: case Op::PSRLH: case Op::PSRAH: case Op::PSLLW: case Op::PSRLW: case Op::PSRAW:
            return s.put_whole(rd, std::format("{}({}, {})", name, RT(), in.sa));
        case Op::PLZCW: return rd ? s.put_gpr(rd, std::format("plzcw({})", RS())) : "";
        // HI and LO
        case Op::PMFHI: return s.put_whole(rd, s.whole(kResHi));
        case Op::PMFLO: return s.put_whole(rd, s.whole(kResLo));
        case Op::PMTHI: return s.put_whole(kResHi, RS());
        case Op::PMTLO: return s.put_whole(kResLo, RS());
        case Op::PMFHL_LW: case Op::PMFHL_UW: case Op::PMFHL_SLW: case Op::PMFHL_LH: case Op::PMFHL_SH:
            return s.put_whole(rd, std::format("{}({}, {})", name, s.whole(kResHi), s.whole(kResLo)));
        case Op::PMTHL_LW: {
            const std::string call = std::format("pmthl_lw({}, {}, {})", s.whole(kResHi), s.whole(kResLo), RS());
            return with_hi_lo_stores(call, hi_lo_results(false));
        }
        // Multiplies that write HI, LO and rd
        case Op::PMULTW: case Op::PMULTUW: case Op::PMULTH:
            return with_hi_lo_stores(std::format("{}({}, {})", name, RS(), RT()), hi_lo_results(true));
        case Op::PMADDW: case Op::PMADDUW: case Op::PMSUBW: case Op::PMADDH: case Op::PMSUBH: case Op::PHMADH:
        case Op::PHMSBH: {
            const std::string call =
                std::format("{}({}, {}, {}, {})", name, s.whole(kResHi), s.whole(kResLo), RS(), RT());
            return with_hi_lo_stores(call, hi_lo_results(true));
        }
        case Op::PDIVW: case Op::PDIVUW: case Op::PDIVBW:
            return with_hi_lo_stores(std::format("{}({}, {})", name, RS(), RT()), hi_lo_results(false));
        default: return std::nullopt;
    }
}

}  // namespace

bool writes_fp_condition(const Insn& in) {
    switch (in.op) {
        case Op::CTC1: case Op::C_F_S: case Op::C_EQ_S: case Op::C_LT_S: case Op::C_LE_S: return true;
        default: return false;
    }
}

bool stop_by_design(Op op) {
    switch (op) {
        case Op::SYSCALL: case Op::BREAK: case Op::ERET: case Op::TLBR: case Op::TLBWI: case Op::TLBWR: case Op::TLBP:
        case Op::BC0F: case Op::BC0T: case Op::BC0FL: case Op::BC0TL:
        case Op::VCALLMS: case Op::VCALLMSR:
        case Op::VILWR: case Op::VISWR: case Op::VLQI: case Op::VSQI: case Op::VLQD: case Op::VSQD: case Op::VRNEXT:
        case Op::VRGET: case Op::VRINIT: case Op::VRXOR:
            return true;
        default: return false;
    }
}

Condition branch_condition(const Insn& in, u32 pc, Spell& s) {
    Condition c;
    const auto one = [&](const char* relation) {
        c.reads = {in.rs};
        c.expr = std::format("static_cast<s64>({}) {} 0", s.gpr(in.rs), relation);
    };
    switch (in.op) {
        case Op::BEQ: case Op::BEQL:
            c.reads = {in.rs, in.rt};
            // A register compared with itself is a constant (a promoted local would make the compiler warn).
            c.expr = in.rs == in.rt && s.ctx().promoted ? "true" : std::format("{} == {}", s.gpr(in.rs), s.gpr(in.rt));
            break;
        case Op::BNE: case Op::BNEL:
            c.reads = {in.rs, in.rt};
            c.expr = in.rs == in.rt && s.ctx().promoted ? "false" : std::format("{} != {}", s.gpr(in.rs), s.gpr(in.rt));
            break;
        case Op::BLEZ: case Op::BLEZL: one("<="); break;
        case Op::BGTZ: case Op::BGTZL: one(">"); break;
        case Op::BLTZ: case Op::BLTZL: case Op::BLTZAL: case Op::BLTZALL: one("<"); break;
        case Op::BGEZ: case Op::BGEZL: case Op::BGEZAL: case Op::BGEZALL: one(">="); break;
        case Op::BC1F: case Op::BC1FL:
            c.reads_fp_condition = true;
            c.expr = std::format("({} & 0x800000u) == 0", s.scalar(kResFcr));
            break;
        case Op::BC1T: case Op::BC1TL:
            c.reads_fp_condition = true;
            c.expr = std::format("({} & 0x800000u) != 0", s.scalar(kResFcr));
            break;
        case Op::BC0F:
        case Op::BC0FL:
            c.through_hook = true;
            c.expr = std::format("!cop0_condition(c, {})", pc_text(pc));
            break;
        case Op::BC0T:
        case Op::BC0TL:
            c.through_hook = true;
            c.expr = std::format("cop0_condition(c, {})", pc_text(pc));
            break;
        case Op::BC2F:
        case Op::BC2FL:
            c.through_hook = true;
            c.expr = "!vu1_busy()";
            break;
        case Op::BC2T:
        case Op::BC2TL:
            c.through_hook = true;
            c.expr = "vu1_busy()";
            break;
        default: c.expr = "false"; break;
    }
    return c;
}

std::optional<InsnText> emit_insn(const EmitContext& ctx, const Insn& in, u32 pc, const ConstantRef* mem_ref,
                                  bool map_pixel) {
    InsnText result;
    Spell s(ctx);
    const std::string P = pc_text(pc);
    const unsigned rs = in.rs, rt = in.rt, rd = in.rd, sa = in.sa;
    // The general registers an instruction reads are read where its text names them.
    const auto RS = [&] { return s.gpr(rs); };
    const auto RT = [&] { return s.gpr(rt); };
    const std::string imm64 = sign_extended(in.imm);
    const u32 fs = rd, ft = rt, fd = sa;  // COP1 fields
    const auto done = [&](std::string text) -> std::optional<InsnText> {
        result.text = std::move(text);
        result.fx = s.fx;
        return result;
    };
    const auto fpr = [&](unsigned r) { return s.scalar(kResFpr + r); };
    const auto put_fpr = [&](unsigned r, const std::string& value) {
        if (map_pixel)
            return s.put_scalar(kResFpr + r, std::format("g_frame_fraction ? {} : ({})", fpr(fs), value));
        const auto slide = [&](unsigned reg, int delay, int duration, int distance, bool negate = false) {
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction ? p3fes::system::motion::panel_slide({}, {}, {}, {}){} : ({})",
                s.gpr(reg), delay, duration, distance, negate ? " ^ 0x80000000u" : "", value));
        };
        // The movement and animation time steps (knowledge/frame_rate.md). Apply elapsed time to the
        // increment before the game integrates it, including on a register-promoted translation.
        switch (pc) {
        case 0x001d5ec4: // camera yaw applied by RwFrameRotate
        case 0x001e0c0c: { // the same input in camera-relative steering
            const char* action = pc == 0x001d5ec4 ? "camera_turn" : "steering_reference";
            return s.put_scalar(kResFpr + r, std::format("g_frame_fraction ? p3fes::system::motion::{}({}) : ({})",
                                                        action, value, value));
        }
        case 0x001ad494: case 0x001ad4a0: case 0x001ad4ac: // collision movement, XYZ per solver iteration
        case 0x001119bc: case 0x001119d0: // RenderWare Maestro animation step
        case 0x00167abc: // party status portrait, before the landing clamp
        case 0x001e144c: // character's angular step
        case 0x00312338: // look-at blend from the previous head rotation toward the target
        case 0x003131a4: // first step after resetting a looping clip
        case 0x003134f4: // regular clip time
        case 0x0031362c: case 0x003136b0: // transition clock
        case 0x00314d74: case 0x00314d98: case 0x00314e44: // secondary animation
        case 0x003b9720: // scene travel distance, including the arrival test
        case 0x003b979c: case 0x003b97bc: case 0x003b97d4:
        case 0x0033c5dc: // particle growth, before expansion into four corners
        case 0x0032b7f8: case 0x0032b854: // two displacement vectors of a moving EPL particle
        case 0x0023aed4: // Shuffle Time texture scroll before wrapping at one
            return s.put_scalar(kResFpr + r, std::format("frame_step({})", value));
        case 0x003b99c8: case 0x003b9a20: case 0x003b9a78: // timed scene movement
        case 0x003b9b14: // eased movement
        case 0x003b9e28: case 0x003b9e78: case 0x003b9ec8: // turn
        case 0x003b9f5c: // eased turn
        case 0x003b9c04: { // path distance, before the spline and its tangent are evaluated
            const auto step = pc == 0x003b9c04 ? std::format("peek<u32>(ea({}, 0x58))", s.gpr(16)) : "0x3f800000u";
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction && {} ? frame_phase({}, {}) : ({})", s.gpr(19), value, step, value));
        }
        case 0x0011fc08: case 0x00120dd0: // Maestro cross-fades
        case 0x00410fb4: case 0x00411034: // shop Maestro fade-in and fade-out ages
        case 0x00126028: // status icons
        case 0x0013ae7c: case 0x0013aeb8: case 0x0013aef4: case 0x0013af40: // Social Link layers
        case 0x003df568: case 0x003df654: case 0x003df740: case 0x003df8c0: // window opening and closing
        case 0x0041ecf8: case 0x0041efdc: case 0x0041f0ac: case 0x0041f1a4: case 0x0041f274: // save selector
        case 0x0011d20c: case 0x0011d8e8: case 0x0011de50: case 0x0011e1e4: // scrolling menu strip
            return s.put_scalar(kResFpr + r, std::format("frame_phase({})", value));
        // Battle results layout (0x236390). The integer age at +0x2668 still
        // selects each staggered interval. Add elapsed time after its delay has
        // been subtracted, before computing the slide, opacity and text position.
        case 0x002364c4: case 0x00236534: case 0x002366d4: case 0x00236758:
        case 0x0023690c: case 0x00236990: case 0x00236c74: case 0x00236cf8:
        case 0x00236eac: case 0x00236f18: case 0x00237234: case 0x0023726c:
        case 0x00237424: case 0x002374f0: case 0x00237a08: case 0x00237aa8:
        case 0x00237c70: case 0x00237cc8: case 0x00238178: case 0x00238268:
        case 0x00238538: case 0x002387e8:
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction ? as<u32>(as<float>({0}) + g_frame_fraction) : ({0})", value));
        // The All-Out Attack's radial reveal advances 36 pixels per tick.
        // Sample the common radius before projecting both ends of each sector.
        case 0x00118ff0: case 0x00119010: case 0x00119030: case 0x00119050:
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, as<u32>(36.f))", value));
        case 0x0011fa54: // Maestro countdown
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction ? as<u32>(as<float>({0}) + (1.f - g_frame_fraction)) : ({0})", value));
        case 0x0041eda0: case 0x0041ee20:
        case 0x0012318c: case 0x001231c8: case 0x00123300: case 0x0012333c:
        case 0x00123468: case 0x001234a4: // repeating status background
        case 0x00126cac: case 0x00126dec: case 0x00126f04: case 0x0012704c:
        case 0x001270f8: case 0x0012718c: case 0x001272b0: // scrolling vertical strip
        case 0x00136924: case 0x00136988: // Social Links
        case 0x0013bd14: case 0x0013bd78: case 0x0015d940: case 0x0015d9b4: // Item and Skill strips
        case 0x00161c8c: case 0x00161c9c: case 0x001674d4: case 0x001674e4: // party status background
        case 0x0011d16c: // remaining distance on menu entry
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, 0xbf800000u)", value));
        // Staggered slides of the character and Persona cards. A negative distance
        // measures pixels remaining. Use the original tick register before truncation.
        case 0x00122224: return slide(4, 0, 8, 500);
        case 0x00122300: return slide(4, 0, 8, -500);
        case 0x001225bc: case 0x00122d08: return slide(4, 0, 5, 400);
        case 0x00122de4: return slide(5, 0, 10, -400);
        case 0x00122e90: return slide(4, 0, 10, 800);
        case 0x001243ec: return slide(19, 0, 3, -20);
        case 0x001244c8: return slide(19, 1, 3, -40);
        case 0x001246e4: return slide(19, 4, 5, -50);
        case 0x00124780: return slide(19, 6, 5, -50);
        case 0x00124a54: return slide(19, 15, 4, -40);
        case 0x001257d8: return slide(18, 0, 3, -20);
        case 0x001258c0: return slide(18, 1, 4, -60);
        case 0x00125f20: return slide(16, 0, 15, 800, true);
        case 0x00125f2c: return slide(16, 0, 15, 800);
        // The strips scroll after their entry animation. The panel clock above
        // already handles the slide itself. Keep both copies of the strip in sync.
        case 0x0012de10: case 0x0012de84: // Equip
        case 0x00133e90: case 0x00133f04: // Persona
        case 0x001549f4: case 0x00154a1c: // System
        case 0x001630b4: case 0x001630cc: // party status
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction && peek<u32>(ea({0}, 24)) >= peek<u32>(ea({0}, 32)) ? frame_phase({1}, 0xbf800000u) : ({1})",
                RS(), value));
        case 0x00183398: // day and date panel, including its last step but not a resting panel
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction && peek<u32>(ea({0}, 8)) != peek<u32>(ea({0}, 16)) ? frame_phase({1}) : ({1})",
                s.gpr(16), value));
        case 0x00184ff4: case 0x00185048: // calendar halves, 30 - age before increment
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction && {0} ? frame_phase({1}, as<u32>(-1.f)) : ({1})", s.gpr(3), value));
        case 0x00185100: // the remaining distance was already truncated to whole pixels
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction ? as<u32>((static_cast<float>({}) + 1.f - g_frame_fraction) * (20.f / 15.f)) : ({})",
                s.gpr(3), value));
        case 0x0018536c: // calendar swing
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, as<u32>(6.f))", value));
        case 0x00186408: // time of day, ten steps each way
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, as<u32>(9.f))", value));
        case 0x00186520:
            return s.put_scalar(kResFpr + r, std::format("frame_phase_cyclic({}, as<u32>(-9.f))", value));
        case 0x001866f8: case 0x00186760: // five-step exit
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, as<u32>(18.f))", value));
        case 0x00186ef4: // Dark Hour fade holds at 20
            return s.put_scalar(kResFpr + r, std::format("{} == 20 ? ({}) : frame_phase({})", s.gpr(3), value, value));
        case 0x00187a10: // spinning loading symbol
            return s.put_scalar(kResFpr + r, std::format("frame_phase_cyclic({}, as<u32>(10.f))", value));
        case 0x001dcdf0: case 0x001dce34: case 0x001dce80: case 0x001dcecc:
            // The slow prompt halves its age with an integer shift. Recover the odd
            // steps from the counter before applying the same inset to all four corners.
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction ? frame_phase(as<u32>(.5f * peek<u32>(ea({}, 0x220))), as<u32>(.5f)) : ({})",
                s.gpr(18), value));
        case 0x0033c7e4: // particle fade-out
        case 0x0032a478: // remaining part of the EPL alpha envelope
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, as<u32>(-1.f))", value));
        case 0x004481a4: case 0x004481f8: case 0x00448284: // terminal markers, opacity and both ends
            return s.put_scalar(kResFpr + r, std::format("marker_advanced ? frame_phase({0}) : ({0})", value));
        // Ballistic particles run in either direction. The path and both
        // ends of the opacity envelope use the same signed step. The birth
        // and expiry ages are reversed for an emitter running backwards.
        case 0x0033fcec: case 0x0033ff34: case 0x0033ff78:
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction && {1} != peek<u32>(ea({2}, 0xfc)) "
                "? frame_phase({0}, as<u32>({3}static_cast<float>(peek<s32>(ea({2}, 0xe0))))) : ({0})",
                value, s.gpr(21), s.gpr(29), pc == 0x0033ff78 ? "-" : ""));
        case 0x003a0004: // the card's secondary rotation stores 90 degrees over 55 steps after drawing
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, as<u32>(90.f / 55.f))", value));
        case 0x0011d848: // MAIN slides by elapsed time, the complement of the artwork's fade.
            return s.put_scalar(kResFpr + r, std::format(
                "g_frame_fraction ? as<u32>(22.f - camp_remaining) : ({})", value));
        case 0x001d60dc: // camera return, before the sine curve
        case 0x00186fd8: // Dark Hour fade-out
        case 0x001dcf34: case 0x001dcf78: case 0x001dcfc4: case 0x001dd010: // fast prompt
        case 0x0032a194: case 0x0032a1e0: case 0x0032a22c: // EPL color curves
        case 0x0032a278: case 0x0032a2e4: case 0x0032a324: case 0x0032a438:
        case 0x0032a59c: case 0x0032a5e8: case 0x0032a634: // EPL value curves, age within segment
        case 0x0032a680: case 0x0032a6ec: case 0x0032a72c:
        case 0x0033c578: case 0x0033c7a0: // particle spin and fade-in
        case 0x002fede4: case 0x0035155c: // encounter and battle cross-fades
        case 0x0023964c: case 0x00239b48: case 0x00239c7c: case 0x00239ccc: // Shuffle Time entry
        case 0x0023a880: case 0x0023ac88: case 0x0023ae4c: // background fade and particle lifetimes
        case 0x0023b1a0: case 0x0023b2f0: case 0x0023b440: case 0x0023b56c: case 0x0023b6b0: case 0x0023b7f4:
        case 0x00256518: case 0x002565a4: // card orbit, horizontal and vertical periods
        case 0x002566d8: case 0x00256794: case 0x00256804: case 0x0025684c: // card transition age
        case 0x0025a200: case 0x0025b774: case 0x0025b868: case 0x0025ba28: case 0x0025ba80: // staggered foreground
        case 0x002637f4: // scrolling level-up background
        case 0x002761a4: case 0x00276410: case 0x0027646c: case 0x002764d0: case 0x0027652c:
        case 0x002776e0: case 0x0027773c: case 0x00277a5c: case 0x00277ab8: case 0x00278218: // level-up fades
        case 0x0045b5c4: // name-entry control age after its delay
        case 0x00268b94: // opening particles
        case 0x0026b5f8: case 0x0026b67c: case 0x0026bdd0: case 0x0026be54: // staggered title option slides
        case 0x0026f4c4: case 0x0026ff68: case 0x002709c8: // logo and the layers behind the campaign menu
        case 0x00270be8: case 0x00270c44: case 0x00270efc: // timed overlays
            return s.put_scalar(kResFpr + r, std::format("frame_phase({})", value));
        // Layer clocks that count up, wrap to zero and drive a sine or a repeating scroll (0x0026a2c0, 0x0026ddc0).
        case 0x0026a6ec: case 0x0026a740: case 0x0026a7bc: case 0x0026a8cc:
        case 0x0026aae4: case 0x0026ae18: case 0x0026ae90: case 0x0026c1bc: // title
        case 0x0026f1f0: case 0x0026fe88: case 0x00270108: // logo and campaign menu
        case 0x00271280: case 0x00271298: case 0x002714a4: // title background behind save selection
        case 0x00278250: // level-up sine, ten ticks
        case 0x0023956c: case 0x0025af54: // Shuffle Time, repeating 180- and 60-tick clocks
        case 0x0044a7dc: // Tartarus terminal ripple, 180 ticks per cycle
        case 0x0023b118: case 0x0023b268: case 0x0023b3b8: // two sets of three tiles, 80 ticks apart
        case 0x0023b4f0: case 0x0023b634: case 0x0023b778:
            return s.put_scalar(kResFpr + r, std::format("frame_phase_cyclic({})", value));
        case 0x003494f8: case 0x00349524: // EPL sine and cosine, phase step at +8(s3)
            return s.put_scalar(kResFpr + r, std::format("frame_phase({}, g_frame_fraction ? peek<u32>(ea({}, 8)) : 0)", value, s.gpr(19)));
        default: return s.put_scalar(kResFpr + r, value);
        }
    };
    const auto load = [&](const char* helper, bool needs_pc) {
        const bool word = in.op == Op::LW || in.op == Op::LWU;
        const auto word_result = [&](std::string value) {
            return s.put_gpr(rt, in.op == Op::LW ? "sx32(" + value + ")" : value, true);
        };
        return memory_access(
            s, in, pc, mem_ref, false, result.hardware,
            [&](const std::string& a) {
                const std::string call =
                    needs_pc ? std::format("{}({}, {})", helper, a, P) : std::format("{}({})", helper, a);
                // Loading symbol opacity is updated after the draw. Its two paths
                // have opposite steps, and the fully opaque hold has no step.
                if (pc == 0x00187ce8 || pc == 0x00187d3c) {
                    const auto active = pc == 0x00187ce8 ? "alpha && alpha < 255" : "alpha < 255";
                    return s.put_gpr(rt, std::format(
                        "[&]() {{ auto alpha = {0}; if (g_frame_fraction && {1}) "
                        "alpha {2}= static_cast<u64>(20.f * (1.f - g_frame_fraction)); return alpha; }}()",
                        call, active, pc == 0x00187ce8 ? "-" : "+"), true);
                }
                return s.put_gpr(rt, call, true);
            },
            !word ? std::function<std::string(const std::string&)>() : [&](const std::string& a) {
                return word_result(std::format("timer_load(c, {}, {})", P, a));
            },
            word ? std::function<std::string(const std::string&)>([&](const std::string& a) {
                return word_result(std::format("hw_load32(c, {}, {})", P, a));
            })
            : in.op == Op::LD ? std::function<std::string(const std::string&)>([&](const std::string& a) {
                return s.put_gpr(rt, std::format("hw_load64(c, {}, {})", P, a), true);
            })
            : std::function<std::string(const std::string&)>());
    };
    const auto store = [&](const char* helper) {
        return memory_access(
            s, in, pc, mem_ref, true, result.hardware,
            [&](const std::string& a) {
                // The message cursor's vertical bounce and the save window's
                // opacity both retain the previous value in the destination.
                if (pc == 0x003a7e58 || pc == 0x003df838 || pc == 0x003dfa4c)
                    return std::format(
                        "if (g_frame_fraction) {{ const float y = peek<s16>({0}); "
                        "sh({0}, static_cast<s64>(y + (static_cast<s16>({1}) - y) * g_frame_fraction), {2}); "
                        "}} else sh({0}, {1}, {2});", a, RT(), P);
                return std::format("{}({}, {}, {});", helper, a, RT(), P);
            },
            in.op != Op::SW ? std::function<std::string(const std::string&)>() : [&](const std::string& a) {
                return std::format("timer_store(c, {}, {}, static_cast<u32>({}));", P, a, RT());
            },
            in.op == Op::SW ? std::function<std::string(const std::string&)>([&](const std::string& a) {
                return std::format("hw_store32(c, {}, {}, static_cast<u32>({}));", P, a, RT());
            })
            : in.op == Op::SD ? std::function<std::string(const std::string&)>([&](const std::string& a) {
                return std::format("hw_store64(c, {}, {}, {});", P, a, RT());
            })
            : std::function<std::string(const std::string&)>());
    };
    const auto lanes = [&](const char* helper) {  // LWL, LWR, LDL, LDR: merge into rt
        return memory_access(s, in, pc, mem_ref, false, result.hardware, [&](const std::string& a) {
            return s.put_gpr(rt, std::format("{}({}, {})", helper, RT(), a), true);
        });
    };
    // A float operation that sets FCR31's cause and sticky bits through `status`, or its value-only twin.
    const auto fpu_op = [&](const char* name, const std::string& arguments) {
        if (ctx.fpu_flags()) {
            s.fx.writes.set(kResFcr);
            return std::format("fpu::{}_s({}{}{})", name, arguments, arguments.empty() ? "" : ", ", s.scalar(kResFcr));
        }
        return std::format("fpu::{}_v({})", name, arguments);
    };

    const auto acc_op = [&](const char* name, bool write_acc, const std::string& arguments) {
        std::string status = "nullptr";
        if (ctx.fpu_flags()) {
            s.fx.writes.set(kResFcr);
            status = "&" + s.scalar(kResFcr);
        }
        return std::format("fpu::acc_op<fastf::{}, {}>(c.fpu_acc_overflow, {}, {})", name, write_acc, status, arguments);
    };

    switch (in.op) {
        // ---- integer ----
        case Op::SLL:
            if (in.word == 0) return done("");
            // The message panel divides 100 * age by six, rounding down to pixels.
            if (pc == 0x003a9198)
                return done(s.put_gpr(rd, std::format(
                    "sll({}, {}) - (g_frame_fraction ? static_cast<u64>(100.f * (1.f - g_frame_fraction)) : 0)", RT(), sa)));
            return done(s.put_gpr(rd, std::format("sll({}, {})", RT(), sa)));
        case Op::SRL: return done(s.put_gpr(rd, std::format("srl({}, {})", RT(), sa)));
        case Op::SRA: return done(s.put_gpr(rd, std::format("sra({}, {})", RT(), sa)));
        case Op::SLLV: return done(s.put_gpr(rd, std::format("sll({}, static_cast<u32>({}))", RT(), RS())));
        case Op::SRLV: return done(s.put_gpr(rd, std::format("srl({}, static_cast<u32>({}))", RT(), RS())));
        case Op::SRAV: return done(s.put_gpr(rd, std::format("sra({}, static_cast<u32>({}))", RT(), RS())));
        case Op::DSLL: return done(s.put_gpr(rd, std::format("dsll({}, {})", RT(), sa)));
        case Op::DSRL: return done(s.put_gpr(rd, std::format("dsrl({}, {})", RT(), sa)));
        case Op::DSRA: return done(s.put_gpr(rd, std::format("dsra({}, {})", RT(), sa)));
        case Op::DSLL32: return done(s.put_gpr(rd, std::format("dsll({}, {})", RT(), sa + 32)));
        case Op::DSRL32: return done(s.put_gpr(rd, std::format("dsrl({}, {})", RT(), sa + 32)));
        case Op::DSRA32: return done(s.put_gpr(rd, std::format("dsra({}, {})", RT(), sa + 32)));
        case Op::DSLLV: return done(s.put_gpr(rd, std::format("dsll({}, static_cast<u32>({}))", RT(), RS())));
        case Op::DSRLV: return done(s.put_gpr(rd, std::format("dsrl({}, static_cast<u32>({}))", RT(), RS())));
        case Op::DSRAV: return done(s.put_gpr(rd, std::format("dsra({}, static_cast<u32>({}))", RT(), RS())));
        case Op::MOVZ: {
            const std::string condition = RT(), value = RS();
            return done(rd ? std::format("if ({} == 0) {}", condition, s.put_gpr(rd, value)) : "");
        }
        case Op::MOVN: {
            const std::string condition = RT(), value = RS();
            return done(rd ? std::format("if ({} != 0) {}", condition, s.put_gpr(rd, value)) : "");
        }
        case Op::SYSCALL:
            // The handler may read and change any register.
            result.unconditional_sync = true;
            return done(std::format("{}syscall(c, {});{}", kWriteBack, P, kReload));
        case Op::BREAK: return done(std::format("brk({}, {});", P, (in.word >> 6) & 0xFFFFF));
        case Op::SYNC: case Op::SYNC_P: case Op::CACHE: return done("barrier();");
        case Op::PREF: return done("");
        case Op::MFHI: return done(s.put_gpr(rd, s.lane(kResHi, 0)));
        case Op::MFLO: return done(s.put_gpr(rd, s.lane(kResLo, 0)));
        case Op::MFHI1: return done(s.put_gpr(rd, s.lane(kResHi, 1)));
        case Op::MFLO1: return done(s.put_gpr(rd, s.lane(kResLo, 1)));
        case Op::MTHI: return done(s.put_lane(kResHi, 0, RS()));
        case Op::MTLO: return done(s.put_lane(kResLo, 0, RS()));
        case Op::MTHI1: return done(s.put_lane(kResHi, 1, RS()));
        case Op::MTLO1: return done(s.put_lane(kResLo, 1, RS()));
        case Op::MULT: case Op::MULTU: case Op::MULT1: case Op::MULTU1: {
            const bool one = in.op == Op::MULT1 || in.op == Op::MULTU1;
            const bool is_signed = in.op == Op::MULT || in.op == Op::MULT1;
            const std::string product = std::format("{}({}, {})", is_signed ? "mult32" : "multu32", RS(), RT());
            return done(std::format("{{ const LoHi m = {}; {} {} {} }}", product, s.put_lane(kResLo, one, "m.lo"),
                                    s.put_lane(kResHi, one, "m.hi"), rd ? s.put_gpr(rd, "m.lo") : std::string()));
        }
        case Op::MADD: case Op::MADDU: case Op::MADD1: case Op::MADDU1: {
            const bool one = in.op == Op::MADD1 || in.op == Op::MADDU1;
            const bool is_signed = in.op == Op::MADD || in.op == Op::MADD1;
            const std::string call = std::format("{}({}, {}, {}, {})", is_signed ? "madd32" : "maddu32",
                                                 s.lane(kResLo, one), s.lane(kResHi, one), RS(), RT());
            return done(std::format("{{ const LoHi m = {}; {} {} {} }}", call, s.put_lane(kResLo, one, "m.lo"),
                                    s.put_lane(kResHi, one, "m.hi"), rd ? s.put_gpr(rd, "m.lo") : std::string()));
        }
        case Op::DIV: case Op::DIVU: case Op::DIV1: case Op::DIVU1: {
            const bool one = in.op == Op::DIV1 || in.op == Op::DIVU1;
            const bool is_signed = in.op == Op::DIV || in.op == Op::DIV1;
            return done(std::format("{{ const LoHi m = {}({}, {}); {} {} }}", is_signed ? "div32" : "divu32", RS(),
                                    RT(), s.put_lane(kResLo, one, "m.lo"), s.put_lane(kResHi, one, "m.hi")));
        }
        case Op::ADD: return done(s.put_gpr(rd, std::format("add({}, {}, {})", RS(), RT(), P), true));
        case Op::ADDU:
            if (pc == 0x00251014) // Shuffle Time keyframes use a 16.16 clock, stepped at 0x0024dbe8
                return done(s.put_gpr(rd, std::format(
                    "addu({0}, g_frame_fraction ? static_cast<u64>(65536.f * g_frame_fraction) : {1})", RS(), RT())));
            return done(s.put_gpr(rd, std::format("addu({}, {})", RS(), RT())));
        case Op::SUB: return done(s.put_gpr(rd, std::format("sub({}, {}, {})", RS(), RT(), P), true));
        case Op::SUBU: {
            auto result = std::format("subu({}, {})", RS(), RT());
            switch (pc) {
            case 0x00184430: // day panel, 255 * (60 - age)
                result = std::format("g_frame_fraction ? p3fes::system::motion::date_fade(ea({}, 0x28)) : ({})",
                                     s.gpr(16), result);
                break;
            case 0x00185114: case 0x00185188: // calendar and time-of-day fades count down
            case 0x00186270: case 0x001864e8: case 0x0018747c:
                result = std::format("g_frame_fraction ? ({0}) + static_cast<u64>(255.f * (1.f - g_frame_fraction)) : ({0})", result);
                break;
            case 0x0018573c: case 0x00186458: case 0x001865e8: case 0x001867a4: case 0x00186820:
            case 0x0018744c: case 0x003a91c8: case 0x003a924c: case 0x003a9334: // message windows
            case 0x00107794: case 0x00107a10: // full-screen black and white fades
            case 0x0011cffc: // MAIN entry
            case 0x0041ea14: case 0x0041ea84: // save window
            case 0x00122250: case 0x0012232c: case 0x001223b0: case 0x001224a8: case 0x001225d0:
            case 0x00122af4: case 0x00122bf0: case 0x00122d1c: case 0x00122da0: case 0x00122ebc: case 0x00122f28:
            case 0x001243b4: case 0x0012448c: case 0x00124514: case 0x00124730:
            case 0x001247cc: case 0x001248e8: case 0x00124a04:
            case 0x001257a0: case 0x0012586c: case 0x0012596c: case 0x00125ad4:
            case 0x00125fd0: case 0x001262e4: case 0x001264e0:
                result = std::format("g_frame_fraction ? p3fes::system::motion::fade_product({0}, {1}) : {0}",
                                     result, pc == 0x00107794 || pc == 0x00107a10);
                break;
            }
            if (pc == 0x0018b7d8 || pc == 0x0018b7e0 || pc == 0x0018ba68 || pc == 0x0018ba70)
                result = std::format("g_frame_fraction ? p3fes::system::motion::panel_units({0}, {1}) : {0}",
                                     result, pc == 0x0018b7d8 || pc == 0x0018ba68);
            // The character art and MAIN share this 255 * remaining numerator.
            if (pc == 0x0011d704)
                result = std::format("g_frame_fraction ? static_cast<u64>(255.f * camp_remaining) : ({})", result);
            if (pc == 0x003a9324)
                result = std::format("g_frame_fraction ? ({0}) + static_cast<u64>(25.f * (1.f - g_frame_fraction)) : ({0})", result);
            // The cursor keeps age five while waiting for input. Fade only during entry.
            if (pc == 0x003a83b0)
                result = std::format("g_frame_fraction && !peek<u16>(ea({0}, 0x1d6)) "
                                     "? p3fes::system::motion::fade_product({1}, false) : ({1})", s.gpr(4), result);
            return done(s.put_gpr(rd, result));
        }
        case Op::AND: return done(s.put_gpr(rd, std::format("{} & {}", RS(), RT())));
        case Op::OR: return done(s.put_gpr(rd, std::format("{} | {}", RS(), RT())));
        case Op::XOR: return done(s.put_gpr(rd, std::format("{} ^ {}", RS(), RT())));
        case Op::NOR: return done(s.put_gpr(rd, std::format("~({} | {})", RS(), RT())));
        case Op::SLT:
            // At the end of a particle's fade-in the last partial step still
            // belongs to the ramp. The other ramp is first in reverse.
            if (pc == 0x0033ff20 || pc == 0x0033ff60) {
                const bool reverse = pc == 0x0033ff60;
                const auto limit = reverse ? s.gpr(16) : "0ull";
                return done(s.put_gpr(rd, std::format(
                    "static_cast<u64>(static_cast<s64>({0}) < static_cast<s64>({1}) || "
                    "(g_frame_fraction > 0 && g_frame_fraction < 1 && {0} == {1} && {1} != {2} "
                    "&& peek<s32>(ea({3}, 0xe0)) == {4}))", RS(), RT(), limit, s.gpr(29), reverse ? -1 : 1)));
            }
            // A turn reaches its final heading at the end of the last tick. The fractional
            // rotation already ran, so keep the turn active until the complete step.
            if (pc == 0x001e1460)
                return done(s.put_gpr(rd, std::format(
                    "static_cast<u64>((g_frame_fraction > 0 && g_frame_fraction < 1) || static_cast<s64>({}) < static_cast<s64>({}))", RS(), RT())));
            // Keep the last partial tick of a slide or fade on its outgoing curve.
            // A zero-length first segment of an EPL curve must still be skipped.
            if (pc == 0x0026b5e0 || pc == 0x0026b664 || pc == 0x0026bdb8 ||
                pc == 0x0026be3c || pc == 0x00270bd4 || pc == 0x00270c2c ||
                pc == 0x003df844 || pc == 0x003dfa58 || pc == 0x0045b578 ||
                pc == 0x0032a1c4 || pc == 0x0032a25c || pc == 0x0032a2b4 || pc == 0x0032a424 ||
                pc == 0x0032a5cc || pc == 0x0032a664 || pc == 0x0032a6bc)
                return done(s.put_gpr(rd, std::format(
                    "static_cast<u64>(static_cast<s64>({0}) < static_cast<s64>({1}) + "
                    "(g_frame_fraction > 0 && g_frame_fraction < 1 && {1} != 0))",
                    RS(), RT())));
            if (rs == rt && ctx.promoted) return done(s.put_gpr(rd, "0ull"));  // nothing is below itself
            return done(s.put_gpr(
                rd, std::format("static_cast<u64>(static_cast<s64>({}) < static_cast<s64>({}))", RS(), RT())));
        case Op::SLTU:
            if (rs == rt && ctx.promoted) return done(s.put_gpr(rd, "0ull"));
            return done(s.put_gpr(rd, std::format("static_cast<u64>({} < {})", RS(), RT())));
        case Op::DADD: return done(s.put_gpr(rd, std::format("dadd({}, {}, {})", RS(), RT(), P), true));
        case Op::DADDU: return done(s.put_gpr(rd, std::format("{} + {}", RS(), RT())));
        case Op::DSUB: return done(s.put_gpr(rd, std::format("dsub({}, {}, {})", RS(), RT(), P), true));
        case Op::DSUBU: return done(s.put_gpr(rd, std::format("{} - {}", RS(), RT())));
        case Op::TGE: return done(std::format("tge({}, {}, {});", RS(), RT(), P));
        case Op::TGEU: return done(std::format("tgeu({}, {}, {});", RS(), RT(), P));
        case Op::TLT: return done(std::format("tlt({}, {}, {});", RS(), RT(), P));
        case Op::TLTU: return done(std::format("tltu({}, {}, {});", RS(), RT(), P));
        case Op::TEQ: return done(std::format("teq({}, {}, {});", RS(), RT(), P));
        case Op::TNE: return done(std::format("tne({}, {}, {});", RS(), RT(), P));
        case Op::TGEI: return done(std::format("tge({}, {}, {});", RS(), imm64, P));
        case Op::TGEIU: return done(std::format("tgeu({}, {}, {});", RS(), imm64, P));
        case Op::TLTI: return done(std::format("tlt({}, {}, {});", RS(), imm64, P));
        case Op::TLTIU: return done(std::format("tltu({}, {}, {});", RS(), imm64, P));
        case Op::TEQI: return done(std::format("teq({}, {}, {});", RS(), imm64, P));
        case Op::TNEI: return done(std::format("tne({}, {}, {});", RS(), imm64, P));
        case Op::MTSAB: return done(std::format("c.sa = mtsab({}, {});", RS(), in.uimm));
        case Op::MTSAH: return done(std::format("c.sa = mtsah({}, {});", RS(), in.uimm));
        case Op::ADDI: return done(s.put_gpr(rt, std::format("add({}, {}, {})", RS(), imm64, P), true));
        case Op::ADDIU:
            if (rs == 0) return done(s.put_gpr(rt, sign_extended(in.imm)));
            if (pc == 0x003a6ff0 || pc == 0x003a7030 || pc == 0x001dcd80) // message and prompt opacity
                return done(s.put_gpr(rt, std::format(
                    "addu({}, g_frame_fraction ? static_cast<s64>({}.f * g_frame_fraction) : {})", RS(), in.imm, imm64)));
            return done(s.put_gpr(rt, std::format("addu({}, {})", RS(), imm64)));
        case Op::DADDI: return done(s.put_gpr(rt, std::format("dadd({}, {}, {})", RS(), imm64, P), true));
        case Op::DADDIU: return done(s.put_gpr(rt, std::format("{} + {}", RS(), imm64)));
        case Op::SLTI: {
            // Stay in each slide's draw path through the last partial step.
            if (pc == 0x0011cfe0 || pc == 0x001243a4 || pc == 0x00124478 || pc == 0x001247b8 ||
                pc == 0x001248d4 || pc == 0x001249f0 || pc == 0x00125790 ||
                pc == 0x00125850 || pc == 0x00125958 || pc == 0x00125ac0 ||
                pc == 0x00126008 || pc == 0x0041ea34 || pc == 0x0041ea9c || pc == 0x004212d0 ||
                pc == 0x003a7e60 || pc == 0x003a91e8 || pc == 0x003a92e8 || pc == 0x003a9360 ||
                pc == 0x001850cc || pc == 0x001865d8 || pc == 0x0018743c ||
                pc == 0x00276190 || pc == 0x002763f8 || pc == 0x00276454 || pc == 0x002764bc ||
                pc == 0x00276514 || pc == 0x002776c8 || pc == 0x00277724 || pc == 0x00277a44 ||
                pc == 0x00277aa0 || pc == 0x00278200 ||
                pc == 0x0025b854 || pc == 0x0025ba14 || pc == 0x0025ba68)
                return done(s.put_gpr(rt, std::format(
                    "static_cast<u64>(static_cast<s64>({}) < {} + (g_frame_fraction > 0 && g_frame_fraction < 1))",
                    RS(), in.imm)));
            // Press Any Button, the campaign menu and campaign selection share the title idle counter.
            // Count original 30000/1001 Hz updates, rounding up to the first tick at or after 45 seconds.
            // Leave any replacement comparison supplied by a code mod intact.
            constexpr s32 title_idle_ticks = (45 * 30'000 + 1'000) / 1'001;
            const bool title_idle = (pc == 0x00265318 || pc == 0x002653e0 || pc == 0x00265838) &&
                                    rs == 2 && rt == 1 && in.imm == 450;
            return done(s.put_gpr(rt, std::format("static_cast<u64>(static_cast<s64>({}) < {})", RS(),
                                                 title_idle ? title_idle_ticks : in.imm)));
        }
        case Op::SLTIU: return done(s.put_gpr(rt, std::format("static_cast<u64>({} < {})", RS(), imm64)));
        case Op::ANDI: {
            auto result = std::format("{} & {}", RS(), hex64(in.uimm));
            // Maestro can also draw a stepped track. Use its own tween for
            // consecutive poses, retaining authored holds and discrete events.
            if (pc == 0x004b1b94 && in.uimm == 2)
                result = std::format("g_frame_fraction && p3fes::system::motion::adjacent_keys(static_cast<u32>({})) "
                                     "? 2ull : ({})", s.gpr(4), result);
            // The shadow camera hides all five child slots. Its pose still has to update
            // their bone transforms. The separate draw test at 0x00318094 stays untouched.
            if (pc == 0x003178d0)
                result = std::format("g_frame_fraction && p3fes::system::motion::shadow_pose(static_cast<u32>({})) "
                                     "? 1ull : ({})", s.gpr(18), result);
            // Model draw normally skips animation for the shadow camera. On display steps
            // evaluate the pose at its first use, and reuse it when drawing the character.
            if (pc == 0x00317a50)
                result = std::format("g_frame_fraction ? p3fes::system::motion::reuse_pose(static_cast<u32>({}), "
                                     "static_cast<u32>({}), ({}) != 0) : ({})", s.gpr(4), s.gpr(31), result, result);
            // The calendar's highlight folds its 0..40 counter into a 0..20..0 triangle before
            // quantizing to 8-bit alpha. Evaluate the triangle at the partial time, then quantize.
            if (pc == 0x00183a94)
                result = std::format("g_frame_fraction ? pulse_alpha(peek<u32>(ea({}, -0x4cfc)), 20) : ({})",
                                     s.gpr(28), result);
            return done(s.put_gpr(rt, result));
        }
        case Op::ORI: return done(s.put_gpr(rt, std::format("{} | {}", RS(), hex64(in.uimm))));
        case Op::XORI: return done(s.put_gpr(rt, std::format("{} ^ {}", RS(), hex64(in.uimm))));
        case Op::LUI:
            return done(s.put_gpr(rt, hex64(static_cast<u64>(static_cast<s64>(static_cast<s32>(in.uimm << 16))))));

        // ---- memory ----
        case Op::LB: return done(load("lb", false));
        case Op::LBU: return done(load("lbu", false));
        case Op::LH: return done(load("lh", true));
        case Op::LHU: return done(load("lhu", true));
        case Op::LW: return done(load("lw", true));
        case Op::LWU: return done(load("lwu", true));
        case Op::LD: return done(load("ld", true));
        case Op::LWL: return done(lanes("lwl"));
        case Op::LWR: return done(lanes("lwr"));
        case Op::LDL: return done(lanes("ldl"));
        case Op::LDR: return done(lanes("ldr"));
        case Op::LQ:
            return done(memory_access(s, in, pc, mem_ref, false, result.hardware, [&](const std::string& a) {
                return rt ? s.put_whole(rt, std::format("lq({})", a)) : std::format("(void)lq({});", a);
            }));
        case Op::SB: return done(store("sb"));
        case Op::SH: return done(store("sh"));
        case Op::SW: return done(store("sw"));
        case Op::SD: return done(store("sd"));
        case Op::SWL: return done(store("swl"));
        case Op::SWR: return done(store("swr"));
        case Op::SDL: return done(store("sdl"));
        case Op::SDR: return done(store("sdr"));
        case Op::SQ:
            return done(memory_access(s, in, pc, mem_ref, true, result.hardware, [&](const std::string& a) {
                return std::format("sq({}, {}, {});", a, s.whole(rt), P);
            }));
        case Op::LWC1:
            return done(memory_access(s, in, pc, mem_ref, false, result.hardware, [&](const std::string& a) {
                const auto load = std::format("lwc1({}, {})", a, P);
                // Menu models are laid out from pixel positions and sizes before projection (G-WIDE).
                if (pc == 0x0020c398 || pc == 0x0020c488 || pc == 0x0020c568)
                    return put_fpr(rt, std::format("p3fes::system::natives::layout_view_width({}, {})", a, load));
                return put_fpr(rt, load);
            }, [&](const std::string& a) { return put_fpr(rt, std::format("timer_load(c, {}, {})", P, a)); },
               [&](const std::string& a) { return put_fpr(rt, std::format("hw_load32(c, {}, {})", P, a)); }));
        case Op::SWC1:
            return done(memory_access(s, in, pc, mem_ref, true, result.hardware, [&](const std::string& a) {
                // Each orbiting EPL particle and name-entry control writes its final
                // coordinates once, after applying every force or snapping to a target.
                if (pc == 0x0032cc7c || pc == 0x0032cc84 || pc == 0x0032cc8c ||
                    pc == 0x0045b254 || pc == 0x0045b25c || pc == 0x0045b2d4 ||
                    pc == 0x0045b300 || pc == 0x0045b318 || pc == 0x0045b328)
                    return std::format(
                        "if (g_frame_fraction) {{ const float old = peek<float>({0}); "
                        "swc1({0}, as<u32>(old + (as<float>({1}) - old) * g_frame_fraction), {2}); "
                        "}} else swc1({0}, {1}, {2});", a, fpr(rt), P);
                return std::format("swc1({}, {}, {});", a, fpr(rt), P);
            }, [&](const std::string& a) { return std::format("timer_store(c, {}, {}, {});", P, a, fpr(rt)); },
               [&](const std::string& a) { return std::format("hw_store32(c, {}, {}, {});", P, a, fpr(rt)); }));
        case Op::LQC2:
            return done(memory_access(s, in, pc, mem_ref, false, result.hardware, [&](const std::string& a) {
                return rt ? std::format("write_vf({}, lqc2({}, {}));", s.vector_out(kResVf + rt), a, P)
                          : std::format("(void)lqc2({}, {});", a, P);
            }));
        case Op::SQC2:
            return done(memory_access(s, in, pc, mem_ref, true, result.hardware, [&](const std::string& a) {
                return std::format("sqc2({}, read_vf({}), {});", a, s.vector(kResVf + rt), P);
            }));

        // ---- COP0 ----
        case Op::MFC0: return done(s.put_gpr(rt, std::format("sx32(mfc0(c, {}, {}, {}))", rd, P, hex32(in.word)), true));
        case Op::MTC0: return done(std::format("mtc0_write(c, {}, {}, static_cast<u32>({}), {});", P, rd, RT(), hex32(in.word)));
        case Op::EI: return done("ei(c);");
        case Op::DI: return done("di(c);");
        case Op::ERET: return done(std::format("stop_unsupported({}, {}, \"eret\");", P, hex32(in.word)));
        case Op::TLBR: case Op::TLBWI: case Op::TLBWR: case Op::TLBP:
            return done(std::format("stop_unsupported({}, {}, \"{}\");", P, hex32(in.word), op_name(in.op)));
        case Op::MFSA: return done(s.put_gpr(rd, "c.sa"));
        case Op::MTSA: return done(std::format("c.sa = static_cast<u32>({}) & 15;", RS()));

        // ---- COP1 ----
        case Op::MFC1: return done(s.put_gpr(rt, std::format("sx32({})", fpr(fs))));
        case Op::MTC1: return done(put_fpr(fs, std::format("static_cast<u32>({})", RT())));
        case Op::CFC1: return done(s.put_gpr(rt, std::format("sx32(fpu::cfc1({}, {}))", rd, s.scalar(kResFcr))));
        case Op::CTC1:
            return done(rd == 31 ? s.put_scalar(kResFcr, std::format("fpu::ctc1_status(static_cast<u32>({}))", RT()))
                                 : "");
        case Op::ADD_S: return done(put_fpr(fd, fpu_op("add", fpr(fs) + ", " + fpr(ft))));
        case Op::SUB_S: return done(put_fpr(fd, fpu_op("sub", fpr(fs) + ", " + fpr(ft))));
        case Op::MUL_S: return done(put_fpr(fd, fpu_op("mul", fpr(fs) + ", " + fpr(ft))));
        case Op::DIV_S: return done(put_fpr(fd, fpu_op("div", fpr(fs) + ", " + fpr(ft))));
        case Op::SQRT_S: return done(put_fpr(fd, fpu_op("sqrt", fpr(ft))));
        case Op::RSQRT_S: return done(put_fpr(fd, fpu_op("rsqrt", fpr(fs) + ", " + fpr(ft))));
        case Op::ABS_S: return done(put_fpr(fd, fpu_op("abs", fpr(fs))));
        case Op::NEG_S: return done(put_fpr(fd, fpu_op("neg", fpr(fs))));
        case Op::MOV_S: return done(put_fpr(fd, fpr(fs)));
        case Op::MAX_S: return done(put_fpr(fd, fpu_op("max", fpr(fs) + ", " + fpr(ft))));
        case Op::MIN_S: return done(put_fpr(fd, fpu_op("min", fpr(fs) + ", " + fpr(ft))));
        case Op::ADDA_S: return done(s.put_scalar(kResFpuAcc, acc_op("add", true, fpr(fs) + ", " + fpr(ft))));
        case Op::SUBA_S: return done(s.put_scalar(kResFpuAcc, acc_op("sub", true, fpr(fs) + ", " + fpr(ft))));
        case Op::MULA_S: return done(s.put_scalar(kResFpuAcc, acc_op("mul", true, fpr(fs) + ", " + fpr(ft))));
        case Op::MADD_S:
            return done(put_fpr(fd, acc_op("madd", false, s.scalar(kResFpuAcc) + ", " + fpr(fs) + ", " + fpr(ft))));
        case Op::MSUB_S:
            return done(put_fpr(fd, acc_op("msub", false, s.scalar(kResFpuAcc) + ", " + fpr(fs) + ", " + fpr(ft))));
        case Op::MADDA_S:
            return done(
                s.put_scalar(kResFpuAcc, acc_op("madd", true, s.scalar(kResFpuAcc) + ", " + fpr(fs) + ", " + fpr(ft))));
        case Op::MSUBA_S:
            return done(
                s.put_scalar(kResFpuAcc, acc_op("msub", true, s.scalar(kResFpuAcc) + ", " + fpr(fs) + ", " + fpr(ft))));
        case Op::CVT_W_S: return done(put_fpr(fd, std::format("fpu::cvt_w_s({})", fpr(fs))));
        case Op::CVT_S_W: return done(put_fpr(fd, std::format("fpu::cvt_s_w({})", fpr(fs))));
        case Op::C_F_S:
            return done(s.put_scalar(kResFcr, std::format("fpu::with_condition({}, false)", s.scalar(kResFcr))));
        case Op::C_EQ_S:
            return done(s.put_scalar(kResFcr, std::format("fpu::with_condition({}, fpu::c_eq_s({}, {}))",
                                                          s.scalar(kResFcr), fpr(fs), fpr(ft))));
        case Op::C_LT_S:
            return done(s.put_scalar(kResFcr, std::format("fpu::with_condition({}, fpu::c_lt_s({}, {}))",
                                                          s.scalar(kResFcr), fpr(fs), fpr(ft))));
        case Op::C_LE_S:
            return done(s.put_scalar(kResFcr, std::format("fpu::with_condition({}, fpu::c_le_s({}, {}))",
                                                          s.scalar(kResFcr), fpr(fs), fpr(ft))));

        // ---- COP2 transfers ----
        case Op::QMFC2: return done(s.put_whole(rt, std::format("read_vf({})", s.vector(kResVf + rd))));
        case Op::QMTC2:
            return done(rd ? std::format("write_vf({}, {});", s.vector_out(kResVf + rd), s.whole(rt)) : "");
        case Op::CFC2:
            // VI0-VI15, the flags, R and CMSAR0 stay in the context; I and Q are promoted.
            if (ctx.promoted && rd == 21) return done(s.put_gpr(rt, std::format("sx32({})", s.scalar(kResVuI)), true));
            if (ctx.promoted && rd == 22) return done(s.put_gpr(rt, std::format("sx32({})", s.scalar(kResVuQ)), true));
            return done(s.put_gpr(rt, std::format("sx32(vu0::cfc2(c, {}, {}))", rd, P), true));
        case Op::CTC2:
            if (ctx.promoted && rd == 21) return done(s.put_scalar(kResVuI, std::format("static_cast<u32>({})", RT())));
            if (ctx.promoted && rd == 22) return done(s.put_scalar(kResVuQ, std::format("static_cast<u32>({})", RT())));
            return done(std::format("vu0::ctc2(c, {}, static_cast<u32>({}), {});", rd, RT(), P));
        case Op::VCALLMS: case Op::VCALLMSR: case Op::VILWR: case Op::VISWR: case Op::VLQI: case Op::VSQI:
        case Op::VLQD: case Op::VSQD: case Op::VRNEXT: case Op::VRGET: case Op::VRINIT: case Op::VRXOR:
            return done(std::format("stop_unsupported({}, {}, \"{}\");", P, hex32(in.word), mnemonic(in)));
        default: break;
    }
    if (op_class(in.op) == Class::Vu0Macro) {
        if (auto text = emit_vu(s, in, pc)) return done(std::move(*text));
        return std::nullopt;
    }
    if (op_class(in.op) == Class::Mmi || in.op == Op::PLZCW) {
        if (auto text = emit_mmi(s, in)) return done(std::move(*text));
        return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace p3fes::ee
