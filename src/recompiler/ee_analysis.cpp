#include "recompiler/ee_analysis.h"

#include <cstdio>
#include <cstdlib>
#include <set>
#include <unordered_set>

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
            // The lowest address first: a function is explored before the labels inside it that a table of code
            // pointers also names.
            const auto lowest = std::ranges::min_element(pending_);
            const u32 start = *lowest;
            pending_.erase(lowest);
            explore(start);
        }
        const size_t before = seeds_.size();
        scan_pointers();
        if (seeds_.size() == before && pending_.empty()) break;
    }
    std::erase_if(data_pointers_, [&](const std::pair<u32, u32>& p) { return !seeds_.contains(p.second); });
    build_functions();
    find_flow_refs();
}

bool Analysis::is_code(u32 va) const {
    return image_.contains(va, 4) && (va & 3) == 0 && code_[(va - image_.base()) / 4] != 0;
}

void Analysis::add_seed(u32 va, Seed seed) {
    if (!image_.contains(va, 4) || (va & 3)) return;
    const auto [it, inserted] = seeds_.emplace(va, seed);
    if (inserted) pending_.push_back(va);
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
            if (code_[index]) {
                // A word of a table of function pointers that another function's flow reaches is a label inside that
                // function, not a function (step 3, phase C): the table is a jump table after all.
                if (table_seeds_.erase(pc)) seeds_.erase(pc);
                break;
            }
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
    // The walk back does not stop at `fn_start`: the jump may be reached first from a label after it (a function the
    // analysis found through a table of code pointers before the one that holds the switch, step 3 phase C).
    const u32 lowest = jr_pc >= image_.base() + 0x1000 ? jr_pc - 0x1000 : image_.base();
    const u32 origin = std::min(fn_start, lowest);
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
        const bool plausible = (target & 3) == 0 && image_.contains(target, 4) && target >= origin &&
                               target - origin < 0x40000 && decode(image_.word(target)).op != Op::Invalid;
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
    // An address built in code that lies in code the analysis reached but is no function start: a function that follows
    // `jr ra` and its delay slot (and zero padding) is entered only through that address (0x00100230 after the syscall
    // stub 0x00100220 is a callback of the scheduler), so it splits the function it was folded into.
    const auto follows_return = [&](u32 va) {
        for (u32 p = va, pad = 0; pad < 9 && p >= image_.base() + 8; p -= 4, ++pad) {
            if (image_.word(p - 8) == kJrRa) return true;
            // A system call stub that never returns (ExitThread's) ends in `syscall` and zero padding.
            if (pad >= 1 && image_.word(p - 4) == 0x0000000Cu) return true;
            if (image_.word(p - 4) != 0) return false;
        }
        return false;
    };
    for (const ConstantRef& c : constants_)
        if (c.kind == RefKind::Address && c.value >= lo && c.value < hi && !seeds_.contains(c.value)) {
            if (plausible_function_start(c.value, true))
                add_seed(c.value, Seed::CodePointer);
            else if (is_code(c.value) && (c.value & 3) == 0 && follows_return(c.value))
                add_seed(c.value, Seed::CodePointer);
        }
    // Words in data.
    data_pointers_.clear();
    const auto img = image_.image();
    // A word is a candidate code pointer when it is aligned and inside the code range. A run of at least four in a row
    // is a table of function pointers (RenderWare's and the Atlus engine's callback tables), and there a function that
    // follows one the analysis never reached is accepted by the rule for addresses built in code (its predecessor's
    // delay slot is the zero word before it): the table at 0x007c9fc0 holds the engine's plug-in callbacks, among them
    // 0x0058c308 (step 3, phase C). A single such word is still not taken: float tables are full of them.
    const auto candidate = [&](size_t i) {
        if (i >= code_.size() || code_[i]) return false;
        const u32 v = load<u32>(img, i * 4);
        return v >= lo && v < hi && !(v & 3);
    };
    // A run is a table of function pointers only when every entry is one: a function the analysis knows, or a plausible
    // start by the rule above. A jump table's case labels are a run of code pointers too, but some of them are inside
    // code the analysis has reached and the cases that end in a branch do not follow a function end. Zero words (up to
    // three in a row) may separate the entries: the method tables of CRI's objects and the engine's structures hold
    // pointers with gaps (0x007a79b0), and a run needs four entries.
    const auto member = [&](size_t i) {
        return i < code_.size() && !code_[i] && (candidate(i) || load<u32>(img, i * 4) == 0);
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
    // 0x0069c520 records were found by nothing else. The pipelines' tables at 0x006b4fb0 are eight-word records {0x131, kind,\n    // function, 0, 0, 0, 0, 0}: the callbacks of RenderWare's PS2All pipelines (0x004a2560 ...).
    // The other words of a record are small numbers or the address of something in the image outside the code range (a
    // name: the game's state table at 0x006939f0 is {enter, leave, flag, flag, name string}, 20 bytes, and its functions
    // are called through 0x002a3a54 and nothing else names them).
    const u32 image_end = image_.base() + static_cast<u32>(img.size());
    const auto plain_word = [&](u32 w) { return w < 0x10000 || (w >= image_.base() && w < image_end && (w < lo || w >= hi)); };
    const auto record_kind = [&](size_t k, u32 stride, u32 mask) {
        if (k + stride > code_.size()) return 0;
        bool empty = true, pointer = false;
        for (u32 j = 0; j < stride; ++j) {
            if (code_[k + j]) return 0;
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
            if (code_[k] || load<u32>(img, k * 4) >= 0x10000) return false;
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
        if (code_[i]) continue;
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

namespace p3fes::ee {

// Loads and stores whose base register holds a constant across branches (step 3, phase C). `explore` forgets the
// registers at every basic block, which is right for the census (it lists what a block builds and uses at once) but
// misses hardware accesses after a branch: the second access to a register the code set up with lui. This pass runs a
// forward flow over each function's reached code (a register is a constant at a point only when every path to it
// agrees; a call keeps the registers the EABI saves) and records the accesses it finds that `explore` did not and that
// are hardware registers. The generated code compares the real address with the constant before it takes the
// hardware path, so a constant that is wrong could only cost a missed hook, never a wrong access.
void Analysis::find_flow_refs() {
    using Regs = std::array<std::optional<u32>, 32>;
    std::set<u32> known;
    for (const ConstantRef& c : constants_)
        if (c.kind != RefKind::Address) known.insert(c.pc);
    const auto meet = [](const Regs& a, const Regs& b) {
        Regs r;
        for (size_t i = 0; i < 32; ++i) r[i] = a[i] == b[i] ? a[i] : std::nullopt;
        return r;
    };
    const auto clobber_call = [](Regs r) {
        for (unsigned i = 1; i < 32; ++i)
            if (!((i >= 16 && i <= 23) || i == 28 || i == 29 || i == 30)) r[i] = std::nullopt;
        return r;
    };
    const auto apply = [&](const Insn& in, Regs& r) {
        std::optional<u32> produced;
        if (in.op == Op::LUI) produced = in.uimm << 16;
        else if ((in.op == Op::ADDIU || in.op == Op::DADDIU) && in.rs == kGp && image_.gp())
            produced = image_.gp() + static_cast<u32>(in.imm);
        else if ((in.op == Op::ADDIU || in.op == Op::DADDIU) && r[in.rs])
            produced = *r[in.rs] + static_cast<u32>(in.imm);
        else if (in.op == Op::ORI && r[in.rs]) produced = *r[in.rs] | in.uimm;
        else if (in.op == Op::ADDIU && in.rs == 0) produced = static_cast<u32>(in.imm);
        else if ((in.op == Op::OR || in.op == Op::ADDU || in.op == Op::DADDU) && in.rt == 0)
            produced = in.rs == 0 ? std::optional<u32>(0) : r[in.rs];
        else if ((in.op == Op::OR || in.op == Op::ADDU || in.op == Op::DADDU) && in.rs == 0) produced = r[in.rt];
        if (const int w = gpr_written(in); w > 0) r[w] = produced;
    };
    for (const auto& [start, f] : functions_) {
        const u32 words = (f.end - f.start) / 4;
        if (words == 0 || words > 40000) continue;
        std::vector<std::optional<Regs>> in(words);
        std::vector<u32> work;
        const auto flow = [&](u32 pc, const Regs& r) {
            if (pc < f.start || pc >= f.end || !is_code(pc)) return;
            const u32 i = (pc - f.start) / 4;
            if (!in[i]) {
                in[i] = r;
                work.push_back(i);
            } else if (const Regs m = meet(*in[i], r); m != *in[i]) {
                in[i] = m;
                work.push_back(i);
            }
        };
        for (const JumpTable& t : jump_tables_)
            if (t.jr_pc >= f.start && t.jr_pc < f.end)
                for (const u32 target : t.targets) flow(target, Regs{});
        flow(f.start, Regs{});
        const auto note = [&](u32 pc, const Insn& insn, const Regs& r) {
            const Class cls = op_class(insn.op);
            if ((cls != Class::Load && cls != Class::Store) || !r[insn.rs] || known.contains(pc)) return;
            const u32 value = *r[insn.rs] + static_cast<u32>(insn.imm);
            if (value < 0x10000000u || value >= 0x14000000u) return;
            flow_refs_.push_back({pc, value, cls == Class::Load ? RefKind::Load : RefKind::Store,
                                  static_cast<u8>(access_size(insn.op))});
            known.insert(pc);
        };
        while (!work.empty()) {
            const u32 i = work.back();
            work.pop_back();
            const u32 pc = f.start + i * 4;
            Regs r = *in[i];
            const Insn insn = decode(image_.word(pc));
            note(pc, insn, r);
            apply(insn, r);
            if (!has_delay_slot(insn.op)) {
                if (insn.op != Op::ERET && insn.op != Op::BREAK) flow(pc + 4, r);
                continue;
            }
            const u32 slot = pc + 4;
            if (!image_.contains(slot, 4)) continue;
            const Insn ds = decode(image_.word(slot));
            Regs after = r;
            note(slot, ds, r);
            apply(ds, after);
            switch (insn.op) {
                case Op::J: flow(jump_target(insn, pc), after); break;
                case Op::JAL: case Op::JALR: flow(pc + 8, clobber_call(after)); break;
                case Op::JR: break;
                default:
                    if (is_link(insn.op)) {
                        flow(pc + 8, clobber_call(after));
                    } else if (is_conditional_branch(insn.op)) {
                        flow(branch_target(insn, pc), after);
                        flow(pc + 8, is_likely(insn.op) ? r : after);
                    }
                    break;
            }
        }
    }
}

}  // namespace p3fes::ee
