#include "recompiler/ee_analysis.h"

#include <set>

namespace p3fes::ee {

namespace {

constexpr u32 kJrRa = 0x03e00008;
constexpr u8 kGp = 28, kRa = 31;

// The general-purpose register an instruction writes, or -1. Over-approximates: a constant is dropped
// whenever its register may change.
int gpr_written(const Insn& in) {
    switch (in.op) {
        case Op::ADDI: case Op::ADDIU: case Op::SLTI: case Op::SLTIU: case Op::ANDI: case Op::ORI: case Op::XORI:
        case Op::LUI: case Op::DADDI: case Op::DADDIU: case Op::LB: case Op::LBU: case Op::LH: case Op::LHU:
        case Op::LW: case Op::LWU: case Op::LWL: case Op::LWR: case Op::LD: case Op::LDL: case Op::LDR: case Op::LQ:
        case Op::MFC0: case Op::MFC1: case Op::CFC1: case Op::QMFC2: case Op::CFC2:
            return in.rt;
        case Op::JAL: case Op::BLTZAL: case Op::BGEZAL: case Op::BLTZALL: case Op::BGEZALL: return kRa;
        case Op::JALR: return in.rd;
        default: break;
    }
    switch (op_class(in.op)) {
        case Class::Integer: case Class::MulDiv: case Class::Mmi: return in.rd;
        default: return -1;
    }
}

struct Tracker {
    std::array<std::optional<u32>, 32> value;
    void clear() { value.fill(std::nullopt); }
};

}  // namespace

std::string_view seed_name(Seed s) {
    switch (s) {
        case Seed::Entry: return "entry";
        case Seed::Call: return "call";
        case Seed::TailJump: return "tail_jump";
        case Seed::CodePointer: return "code_pointer";
        case Seed::DataPointer: return "data_pointer";
    }
    return "?";
}

Analysis::Analysis(const EeImage& image) : image_(image), code_(image.image().size() / 4, 0) {
    add_seed(image_.entry(), Seed::Entry);
    // Explore everything the seeds reach, then look for function starts held in code and data, until no
    // new function appears.
    for (int round = 0; round < 64; ++round) {
        while (!pending_.empty()) {
            const u32 start = pending_.back();
            pending_.pop_back();
            explore(start);
        }
        const size_t before = seeds_.size();
        scan_pointers();
        if (seeds_.size() == before && pending_.empty()) break;
    }
    build_functions();
}

bool Analysis::is_code(u32 va) const {
    return image_.contains(va, 4) && (va & 3) == 0 && code_[(va - image_.base()) / 4] != 0;
}

void Analysis::add_seed(u32 va, Seed seed) {
    if (!image_.contains(va, 4) || (va & 3)) return;
    const auto [it, inserted] = seeds_.emplace(va, seed);
    if (inserted) pending_.push_back(va);
}

bool Analysis::plausible_function_start(u32 va) const {
    if (!image_.contains(va, 4) || (va & 3) || is_code(va)) return false;
    // What precedes a function: the end of another (jr ra or j and its delay slot), possibly zero padding.
    u32 p = va;
    for (int pad = 0; pad < 8 && p >= image_.base() + 4 && image_.word(p - 4) == 0 && !is_code(p - 4); ++pad) p -= 4;
    if (p >= image_.base() + 8) {
        const u32 before = image_.word(p - 8);
        const Insn b = decode(before);
        const bool ends = before == kJrRa || b.op == Op::J || (b.op == Op::JR) || b.op == Op::ERET;
        if (!ends) return false;
    }
    // What follows: valid instructions up to a return.
    for (u32 a = va, n = 0; n < 4096 && image_.contains(a, 4); a += 4, ++n) {
        const u32 w = image_.word(a);
        const Insn in = decode(w);
        if (in.op == Op::Invalid) return false;
        if (w == kJrRa) return true;
    }
    return false;
}

void Analysis::explore(u32 fn_start) {
    std::vector<u32> blocks{fn_start};
    Tracker t;
    while (!blocks.empty()) {
        u32 pc = blocks.back();
        blocks.pop_back();
        t.clear();
        while (true) {
            if (!image_.contains(pc, 4)) {
                bad_targets_.emplace_back(pc, pc);
                break;
            }
            const size_t index = (pc - image_.base()) / 4;
            if (code_[index]) break;
            code_[index] = 1;
            const Insn in = decode(image_.word(pc));
            if (in.op == Op::Invalid) {
                undecodable_.push_back({pc, in.word});
                break;
            }

            // Constants and the addresses they build.
            const auto note_access = [&](RefKind kind) {
                if (t.value[in.rs]) {
                    constants_.push_back({pc, *t.value[in.rs] + static_cast<u32>(in.imm), kind,
                                          static_cast<u8>(access_size(in.op))});
                }
            };
            const Class cls = op_class(in.op);
            if (cls == Class::Load) note_access(RefKind::Load);
            if (cls == Class::Store) note_access(RefKind::Store);
            std::optional<u32> produced;
            if (in.op == Op::LUI) {
                produced = in.uimm << 16;
            } else if ((in.op == Op::ADDIU || in.op == Op::DADDIU) && in.rs == kGp && image_.gp()) {
                produced = image_.gp() + static_cast<u32>(in.imm);
                constants_.push_back({pc, *produced, RefKind::Address, 0});
            } else if ((in.op == Op::ADDIU || in.op == Op::DADDIU) && t.value[in.rs]) {
                produced = *t.value[in.rs] + static_cast<u32>(in.imm);
                constants_.push_back({pc, *produced, RefKind::Address, 0});
            } else if (in.op == Op::ORI && t.value[in.rs]) {
                produced = *t.value[in.rs] | in.uimm;
                constants_.push_back({pc, *produced, RefKind::Address, 0});
            } else if (in.op == Op::ADDIU && in.rs == 0) {
                produced = static_cast<u32>(in.imm);
            }
            if (in.op == Op::SYSCALL) {
                syscalls_.push_back({pc, t.value[3] ? static_cast<s32>(*t.value[3]) : 0, t.value[3].has_value()});
            }
            if (const int w = gpr_written(in); w > 0) t.value[w] = produced;

            if (!has_delay_slot(in.op)) {
                if (in.op == Op::ERET || in.op == Op::BREAK) break;
                pc += 4;
                continue;
            }

            // Branches and jumps: the delay slot runs first (for branch-likely only when taken).
            const u32 slot = pc + 4;
            if (image_.contains(slot, 4) && !code_[(slot - image_.base()) / 4]) {
                const Insn ds = decode(image_.word(slot));
                code_[(slot - image_.base()) / 4] = 1;
                if (ds.op == Op::Invalid) undecodable_.push_back({slot, ds.word});
                if (has_delay_slot(ds.op)) undecodable_.push_back({slot, ds.word});  // a jump in a delay slot
                if (op_class(ds.op) == Class::Load) {
                    if (t.value[ds.rs])
                        constants_.push_back({slot, *t.value[ds.rs] + static_cast<u32>(ds.imm), RefKind::Load,
                                              static_cast<u8>(access_size(ds.op))});
                } else if (op_class(ds.op) == Class::Store) {
                    if (t.value[ds.rs])
                        constants_.push_back({slot, *t.value[ds.rs] + static_cast<u32>(ds.imm), RefKind::Store,
                                              static_cast<u8>(access_size(ds.op))});
                } else if ((ds.op == Op::ADDIU || ds.op == Op::DADDIU) && t.value[ds.rs]) {
                    constants_.push_back({slot, *t.value[ds.rs] + static_cast<u32>(ds.imm), RefKind::Address, 0});
                } else if (ds.op == Op::ORI && t.value[ds.rs]) {
                    constants_.push_back({slot, *t.value[ds.rs] | ds.uimm, RefKind::Address, 0});
                } else if ((ds.op == Op::ADDIU || ds.op == Op::DADDIU) && ds.rs == kGp && image_.gp()) {
                    constants_.push_back({slot, image_.gp() + static_cast<u32>(ds.imm), RefKind::Address, 0});
                }
            }
            const u32 next = pc + 8;
            switch (in.op) {
                case Op::JAL: {
                    const u32 target = jump_target(in, pc);
                    call_edges_.emplace_back(pc, target);
                    if (image_.contains(target, 4)) add_seed(target, Seed::Call);
                    else bad_targets_.emplace_back(pc, target);
                    blocks.push_back(next);
                    break;
                }
                case Op::J: {
                    const u32 target = jump_target(in, pc);
                    if (!image_.contains(target, 4)) {
                        bad_targets_.emplace_back(pc, target);
                    } else if (seeds_.contains(target) || target < fn_start ||
                               (target > pc ? target - pc : pc - target) > 0x8000) {
                        jump_edges_.emplace_back(pc, target);
                        add_seed(target, Seed::TailJump);
                    } else {
                        blocks.push_back(target);
                    }
                    break;
                }
                case Op::JALR:
                    indirect_calls_.push_back(pc);
                    blocks.push_back(next);
                    break;
                case Op::JR:
                    if (in.rs != kRa) {
                        std::vector<u32> successors;
                        resolve_jump(pc, in, fn_start, successors);
                        for (const u32 s : successors) blocks.push_back(s);
                    }
                    break;
                default: {  // conditional branches
                    const u32 target = branch_target(in, pc);
                    if (is_link(in.op)) {
                        call_edges_.emplace_back(pc, target);
                        add_seed(target, Seed::Call);
                    } else if (image_.contains(target, 4)) {
                        blocks.push_back(target);
                    } else {
                        bad_targets_.emplace_back(pc, target);
                    }
                    // "b" (beq zero, zero) never falls through.
                    const bool always = (in.op == Op::BEQ || in.op == Op::BEQL) && in.rs == 0 && in.rt == 0;
                    if (!always) blocks.push_back(next);
                    break;
                }
            }
            break;
        }
    }
}

void Analysis::resolve_jump(u32 jr_pc, const Insn& jr, u32 fn_start, std::vector<u32>& successors) {
    // CodeWarrior's switch: sltiu c, i, N; beq c, zero, default; sll t, i, 2; lui b, hi; addu b, b, t;
    // lw x, lo(b); jr x. Walk back from the jr through straight-line code to find each piece.
    const u32 lowest = std::max(fn_start, jr_pc >= 0x1000 ? jr_pc - 0x1000 : 0u);
    const auto find_def = [&](u32 from, int reg, Insn& out) -> u32 {
        for (u32 a = from; a >= lowest && a >= image_.base(); a -= 4) {
            const Insn in = decode(image_.word(a));
            if (gpr_written(in) == reg) {
                out = in;
                return a;
            }
        }
        return 0;
    };
    Insn load;
    const u32 load_pc = find_def(jr_pc - 4, jr.rs, load);
    if (!load_pc || load.op != Op::LW) {
        unresolved_.push_back({jr_pc, std::format("jr {}: no table load found", gpr_name(jr.rs))});
        return;
    }
    Insn sum;
    const u32 sum_pc = find_def(load_pc - 4, load.rs, sum);
    // lui b, hi; lw x, lo(b); jr x: a tail call through a pointer variable. lw x, off(p); jr x with p not an
    // indexed table: a tail call through a pointer held in a structure. Both resolve at run time, through the
    // table of verified targets, like JALR.
    if (sum_pc && sum.op == Op::LUI) {
        pointer_jumps_.push_back({jr_pc, (sum.uimm << 16) + static_cast<u32>(load.imm), {}});
        return;
    }
    if (!sum_pc || (sum.op != Op::ADDU && sum.op != Op::DADDU)) {
        pointer_jumps_.push_back({jr_pc, 0, std::format("{}({})", load.imm, gpr_name(load.rs))});
        return;
    }
    std::optional<u32> base;
    int index_reg = -1;
    if (sum_pc && (sum.op == Op::ADDU || sum.op == Op::DADDU)) {
        for (const auto [a, b] : {std::pair{sum.rs, sum.rt}, std::pair{sum.rt, sum.rs}}) {
            Insn d;
            const u32 dpc = find_def(sum_pc - 4, a, d);
            if (!dpc) continue;
            u32 value = 0;
            if (d.op == Op::LUI) {
                value = d.uimm << 16;
            } else if (d.op == Op::ADDIU) {
                Insn hi;
                if (!find_def(dpc - 4, d.rs, hi) || hi.op != Op::LUI) continue;
                value = (hi.uimm << 16) + static_cast<u32>(d.imm);
            } else {
                continue;
            }
            base = value + static_cast<u32>(load.imm);
            Insn shift;
            if (find_def(sum_pc - 4, b, shift) && shift.op == Op::SLL && shift.sa == 2) index_reg = shift.rt;
            break;
        }
    }
    if (!base) {
        // An index scaled by four marks a table; without one the sum is a structure address.
        bool scaled = false;
        for (const u8 r : {sum.rs, sum.rt}) {
            Insn d;
            if (find_def(sum_pc - 4, r, d) && d.op == Op::SLL && d.sa == 2) scaled = true;
        }
        if (!scaled) {
            pointer_jumps_.push_back(
                {jr_pc, 0, std::format("{}({}+{})", load.imm, gpr_name(sum.rs), gpr_name(sum.rt))});
            return;
        }
        unresolved_.push_back({jr_pc, std::format("jr {}: table base not found", gpr_name(jr.rs))});
        return;
    }
    JumpTable table;
    table.jr_pc = jr_pc;
    table.table = *base;
    u32 count = 0;
    if (index_reg >= 0) {
        for (u32 a = jr_pc - 4; a >= lowest && a >= image_.base(); a -= 4) {
            const Insn in = decode(image_.word(a));
            if (in.op == Op::SLTIU && in.rs == index_reg) {
                count = in.uimm;
                table.bounded = true;
                break;
            }
        }
    }
    const u32 limit = table.bounded ? count : 1024;
    for (u32 i = 0; i < limit; ++i) {
        const u32 entry = *base + i * 4;
        if (!image_.contains(entry, 4)) break;
        const u32 target = image_.word(entry);
        const bool plausible = (target & 3) == 0 && image_.contains(target, 4) && target >= fn_start &&
                               target - fn_start < 0x40000 && decode(image_.word(target)).op != Op::Invalid;
        if (!plausible) {
            if (table.bounded) {
                unresolved_.push_back({jr_pc, std::format("table 0x{:08x} entry {} is 0x{:08x}", *base, i, target)});
                return;
            }
            break;
        }
        table.targets.push_back(target);
    }
    if (table.targets.empty()) {
        unresolved_.push_back({jr_pc, std::format("table 0x{:08x} has no code entries", *base)});
        return;
    }
    successors = table.targets;
    jump_tables_.push_back(std::move(table));
}

void Analysis::scan_pointers() {
    // Function starts are where code is; take the code range reached so far.
    u32 lo = ~0u, hi = 0;
    for (size_t i = 0; i < code_.size(); ++i)
        if (code_[i]) {
            const u32 va = image_.base() + static_cast<u32>(i * 4);
            lo = std::min(lo, va);
            hi = std::max(hi, va + 4);
        }
    if (lo >= hi) return;
    // Addresses built in code.
    for (const ConstantRef& c : constants_)
        if (c.kind == RefKind::Address && c.value >= lo && c.value < hi && !seeds_.contains(c.value) &&
            plausible_function_start(c.value))
            add_seed(c.value, Seed::CodePointer);
    // Words in data.
    data_pointers_.clear();
    const auto img = image_.image();
    for (size_t i = 0; i < code_.size(); ++i) {
        if (code_[i]) continue;
        const u32 value = load<u32>(img, i * 4);
        if (value < lo || value >= hi || (value & 3)) continue;
        const u32 word_va = image_.base() + static_cast<u32>(i * 4);
        if (seeds_.contains(value)) {
            data_pointers_.emplace_back(word_va, value);
        } else if (plausible_function_start(value)) {
            add_seed(value, Seed::DataPointer);
            data_pointers_.emplace_back(word_va, value);
        }
    }
}

void Analysis::build_functions() {
    code_words_ = 0;
    code_start_ = ~0u;
    code_end_ = 0;
    for (size_t i = 0; i < code_.size(); ++i)
        if (code_[i]) {
            ++code_words_;
            const u32 va = image_.base() + static_cast<u32>(i * 4);
            code_start_ = std::min(code_start_, va);
            code_end_ = std::max(code_end_, va + 4);
        }
    std::vector<u32> starts;
    for (const auto& [va, seed] : seeds_)
        if (is_code(va)) starts.push_back(va);
    for (size_t k = 0; k < starts.size(); ++k) {
        Function f;
        f.start = starts[k];
        f.seed = seeds_.at(f.start);
        const u32 limit = k + 1 < starts.size() ? starts[k + 1] : code_end_;
        u32 last = f.start;
        for (u32 a = f.start; a < limit; a += 4)
            if (is_code(a)) {
                ++f.instructions;
                last = a;
            }
        f.end = k + 1 < starts.size() && last + 4 >= limit ? limit : last + 4;
        functions_.emplace(f.start, std::move(f));
    }
    for (const auto& [pc, target] : call_edges_)
        if (Function* f = const_cast<Function*>(function_containing(pc)); f && functions_.contains(target))
            f->callees.push_back(target);
    for (auto& [va, f] : functions_) {
        std::ranges::sort(f.callees);
        f.callees.erase(std::unique(f.callees.begin(), f.callees.end()), f.callees.end());
    }
    // Reachability from the entry point: calls, tail jumps and code pointers built in reached functions.
    std::map<u32, std::vector<u32>> edges;
    for (const auto& [pc, target] : call_edges_)
        if (const Function* f = function_containing(pc)) edges[f->start].push_back(target);
    for (const auto& [pc, target] : jump_edges_)
        if (const Function* f = function_containing(pc)) edges[f->start].push_back(target);
    for (const ConstantRef& c : constants_)
        if (c.kind == RefKind::Address && functions_.contains(c.value))
            if (const Function* f = function_containing(c.pc)) edges[f->start].push_back(c.value);
    std::vector<u32> work{image_.entry()};
    std::set<u32> seen{image_.entry()};
    while (!work.empty()) {
        const u32 f = work.back();
        work.pop_back();
        if (auto it = functions_.find(f); it != functions_.end()) it->second.from_entry = true;
        for (const u32 g : edges[f])
            if (seen.insert(g).second) work.push_back(g);
    }
    std::ranges::sort(constants_, [](const ConstantRef& a, const ConstantRef& b) { return a.pc < b.pc; });
    std::ranges::sort(undecodable_, [](const Undecodable& a, const Undecodable& b) { return a.pc < b.pc; });
    std::ranges::sort(unresolved_, [](const UnresolvedJump& a, const UnresolvedJump& b) { return a.pc < b.pc; });
    std::ranges::sort(jump_tables_, [](const JumpTable& a, const JumpTable& b) { return a.jr_pc < b.jr_pc; });
    std::ranges::sort(indirect_calls_);
    std::ranges::sort(syscalls_, [](const SyscallSite& a, const SyscallSite& b) { return a.pc < b.pc; });
    std::ranges::sort(bad_targets_);
    std::ranges::sort(pointer_jumps_, [](const PointerJump& a, const PointerJump& b) { return a.pc < b.pc; });
    std::ranges::sort(data_pointers_);
}

const Function* Analysis::function_containing(u32 va) const {
    auto it = functions_.upper_bound(va);
    if (it == functions_.begin()) return nullptr;
    --it;
    return va < it->second.end ? &it->second : nullptr;
}

}  // namespace p3fes::ee
