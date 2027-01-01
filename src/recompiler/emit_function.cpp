#include <algorithm>
#include <array>

#include "recompiler/emit_internal.h"

// Control flow. A guest function becomes one C++ function whose instructions follow in address order, with a
// label at every address a branch reaches. A delay slot is emitted inside its branch, after the condition and
// the registers the branch reads are fixed, and again at its own address when something jumps there.

namespace p3fes::ee {

namespace {

enum class Reach { Start, Inside, Unknown };

class FunctionEmitter {
public:
    FunctionEmitter(const ProgramInfo& info, ProgramState& state, const Function& f, u32 entry, const EmitContext& ctx)
        : info_(info), analysis_(info.analysis), image_(info.analysis.image()), state_(state), f_(f), entry_(entry),
          primary_(entry == f.start), ctx_(ctx), spell_(ctx) {}

    GeneratedFunction run();
    FunctionSummary summary();

private:
    // ---- addresses ----
    bool in_body(u32 a) const {
        if (!f_.continuations.empty()) return std::ranges::binary_search(code_, a);
        return a >= f_.start && a < f_.end && (a & 3) == 0 && analysis_.is_code(a);
    }
    // A branch or jump to `target` stays in this C++ function. A J to the function's own start is a tail call.
    bool internal_goto(u32 target, bool as_jump) const { return in_body(target) && !(as_jump && target == f_.start); }
    Insn insn_at(u32 a) const { return decode(image_.word(a)); }
    bool is_slot(u32 a) const {
        return a != f_.start && analysis_.is_code(a - 4) && has_delay_slot(insn_at(a - 4).op);
    }
    const ConstantRef* mem_ref(u32 pc) const {
        const auto it = info_.mem_refs.find(pc);
        return it == info_.mem_refs.end() ? nullptr : it->second;
    }
    std::vector<u32> internal_targets(u32 pc, const Insn& in) const;
    Reach reach(u32 target, u32 from);

    // ---- statements ----
    std::string go(u32 target, u32 from, bool as_jump);
    std::string tail_call(u32 target, u32 from);
    std::string flow_to(u32 succ, u32 from, size_t index);
    std::string insn_statement(u32 pc, const Insn& in, bool count, bool top_level = false);
    std::string branch_group(u32 pc, const Insn& in, bool& falls);
    std::string jump_register_group(u32 pc, const Insn& in, const std::string& slot, const Insn& slot_insn);
    void tally(const Insn& in, u32 pc, bool supported);

    // ---- registers in locals (emit_state.h) ----
    // A statement group (an instruction, or a branch with its delay slot) is a node of the function's flow graph;
    // `fx` is what its text reads and writes, `edges` the addresses control goes to inside the function.
    struct Node {
        Effects fx;
        std::vector<u32> edges;
        // Control goes on after an unconditional call: every register was written back before and loaded after.
        bool clears = false;
        // What the node calls: the functions called directly, or opaque for a call through a register or a system
        // call (anything may change). The registers loaded again after a call are the ones the callee can change.
        std::vector<u32> call_targets;
        bool opaque = false;
        std::string text;
    };
    std::vector<Node> statements();
    bool jump_to_entry() const { return !primary_ || code_.front() != entry_; }
    void edge(u32 target) { node_.edges.push_back(target); }
    // The register locals' declarations, and the statements of the whole body (labels included) with the register
    // tokens turned into names and the write-backs and reloads in place.
    struct Assembled {
        std::string declarations, body;
    };
    Assembled assemble(const std::vector<Node>& nodes);

    const ProgramInfo& info_;
    const Analysis& analysis_;
    const EeImage& image_;
    ProgramState& state_;
    const Function& f_;
    u32 entry_;
    bool primary_;

    std::vector<u32> code_;     // the code words of the body, in address order
    std::set<u32> targets_;     // addresses some branch or jump in the body goes to
    std::set<u32> slot_copies_; // delay slots that also exist as ordinary instructions
    std::vector<u32> emitted_;  // the addresses that get a statement, in order
    std::set<u32> used_;        // labels the statements refer to
    bool uses_ra0_ = false;
    bool fall_through_noted_ = false;
    const EmitContext& ctx_;
    std::set<u32> callees_;  // the functions this one calls or tail-calls directly
    bool opaque_ = false;    // it calls through a register or makes a system call
    RegSet writes_;          // every register its text writes
    Spell spell_;  // names the registers of the text being written; its effects belong to `node_`
    Node node_;    // the node being written
};

std::string join(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& line : lines) {
        if (line.empty()) continue;
        out += line;
        out += '\n';
    }
    return out;
}

std::vector<u32> FunctionEmitter::internal_targets(u32 pc, const Insn& in) const {
    std::vector<u32> out;
    if (in.op == Op::J) {
        const u32 t = jump_target(in, pc);
        if (internal_goto(t, true)) out.push_back(t);
    } else if (in.op == Op::JR) {
        if (in.rs != 31) {
            if (const auto it = info_.tables.find(pc); it != info_.tables.end())
                for (const u32 t : it->second->targets)
                    if (internal_goto(t, false)) out.push_back(t);
        }
    } else if (is_conditional_branch(in.op) && !is_link(in.op)) {
        const u32 t = branch_target(in, pc);
        if (internal_goto(t, false)) out.push_back(t);
    }
    return out;
}

// A target outside this C++ function must be a function start or an address that gets a function of its own.
Reach FunctionEmitter::reach(u32 target, u32 from) {
    if (info_.starts.contains(target)) return Reach::Start;
    const Function* owner = analysis_.function_containing(target);
    if (!owner || !analysis_.is_code(target)) {
        state_.report.unknown_targets.push_back(target);
        return Reach::Unknown;
    }
    if (primary_ && info_.bound.contains(owner->start))
        state_.report.landings_in_bound.push_back({from, target, owner->start});
    if (primary_ && state_.landing_seen.emplace(from, target).second)
        state_.report.landings.push_back({from, target, owner->start});
    state_.extras.emplace(target, ExtraRef{owner->start, from});
    return Reach::Inside;
}

std::string FunctionEmitter::tail_call(u32 target, u32 from) {
    if (reach(target, from) == Reach::Unknown)
        return std::format("unknown_target({}, {});", hex32(from), hex32(target));
    // The callee reads the context: the registers are written back first, and nothing is left to load after.
    callees_.insert(target);
    return std::format("{}[[clang::musttail]] return {}(c);", kWriteBack, function_name(target));
}

// The statements that continue at `target` after the instruction at `from`.
std::string FunctionEmitter::go(u32 target, u32 from, bool as_jump) {
    if (!internal_goto(target, as_jump)) return tail_call(target, from);
    used_.insert(target);
    edge(target);
    std::string text;
    if (target <= from) {  // a back-edge is a safe point and keeps loads from being cached across iterations
        // The runtime reads the context only on the slow path, so only that path writes the registers back
        // (the runtime puts the context back as it found it: runtime.h).
        text = ctx_.promoted
                   ? std::format("if (poll_loop_due(c)) {{ {}safe_point(c, {}); }} ", kWriteBack, hex32(from))
                   : std::format("poll_loop(c, {}); ", hex32(from));
        if (primary_) ++state_.report.back_edges;
    }
    return text + std::format("goto {};", label_name(target));
}

// Where the flow goes after the group at emitted_[index] when it does not branch away.
std::string FunctionEmitter::flow_to(u32 succ, u32 from, size_t index) {
    if (in_body(succ)) {
        edge(succ);
        if (index + 1 < emitted_.size() && emitted_[index + 1] == succ) return {};
        used_.insert(succ);
        return std::format("goto {};", label_name(succ));
    }
    if (analysis_.is_code(succ) && primary_ && !fall_through_noted_) {
        fall_through_noted_ = true;
        state_.report.fall_throughs.push_back({f_.start, succ, info_.starts.contains(succ)});
    }
    if (!analysis_.is_code(succ))
        return std::format("stop_unsupported({}, 0, \"the code runs past the end of the reached code\");", hex32(from));
    return tail_call(succ, from);
}

void FunctionEmitter::tally(const Insn& in, u32 pc, bool supported) {
    auto& table = supported ? state_.by_design : state_.unsupported;
    if (supported && !stop_by_design(in.op)) return;
    FormCount& form = table[mnemonic(in)];
    if (form.count++ == 0) {
        form.mnemonic = mnemonic(in);
        form.first_pc = pc;
    }
}

std::string FunctionEmitter::insn_statement(u32 pc, const Insn& in, bool count, bool top_level) {
    if (in.word == 0) return {};
    // The small map projects the floor and each icon separately. Keep the same precision
    // for both. Only remove round trips to whole pixels, never conversions used as indices.
    bool map_pixel = false;
    if (pc >= 0x00429ef0 && pc < 0x0042fc00 && (in.op == Op::CVT_W_S || in.op == Op::CVT_S_W)) {
        const u32 cast = in.op == Op::CVT_W_S ? pc : pc - 4;
        const auto project = insn_at(cast - 4), truncate = insn_at(cast), expand = insn_at(cast + 4);
        map_pixel = project.op == Op::MSUB_S && truncate.op == Op::CVT_W_S && expand.op == Op::CVT_S_W &&
                    project.sa == truncate.rd && truncate.sa == expand.rd;
    }
    const auto result = emit_insn(ctx_, in, pc, mem_ref(pc), map_pixel);
    if (count && (primary_ || (!result && info_.bound.contains(f_.start)))) {
        tally(in, pc, result.has_value());
        if (result && result->hardware) ++state_.report.hardware_sites;
    }
    if (result) {
        spell_.fx.merge(result->fx);
        // A system call as an instruction of its own: control goes on after it with the registers just loaded.
        if (top_level && result->unconditional_sync) node_.clears = true;
        // A system call: the handler may change any register.
        if (result->unconditional_sync) node_.opaque = opaque_ = true;
    }
    if (!result)
        return std::format("stop_unsupported({}, {}, \"no translation for {}\");", hex32(pc), hex32(in.word),
                           mnemonic(in));
    if (result->text.empty()) return {};
    return result->text + "  // " + disassemble(in, pc);
}

// JR through a register that is not $ra: a jump table, a pointer, or a register nothing resolved.
std::string FunctionEmitter::jump_register_group(u32 pc, const Insn& in, const std::string& slot,
                                                 const Insn& slot_insn) {
    const std::string target = std::format("static_cast<u32>({})", spell_.gpr(in.rs));
    // A system call may change any register once it is bound.
    const bool independent =
        (gpr_dest(slot_insn) != static_cast<int>(in.rs) || in.rs == 0) && slot_insn.op != Op::SYSCALL;
    std::vector<std::string> lines;
    // The register is read before the slot runs; when the slot cannot change it, reading it after is the same.
    if (!independent || slot.empty()) {
        lines.push_back(std::format("const u32 t = {};", target));
        lines.push_back(slot);
    } else {
        lines.push_back(slot);
    }
    const std::string t = independent && !slot.empty() ? target : "t";
    const auto table = info_.tables.find(pc);
    if (table != info_.tables.end()) {
        if (primary_) ++state_.report.jump_table_switches;
        std::vector<u32> targets = table->second->targets;
        std::ranges::sort(targets);
        targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
        lines.push_back(std::format("switch ({}) {{", t));
        for (const u32 target_address : targets)
            lines.push_back(std::format("case {}: {}", hex32(target_address), go(target_address, pc, false)));
        lines.push_back(std::format("default: unknown_target({}, {});", hex32(pc), t));
        lines.push_back("}");
    } else {
        if (primary_) ++state_.report.indirect_dispatches;
        opaque_ = true;  // a tail call through a register: it can end up anywhere
        lines.push_back(
            std::format("{}[[clang::musttail]] return resolve_function({}, {})(c);", kWriteBack, t, hex32(pc)));
    }
    return "{\n" + join(lines) + "}\n";
}

std::string FunctionEmitter::branch_group(u32 pc, const Insn& in, bool& falls) {
    const u32 slot_pc = pc + 4;
    if (!image_.contains(slot_pc, 4)) {
        falls = false;
        return std::format("stop_unsupported({}, {}, \"missing delay slot\");\n", hex32(pc), hex32(in.word));
    }
    const Insn slot_insn = insn_at(slot_pc);
    std::string slot = has_delay_slot(slot_insn.op)
                           ? std::format("stop_unsupported({}, {}, \"a jump in a delay slot\");", hex32(slot_pc),
                                         hex32(slot_insn.word))
                           : insn_statement(slot_pc, slot_insn, true);
    falls = false;
    if (primary_) tally(in, pc, true);
    const std::string comment = "  // " + disassemble(in, pc);
    const auto ra = [&] { return spell_.put_gpr(31, hex64(pc + 8)); };  // the link register, for the forms that link

    switch (in.op) {
        case Op::J: return join({"// " + disassemble(in, pc), slot, go(jump_target(in, pc), pc, true)});

        case Op::JAL: {
            const u32 target = jump_target(in, pc);
            falls = true;
            std::string call =
                reach(target, pc) == Reach::Unknown
                    ? std::format("unknown_target({}, {});", hex32(pc), hex32(target))
                    : std::format("{}{}(c);{}", kWriteBack, function_name(target), kReload);
            // After BootupCheckMemcard the opening task normally requests OP_LOGO and enters state 0.
            // Use the same OP_TITLE request and wait state (6) as the end of the opening movie.
            // Keep a mod's replacement call or initial state intact.
            if (pc == 0x00265d84 && target == 0x00266cb0 && in_body(pc + 12)) {
                constexpr u32 load_title = 0x00266a20;
                const auto state = insn_at(pc + 8);
                if (state.op == Op::SW && state.rs == 17 && state.rt == 0 && state.imm == 4 &&
                    info_.starts.contains(load_title)) {
                    call = std::format("if (p3fes::system::take_skip_opening()) {{ {}{}(c); {}"
                                       "sw(ea({}, 4), 6, {}); {} }}\n",
                                       kWriteBack, function_name(load_title), kReload, spell_.gpr(state.rs),
                                       hex32(pc + 8), go(pc + 12, pc, false)) + call;
                    node_.call_targets.push_back(load_title);
                    callees_.insert(load_title);
                }
            }
            // Small steering changes go directly to the matrix setter instead of the turn task.
            if (pc == 0x001e0e30 && target == 0x001ad9e0)
                call = std::format("{}if (g_frame_fraction > 0 && g_frame_fraction < 1) "
                                   "p3fes::system::motion::steer(static_cast<u32>({})); else {}(c);{}",
                                   kWriteBack, spell_.gpr(17), function_name(target), kReload);
            // Only the pose evaluation consumes a fractional phase. The preceding comparison
            // selects the active animation using the original clock.
            if (pc == 0x003135dc && target == 0x004b7510)
                call = std::format("{}if (g_frame_fraction) c.fpr[12] = p3fes::system::motion::transition_phase("
                                   "c.fpr[12], static_cast<u32>({})); {}(c);{}",
                                   kWriteBack, spell_.gpr(18), function_name(target), kReload);
            if (pc == 0x003cfce4 || pc == 0x003cfdbc)
                call = std::format("if (g_frame_hook && !g_frame_fraction) "
                                   "p3fes::system::motion::portrait_clock(static_cast<u32>({})); ", spell_.gpr(17)) + call;
            const auto calls = [&](u32 at, u32 callee) {
                if (!in_body(at)) return false;
                const auto op = insn_at(at);
                return op.op == Op::JAL && jump_target(op, at) == callee;
            };
            // A finished clip waits for the script to start its successor. On display
            // steps keep the active look-at adjustment when rebuilding the held pose.
            // Use the same arguments as 0x313868 without advancing the clip or changing
            // which animation layer the caller passes on.
            if (pc == 0x003134d8 && target == 0x00466ef0 && calls(0x00313878, 0x00311730)) {
                const auto clip = spell_.gpr(18);
                call = std::format("{}if (g_frame_fraction && (peek<u16>(ea({}, 0x4c)) & 0x1e0)) {{ "
                                   "c.gpr[5].lo = {}; c.gpr[6].lo = ea(c.gpr[5].lo, 0x4c); c.gpr[7].lo = 0; "
                                   "{}(c); }} else {}(c);{}",
                                   kWriteBack, clip, clip, function_name(0x00311730), function_name(target), kReload);
                node_.call_targets.push_back(0x00311730);
                callees_.insert(0x00311730);
            }
            // The terminal draws the previous ripple mesh, then evaluates the next
            // one. On display steps draw once, after evaluating the partial phase.
            if ((pc == 0x0044aab0 || pc == 0x0044aacc) && calls(0x0044aab0, 0x002699d0) && calls(0x0044aacc, 0x00269a10)) {
                if (pc == 0x0044aab0) {
                    call = std::format("{}if (!g_frame_fraction) {}(c);{}", kWriteBack, function_name(target), kReload);
                } else {
                    call = std::format("{}if (g_frame_fraction) {{ Context draw = c; {}(c); "
                                       "draw.gpr[31].lo = 0x0044aab8; {}(draw); }} else {}(c);{}",
                                       kWriteBack, function_name(target), function_name(0x002699d0), function_name(target), kReload);
                    node_.call_targets.push_back(0x002699d0);
                    callees_.insert(0x002699d0);
                }
            }
            if (target == 0x001127d0 && (pc == 0x00112684 || f_.start == 0x0043ca30))
                call = std::format("{}if (g_frame_hook) p3fes::system::motion::draw_queued_sprite(c, {}); "
                                   "else {}(c);{}", kWriteBack, function_name(target), function_name(target), kReload);
            if ((pc == 0x00168420 || pc == 0x001684d0 || pc == 0x00168528 || pc == 0x00168544) && target == 0x00111d50)
                call = std::format("if (g_frame_hook && !g_frame_fraction) "
                                   "p3fes::system::motion::status_fade(static_cast<u32>({}), {}); ",
                                   spell_.gpr(4), pc == 0x00168528) + call;
            // Keep the original glyph update and its tests for starting the next letter.
            // Only the opacity byte passed to the draw sees the elapsed part of that change.
            if (pc == 0x003b14cc)
                call = std::format("if (g_frame_fraction) glyph_alpha = peek<u8>(ea({}, 0x10)); ",
                                   spell_.gpr(5)) + call;
            if (pc == 0x003b150c)
                call = std::format("{}if (g_frame_fraction && !{}) {{ auto& colour = c.gpr[10].lo; "
                                   "const float change = static_cast<float>(colour & 255) - glyph_alpha; "
                                   "colour = (colour & ~255ull) | static_cast<u32>(glyph_alpha + change * g_frame_fraction); "
                                   "}} {}(c);{}", kWriteBack, spell_.gpr(21), function_name(target), kReload);
            node_.clears = true;
            node_.call_targets.push_back(target);
            callees_.insert(target);
            return join({ra() + comment, slot, call});
        }

        case Op::JALR: {
            if (primary_) {
                ++state_.report.indirect_calls;
                if (in.rd != 31) ++state_.report.link_register_calls;
            }
            std::vector<std::string> lines{
                std::format("{{ const u32 t = static_cast<u32>({});{}", spell_.gpr(in.rs), comment)};
            if (in.rd != 0) lines.push_back(spell_.put_gpr(in.rd, hex64(pc + 8)));
            lines.push_back(slot);
            node_.opaque = opaque_ = true;
            if (in.rd == 31) {
                falls = true;
                node_.clears = true;
                lines.push_back(std::format("{}resolve_function(t, {})(c);{} }}", kWriteBack, hex32(pc), kReload));
            } else {
                // Returning through the alternate link dispatches to PC+8. Returning through $ra goes
                // directly to our caller. Both transfers reuse the current host call frame.
                if (in.rd != 0 && analysis_.is_code(pc + 8)) reach(pc + 8, pc);
                lines.push_back(std::format("{}[[clang::musttail]] return resolve_function(t, {})(c); }}", kWriteBack,
                                            hex32(pc)));
            }
            return join(lines);
        }

        case Op::JR: {
            if (in.rs == 31) {
                uses_ra0_ = true;
                if (primary_) ++state_.report.return_sites;
                if (gpr_dest(slot_insn) == 31 || slot_insn.op == Op::SYSCALL)
                    return join({std::format("{{ const u64 t = {};", spell_.gpr(31)) + comment, slot,
                                 std::format("P3FES_CHECK_RETURN({}, t);", hex32(pc)),
                                 std::string(kWriteBack) + "return; }"});
                return join({"// " + disassemble(in, pc), slot,
                             std::format("P3FES_CHECK_RETURN({}, {});", hex32(pc), spell_.gpr(31)),
                             std::string(kWriteBack) + "return;"});
            }
            return "// " + disassemble(in, pc) + "\n" + jump_register_group(pc, in, slot, slot_insn);
        }

        default: break;
    }

    // Conditional branches, with and without a link and in their likely forms.
    Condition cond = branch_condition(in, pc, spell_);
    const u32 target = branch_target(in, pc);
    // mcProc ends in a shared fade/window update. Its state machine above that
    // point owns the memory card and input. Run only the visual tail on display steps.
    if (pc == 0x0041e850 && target == 0x0041e9ec)
        cond.expr = "g_frame_fraction || (" + cond.expr + ")";
    // The heap lock's outer entry and exit change thread priorities and wake a
    // helper. Display steps cannot switch threads. Keep the nested count and
    // allocator work in the journal, leaving scheduling to the committed tick.
    if ((pc == 0x0053f8d4 && target == 0x0053f91c) || (pc == 0x0053f960 && target == 0x0053f990))
        cond.expr = "g_frame_fraction || (" + cond.expr + ")";
    // Keep the outgoing layer alive through the last fraction of a menu cross-fade.
    if (pc == 0x0011f9b4 || pc == 0x0011fb90 || pc == 0x00120d44 || pc == 0x00411074)
        cond.expr = "(g_frame_fraction > 0 && g_frame_fraction < 1) || (" + cond.expr + ")";
    if (pc == 0x0011b5c0 || pc == 0x0011b5fc) // The outgoing artwork is still visible for part of the last tick.
        cond.expr = "!(g_frame_fraction > 0 && g_frame_fraction < 1) && (" + cond.expr + ")";
    // CalcMsgMng may finish a panel, release it or start a script on the last tick.
    // Display steps only need the panel's visual clock.
    if (pc == 0x003a6eb0 || pc == 0x003a6f88 || pc == 0x003a709c || pc == 0x003a70d0)
        cond.expr = "g_frame_fraction || (" + cond.expr + ")";
    // Evaluate the last segment of a move or turn before snapping to its endpoint.
    if (pc == 0x003b9b94 || pc == 0x003b9ff0)
        cond.expr = "(g_frame_fraction > 0 && g_frame_fraction < 1) || (" + cond.expr + ")";
    const bool likely = is_likely(in.op);
    if (is_link(in.op)) {
        falls = true;
        const std::string call =
            reach(target, pc) == Reach::Unknown
                ? std::format("unknown_target({}, {});", hex32(pc), hex32(target))
                : std::format("{}{}(c);{}", kWriteBack, function_name(target), kReload);
        node_.call_targets.push_back(target);
        callees_.insert(target);
        // The link register is written whether or not the branch is taken; the condition is read first.
        if (likely)
            return join({std::format("{{ const bool t = {};{}", cond.expr, comment), ra(),
                         "if (t) {", slot, call, "} }"});
        // The call is several statements once registers are written back and loaded again.
        return join({std::format("{{ const bool t = {};{}", cond.expr, comment), ra(), slot,
                     ctx_.promoted ? "if (t) { " + call + " } }" : "if (t) " + call + " }"});
    }
    falls = true;
    const bool always = (in.op == Op::BEQ || in.op == Op::BEQL) && in.rs == 0 && in.rt == 0;
    if (always) {
        falls = false;
        return join({"// " + disassemble(in, pc), slot, go(target, pc, false)});
    }
    if (likely) {  // the slot runs only when the branch is taken
        return join({std::format("if ({}) {{{}", cond.expr, comment), slot, go(target, pc, false), "}"});
    }
    if (slot.empty()) return join({std::format("if ({}) {{{}", cond.expr, comment), go(target, pc, false), "}"});
    const int slot_writes = gpr_dest(slot_insn);
    bool conflict = cond.through_hook || slot_insn.op == Op::SYSCALL ||
                    (cond.reads_fp_condition && writes_fp_condition(slot_insn));
    for (const unsigned r : cond.reads)
        if (r != 0 && slot_writes == static_cast<int>(r)) conflict = true;
    if (!conflict)
        return join(
            {"// " + disassemble(in, pc), slot, std::format("if ({}) {{", cond.expr), go(target, pc, false), "}"});
    return join({std::format("{{ const bool t = {};{}", cond.expr, comment), slot, "if (t) {", go(target, pc, false),
                 "} }"});
}

std::vector<FunctionEmitter::Node> FunctionEmitter::statements() {
    for (u32 a = f_.start; a < f_.end; a += 4)
        if (analysis_.is_code(a)) code_.push_back(a);
    if (!f_.continuations.empty()) {
        // Emit the out-of-line blocks as local labels. A real call into the
        // same block still gets its own entry and its own return check.
        std::vector<u32> pending = f_.continuations;
        std::set<u32> seen{f_.start};
        while (!pending.empty()) {
            const u32 start = pending.back();
            pending.pop_back();
            if (!seen.insert(start).second) continue;
            const auto& part = analysis_.functions().at(start);
            for (u32 a = part.start; a < part.end; a += 4)
                if (analysis_.is_code(a)) code_.push_back(a);
            pending.insert(pending.end(), part.continuations.begin(), part.continuations.end());
        }
        std::ranges::sort(code_);
    }
    // Which addresses do branches reach? A delay slot reached that way also exists as an ordinary instruction.
    for (const u32 a : code_) {
        const Insn in = insn_at(a);
        if (has_delay_slot(in.op))
            for (const u32 t : internal_targets(a, in)) targets_.insert(t);
    }
    if (jump_to_entry()) targets_.insert(entry_);
    for (const u32 a : code_)
        if (is_slot(a) && targets_.contains(a)) slot_copies_.insert(a);
    for (const u32 a : code_)
        if (!is_slot(a) || slot_copies_.contains(a)) emitted_.push_back(a);

    std::vector<Node> nodes(emitted_.size());
    for (size_t i = 0; i < emitted_.size(); ++i) {
        const u32 a = emitted_[i];
        const Insn in = insn_at(a);
        node_ = Node{};
        spell_.fx = Effects{};
        std::string text;
        if (!has_delay_slot(in.op)) {
            text = insn_statement(a, in, !is_slot(a), true);
            if (in.op != Op::BREAK && in.op != Op::ERET) {
                const std::string next = flow_to(a + 4, a, i);
                if (!next.empty()) text += "\n" + next;
            }
        } else {
            bool falls = false;
            text = branch_group(a, in, falls);
            if (falls) text += flow_to(a + 8, a, i);
        }
        // Keep gameplay on committed ticks. Record the display paths as ordinary
        // control-flow edges so register promotion accounts for the skipped code.
        u32 visual_target = 0;
        switch (a) {
        case 0x001c8654: visual_target = 0x001cd48c; break; // project the active prompt, skip field events
        case 0x001f2324: visual_target = 0x001f2ec8; break; // Shuffle Time foreground
        case 0x001f2ed8: visual_target = 0x001f2ee0; break; // active keyframes without changing the camera
        case 0x001f2ef0: visual_target = 0x001f2ef8; break; // update card poses
        case 0x001f2f08: visual_target = 0x001f2f20; break; // leave battle state alone
        case 0x00253a98: visual_target = 0x00253ac8; break; // animation clock
        case 0x00253af8: visual_target = 0x00254824; break; // pose and particle loop without selection or rewards
        case 0x00254864: visual_target = 0x00254b6c; break;
        case 0x0027cc4c: visual_target = 0x0027cc8c; break; // battle unit paths
        case 0x0027cc94: visual_target = 0x0027cca4; break; // camera
        case 0x0027ccac: case 0x0027ccd0: visual_target = 0x0027ccd8; break;
        case 0x0028658c: visual_target = 0x002865fc; break; // skip action transitions
        case 0x00286618: visual_target = 0x00286838; break; // model transform
        case 0x0028699c: case 0x002872d0: visual_target = 0x002873bc; break; // next unit
        case 0x0031f5d8: visual_target = 0x0031f6bc; break; // model updated, leave both sound cue timers to the full tick
        case 0x003a7044: visual_target = 0x003a7064; break; // clamp opacity to zero, leave release to the full tick
        case 0x003a8470: visual_target = 0x003a8488; break; // panel to cursor, skip input and message commands
        case 0x003ba05c: visual_target = 0x003ba69c; break; // transforms to active EPL updates, skipping cues
        case 0x003ba768: visual_target = 0x003baa3c; break; // finish after the effects, before script events
        }
        if (visual_target)
            text = "if (g_frame_fraction) { " + go(visual_target, a, false) + " }\n" + text;
        // The two terminal markers have independent delays, then clamp at 23.
        // Only the iteration that incremented the clock can sample a new age.
        if (a == 0x00448164) text = "marker_advanced = false;\n" + text;
        if (a == 0x00448194) text = "marker_advanced = true;\n" + text;
        // The projected character shadow eases toward the light. Scale its
        // blend only after the game has chosen the angular limit for this tick.
        if (a == 0x00315498) {
            const auto blend = spell_.scalar(kResFpr + 20);
            text = spell_.put_scalar(kResFpr + 20, "frame_step(" + blend + ")") + "\n" + text;
        }
        if (a == 0x0028658c || a == 0x002a4790) {
            const bool camera = a == 0x002a4790;
            text = std::format("if (g_frame_fraction) p3fes::system::motion::battle_pose(static_cast<u32>({}), {});\n",
                               camera ? "0" : spell_.gpr(20), camera) + text;
        }
        if (!text.empty() && text.back() != '\n') text += '\n';
        // The diagnostic build looks for an interrupt at the start of every basic block: the first statement,
        // every branch target and every statement after a branch or call.
        if (ctx_.block_safe_points && i > 0 &&
            (targets_.contains(a) || has_delay_slot(insn_at(emitted_[i - 1]).op))) {
            text = std::format("{{ {}safe_point(c, {}); }}\n", kWriteBack, hex32(a)) + text;
            if (primary_) ++state_.report.back_edges;
        }
        node_.text = std::move(text);
        node_.fx = spell_.fx;
        writes_ |= node_.fx.writes;
        nodes[i] = std::move(node_);
    }
    return nodes;
}

// The first pass needs register uses and call edges only. Register reloads
// cannot be finalised until the summaries of all callees are known.
FunctionSummary FunctionEmitter::summary() {
    const auto nodes = statements();
    RegSet wide, split;
    std::array<u32, kResCount> halves{}, wholes{};
    for (const Node& n : nodes) {
        wide |= n.fx.wide;
        count_register_uses(n.text, halves, wholes);
    }
    for (unsigned res = 0; res < kResFpr; ++res)
        if (wide.test(res) && halves[res] > wholes[res]) split.set(res);
    return {writes_, split, std::vector<u32>(callees_.begin(), callees_.end()), opaque_};
}

GeneratedFunction FunctionEmitter::run() {
    const auto nodes = statements();
    if (jump_to_entry()) used_.insert(entry_);

    const Assembled assembled = assemble(nodes);
    GeneratedFunction out;
    out.address = entry_;
    out.container = f_.start;
    out.instructions = static_cast<u32>(code_.size());
    std::string& text = out.text;
    text = std::format("// guest function 0x{:08x}{}, {} instructions\n", f_.start,
                       primary_ ? std::string() : std::format(" entered at 0x{:08x}", entry_), code_.size());
    text += std::format("void {}(Context& c) {{\n", function_name(entry_));
    if (uses_ra0_) text += "P3FES_RA0(c);\n";
    // The safe point comes before the registers are loaded: nothing is written back yet.
    text += ctx_.block_safe_points ? std::format("safe_point(c, {});\n", hex32(entry_))
                                   : std::format("poll(c, {});\n", hex32(entry_));
    // The start of the active task list, before its first update (knowledge/frame_rate.md).
    if (entry_ == 0x00194100) text += "if (g_frame_hook) g_frame_hook(c);\n";
    // The result slide and the level-up panels have independent lifetimes.
    // Run their layout functions in draw order, skipping input, rewards and scripts.
    if (entry_ == 0x001ef7f0)
        text += std::format("if (g_frame_fraction) {{\n"
                            "    const u32 panel = peek<u32>(ea(c.gpr[28].lo, -0x49e0));\n"
                            "    if (panel && (peek<u32>(panel) & 3) == 3 && peek<u32>(panel + 0x2668) < 10) {}(c);\n"
                            "    {}(c);\n    {}(c);\n    {}(c);\n"
                            "    c.gpr[2].lo = 0; return;\n"
                            "}}\n", function_name(0x00236390), function_name(0x00263170),
                            function_name(0x00275bc0), function_name(0x002770f0));
    // The Shuffle Time controller queues the selected card's effect on layer 7
    // while bit 0x800 is set (0x001f6034 and 0x001f9064). Display steps bypass
    // that controller. Run just the existing effect before the card layout.
    if (entry_ == 0x001f2300 && info_.starts.contains(0x001f9c60))
        text += std::format("if (g_frame_fraction) {{\n"
                            "    const u32 shuffle = peek<u32>(ea(c.gpr[28].lo, -0x4a10));\n"
                            "    if (shuffle && (peek<u32>(shuffle) & 0x800)) {{\n"
                            "        Context effect = c;\n"
                            "        {}(effect);\n"
                            "    }}\n"
                            "}}\n", function_name(0x001f9c60));
    // The shop controller starts the next Maestro clip before the background draws. Display steps skip
    // that controller. Run its visual timeline on the first background task's shared data, before Maestro.
    if (entry_ == 0x00401210 && info_.starts.contains(0x00400e90))
        text += std::format("if (g_frame_fraction) {{\n"
                            "    Context background = c;\n"
                            "    background.gpr[4].lo = peek<u32>(ea(c.gpr[4].lo, 0x3c));\n"
                            "    {}(background);\n"
                            "}}\n", function_name(0x00400e90));
    // The two camp exit paths subtract one (0x11b5b8) or four (0x11b5f4)
    // before calling the same draw routine. Sample the countdown once, while
    // the return address still identifies the caller. A fast step can pass zero.
    if (entry_ == 0x0011d6d0)
        text += "float camp_remaining = 0.f;\n"
                "if (g_frame_fraction) {\n"
                "    const float step = c.gpr[31].lo == 0x0011b618 ? 4.f : 1.f;\n"
                "    camp_remaining = peek<s32>(ea(c.gpr[4].lo, 4)) + step * (1.f - g_frame_fraction);\n"
                "    if (camp_remaining < 0.f) camp_remaining = 0.f;\n"
                "}\n";
    // A code patch or a jump can enter another copy of either function in the middle, where these start at rest.
    else if (assembled.body.contains("camp_remaining")) text += "float camp_remaining = 0.f;\n";
    if (assembled.body.contains("glyph_alpha")) text += "u32 glyph_alpha = 0;\n";
    if (assembled.body.contains("marker_advanced")) text += "bool marker_advanced = false;\n";
    if (entry_ == 0x0018b700)
        text += "if (g_frame_fraction) p3fes::system::motion::panel_clock(static_cast<u32>(c.gpr[4].lo));\n";
    // Footsteps, menu sound cues and the sprite file queue run once per committed tick.
    // 2D Draw Begin pumps the queue at 0x00198abc before the separate sprite draw.
    if (entry_ == 0x001da020 || entry_ == 0x0010a4e0 || entry_ == 0x001120c0)
        text += "if (g_frame_fraction) return;\n";
    // The native particle bridge consumes the source clusters directly. The
    // PS2 instancer would build a second set of vertices no display pass reads.
    if (entry_ == 0x004861b0)
        text += "if (g_frame_fraction) { c.gpr[2].lo = 1; return; }\n";
    // An observed function calls its native first, with the registers it was called with (they are in the context).
    if (primary_ && entry_ == f_.start)
        if (const auto observed = info_.observed.find(f_.start); observed != info_.observed.end())
            text += std::format("p3fes::system::profiled::{}(c);\n", observed->second->native);
    text += assembled.declarations;
    if (jump_to_entry()) {
        text += std::format("goto {};\n", label_name(entry_));
    }
    text += assembled.body;
    text += "}\n";
    for (const u32 label : used_)
        if (!std::ranges::binary_search(emitted_, label))
            fail("internal error: function 0x{:08x} jumps to 0x{:08x}, which has no statement", f_.start, label);
    return out;
}

FunctionEmitter::Assembled FunctionEmitter::assemble(const std::vector<Node>& nodes) {
    Assembled out;
    std::map<u32, size_t> index;  // the node of each address
    for (size_t i = 0; i < emitted_.size(); ++i) index.emplace(emitted_[i], i);

    if (!ctx_.promoted) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            if (used_.contains(emitted_[i])) out.body += std::format("{}:;\n", label_name(emitted_[i]));
            out.body += resolve_tokens(nodes[i].text, Layout{});
        }
        return out;
    }

    // The registers the function uses get a local each, loaded when the function starts.
    RegSet used;
    Layout layout;
    layout.split = ctx_.split;
    for (const Node& n : nodes) {
        used |= n.fx.reads | n.fx.writes;
        layout.wide |= n.fx.wide;
    }
    for (unsigned res = 0; res < kResCount; ++res)
        if (used.test(res)) out.declarations += declare_local(res, layout) + "\n";
    // Which registers may have been written since the function started or since the last write-back, at the start
    // of each node: a forward may-analysis over the flow graph. Writing back more than that is harmless (a local
    // always holds the register's value), writing back less would lose a store.
    std::vector<RegSet> dirty(nodes.size());
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = 0; i < nodes.size(); ++i) {
            const RegSet after = nodes[i].clears ? RegSet{} : dirty[i] | nodes[i].fx.writes;
            for (const u32 target : nodes[i].edges) {
                const auto it = index.find(target);
                if (it == index.end()) fail("internal error: an edge to 0x{:08x}, which has no statement", target);
                const RegSet merged = dirty[it->second] | after;
                if (merged != dirty[it->second]) {
                    dirty[it->second] = merged;
                    changed = true;
                }
            }
        }
    }

    // A reload must cover everything this node or a successor can read, write
    // or write back. Propagate these sets backwards once for the whole graph
    // instead of walking all reachable nodes separately for each call.
    std::vector<RegSet> needed(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        dirty[i] |= nodes[i].fx.writes;
        needed[i] = nodes[i].fx.reads | dirty[i];
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = nodes.size(); i-- > 0;) {
            const RegSet before = needed[i];
            for (const u32 target : nodes[i].edges) needed[i] |= needed[index.at(target)];
            if (needed[i] != before) changed = true;
        }
    }

    for (size_t i = 0; i < nodes.size(); ++i) {
        if (used_.contains(emitted_[i])) out.body += std::format("{}:;\n", label_name(emitted_[i]));
        std::string writeback, reload;
        if (nodes[i].text.contains(kWriteBack)) {
            for (unsigned res = 0; res < kResCount; ++res)
                if (dirty[i].test(res) && res != kResVf) writeback += writeback_local(res, layout) + " ";
        }
        if (nodes[i].text.contains(kReload)) {
            // Only what the callee can change needs loading again: every other register still holds, in the
            // context, the value the local was just written back with (or never changed).
            RegSet changed;
            if (nodes[i].opaque || nodes[i].call_targets.empty()) {
                changed.set();
            } else {
                for (const u32 target : nodes[i].call_targets) changed |= info_.writes_of_call(target);
            }
            const RegSet reloads = needed[i] & changed;
            for (unsigned res = 0; res < kResCount; ++res)
                if (reloads.test(res)) reload += reload_local(res, layout) + " ";
        }
        out.body += resolve_tokens(nodes[i].text, layout, writeback, reload);
    }
    return out;
}

}  // namespace

void summarize_functions(ProgramInfo& info) {
    // Find what each function writes and which 128-bit registers it mostly uses by halves.
    for (const auto& [start, f] : info.analysis.functions()) {
        if (const auto bound = info.bound.find(start); bound != info.bound.end()) {
            // A bound function's body is never run: a call to it changes what its row says it writes, or everything
            // (a native may write any register, and a native that stops writes none the caller can see).
            FunctionSummary summary;
            summary.opaque = bound->second->writes_all;
            summary.writes = bound->second->writes_all ? RegSet{} : bound->second->writes;
            info.summaries.emplace(start, summary);
            continue;
        }
        ProgramState discarded;
        FunctionEmitter first(info, discarded, f, start, info.ctx);
        info.summaries.emplace(start, first.summary());
    }
    // What a call to a function can change: what it writes and what its callees write, whatever they call.
    RegSet all;
    all.set();
    for (const auto& [start, summary] : info.summaries)
        info.callee_writes[start] = summary.opaque ? all : summary.writes;
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& [start, summary] : info.summaries) {
            RegSet writes = info.callee_writes[start];
            for (const u32 callee : summary.callees) writes |= info.writes_of_call(callee);
            if (writes != info.callee_writes[start]) {
                info.callee_writes[start] = writes;
                changed = true;
            }
        }
    }
}

namespace {

// The thunk of a bound function: the guest function's address calls native code and its body is not run.
GeneratedFunction emit_thunk(const BindingRow& row, const Function& f, ProgramState& state) {
    GeneratedFunction out;
    out.address = out.container = f.start;
    out.instructions = 0;  // nothing of the guest function is translated
    ++state.report.bound_functions;
    state.report.bound_instructions += f.instructions;
    std::string body;
    if (row.kind == "native" || row.kind == "iop") {
        body = std::format("    p3fes::system::profiled::{}(c);\n", row.native);
        // A partial step can issue draws, but an external effect must wait for the complete tick.
        if (!row.native.starts_with("rw_") && !row.native.starts_with("game_") && row.native != "sky_queue_run")
            body = std::format("    require_full_tick({});\n", hex32(f.start)) + body;
    } else if (row.kind == "unbound")
        body = std::format("    unbound_function(c, {}, {:?});\n", hex32(f.start), row.name);
    else
        body = "    // intentionally empty (knowledge/platform-bindings.tsv)\n    (void)c;\n";
    out.text = std::format("// guest function 0x{:08x} bound: {} ({}, {})\nvoid {}(Context& c) {{\n{}}}\n", f.start,
                           row.name, row.kind, row.library, function_name(f.start), body);
    return out;
}

}  // namespace

GeneratedFunction emit_function(const ProgramInfo& info, ProgramState& state, const Function& f, u32 entry) {
    // The thunk replaces the function's own entry. An address inside its range that other code branches to (a
    // tail jump into the end of what the analysis took for one function) keeps the translated original.
    if (const auto bound = info.bound.find(f.start); bound != info.bound.end() && entry == f.start)
        return emit_thunk(*bound->second, f, state);
    EmitContext ctx = info.ctx;
    if (ctx.promoted) ctx.split = info.summaries.at(f.start).split;
    return FunctionEmitter(info, state, f, entry, ctx).run();
}

}  // namespace p3fes::ee
