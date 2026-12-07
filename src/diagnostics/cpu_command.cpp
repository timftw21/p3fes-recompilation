#include "diagnostics/cpu_command.h"

#include <print>

#include "diagnostics/cpu_check.h"

namespace p3fes {

std::string h64(u64 v) { return std::format("0x{:x}", v); }

int cpu_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    const auto has = [&](const char* name) { return options.contains(name); };
    CpuOptions o;
    if (has("cases")) o.cases = static_cast<u32>(std::stoul(options.at("cases")));
    if (has("sample")) o.sample = static_cast<u32>(std::stoul(options.at("sample")));
    if (has("seed")) o.seed = std::stoull(options.at("seed"));
    if (has("only")) o.only = static_cast<u32>(std::stoul(options.at("only"), nullptr, 16));
    if (has("iterations")) o.iterations = static_cast<u32>(std::stoul(options.at("iterations")));
    if (has("repeat")) o.repeat = static_cast<u32>(std::stoul(options.at("repeat")));
    o.detail = has("detail");
    o.leaf_only = has("leaf-only");
    if (!has("unicorn") && !has("unicorn-functions") && !has("model") && !has("mmi") && !has("bench") &&
        !has("signatures"))
        fail("cpu wants one of --unicorn, --unicorn-functions, --model, --mmi, --bench, --signatures");

    u64 mismatches = 0;
    out.begin_object();
    if (has("unicorn")) {
        std::println(stderr, "Checking the instruction forms and branch groups against Unicorn");
        out.key("unicorn").begin_object();
        mismatches += run_unicorn_forms(paths, o, out);
        out.end_object();
    }
    if (has("unicorn-functions")) {
        std::println(stderr, "Checking whole functions against Unicorn");
        out.key("unicorn_functions").begin_object();
        mismatches += run_unicorn_functions(paths, o, out);
        out.end_object();
    }
    if (has("model")) {
        std::println(stderr, "Checking the float paths against the exact model");
        out.key("model").begin_object();
        mismatches += run_model_checks(paths, o, out);
        out.end_object();
    }
    if (has("model") || has("mmi")) {
        std::println(stderr, "Checking the MMI helpers against the scalar reference");
        out.key("mmi").begin_object();
        mismatches += run_mmi_checks(o, out);
        out.end_object();
        std::println(stderr,
                     "Checking the quadword, COP0, shift-amount and no-op instructions against their definitions");
        out.key("r5900_references").begin_object();
        mismatches += run_r5900_checks(o, out);
        out.end_object();
    }
    if (has("signatures")) {
        std::println(stderr, "Running every function once and hashing what it leaves behind");
        out.key("signatures").begin_object();
        run_signatures(paths, o, out);
        out.end_object();
    }
    if (has("bench")) {
        std::println(stderr, "Timing the translated functions");
        out.key("bench").begin_object();
        run_bench(paths, o, out);
        out.end_object();
    }
    out.field("mismatches", mismatches).field("ok", mismatches == 0);
    out.end_object();
    return mismatches == 0 ? 0 : 1;
}

}  // namespace p3fes
