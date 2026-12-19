#include "recompiler/recompile.h"

#include <chrono>
#include <print>

#include "common/sha256.h"
#include "install/disc.h"
#include "recompiler/emit.h"
#include "recompiler/flags.h"

namespace p3fes {

EeImage load_executable(const Paths& paths) {
    if (!fs::exists(paths.executable()))
        fail("{} is missing: run p3fes-tool extract first", display(paths.executable()));
    std::vector<u8> bytes = read_file(paths.executable());
    if (hex(Sha256::of(bytes)) != supported::kElfSha256)
        fail("{} is not the supported executable: run p3fes-tool extract again", display(paths.executable()));
    return EeImage(std::move(bytes));
}

namespace {

std::string address(u32 v) { return std::format("0x{:08x}", v); }

void write_flag_sites(JsonWriter& out, std::string_view key, const std::vector<ee::FlagSite>& sites) {
    out.key(key).begin_array();
    for (const ee::FlagSite& s : sites) {
        out.begin_object().field("pc", address(s.pc)).field("function", address(s.function));
        out.field("register", s.reg);
        if (!s.use.empty()) out.field("use", s.use);
        out.end_object();
    }
    out.end_array();
}

void write_flag_consumers(JsonWriter& out, const ee::FlagConsumers& c, const ee::FlagPlan& plan) {
    out.key("flag_consumers").begin_object();
    write_flag_sites(out, "cfc1_fcr31", c.fcr31_reads);
    write_flag_sites(out, "ctc1_fcr31", c.fcr31_writes);
    out.field("bc1_sites", c.fp_condition_reads.size()).field("c_cond_sites", c.fp_condition_writes);
    out.field("fpu_arithmetic_sites", c.fp_arithmetic_sites);
    write_flag_sites(out, "cfc2_status", c.vu_status_reads);
    write_flag_sites(out, "cfc2_mac", c.vu_mac_reads);
    write_flag_sites(out, "cfc2_clip", c.vu_clip_reads);
    write_flag_sites(out, "ctc2_flags", c.vu_status_writes);
    out.key("cfc2_sites_by_register").begin_object();
    for (const auto& [reg, count] : c.cfc2_by_register) out.field(std::to_string(reg), count);
    out.end_object();
    out.key("ctc2_sites_by_register").begin_object();
    for (const auto& [reg, count] : c.ctc2_by_register) out.field(std::to_string(reg), count);
    out.end_object();
    out.field("vu0_flag_updating_sites", c.vu_flag_sites).field("vclip_sites", c.vu_clip_sites);
    out.field("vu0_division_sites", c.vu_division_sites);
    out.key("computed_in_lazy_mode").begin_object();
    out.field("fcr31_condition_bit", true).field("fcr31_cause_and_sticky_bits", plan.fpu_exceptions);
    out.field("vu0_mac", plan.vu_mac).field("vu0_status", plan.vu_status).field("vu0_clip", plan.vu_clip);
    out.end_object();
    out.end_object();
}

void write_forms(JsonWriter& out, std::string_view key, const std::vector<ee::FormCount>& forms) {
    out.key(key).begin_array();
    for (const ee::FormCount& f : forms)
        out.begin_object()
            .field("form", f.mnemonic)
            .field("count", f.count)
            .field("first", address(f.first_pc))
            .end_object();
    out.end_array();
}

}  // namespace

int recompile_command(const Paths& paths, const RecompileOptions& options, JsonWriter& out) {
    const auto started = std::chrono::steady_clock::now();
    const auto seconds = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    };
    ee::EmitOptions emit_options;
    emit_options.shard_kib = options.shard_kib;
    emit_options.promote = options.promote;
    emit_options.exact_flags = options.exact_flags;
    emit_options.block_safe_points = options.block_safe_points;
    // The functions native code stands in for (hand-written; extract and census never touch it).
    const Bindings bindings = load_bindings(paths.knowledge / "platform-bindings.tsv");
    emit_options.bindings = &bindings;
    EeImage elf = load_executable(paths);
    std::set<u32> original_entries;
    if (options.patches) {
        const ee::Analysis original(elf);
        for (const auto& [start, f] : original.functions()) original_entries.insert(start);
    }
    const auto callbacks = options.patches ? options.patches->prepare(elf) : std::vector<u32>{};
    std::println(stderr, "Analysing the executable");
    const ee::Analysis analysis(elf, false, callbacks, original_entries);
    // Classify every patch against the actual translated control flow, including
    // helper routines placed in unused data. Only genuine data reaches the
    // per-frame writer. Conditional changes to instructions are unsupported.
    std::vector<u8> code;
    if (options.patches) {
        for (const auto& write : options.patches->writes) {
            bool instruction = false;
            for (u32 a = write.address & ~3u; a < write.address + write.bytes.size(); a += 4)
                instruction |= analysis.is_code(a);
            if (instruction && write.test.width) fail("Conditional code patch at 0x{:08x}", write.address);
            code.push_back(instruction ? 1 : 0);
        }
    }
    const bool reached_ok = analysis.undecodable().empty() && analysis.unresolved_jumps().empty() &&
                            analysis.bad_targets().empty();
    if (options.tests && reached_ok) {
        std::println(stderr, "Writing data/local/generated_tests ({:.1f} s)", seconds());
        const ee::TestStats stats = ee::write_tests(analysis, paths.local / "generated_tests", emit_options);
        out.begin_object().field("ok", true).field("stage", "tests");
        out.field("directory", display(paths.local / "generated_tests"));
        out.field("instruction_forms", stats.forms).field("forms_in_reached_code", stats.reached_forms);
        out.field("branch_group_tests", stats.branch_tests).field("source_bytes", stats.bytes);
        out.field("seconds", seconds()).end_object();
        return 0;
    }
    std::println(stderr, "Translating {} functions ({:.1f} s)", analysis.functions().size(), seconds());
    const ee::Program program = ee::emit_program(analysis, emit_options);
    const ee::EmitReport& r = program.report;
    const double analysed = seconds();

    u64 instructions = 0, jump_table_entries = 0;
    for (const auto& [start, f] : analysis.functions()) instructions += f.instructions;
    for (const ee::JumpTable& t : analysis.jump_tables()) jump_table_entries += t.targets.size();

    ee::WriteStats written;
    const bool ok = reached_ok && r.unsupported.empty() && r.unknown_targets.empty() && r.bindings_not_functions.empty();
    if (options.generate && ok) {
        std::println(stderr, "Writing translated functions ({:.1f} s)", seconds());
        written = ee::write_program(program, options.output.empty() ? paths.local / "generated" : options.output, emit_options);
        if (options.patches) write_file(options.output / "instructions.bin", code);
    }

    out.begin_object();
    out.field("ok", ok).field("stage", options.tests ? "tests" : options.generate ? "all" : "analysis");
    out.field("executable_sha256", supported::kElfSha256);

    // Binding coverage is reported apart from the translated code: how much of the executable native code
    // replaces, and what stops are left.
    {
        std::map<std::string, u32> by_kind;
        u32 functions = 0, kernel_calls = 0;
        for (const BindingRow& row : bindings.rows) {
            ++by_kind[row.kind];
            (row.is_kernel_call ? kernel_calls : functions) += 1;
        }
        out.key("bindings").begin_object();
        out.field("file", "knowledge/platform-bindings.tsv").field("rows", bindings.rows.size());
        out.field("guest_functions", functions).field("kernel_calls", kernel_calls);
        out.key("rows_by_kind").begin_object();
        for (const auto& [kind, n] : by_kind) out.field(kind, n);
        out.end_object();
        out.field("functions_replaced_by_thunks", r.bound_functions);
        out.field("guest_instructions_not_translated", r.bound_instructions);
        out.field("guest_instructions_translated", instructions - r.bound_instructions);
        out.key("addresses_that_are_not_function_starts").begin_array();
        for (const u32 a : r.bindings_not_functions) out.value(address(a));
        out.end_array();
        // Addresses inside a bound function's range that other code reaches: they keep the translated original.
        out.key("branches_into_the_range_of_bound_functions").begin_array();
        for (const ee::Landing& l : r.landings_in_bound)
            out.begin_object().field("pc", address(l.pc)).field("target", address(l.target)).end_object();
        out.end_array();
        out.end_object();
    }
    out.key("analysis").begin_object();
    out.field("functions", analysis.functions().size()).field("instructions", instructions);
    out.field("code_start", address(analysis.code_start())).field("code_end", address(analysis.code_end()));
    out.field("jump_tables", analysis.jump_tables().size()).field("jump_table_entries", jump_table_entries);
    out.field("jalr_sites", analysis.indirect_calls().size()).field("syscall_sites", analysis.syscalls().size());
    out.field("undecodable", analysis.undecodable().size()).field("bad_targets", analysis.bad_targets().size());
    out.key("undecodable_sites").begin_array();
    for (const auto& site : analysis.undecodable())
        out.begin_object().field("pc", address(site.pc)).field("word", address(site.word)).end_object();
    out.end_array();
    out.key("bad_target_sites").begin_array();
    for (const auto& [pc, target] : analysis.bad_targets()) {
        out.begin_object().field("pc", address(pc)).field("target", address(target));
        if (elf.contains(pc, 4)) out.field("word", address(elf.word(pc)));
        out.end_object();
    }
    out.end_array();
    out.key("pointer_jumps").begin_array();
    for (const ee::PointerJump& p : analysis.pointer_jumps()) {
        out.begin_object().field("pc", address(p.pc));
        if (p.variable) out.field("variable", address(p.variable));
        else out.field("member", p.member);
        out.end_object();
    }
    out.end_array();
    out.key("unresolved_jumps").begin_array();
    for (const ee::UnresolvedJump& u : analysis.unresolved_jumps())
        out.begin_object().field("pc", address(u.pc)).field("word", address(elf.word(u.pc))).field("reason", u.reason).end_object();
    out.end_array();
    out.end_object();

    const ee::FlagConsumers flag_consumers = ee::find_flag_consumers(analysis);
    write_flag_consumers(out, flag_consumers, ee::plan_flags(flag_consumers));

    out.key("translation").begin_object();
    write_forms(out, "unsupported_forms", r.unsupported);
    write_forms(out, "stops_by_design", r.stops_by_design);
    out.field("return_sites_with_check", r.return_sites).field("jump_table_switches", r.jump_table_switches);
    out.field("indirect_dispatches", r.indirect_dispatches).field("indirect_calls", r.indirect_calls);
    out.field("link_register_calls", r.link_register_calls).field("hardware_sites", r.hardware_sites);
    out.field("loop_back_edge_safe_points", r.back_edges);
    out.key("context_accesses").begin_object();
    out.field("loads", r.context_loads).field("stores", r.context_stores);
    out.field("most_in_one_function", r.most_context_accesses);
    out.field("note", "an estimate from the generated text: sites that read or write a context field");
    out.end_object();
    out.field("extra_entries", r.extra_entries.size()).field("fall_throughs", r.fall_throughs.size());
    out.field("branch_targets_inside_other_functions", r.landings.size());
    out.key("landings").begin_array();
    for (const ee::Landing& l : r.landings)
        out.begin_object()
            .field("pc", address(l.pc))
            .field("target", address(l.target))
            .field("function", address(l.container))
            .end_object();
    out.end_array();
    out.key("extra_entry_addresses").begin_array();
    for (const u32 a : r.extra_entries) out.value(address(a));
    out.end_array();
    out.key("fall_through_functions").begin_array();
    for (const ee::FallThrough& f : r.fall_throughs)
        out.begin_object()
            .field("function", address(f.function))
            .field("next", address(f.next))
            .field("next_is_function", f.next_is_function_start)
            .end_object();
    out.end_array();
    out.key("unknown_targets").begin_array();
    for (const u32 a : r.unknown_targets) out.value(address(a));
    out.end_array();
    out.field("seconds", analysed);
    out.end_object();

    if (options.generate && ok) {
        out.key("generated").begin_object();
        out.field("directory", display(options.output.empty() ? paths.local / "generated" : options.output))
            .field("shard_kib", options.shard_kib);
        out.field("shards", written.shards).field("functions", program.functions.size());
        out.field("guest_instructions", written.guest_instructions).field("source_bytes", written.source_bytes);
        out.field("files_written", written.files_written).field("files_unchanged", written.files_unchanged);
        out.field("files_removed", written.files_removed).field("seconds", seconds());
        out.end_object();
    }
    out.end_object();
    return ok ? 0 : 1;
}

}  // namespace p3fes
