#include "recompiler/ee_analysis.h"

#include <cstdio>
#include <cstdlib>
#include <set>
#include <unordered_set>

#include "cpu/layout.h"
#include "recompiler/ps2_tables.h"

namespace p3fes::ee {

namespace {

constexpr u32 kJrRa = 0x03e00008;
constexpr u8 kGp = 28, kRa = 31;
constexpr u8 kSlot = 1, kWalked = 2, kBlockEntry = 4;

// Follow the SLTIU result to the branch which sends out-of-range indices away from the JR.
u32 switch_bound(const EeImage& image, u32 lowest, u32 jr, u32 shift, unsigned index) {
    for (s64 cursor = s64{jr} - 4; cursor >= lowest; cursor -= 4) {
        const u32 test_pc = static_cast<u32>(cursor);
        const Insn test = decode(image.word(test_pc));
        if (test.op != Op::SLTIU || test.rs != index || !test.rt || test.imm <= 0) continue;
        for (u32 pc = test_pc + 4; pc < jr; pc += 4) {
            const Insn guard = decode(image.word(pc));
            if (!has_delay_slot(guard.op)) {
                if (gpr_dest(guard) == test.rt || guard.op == Op::SYSCALL) return 0;
                continue;
            }
            if ((guard.op != Op::BEQ && guard.op != Op::BEQL) ||
                !((guard.rs == test.rt && guard.rt == 0) || (guard.rt == test.rt && guard.rs == 0))) return 0;
            const u32 target = branch_target(guard, pc);
            if (target > test_pc && target <= jr + 4) return 0;
            for (u32 q = pc + 8; q < jr; q += 4)
                if (has_delay_slot(decode(image.word(q)).op)) return 0;
            // The tested index and the scaled index must be the same value. The likely branch's
            // slot runs only on the default path (the game's switch at 0x00532340 does this).
            for (u32 q = std::min(test_pc, shift); q < std::max(test_pc, shift); q += 4) {
                if (is_likely(guard.op) && q == pc + 4) continue;
                const Insn between = decode(image.word(q));
                if (gpr_dest(between) == static_cast<int>(index) || is_link(between.op) || between.op == Op::SYSCALL)
                    return 0;
            }
            return test.uimm;
        }
        break;
    }
    return 0;
}

using Regs = std::array<std::optional<u32>, 32>;

Regs meet(const Regs& a, const Regs& b) {
    Regs r;
    for (size_t i = 0; i < 32; ++i) r[i] = a[i] == b[i] ? a[i] : std::nullopt;
    return r;
}

bool call_preserves(unsigned i) {
    return (i >= 16 && i <= 23) || i == 28 || i == 29 || i == 30;
}

Regs clobber_call(Regs r) {
    for (unsigned i = 1; i < 32; ++i)
        if (!call_preserves(i)) r[i] = std::nullopt;
    return r;
}

void apply_constant(const EeImage& image, const Insn& in, Regs& r) {
    if (in.op == Op::SYSCALL) {
        r.fill(std::nullopt);
        return;
    }
    std::optional<u32> produced;
    if (in.op == Op::LUI) produced = in.uimm << 16;
    else if ((in.op == Op::ADDIU || in.op == Op::DADDIU) && in.rs == kGp && image.gp())
        produced = image.gp() + static_cast<u32>(in.imm);
    else if ((in.op == Op::ADDIU || in.op == Op::DADDIU) && r[in.rs])
        produced = *r[in.rs] + static_cast<u32>(in.imm);
    else if (in.op == Op::ORI && r[in.rs]) produced = *r[in.rs] | in.uimm;
    else if (in.op == Op::ADDIU && in.rs == 0) produced = static_cast<u32>(in.imm);
    else if ((in.op == Op::OR || in.op == Op::ADDU || in.op == Op::DADDU) && in.rt == 0)
        produced = in.rs == 0 ? std::optional<u32>(0) : r[in.rs];
    else if ((in.op == Op::OR || in.op == Op::ADDU || in.op == Op::DADDU) && in.rs == 0) produced = r[in.rt];
    if (const int w = gpr_dest(in); w > 0) r[w] = produced;
}

// Propagate constants over reachable edges, including the delay slot and each verified switch case.
template<class State, class Reachable, class Apply, class Meet, class Clobber>
std::vector<std::optional<State>> flow_inputs(const EeImage& image, u32 start, u32 end,
                                              const std::vector<JumpTable>& tables, Reachable reachable,
                                              Apply apply, Meet merge, Clobber clobber) {
    const u32 words = (end - start) / 4;
    std::vector<std::optional<State>> in(words);
    std::vector<u32> work;
    const auto flow = [&](u32 pc, const State& r) {
        if (pc < start || (pc - start) / 4 >= words || !reachable(pc)) return;
        const u32 i = (pc - start) / 4;
        if (!in[i]) {
            in[i] = r;
            work.push_back(i);
        } else if (const State m = merge(*in[i], r); m != *in[i]) {
            in[i] = m;
            work.push_back(i);
        }
    };
    flow(start, State{});
    while (!work.empty()) {
        const u32 i = work.back();
        work.pop_back();
        const u32 pc = start + i * 4;
        State r = *in[i];
        const Insn insn = decode(image.word(pc));
        apply(pc, insn, r);
        if (!has_delay_slot(insn.op)) {
            if (insn.op != Op::ERET && insn.op != Op::BREAK) flow(pc + 4, r);
            continue;
        }
        const u32 slot = pc + 4;
        if (!image.contains(slot, 4)) continue;
        const Insn ds = decode(image.word(slot));
        State after = r;
        apply(slot, ds, after);
        switch (insn.op) {
            case Op::J: flow(jump_target(insn, pc), after); break;
            case Op::JAL: flow(pc + 8, clobber(after)); break;
            case Op::JALR: if (insn.rd != 0) flow(pc + 8, clobber(after)); break;
            case Op::JR:
                if (insn.rs != kRa)
                    for (const JumpTable& table : tables)
                        if (table.jr_pc == pc)
                            for (const u32 target : table.targets) flow(target, after);
                break;
            default:
                if (is_link(insn.op)) {
                    flow(pc + 8, merge(clobber(after), is_likely(insn.op) ? r : after));
                } else if (is_conditional_branch(insn.op)) {
                    flow(branch_target(insn, pc), after);
                    if (!((insn.op == Op::BEQ || insn.op == Op::BEQL) && insn.rs == insn.rt))
                        flow(pc + 8, is_likely(insn.op) ? r : after);
                }
                break;
        }
    }
    return in;
}

template<class Reachable>
auto constant_inputs(const EeImage& image, u32 start, u32 end, const std::vector<JumpTable>& tables, Reachable reached) {
    return flow_inputs<Regs>(image, start, end, tables, reached,
        [&](u32, const Insn& in, Regs& r) { apply_constant(image, in, r); }, meet, clobber_call);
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

Analysis::Analysis(const EeImage& image, bool index_image_pointers, std::span<const u32> callbacks,
                   const std::set<u32>& original_entries)
    : image_(image), code_(image.image().size() / 4, 0) {
    if ((image_.entry() & 3) || !image_.contains(image_.entry(), 4)) fail("invalid EE entry point 0x{:08x}", image_.entry());
    add_seed(image_.entry(), Seed::Entry);
    for (u32 va : callbacks) add_seed(va, Seed::CodePointer);
    // Explore everything the seeds reach, then look for function starts held in code and data, until no
    // new function appears.
    for (;;) {
        while (!pending_.empty()) {
            // The lowest address first: a function is explored before the labels inside it that a table of code
            // pointers also names.
            const auto lowest = std::ranges::min_element(pending_);
            const u32 start = *lowest;
            pending_.erase(lowest);
            if (seeds_.contains(start)) explore(start, start);
        }
        const size_t before = seeds_.size();
        scan_pointers();
        if (seeds_.size() != before || !pending_.empty()) continue;
        // A nested dispatch can be reached first as a tentative callback, before its outer
        // switch is known. Reconsider indirect jumps with the complete set of incoming edges.
        const size_t tables_before = jump_tables_.size();
        std::vector<u32> retry;
        for (const auto& site : pointer_jumps_) retry.push_back(site.pc);
        for (const auto& site : unresolved_) retry.push_back(site.pc);
        pointer_jumps_.clear();
        unresolved_.clear();
        for (const u32 pc : retry) {
            const auto next = seeds_.upper_bound(pc);
            const u32 start = next == seeds_.begin() ? pc : std::prev(next)->first;
            std::vector<u32> targets;
            resolve_jump(pc, decode(image_.word(pc)), start, targets);
            for (const u32 target : targets) explore(start, target);
        }
        if (jump_tables_.size() == tables_before && pending_.empty() && !scan_flow_addresses()) break;
    }
    build_functions(index_image_pointers, original_entries);
    find_flow_refs();
}

bool Analysis::is_code(u32 va) const {
    return image_.contains(va, 4) && (va & 3) == 0 && code_[(va - image_.base()) / 4] != 0;
}

bool Analysis::is_block_entry(u32 va) const {
    return is_code(va) && (code_[(va - image_.base()) / 4] & kBlockEntry);
}

void Analysis::add_seed(u32 va, Seed seed) {
    if (!image_.contains(va, 4) || (va & 3)) return;
    const auto [it, inserted] = seeds_.emplace(va, seed);
    if (inserted) pending_.push_back(va);
    else if (seed == Seed::Call && (it->second == Seed::DataPointer || it->second == Seed::CodePointer)) {
        table_seeds_.erase(va);
        it->second = seed;
    }
}

bool Analysis::plausible_function_start(u32 va, bool after_branch, bool slot_before) const {
    if (!image_.contains(va, 4) || (va & 3) || is_code(va)) return false;
    // What precedes a function: the end of another (jr ra or j and its delay slot), possibly zero padding. The
    // delay slot is a zero word (a nop) in nearly every function, so for an address built in code (`after_branch`)
    // a zero word before `va` is tried both as padding and as the slot: a function that follows one the analysis
    // never reached has its predecessor's slot as data (the timer 0 handler at 0x00196fe0 was missed that way,
    // step 3). Not for words in data: that rule takes float tables and other data for code (it doubled the code).
    const auto follows_a_function_end = [&](u32 q) {
        if (q < image_.base() + 8) return true;
        const u32 before = image_.word(q - 8);
        const Insn b = decode(before);
        bool ends = before == kJrRa || b.op == Op::J || (b.op == Op::JR) || b.op == Op::ERET;
        // A function can also end in an unconditional branch (`b`, BEQ zero, zero, or BGEZ zero) and its delay slot:
        // the libc function before 0x00523cc0 does, and the address the code builds for that one was missed (step 3).
        // Only for an address built in code: the same rule applied to words in data takes the case labels of a
        // switch for functions (258 of them), because the case before each ends in a branch.
        if (after_branch) ends = ends || (b.op == Op::BEQ && b.rs == 0 && b.rt == 0) || (b.op == Op::BGEZ && b.rs == 0);
        return ends;
    };
    bool follows = false;
    u32 p = va;
    for (u32 pad = 0;; ++pad, p -= 4) {
        if ((after_branch || slot_before) && follows_a_function_end(p)) {
            follows = true;
            break;
        }
        if (pad >= 8 || p < image_.base() + 4 || image_.word(p - 4) != 0 || is_code(p - 4)) break;
    }
    if (!follows && !follows_a_function_end(p)) return false;
    // What follows: valid instructions up to a return.
    for (u32 a = va, n = 0; n < 32768 && image_.contains(a, 4); a += 4, ++n) { // 0x001c8620 is 1,500 instructions before its first return
        const u32 w = image_.word(a);
        const Insn in = decode(w);
        if (in.op == Op::Invalid) return false;
        if (w == kJrRa) return true;
    }
    return false;
}

void Analysis::explore(u32 fn_start, u32 entry) {
    std::vector<u32> blocks{entry};
    Tracker t;
    while (!blocks.empty()) {
        u32 pc = blocks.back();
        blocks.pop_back();
        if (image_.contains(pc, 4)) code_[(pc - image_.base()) / 4] |= kBlockEntry;
        t.clear();
        while (true) {
            if (!image_.contains(pc, 4)) {
                bad_targets_.emplace_back(pc, pc);
                break;
            }
            const size_t index = (pc - image_.base()) / 4;
            // An inferred table entry reached by another function's ordinary flow is an internal label.
            if (pc != fn_start && table_seeds_.erase(pc)) seeds_.erase(pc);
            if (code_[index] & kWalked) break;
            code_[index] |= kWalked;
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
                t.clear();
            }
            if (const int w = gpr_dest(in); w > 0) t.value[w] = produced;

            if (!has_delay_slot(in.op)) {
                if (in.op == Op::ERET || in.op == Op::BREAK) break;
                pc += 4;
                continue;
            }

            // Branches and jumps: the delay slot runs first (for branch-likely only when taken).
            const u32 slot = pc + 4;
            if (!image_.contains(slot, 4)) {
                bad_targets_.emplace_back(pc, slot);
                break;
            }
            if (!(code_[(slot - image_.base()) / 4] & kSlot)) {
                const Insn ds = decode(image_.word(slot));
                code_[(slot - image_.base()) / 4] |= kSlot;
                if (ds.op == Op::Invalid) undecodable_.push_back({slot, ds.word});
                if (has_delay_slot(ds.op)) undecodable_.push_back({slot, ds.word});  // a jump in a delay slot
                if (ds.op == Op::SYSCALL) {
                    syscalls_.push_back({slot, t.value[3] ? static_cast<s32>(*t.value[3]) : 0, t.value[3].has_value()});
                } else if (op_class(ds.op) == Class::Load) {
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
                    if (in.rd != 0) blocks.push_back(next);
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
                        if (image_.contains(target, 4)) add_seed(target, Seed::Call);
                        else bad_targets_.emplace_back(pc, target);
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
    // The walk back does not stop at `fn_start`: the jump may be reached first from a label after it (a function the
    // analysis found through a table of code pointers before the one that holds the switch, step 3 phase C).
    const u32 lowest = jr_pc >= image_.base() + 0x1000 ? jr_pc - 0x1000 : image_.base();
    const u32 origin = std::min(fn_start, lowest);
    const auto find_def = [&](u32 from, int reg, Insn& out) -> u32 {
        if (reg == 0) return 0;
        for (s64 cursor = from; cursor >= lowest && cursor < jr_pc; cursor -= 4) {
            const u32 a = static_cast<u32>(cursor);
            const Insn in = decode(image_.word(a));
            if (is_link(in.op) || in.op == Op::J || in.op == Op::JR || in.op == Op::SYSCALL ||
                in.op == Op::BREAK || in.op == Op::ERET) break;
            if (a > image_.base()) {
                const Op previous = decode(image_.word(a - 4)).op;
                if (is_link(previous) || previous == Op::J || previous == Op::JR) break;
                if (is_likely(previous)) continue;  // the fall-through path annulled this slot
            }
            if (gpr_dest(in) == reg) {
                out = in;
                return a;
            }
        }
        return 0;
    };
    Insn load;
    const u32 load_pc = find_def(jr_pc - 4, jr.rs, load);
    // Hand-written helpers can tail-call an existing function via a constant
    // address assembled in a register. Keep the runtime target check.
    if (load_pc && (load.op == Op::ORI || load.op == Op::ADDIU || load.op == Op::DADDIU)) {
        Insn upper;
        if (find_def(load_pc - 4, load.rs, upper) && upper.op == Op::LUI) {
            const u32 hi = upper.uimm << 16;
            const u32 target = load.op == Op::ORI ? hi | load.uimm : hi + u32(load.imm);
            if (image_.contains(target, 4) && !(target & 3)) {
                add_seed(target, Seed::TailJump);
                pointer_jumps_.push_back({jr_pc, 0, std::format("constant 0x{:08x}", target)});
                return;
            }
        }
    }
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
    unsigned index_reg = 0;
    u32 shift_pc = 0;
    if (sum_pc && (sum.op == Op::ADDU || sum.op == Op::DADDU)) {
        for (const auto [a, b] : {std::pair{sum.rs, sum.rt}, std::pair{sum.rt, sum.rs}}) {
            Insn d;
            const u32 dpc = find_def(sum_pc - 4, a, d);
            if (!dpc) continue;
            u32 value = 0;
            if (d.op == Op::LUI) {
                value = d.uimm << 16;
            } else if (d.op == Op::ADDIU || d.op == Op::DADDIU || d.op == Op::ORI) {
                Insn hi;
                if (!find_def(dpc - 4, d.rs, hi) || hi.op != Op::LUI) continue;
                value = d.op == Op::ORI ? (hi.uimm << 16) | d.uimm : (hi.uimm << 16) + static_cast<u32>(d.imm);
            } else {
                continue;
            }
            Insn shift;
            shift_pc = find_def(sum_pc - 4, b, shift);
            if (shift_pc && shift.op == Op::SLL && shift.sa == 2) {
                base = value + static_cast<u32>(load.imm);
                index_reg = shift.rt;
                break;
            }
        }
    }
    // Optimized loops hoist bases across basic blocks and calls. Nested switches can reuse
    // the outer switch's scaled index. Recover both only when incoming paths agree.
    if (!base && fn_start <= sum_pc && jr_pc - fn_start < 0x10000u) {
        const u32 end = static_cast<u32>(std::min<u64>(u64{jr_pc} + 0x1000,
                                                       u64{image_.base()} + image_.image().size()));
        const auto reached = [&](u32 pc) {
            const auto it = seeds_.find(pc);
            return pc == fn_start || it == seeds_.end() || it->second == Seed::DataPointer;
        };
        const auto values = constant_inputs(image_, fn_start, end, jump_tables_, reached);
        const auto& state = values[(sum_pc - fn_start) / 4];
        for (const auto [a, b] : {std::pair{sum.rs, sum.rt}, std::pair{sum.rt, sum.rs}}) {
            if (!state || !(*state)[a] || b == 0) continue;
            struct Shift {
                u32 pc = 0;
                unsigned index = 0;
                bool operator==(const Shift&) const = default;
            };
            const auto apply = [&](u32 pc, const Insn& in, Shift& s) {
                const int dest = gpr_dest(in);
                if (dest == b && in.op == Op::SLL && in.sa == 2) s = {pc, in.rt};
                else if (in.op == Op::SYSCALL || dest == b || (s.pc && dest == static_cast<int>(s.index))) s = {};
            };
            const auto shifts = flow_inputs<Shift>(image_, fn_start, end, jump_tables_, reached, apply,
                [](Shift l, Shift r) { return l == r ? l : Shift{}; },
                [&](Shift s) { return call_preserves(b) && call_preserves(s.index) ? s : Shift{}; });
            const auto& shift = shifts[(sum_pc - fn_start) / 4];
            if (shift && shift->pc) {
                shift_pc = shift->pc;
                index_reg = shift->index;
                base = *(*state)[a] + static_cast<u32>(load.imm);
                break;
            }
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
    if (*base & 3) {
        unresolved_.push_back({jr_pc, std::format("unaligned table address 0x{:08x}", *base)});
        return;
    }
    table.jr_pc = jr_pc;
    table.table = *base;
    const u32 count = switch_bound(image_, lowest, jr_pc, shift_pc, index_reg);
    if (!count) {
        unresolved_.push_back({jr_pc, std::format("table 0x{:08x} has no verified index bound", *base)});
        return;
    }
    table.bounded = true;
    table.slots = count;
    for (u32 i = 0; i < count; ++i) {
        const u32 entry = *base + i * 4;
        if (entry < *base || !image_.contains(entry, 4)) {
            unresolved_.push_back({jr_pc, std::format("table 0x{:08x} ends before entry {}", *base, i)});
            return;
        }
        const u32 target = image_.word(entry);
        // A mod may increase the guard beyond the last populated slot.
        // Null has no landing and still traps in the emitted switch's default.
        if (!target && image_.overlaid()) continue;
        const bool local = target >= origin && target - origin < 0x40000;
        const bool known = image_.overlaid() && seeds_.contains(target);
        const bool plausible = (target & 3) == 0 && image_.contains(target, 4) &&
                               (local || known) && decode(image_.word(target)).op != Op::Invalid;
        if (!plausible) {
            unresolved_.push_back({jr_pc, std::format("table 0x{:08x} entry {} is 0x{:08x}", *base, i, target)});
            return;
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

// Function starts are where code is: the code range reached so far. Empty (first >= second) when there is none.
std::pair<u32, u32> Analysis::reached_range() const {
    u32 lo = ~0u, hi = 0;
    for (size_t i = 0; i < code_.size(); ++i)
        if (code_[i]) {
            const u32 va = image_.base() + static_cast<u32>(i * 4);
            lo = std::min(lo, va);
            hi = std::max(hi, va + 4);
        }
    // Helpers installed outside the original text must not turn the entire
    // intervening data segment into candidates for the pointer heuristics.
    // Explicit mod callbacks and direct branch targets are seeded separately.
    if (image_.overlaid()) {
        lo = std::max(lo, 0x00100000u);
        hi = std::min(hi, 0x005a2000u);
    }
    return {lo, hi};
}

// Takes an address built in code as a function start when it looks like one. The address can also lie in code the
// analysis reached: a function that follows `jr ra` or a tail jump, its delay slot and zero padding is entered only
// through that address (0x00100230 after the syscall stub 0x00100220 is a callback of the scheduler; 0x00537808 after
// the jump at 0x005377fc is one of CRI's), so it splits the function it was folded into.
void Analysis::add_built_address(u32 va) {
    if (seeds_.contains(va)) return;
    const auto follows_function = [&] {
        for (u32 p = va, pad = 0; pad < 9 && p >= image_.base() + 8; p -= 4, ++pad) {
            const u32 before = image_.word(p - 8);
            if (before == kJrRa || decode(before).op == Op::J) return true;
            // A system call stub that never returns (ExitThread's) ends in `syscall` and zero padding.
            if (pad >= 1 && image_.word(p - 4) == 0x0000000Cu) return true;
            if (image_.word(p - 4) != 0) return false;
        }
        return false;
    };
    if (plausible_function_start(va, true) || (is_code(va) && follows_function())) add_seed(va, Seed::CodePointer);
}

// The addresses `explore` cannot see: built from a register set in an earlier block, or copied to another one. The flow
// of the whole function gives them, so this runs when the seeds have settled. True when it added one.
bool Analysis::scan_flow_addresses() {
    const auto [lo, hi] = reached_range();
    std::set<std::pair<u32, u32>> built;  // (address, the instruction that completes it)
    for (auto it = seeds_.begin(); it != seeds_.end(); ++it) {
        const auto next = std::next(it);
        const u32 start = it->first, end = std::min(next == seeds_.end() ? hi : next->first, hi);
        if (start >= end || !is_code(start)) continue;
        const auto in = constant_inputs(image_, start, end, jump_tables_, [&](u32 pc) { return is_code(pc); });
        const auto note = [&](u32 pc, Regs& r) {
            const Insn insn = decode(image_.word(pc));
            apply_constant(image_, insn, r);
            if (insn.op != Op::ADDIU && insn.op != Op::DADDIU && insn.op != Op::ORI) return;
            if (const auto value = r[insn.rt]; value && *value >= lo && *value < hi) built.emplace(*value, pc);
        };
        for (u32 i = 0; i < in.size(); ++i) {
            if (!in[i]) continue;
            Regs r = *in[i];
            const u32 pc = start + i * 4;
            note(pc, r);
            if (has_delay_slot(decode(image_.word(pc)).op) && image_.contains(pc + 4, 4)) note(pc + 4, r);
        }
    }
    std::set<u32> added;
    for (const auto& [va, pc] : built) {
        const size_t before = seeds_.size();
        add_built_address(va);
        if (seeds_.size() != before) added.insert(va);
        if (added.contains(va)) constants_.push_back({pc, va, RefKind::Address, 0});
    }
    return !added.empty();
}

void Analysis::scan_pointers() {
    const auto [lo, hi] = reached_range();
    if (lo >= hi) return;
    // Addresses built in code.
    for (const ConstantRef& c : constants_)
        if (c.kind == RefKind::Address && c.value >= lo && c.value < hi) add_built_address(c.value);
    // Words in data.
    data_pointers_.clear();
    const auto img = image_.image();
    std::vector<bool> switch_word(code_.size());
    for (const JumpTable& table : jump_tables_) {
        const size_t first = (table.table - image_.base()) / 4;
        std::fill_n(switch_word.begin() + first, table.slots, true);
    }
    const auto data_word = [&](size_t i) { return i < code_.size() && !code_[i] && !switch_word[i]; };
    // A word is a candidate code pointer when it is aligned and inside the code range. A run of at least four in a row
    // is a table of function pointers (RenderWare's and the Atlus engine's callback tables), and there a function that
    // follows one the analysis never reached is accepted by the rule for addresses built in code (its predecessor's
    // delay slot is the zero word before it): the table at 0x007c9fc0 holds the engine's plug-in callbacks, among them
    // 0x0058c308 (step 3, phase C). A single such word is still not taken: float tables are full of them.
    const auto candidate = [&](size_t i) {
        if (!data_word(i)) return false;
        const u32 v = load<u32>(img, i * 4);
        return v >= lo && v < hi && !(v & 3);
    };
    // A run is a table of function pointers only when every entry is one: a function the analysis knows, or a plausible
    // start by the rule above. A jump table's case labels are a run of code pointers too, but some of them are inside
    // code the analysis has reached and the cases that end in a branch do not follow a function end. Zero words (up to
    // three in a row) may separate the entries: the method tables of CRI's objects and the engine's structures hold
    // pointers with gaps (0x007a79b0), and a run needs four entries.
    const auto member = [&](size_t i) {
        return data_word(i) && (candidate(i) || load<u32>(img, i * 4) == 0);
    };
    const auto extend = [&](size_t from, bool forward) {
        size_t at = from, zeros = 0;
        for (;;) {
            const size_t next = forward ? at + 1 : at - 1;
            if (!forward && at == 0) break;
            if (!member(next)) break;
            zeros = candidate(next) ? 0 : zeros + 1;
            if (zeros > 3) break;
            at = next;
        }
        while (at != from && !candidate(at)) at = forward ? at - 1 : at + 1; // do not end on a zero
        return at;
    };
    std::vector<s8> run_verdict(code_.size(), -1); // per word: -1 not looked at, 0 not a table, 1 a table
    const auto in_table_run = [&](size_t i) {
        if (run_verdict[i] >= 0) return run_verdict[i] == 1;
        const size_t first = extend(i, false), last = extend(i, true);
        size_t entries = 0;
        bool table = true;
        for (size_t k = first; table && k <= last; ++k) {
            if (!candidate(k)) continue;
            ++entries;
            const u32 v = load<u32>(img, k * 4);
            if (seeds_.contains(v)) continue;
            table = !is_code(v) && plausible_function_start(v, false, true);
        }
        table = table && entries >= 4;
        std::fill(run_verdict.begin() + static_cast<std::ptrdiff_t>(first),
                  run_verdict.begin() + static_cast<std::ptrdiff_t>(last) + 1, static_cast<s8>(table ? 1 : 0));
        return table;
    };
    // Three code pointers in a row, each a plausible function start by the rule above, are a table too: the engine's state
    // tables hold {enter, update, leave} triples with a name next to them (0x005e4d00, whose first entry 0x001924d0 no
    // other code or run refers to). A jump table's labels and float tables fail the all-plausible test.
    const auto in_triple = [&](size_t i) {
        const auto good = [&](size_t k) {
            if (k >= code_.size() || !candidate(k)) return false;
            const u32 v = load<u32>(img, k * 4);
            return seeds_.contains(v) || (!is_code(v) && plausible_function_start(v, false, true));
        };
        for (size_t first = i >= 2 ? i - 2 : 0; first <= i; ++first)
            if (good(first) && good(first + 1) && good(first + 2)) return true;
        return false;
    };
    // Tables of records of two to eight words in which some words are function pointers and the rest are small integers
    // (below 0x10000) or zero: the script command table at 0x007b92b0 is {function, argument count}, and the record table
    // at 0x0069c520 is {function, function, size, size}. At least four records, each pointer a known function or a
    // plausible start, and no more than one pointer in four that is neither (a function may follow data or end in a
    // branch). Step 5 (RenderWare 3D): the script's command functions around 0x001c2160 and the second function of the
    // 0x0069c520 records were found by nothing else. The pipelines' tables at 0x006b4fb0 are eight-word records {0x131, kind,
    // function, 0, 0, 0, 0, 0}: the callbacks of RenderWare's PS2All pipelines (0x004a2560 ...).
    // The other words of a record are small numbers or the address of something in the image outside the code range (a
    // name: the game's state table at 0x006939f0 is {enter, leave, flag, flag, name string}, 20 bytes, and its functions
    // are called through 0x002a3a54 and nothing else names them).
    const u32 image_end = image_.base() + static_cast<u32>(img.size());
    const auto plain_word = [&](u32 w) { return w < 0x10000 || (w >= image_.base() && w < image_end && (w < lo || w >= hi)); };
    const auto record_kind = [&](size_t k, u32 stride, u32 mask) {
        if (k + stride > code_.size()) return 0;
        bool empty = true, pointer = false;
        for (u32 j = 0; j < stride; ++j) {
            if (!data_word(k + j)) return 0;
            const u32 w = load<u32>(img, (k + j) * 4);
            if (w) empty = false;
            if ((mask >> j) & 1) {
                if (w == 0) continue; // an optional function
                if (!candidate(k + j)) return 0;
                pointer = true;
            } else if (!plain_word(w)) {
                return 0;
            }
        }
        (void)empty;
        return pointer ? 1 : 2; // a record with no function (a zero callback and a small number) is a gap
    };
    std::vector<s8> record_verdict(code_.size(), -1);
    std::unordered_set<u64> record_tried; // (word, stride, pointer mask) of the runs already judged
    const auto in_record_table = [&](size_t i) {
        if (record_verdict[i] >= 0) return record_verdict[i] == 1;
        for (u32 stride = 2; stride <= 8; ++stride)
            for (u32 j = 0; j < stride && j <= i; ++j) {
                const size_t k0 = i - j;
                u32 mask = 0;
                bool shape = k0 + stride <= code_.size();
                for (u32 m = 0; shape && m < stride; ++m) {
                    if (candidate(k0 + m)) mask |= 1u << m;
                    else if (!plain_word(load<u32>(img, (k0 + m) * 4))) shape = false;
                }
                if (!shape || !((mask >> j) & 1) || record_kind(k0, stride, mask) != 1) continue;
                const auto tried_key = [&](size_t word) { return (u64{word} << 16) | (u64{stride} << 8) | mask; };
                if (record_tried.contains(tried_key(i))) continue;
                // The run: contiguous matching records, with at most 64 words of empty ones in a row (a table has gaps, a zeroed
                // area is no table) and at most 8192 records.
                size_t first = k0, last = k0, empties = 0, count = 0;
                while (first >= stride && count < 4096) {
                    const int kind = record_kind(first - stride, stride, mask);
                    if (!kind || (kind == 2 && ++empties > 64 / stride)) break;
                    if (kind == 1) empties = 0;
                    first -= stride, ++count;
                }
                empties = 0;
                while (count < 8192) {
                    const int kind = record_kind(last + stride, stride, mask);
                    if (!kind || (kind == 2 && ++empties > 64 / stride)) break;
                    if (kind == 1) empties = 0;
                    last += stride, ++count;
                }
                for (size_t k = first; k <= last + stride - 1 && k < code_.size(); ++k) record_tried.insert(tried_key(k));
                size_t records = 0, pointers = 0, good = 0;
                for (size_t k = first; k <= last; k += stride) {
                    if (record_kind(k, stride, mask) != 1) continue;
                    ++records;
                    for (u32 m = 0; m < stride; ++m) {
                        const u32 v = load<u32>(img, (k + m) * 4);
                        if (!((mask >> m) & 1) || v == 0) continue;
                        ++pointers;
                        if (seeds_.contains(v) || (!is_code(v) && plausible_function_start(v, false, true))) ++good;
                    }
                }
                if (records >= 4 && good >= 4 && good * 4 >= pointers * 3) {
                    for (size_t k = first; k <= last; k += stride)
                        for (u32 m = 0; m < stride; ++m) record_verdict[k + m] = 1;
                    return true;
                }
            }
        record_verdict[i] = 0;
        return false;
    };
    // A function pointer alone in a record of small numbers: the two words before it and the two after it are all below
    // 0x10000 (a tag, a kind, zeros), and the target follows a function's end and its padding and returns. RenderWare's
    // pipeline tables hold callbacks as {0x131, kind, function, 0, ...} records that come one or two at a time (0x006b5110:
    // the PS2All object setup 0x004a2560).
    const auto isolated_callback = [&](size_t i, u32 value) {
        if (i < 2 || i + 2 >= code_.size()) return false;
        for (const size_t k : {i - 2, i - 1, i + 1, i + 2})
            if (!data_word(k) || load<u32>(img, k * 4) >= 0x10000) return false;
        // At least one of the neighbours is a number rather than padding.
        if (load<u32>(img, (i - 2) * 4) == 0 && load<u32>(img, (i - 1) * 4) == 0) return false;
        return !is_code(value) && plausible_function_start(value, false, true);
    };
    // Judge every record table before taking pointers from them: a record whose optional function is zero gives a
    // narrower shape than its neighbours (0x006939f0's third record has no leave function), and the run found from a
    // later, fuller record must still cover it.
    for (size_t i = 0; i < code_.size(); ++i)
        if (candidate(i)) (void)in_record_table(i);
    for (size_t i = 0; i < code_.size(); ++i) {
        if (!data_word(i)) continue;
        const u32 value = load<u32>(img, i * 4);
        if (value < lo || value >= hi || (value & 3)) continue;
        const u32 word_va = image_.base() + static_cast<u32>(i * 4);
        if (seeds_.contains(value)) {
            data_pointers_.emplace_back(word_va, value);
        } else if (plausible_function_start(value)) {
            add_seed(value, Seed::DataPointer);
            data_pointers_.emplace_back(word_va, value);
        } else if (in_triple(i)) {
            table_seeds_.insert(value);
            add_seed(value, Seed::DataPointer);
            data_pointers_.emplace_back(word_va, value);
        } else if (in_table_run(i) || (in_record_table(i) && plausible_function_start(value, false, true))) {
            table_seeds_.insert(value);
            add_seed(value, Seed::DataPointer);
            data_pointers_.emplace_back(word_va, value);
        } else if (isolated_callback(i, value)) {
            table_seeds_.insert(value);
            add_seed(value, Seed::DataPointer);
            data_pointers_.emplace_back(word_va, value);
        }
    }
    std::erase_if(data_pointers_, [&](const std::pair<u32, u32>& p) { return !seeds_.contains(p.second); });
    // Some tables are recognized only after a tentative callback has been explored. A case
    // address found solely in its own switch table is a label, even when it follows JR's slot.
    std::set<u32> independent_entries;
    for (const auto& [word, target] : data_pointers_) independent_entries.insert(target);
    for (const ConstantRef& ref : constants_)
        if (ref.kind == RefKind::Address && seeds_.contains(ref.value)) independent_entries.insert(ref.value);
    for (const JumpTable& table : jump_tables_)
        for (const u32 target : table.targets) {
            const auto it = seeds_.find(target);
            if (it != seeds_.end() && it->second == Seed::DataPointer && !independent_entries.contains(target))
                seeds_.erase(it);
        }
}

void Analysis::build_functions(bool index_image_pointers, const std::set<u32>& original_entries) {
    code_words_ = 0;
    code_start_ = ~0u;
    code_end_ = 0;
    for (size_t i = 0; i < code_.size(); ++i)
        if (code_[i]) {
            ++code_words_;
            const u32 va = image_.base() + static_cast<u32>(i * 4);
            code_start_ = std::min(code_start_, va);
            code_end_ = std::max(code_end_, va + 4);
        } else if (index_image_pointers) {
            const u32 va = image_.base() + static_cast<u32>(i * 4);
            u32 target;
            if (layout::ram_offset(image_.word(va), target) && image_.contains(target))
                image_pointers_.emplace_back(va, target);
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
    // Function boundaries can be discovered after a branch was followed as local flow.
    // Map such edges (including fall-through and jump-table cases) to their final owners.
    const auto connect = [&](Function& from, u32 target) {
        if (target >= from.start && target < from.end) return;
        if (const Function* to = function_containing(target); to && is_code(target)) {
            edges[from.start].push_back(to->start);
            // A patch often jumps out to free space and back into the middle of
            // the same stack frame. Distance alone would classify both jumps
            // as tail calls, losing the return address saved by the prologue.
            if (!original_entries.empty() && to->seed == Seed::TailJump && !original_entries.contains(to->start))
                from.continuations.push_back(to->start);
        }
    };
    for (auto& [start, f] : functions_) {
        for (u32 pc = start; pc < f.end; pc += 4) {
            if (!(code_[(pc - image_.base()) / 4] & kWalked)) continue;
            const Insn in = decode(image_.word(pc));
            if (in.op == Op::J) connect(f, jump_target(in, pc));
            if (is_conditional_branch(in.op) && !is_link(in.op)) connect(f, branch_target(in, pc));
            if (in.op == Op::J || in.op == Op::JR || in.op == Op::ERET || in.op == Op::BREAK ||
                (in.op == Op::JALR && in.rd == 0) ||
                ((in.op == Op::BEQ || in.op == Op::BEQL) && in.rs == in.rt)) continue;
            connect(f, pc + (has_delay_slot(in.op) ? 8 : 4));
        }
    }
    for (const JumpTable& t : jump_tables_)
        if (const Function* from = function_containing(t.jr_pc))
            for (const u32 target : t.targets) connect(functions_.at(from->start), target);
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

namespace p3fes::ee {

// Loads and stores whose base register holds a constant across branches (step 3, phase C). `explore` forgets the
// registers at every basic block, which is right for the census (it lists what a block builds and uses at once) but
// misses hardware accesses after a branch: the second access to a register the code set up with lui. This pass runs a
// forward flow over each function's reached code (a register is a constant at a point only when every path to it
// agrees; a call keeps the registers the EABI saves) and records the accesses it finds that `explore` did not and that
// are hardware registers. The generated code compares the real address with the constant before it takes the
// hardware path, so a constant that is wrong could only cost a missed hook, never a wrong access.
void Analysis::find_flow_refs() {
    std::set<u32> known;
    for (const ConstantRef& c : constants_)
        if (c.kind != RefKind::Address) known.insert(c.pc);
    for (const auto& [start, f] : functions_) {
        const u32 words = (f.end - f.start) / 4;
        if (words == 0 || words > 40000) continue;
        const auto in = constant_inputs(image_, start, f.end, jump_tables_, [&](u32 pc) { return is_code(pc); });
        const auto note = [&](u32 pc, const Insn& insn, const Regs& r) {
            const Class cls = op_class(insn.op);
            if ((cls != Class::Load && cls != Class::Store) || !r[insn.rs] || known.contains(pc)) return;
            const u32 value = *r[insn.rs] + static_cast<u32>(insn.imm);
            const u32 physical = value >= 0x80000000u && value < 0xc0000000u ? value & 0x1fffffffu : value;
            if (physical < 0x10000000u || physical >= 0x20000000u || !ps2::hardware_register(value)) return;
            flow_refs_.push_back({pc, value, cls == Class::Load ? RefKind::Load : RefKind::Store,
                                  static_cast<u8>(access_size(insn.op))});
            known.insert(pc);
        };
        // Record stable input values only. An early visit can precede another incoming edge
        // which invalidates the apparent constant. A delay slot can also be entered directly.
        for (u32 i = 0; i < words; ++i) {
            const u32 pc = f.start + i * 4;
            if (!in[i]) continue;
            const Insn insn = decode(image_.word(pc));
            if (i == 0 || !in[i - 1] || !has_delay_slot(decode(image_.word(pc - 4)).op))
                note(pc, insn, *in[i]);
            if (!has_delay_slot(insn.op) || !image_.contains(pc + 4, 4)) continue;
            Regs slot_regs = *in[i];
            apply_constant(image_, insn, slot_regs);
            if (i + 1 < words && in[i + 1]) slot_regs = meet(slot_regs, *in[i + 1]);
            note(pc + 4, decode(image_.word(pc + 4)), slot_regs);
        }
    }
}

}  // namespace p3fes::ee
