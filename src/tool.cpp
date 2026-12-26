// p3fes-tool: install, recompilation and diagnostics (DESIGN.txt section 8).
//
// Every command is non-interactive, prints progress to stderr, prints a JSON result to stdout (also saved
// in data/local/reports/<command>.json) and exits with:
//   0 success, 1 a check failed or the input is unsupported, 2 usage error, 3 internal error.

#include <chrono>
#include <cstring>
#include <print>
#include <ranges>

#include "common/cpu.h"
#include "common/file.h"
#include "common/json.h"
#include "common/sha256.h"
#include "cpu/selftest.h"
#include "cpu/stop.h"
#include "diagnostics/boot_plan.h"
#include "diagnostics/cpu_command.h"
#include "diagnostics/run.h"
#include "diagnostics/vu1_programs.h"
#include "diagnostics/movie_command.h"
#include "diagnostics/perf_command.h"
#include "install/assets.h"
#include "install/disc.h"
#include "install/install.h"
#include "mods/mods.h"
#include "recompiler/census.h"
#include "recompiler/bindings.h"
#include "recompiler/ee_analysis.h"
#include "recompiler/elf.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/r5900.h"
#include "recompiler/recompile.h"
#include "recompiler/vu.h"

using namespace p3fes;

namespace {

constexpr const char* kUsage = R"(usage: p3fes-tool <command> [options]

commands:
  selftest   check the hashing and the R5900 and VU decoders against known answers
  verify     check the disc image (size, layout, SHA-256) without writing anything
  extract    verify, unpack the executable, SYSTEM.CNF and the IOP modules into data/local/disc, and record
             the disc's identity, every file's SHA-256 and the IOP modules in knowledge/
               --file <container>:<path> --to <file>   unpack one file instead (container: disc, BTL.CVM,
                                                       BGM.CVM or DATA.CVM)
  census     find the executable's code, name what the evidence names, count instructions, kernel calls,
             hardware accesses and VU microcode, and survey the CVM archives' assets, into knowledge/
             --movies                        refresh only the movie table from the indexed disc files
  inspect    --address <hex> [--count <n>]   disassemble around an address and name its function
             --function <hex>                disassemble a whole function
             --vu <hex> [--count <n>]        disassemble VU microcode
             --vu-programs                   index upload references and arithmetic across the VU1 census
             --data <hex> [--count <n>]      the image's bytes as rows of four words and text (n rows of 16 bytes)
             --callers <hex>                 every call, tail jump, address built in code and data word that
                                             refers to a function, with the constant arguments at each call
             --file <container>:<path>       a file's place, size and first bytes
  recompile  --stage analysis|generate|all|tests   analysis (default): find the code and report what the
             generator would emit; generate (or all): also write the C++ guest library to data/local/generated;
             tests: write the generated CPU check functions to data/local/generated_tests
               --shard-kib <n>               guest code per shard (default 32)
               --promote on|off              keep each function's registers in locals (default on) or in the context
               --flags lazy|exact            compute only the arithmetic flags reached code reads (default lazy) or
                                             all of them
               --safe-points back-edges|blocks   where interrupts are delivered: at loop back-edges and function
                                             entries (default), or at the start of every basic block (diagnostic)
  movie      --file <path> [--frames <n,n,...>] [--dir <folder>]
                                             decode a Sofdec movie of the disc with FFmpeg and write the chosen frames
                                             as PNGs (data/local/screenshots/movies/); reports the frame and audio counts
  cpu        --unicorn                       run each shared MIPS form and branch group in the translated code and
                                             in Unicorn and compare (--cases <n>, default 100)
             --unicorn-functions             compare whole translated leaf functions with Unicorn running the
                                             original bytes (--sample <n>, default 200; --only <hex address>)
             --model                         compare the float fast paths with the exact model, and the MMI
                                             helpers with a scalar reference (--cases <n>)
             --bench                         time the translated functions with fixed inputs (--iterations <n>,
                                             --repeat <n>, --leaf-only, --detail for every function)
             --signatures                    run every function once from fixed inputs and hash what it leaves
                                             behind, to compare two builds of the generated code
  boot       --plan [--top <n>]              the static boot path as ranked queues: the kernel calls it makes, the
                                             library functions that reach the IOP (RPC calls by server id and
                                             function number) and the hardware frontier by function, each with its
                                             binding status (knowledge/platform-bindings.tsv); --top is the length
                                             of the merged queue of next stops
  mods       --dir <folder>                  check mod folders and ZIPs and list replacements in load order
  run        --headless [--seconds <n>] [--virtual-seconds <n>] [--frames <n>] [--trace-calls]
                                             run the generated code from the entry point on the native kernel and
                                             report how it ended (a named stop), with the threads, interrupt
                                             handlers, kernel calls and virtual time
                                             --frames ends the run after the Nth present (the game showing a new
                                             display buffer) with the reason frames and the frame summary;
                                             --trace-calls counts the targets of indirect calls in the report
             --screenshots [<n,n,...|last>]  write PNGs of the presented display buffer at those presents (the last
                                             when none is named; 4:3, and
                                             the native image next to it) to data/local/screenshots/
             --screenshot-every <n>          and of every nth present
             --input <file>                  port 1's DualShock 2 follows a script (system/input_script.h):
                                             "<frame> press cross start for 3 frames", "<frame> hold up", "<frame> release
                                             up", "<frame> stick lx 255", "<frame> stick left 128 0"
             --card-seed <folder>            the scratch memory card's slot 1 starts with a copy of the save folders
                                             in <folder> (a copy of data/user/memcards/slot1): load a save headless
             --skip-opening                  go straight to the title screen after the memory card check
             --vu-usage                      count VU1 uploads, starts and resumes without executing microprograms
             --mods <folder>                 enable mod folders and ZIPs in alphabetical order
             --vu-census                     run every VIF1 transfer through the tool-only VU1 reference machine and
                                             list the microprograms that ran (knowledge/vu1_programs.md, "Checks")
             --vu-check                      ... and compare each vertex they kicked with the vertex shader's model:
                                             exit 1 when none was compared or one on the screen differs. Both exit 1
                                             for a VIF1 code or an instruction the machine does not know
             --vu-check-from <n>, --vu-check-every <n>   compare only from present n on, or 12 presents in every n
             --vu-check-length <n>           presents per sample including one for the previous draw list (minimum 2)
             --stop-on-opaque                a transfer of GS packets whose builder is not bound ends the run naming
                                             its sender (the stop reason opaque_transfer)
             --no-render, --warp, --d3d-debug   skip the renderer, force WARP, enable the D3D11 debug layer
             --scale <n>                     draw at n times the native resolution (1 to 8; an enhancement, R-SCALE:
                                             screenshots and fingerprints are of the scaled image)
             --widescreen                    16:9 (an enhancement, G-WIDE and R-WIDE): the display cameras widened,
                                             2D kept in the 4:3 area, screenshots and fingerprints at 16:9
             --anisotropy <n>                anisotropic texture filtering on meshes (1 off, 2, 4, 8 or 16)
             --msaa <n>                      multisample 3D edges (1 off, 4 or 8 samples)
             --fxaa                          smooth edges in the final picture, including captures
             --fps <hz> [--fps-from <tick>]  run higher-rate movement and drawing after this original game tick
             --ticks <n>                     end after n original ticks at any rate (input scripts also count ticks)
             --frame-audit [<first tick>]    list active tasks and recurring time steps, measure additional motion
                                             and fingerprint the original updates. Use --no-render for a fast pass.
             --motion-trace                  include the first mesh's position and orientation per task and frame
                                             in --frame-audit for inspecting motion over a short interval
             --check-timing                  compare --frame-audit with a second run at the original rate for the
                                             same --ticks and inputs. Report changed tasks, draws, clock and audio.
             --selftest fault|threads|services|graphics|render|audio|cards|input|play|all [--warp]
                                             prove that a host fault in the guest window becomes a stop report, that
                                             the kernel's scheduler, context switch, interrupts and virtual clock
                                             behave (including faults and stops on a second guest thread), and that
                                             the native services (IOP boot, disc, pads, memory cards, sound, ADX
                                             output, timers) answer as their rules say, through the generated thunks
                                             (--warp: the render checks on the software device)
             --audio-capture <file.wav>      write what the mixer produced (48 kHz stereo, 16-bit PCM) at the end
                                             of the run
             --stop-on-timer-overflow        stop at a timer mode that enables an overflow interrupt (the game's own
                                             timer 0 does at boot; knowledge/kernel_semantics.md K-TIMER-OVF)
             --perf-capture <first>[:<count>]  record the presents first .. first+count-1 (default 300 of them; the run
                                             ends at the last): per present the wall time, the EE thread's time by
                                             runtime zone (guest, kernel, graphics, mesh, audio, movie, disc, other and
                                             the two waits), the render thread's CPU time, the GPU time and the draw,
                                             state-change, texture-upload and vertex counts; a fingerprint (SHA-256 of
                                             the displayed image at three presents of the window and of the mixer's
                                             output over it); the process's peak memory. The summary is in the run
                                             report, everything in data/local/reports/perf_<name>.json (read it with
                                             perf). Zones and the fingerprint cost nothing outside the window.
               --perf-name <name>            the capture's name (default run)
               --profile                     also sample the EE and render threads (--profile-hz <n>, default 1000;
                                             --profile-seconds <n> buffer, default 120; --no-profile-render): the report
                                             names the guest functions, native functions and modules by samples
               --profile-lines <name>        also list the samples inside the native functions whose symbol contains
                                             <name> by source line (e.g. run_fmac): where a hot helper spends its time
               --no-fingerprint, --hash-presents <n,n,n>   leave the fingerprint out, or choose its presents
               --no-zones                    leave the zone accounting out (it costs about 2% of the EE thread's time
                                             while the window runs; ee_ms is then the wall time)
  perf       --file <capture.json> [--baseline <other capture.json>] [--top <n>]
                                             read a performance capture (F10's or run --perf-capture's): frame times,
                                             counts, zones, the sampling profile, the fingerprint and a verdict on what
                                             limits the frame; --baseline compares two metric by metric (zones, top
                                             functions) and a changed fingerprint is a failed check (exit 1)
  bench      [--scenario <name>] [--quick] [--repeat <n>] [--warp] [--no-profile] [--baseline <bench.json>]
             [--out <file>] [--profile-hz <n>] [--scale <n>] [--widescreen]
             [--anisotropy <n>] [--msaa <n>] [--fxaa]
                                             run the scenarios of knowledge/bench_scenarios.tsv headless, each run in a
                                             process of its own (virtual clock, no pacing, a real GPU unless --warp): per
                                             scenario the median, 99th percentile, mean and maximum of the wall, EE,
                                             render CPU and GPU time per present, presents a second, draws and state
                                             changes, peak memory, the spread of --repeat runs, the profile of one more
                                             run, and the fingerprint (it must be identical in every run of one build).
                                             --quick runs the short scenarios only; --baseline compares with an earlier
                                             report and a changed fingerprint is a failed check (exit 1). The input
                                             scripts are local-only (data/local/input); the report is data/local/reports/
                                             bench.json, with a timestamped copy in data/local/bench/

options for every command:
  --iso <file>   the disc image (default: the one .iso in "Shin Megami Tensei - Persona 3 FES/")
)";

struct Args {
    std::string command;
    std::map<std::string, std::string> options;
    bool has(std::string_view k) const { return options.contains(std::string(k)); }
    std::string get(std::string_view k, std::string fallback = {}) const {
        auto it = options.find(std::string(k));
        return it == options.end() ? fallback : it->second;
    }
};

u32 parse_hex32(std::string_view text) {
    if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
    u32 v = 0;
    if (text.empty() || text.size() > 8) throw UsageError(std::format("not a hex address: {}", text));
    for (const char c : text) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else throw UsageError(std::format("not a hex address: {}", text));
    }
    return v;
}

Paths paths_for(const Args& args) {
    Paths p = default_paths();
    if (args.has("iso")) p.iso = utf8_path(args.get("iso"));
    return p;
}

Args parse_args(int argc, const char* const* argv);

// ---- selftest ----

bool check(JsonWriter& out, std::string_view name, bool ok, std::string_view detail = {}) {
    out.begin_object().field("check", name).field("ok", ok);
    if (!detail.empty()) out.field("detail", detail);
    out.end_object();
    if (!ok) std::println(stderr, "FAILED {} {}", name, detail);
    return ok;
}

int selftest(JsonWriter& out) {
    bool all = true;
    out.begin_object();
    out.field("sha_extensions", cpu_has_sha());
    out.key("checks").begin_array();

    // SHA-256 known answers (FIPS 180-2), both paths.
    struct Kat {
        std::string input;
        std::string_view digest;
    };
    const Kat kats[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
        {std::string(1000000, 'a'), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"},
    };
    for (const bool hardware : {false, true}) {
        if (hardware && !cpu_has_sha()) continue;
        sha256_set_hardware(hardware);
        for (const Kat& k : kats) {
            const auto d = hex(Sha256::of({reinterpret_cast<const u8*>(k.input.data()), k.input.size()}));
            all &= check(out, std::format("sha256 {} {}-byte input", hardware ? "SHA-NI" : "portable", k.input.size()),
                         d == k.digest, d);
        }
        // Split updates agree with one update.
        Sha256 split;
        const std::string text(1000, 'x');
        for (size_t i = 0; i < text.size(); i += 37)
            split.update({reinterpret_cast<const u8*>(text.data()) + i, std::min<size_t>(37, text.size() - i)});
        all &= check(out, std::format("sha256 {} split updates", hardware ? "SHA-NI" : "portable"),
                     hex(split.finish()) == hex(Sha256::of({reinterpret_cast<const u8*>(text.data()), text.size()})));
    }
    sha256_set_hardware(cpu_has_sha());

    // The command line: each option by its name, its kind of value and nothing else.
    {
        const auto parses = [](const std::vector<const char*>& words) -> std::optional<Args> {
            std::vector<const char*> argv{"p3fes-tool"};
            argv.insert(argv.end(), words.begin(), words.end());
            try {
                return parse_args(static_cast<int>(argv.size()), argv.data());
            } catch (const UsageError&) {
                return std::nullopt;
            }
        };
        const auto run = parses({"run", "--headless", "--frames", "12", "--seconds", "1.5", "--screenshots", "--no-render",
                                 "--iso", "a b.iso"});
        all &= check(out, "options: flags, numbers, text and a value left out",
                     run && run->has("headless") && run->get("frames") == "12" && run->get("seconds") == "1.5" &&
                         run->has("screenshots") && run->get("screenshots").empty() && run->has("no-render") &&
                         run->get("iso") == "a b.iso");
        std::string accepted;
        const std::vector<const char*> wrong[] = {
            {}, {"walk"}, {"run", "--secnds", "3"}, {"run", "--"}, {"run", "frames"}, {"run", "--headless", "1"},
            {"run", "--frames"}, {"run", "--frames", "--headless"}, {"run", "--frames", "12abc"}, {"run", "--frames", "-5"},
            {"run", "--frames", "99999999999"}, {"run", "--seconds", "nan"}, {"run", "--seconds", "1.5s"},
            {"bench", "--repeat", "abc"}, {"inspect", "--address", "100000", "--count", "abc"}, {"verify", "--frames", "1"}};
        for (const auto& words : wrong)
            if (parses(words))
                accepted += (words.empty() ? "(nothing)" : std::string(words[0]) + " " + words.back()) + "; ";
        all &= check(out, "options: unknown ones, missing values and malformed numbers are refused",
                     accepted.empty(), accepted);
    }

    // The benchmark's comparison: only two complete, equal fingerprints are the same.
    {
        const auto differences = [](std::string_view a, std::string_view b) {
            JsonValue x, y;
            std::string error;
            const bool has_a = json_parse(a, x, error), has_b = json_parse(b, y, error);
            return fingerprint_differences(has_a ? &x : nullptr, has_b ? &y : nullptr).size();
        };
        constexpr std::string_view full = R"({"images":[{"present":3,"sha256":"aa"},{"present":5,"sha256":"bb"}],"audio":{"sha256":"cc"}})";
        constexpr std::string_view one = R"({"images":[{"present":3,"sha256":"aa"}],"audio":{"sha256":"cc"}})";
        constexpr std::string_view other = R"({"images":[{"present":3,"sha256":"aa"},{"present":5,"sha256":"b0"}],"audio":{"sha256":"c0"}})";
        constexpr std::string_view silent = R"({"images":[{"present":3,"sha256":"aa"},{"present":5,"sha256":"bb"}],"audio":null})";
        constexpr std::string_view unread = R"({"images":[{"present":3,"sha256":"unavailable"}],"audio":{"sha256":"cc"}})";
        all &= check(out, "fingerprints: a missing one, image or audio hash is a difference",
                     differences(full, full) == 0 && differences(full, other) == 2 && differences(full, one) == 1 &&
                         differences(one, full) == 1 && differences(silent, full) == 1 && differences(full, silent) == 1 &&
                         differences(unread, unread) == 1 && differences(full, "") == 1 && differences("", full) == 1 &&
                         differences("", "") == 1);
    }

    // R5900 decoding and disassembly.
    struct Case {
        u32 word, pc;
        std::string_view text;
    };
    const Case cases[] = {
        {0x27bdfff0, 0x100000, "addiu sp, sp, -0x10"},  {0x03e00008, 0x100000, "jr ra"},
        {0x0c040002, 0x100000, "jal 0x00100008"},       {0x3c011000, 0x100000, "lui at, 0x1000"},
        {0x7fbf0000, 0x100000, "sq ra, 0x0(sp)"},       {0x78a40010, 0x100000, "lq a0, 0x10(a1)"},
        {0x2403ffff, 0x100000, "li v1, -0x1"},          {0x0000000c, 0x100000, "syscall"},
        {0x4a000038, 0x100000, "vcallms 0x0"},          {0x48220800, 0x100000, "qmfc2 v0, $vf1"},
        {0x48220801, 0x100000, "qmfc2.i v0, $vf1"},     {0x70851008, 0x100000, "paddw v0, a0, a1"},
        {0x70851389, 0x100000, "pcpyld v0, a0, a1"},    {0x46020800, 0x100000, "add.s $f0, $f1, $f2"},
        {0x460208dc, 0x100000, "madd.s $f3, $f1, $f2"}, {0x42000038, 0x100000, "ei"},
        {0x42000039, 0x100000, "di"},                   {0x0000040f, 0x100000, "sync.p"},
        {0x10000003, 0x100000, "b 0x00100010"},         {0x4c000000, 0x100000, ".word 0x4c000000"},
        {0x00000000, 0x100000, "nop"},                  {0x0085102d, 0x100000, "daddu v0, a0, a1"},
        {0x4be3106f, 0x100000, "vmini.xyzw $vf1, $vf2, $vf3"},
    };
    for (const Case& c : cases) {
        const std::string text = ee::disassemble(ee::decode(c.word), c.pc);
        all &= check(out, std::format("r5900 0x{:08x}", c.word), text == c.text, text);
    }
    // VU micro pairs.
    {
        const vu::Pair nop = vu::decode(0x8000033c, 0x000002ff);
        all &= check(out, "vu nop pair", nop.valid() && nop.upper == vu::Upper::NOP && nop.lower == vu::Lower::MOVE);
        const vu::Pair e = vu::decode(0x8000033c, 0x400002ff);
        all &= check(out, "vu E bit", e.e && !e.i);
        const vu::Pair kick = vu::decode(0x80000efc, 0x000002ff);
        all &= check(out, "vu xgkick", kick.lower == vu::Lower::XGKICK, vu::disassemble(kick, 0));
        const vu::Pair loi = vu::decode(0x3f800000, 0x800002ff);
        all &= check(out, "vu loi", loi.i && loi.lower == vu::Lower::LoiImmediate, vu::disassemble(loi, 0));
        const auto mini = vu::decode(0x8000033c, 0x01e3106f);
        all &= check(out, "vu mini reads the second vector", vu::disassemble(mini, 0).starts_with("mini.xyzw vf1, vf2, vf3"));
    }
    // Tables.
    all &= check(out, "syscall names", ps2::syscall_name(2) == "SetGsCrt" && ps2::syscall_name(-67) == "iSignalSema");
    {
        const auto r = ps2::hardware_register(0x10009000);
        all &= check(out, "hardware register names",
                     r && r->name == "D1_CHCR" && ps2::hardware_register(0x12001000)->name == "CSR");
        all &= check(out, "unit-specific registers through a kernel mirror",
                     ps2::hardware_register(0xb0000830)->name == "T1_HOLD" &&
                     ps2::hardware_register(0xb0001030)->name.empty() &&
                     ps2::hardware_register(0xb00038a0)->name.empty() &&
                     ps2::hardware_register(0xb0003ca0)->name == "VIF1_BASE");
    }
    // Disc helpers.
    all &= check(out, "SYSTEM.CNF boot line",
                 boot_executable("BOOT2 = cdrom0:\\SLUS_216.21;1\r\nVER = 1.00\r\n") == "SLUS_216.21");

    // The hand-written bindings file: it parses, every native it names exists, and its kernel call rows agree with
    // the kernel (src/system/kernel_calls.cpp) and PS2SDK's names.
    {
        const fs::path file = default_paths().knowledge / "platform-bindings.tsv";
        if (fs::exists(file)) {
            try {
                const Bindings bindings = load_bindings(file);
                all &= check(out, "platform-bindings.tsv loads and agrees with the kernel and the natives",
                             !bindings.rows.empty(), std::format("{} rows", bindings.rows.size()));
            } catch (const Failure& e) {
                all &= check(out, "platform-bindings.tsv loads and agrees with the kernel and the natives", false,
                             e.what());
            }
        }
    }

    // The guest window, memory and integer helpers, MMI, and the exact float model (src/cpu/). With the
    // extracted executable present it also loads it into the window.
    {
        const Paths paths = default_paths();
        all &= cpu::selftest(
            [&](std::string_view name, bool ok, std::string_view detail) { return check(out, name, ok, detail); },
            fs::exists(paths.executable()) ? paths.executable() : fs::path());
    }

    out.end_array();
    out.field("ok", all);
    out.end_object();
    return all ? 0 : 1;
}

// ---- census ----

std::vector<std::string_view> strings_with(std::span<const u8> bytes, std::span<const std::string_view> needles) {
    std::vector<std::string_view> found;
    size_t i = 0;
    while (i < bytes.size()) {
        size_t j = i;
        while (j < bytes.size() && bytes[j] >= 0x20 && bytes[j] < 0x7f) ++j;
        if (j - i >= 4) {
            const std::string_view s(reinterpret_cast<const char*>(bytes.data() + i), j - i);
            for (const auto n : needles)
                if (s.find(n) != std::string_view::npos) {
                    found.push_back(s);
                    break;
                }
        }
        i = j + 1;
    }
    return found;
}

int census(const Args& args, JsonWriter& out) {
    Paths paths = paths_for(args);
    if (paths.iso.empty()) paths.iso = find_iso(paths.root);
    if (args.has("movies")) {
        const Disc disc(paths.iso);
        out.begin_object().field("ok", true).field("movies", census_movies(disc, paths.knowledge)).end_object();
        return 0;
    }
    if (!fs::exists(paths.executable()))
        fail("{} is missing: run p3fes-tool extract first", display(paths.executable()));
    std::vector<u8> elf_bytes = read_file(paths.executable());
    if (hex(Sha256::of(elf_bytes)) != supported::kElfSha256)
        fail("{} is not the supported executable: run p3fes-tool extract again", display(paths.executable()));
    const EeImage elf(std::move(elf_bytes));

    JsonWriter j;
    j.begin_object();
    j.field("executable_sha256", supported::kElfSha256).field("iso_sha256", supported::kIsoSha256);

    std::println(stderr, "Analysing the executable");
    const ee::Analysis analysis(elf);
    census_executable(analysis, paths.knowledge, j);

    // Where ADX is decoded: the EE executable against the IOP's CRI module.
    {
        static constexpr std::string_view decoder[] = {"ADXB", "ADXSJD", "adxb_", "adxsjd"};
        static constexpr std::string_view output[] = {"PS2RNA", "IOPRNA", "PSM", "DTX"};
        const auto irx = read_file(paths.disc_dir() / "LIB31" / "CRI_ADXI.IRX");
        const auto ee_decoder = strings_with(elf.image(), decoder);
        const auto iop_decoder = strings_with(irx, decoder);
        const auto ee_output = strings_with(elf.image(), output);
        const auto iop_output = strings_with(irx, output);
        j.key("adx_decoding").begin_object();
        j.field("ee_decoder_strings", ee_decoder.size()).field("iop_decoder_strings", iop_decoder.size());
        j.field("ee_output_strings", ee_output.size()).field("iop_output_strings", iop_output.size());
        j.key("ee_decoder_examples").begin_array();
        for (size_t i = 0; i < std::min<size_t>(ee_decoder.size(), 6); ++i) j.value(ee_decoder[i]);
        j.end_array();
        j.key("iop_output_examples").begin_array();
        for (size_t i = 0; i < std::min<size_t>(iop_output.size(), 6); ++i) j.value(iop_output[i]);
        j.end_array();
        j.field("decoder_side", !ee_decoder.empty() && iop_decoder.empty() ? "EE"
                                : iop_decoder.empty()                      ? "unknown"
                                                                           : "IOP");
        j.end_object();
    }

    std::println(stderr, "Surveying the CVM archives");
    const Disc disc(paths.iso);
    census_assets(disc, paths.knowledge, j);
    j.end_object();
    write_text(paths.knowledge / "census.json", j.text());

    out.begin_object();
    out.field("ok", true).field("written", "knowledge/census.json and the census tables");
    out.key("census").json(std::string_view(j.text()).substr(0, j.text().size() - 1));
    out.end_object();
    return 0;
}

// ---- inspect ----

int inspect(const Args& args, JsonWriter& out) {
    Paths paths = paths_for(args);
    out.begin_object();
    if (args.has("file")) {
        const std::string spec = args.get("file");
        const size_t colon = spec.find(':');
        if (colon == std::string::npos) throw UsageError("--file wants <container>:<path>");
        if (paths.iso.empty()) paths.iso = find_iso(paths.root);
        const Disc disc(paths.iso);
        const std::string container = spec.substr(0, colon);
        const IsoVolume& v = container == "disc" ? disc.root() : *disc.cvm(container).volume;
        const IsoEntry* e = v.find(spec.substr(colon + 1));
        if (!e) fail("{} has no file {}", container, spec.substr(colon + 1));
        const auto head = v.read_head(*e, 64);
        out.field("container", container).field("path", e->path).field("lba", e->lba).field("size", e->size);
        out.field("iso_offset", std::format("0x{:x}", v.file_offset(*e))).field("head", hex(head));
        out.end_object();
        return 0;
    }
    if (!fs::exists(paths.executable()))
        fail("{} is missing: run p3fes-tool extract first", display(paths.executable()));
    const EeImage elf(read_file(paths.executable()));
    if (args.has("vu")) {
        const u32 start = parse_hex32(args.get("vu")) & ~7u;
        const u32 count = static_cast<u32>(std::stoul(args.get("count", "64")));
        out.key("lines").begin_array();
        for (u32 i = 0; i < count && elf.contains(start + i * 8, 8); ++i) {
            const u32 at = start + i * 8;
            out.value(std::format("{:08x}: {}", at, vu::disassemble(vu::decode(elf.word(at), elf.word(at + 4)), i)));
        }
        out.end_array();
        out.end_object();
        return 0;
    }
    if (args.has("data")) {
        // Bytes of the loaded image as rows of sixteen: words and text (the image's file data; .bss is not in it).
        const u32 start = parse_hex32(args.get("data")) & ~15u;
        const u32 count = static_cast<u32>(std::stoul(args.get("count", "16")));
        out.key("lines").begin_array();
        for (u32 i = 0; i < count && elf.contains(start + i * 16, 16); ++i) {
            const u32 at = start + i * 16;
            std::string text;
            for (u32 b = 0; b < 16; ++b) {
                const u8 ch = elf.image()[at + b - elf.base()];
                text += ch >= 0x20 && ch < 0x7f ? static_cast<char>(ch) : '.';
            }
            out.value(std::format("{:08x}: {:08x} {:08x} {:08x} {:08x}  {}", at, elf.word(at), elf.word(at + 4),
                                  elf.word(at + 8), elf.word(at + 12), text));
        }
        out.end_array();
        out.end_object();
        return 0;
    }
    std::println(stderr, "Analysing the executable");
    const ee::Analysis analysis(elf, args.has("vu-programs"));
    if (args.has("vu-programs")) {
        const bool ok = inspect_vu_programs(analysis, paths.knowledge, out);
        out.end_object();
        return ok ? 0 : 1;
    }
    const auto named = identify_functions(analysis);
    u32 from = 0, to = 0;
    if (args.has("callers")) {
        // Every reference to a function: calls and tail jumps with the constant arguments at the site, addresses
        // built in code (callbacks being registered) and words in data.
        const u32 target = parse_hex32(args.get("callers"));
        const auto arg_text = [](const std::array<std::optional<u32>, 8>& a) {
            std::string text;
            for (size_t i = 0; i < 8; ++i)
                text += std::format("{}{}", i ? "," : "", a[i] ? std::format("{:#x}", *a[i]) : std::string("?"));
            return text;
        };
        const auto owner = [&](u32 pc) {
            const ee::Function* f = analysis.function_containing(pc);
            if (!f) return std::string("?");
            std::string text = std::format("0x{:08x}", f->start);
            if (const auto it = named.find(f->start); it != named.end()) text += " " + it->second.name;
            return text;
        };
        out.field("target", std::format("0x{:08x}", target));
        out.key("references").begin_array();
        for (const auto& [start, f] : analysis.functions())
            for (u32 pc = f.start; pc < f.end; pc += 4) {
                if (!analysis.is_code(pc)) continue;
                const ee::Insn in = ee::decode(elf.word(pc));
                const bool call = in.op == ee::Op::JAL || in.op == ee::Op::J;
                const bool link = ee::is_conditional_branch(in.op) && ee::is_link(in.op);
                if ((call && ee::jump_target(in, pc) == target) || (link && ee::branch_target(in, pc) == target))
                    out.value(std::format("{:08x} in {}: {} args {}", pc, owner(pc), call && in.op == ee::Op::J ? "tail jump" : "call",
                                          arg_text(constant_call_arguments(analysis, pc))));
            }
        for (const ee::ConstantRef& c : analysis.constants())
            if (c.kind == ee::RefKind::Address && c.value == target)
                out.value(std::format("{:08x} in {}: address built in code", c.pc, owner(c.pc)));
        for (const auto& [word, value] : analysis.data_pointers())
            if (value == target) out.value(std::format("{:08x}: data word holds it", word));
        out.end_array();
        out.end_object();
        return 0;
    }
    if (args.has("function")) {
        const ee::Function* f = analysis.function_containing(parse_hex32(args.get("function")));
        if (!f) fail("no function contains {}", args.get("function"));
        from = f->start;
        to = f->end;
    } else if (args.has("address")) {
        const u32 at = parse_hex32(args.get("address")) & ~3u;
        const u32 count = static_cast<u32>(std::stoul(args.get("count", "32")));
        from = at >= count * 2 ? at - (count / 2) * 4 : at;
        to = from + count * 4;
    } else {
        throw UsageError("inspect wants --address, --function, --vu or --file");
    }
    if (const ee::Function* f = analysis.function_containing(from)) {
        out.key("function").begin_object();
        out.field("start", std::format("0x{:08x}", f->start)).field("end", std::format("0x{:08x}", f->end));
        out.field("instructions", f->instructions)
            .field("seed", ee::seed_name(f->seed))
            .field("from_entry", f->from_entry);
        if (auto it = named.find(f->start); it != named.end())
            out.field("name", it->second.name)
                .field("library", it->second.library)
                .field("evidence", it->second.evidence);
        out.end_object();
    }
    out.key("lines").begin_array();
    for (u32 pc = from; pc < to && elf.contains(pc, 4); pc += 4) {
        const ee::Insn in = ee::decode(elf.word(pc));
        std::string line = std::format("{:08x}: {:08x}  {}{}", pc, in.word, analysis.is_code(pc) ? "" : "(data) ",
                                       ee::disassemble(in, pc));
        if (in.op == ee::Op::JAL)
            if (auto it = named.find(ee::jump_target(in, pc)); it != named.end()) line += "   ; " + it->second.name;
        out.value(line);
    }
    out.end_array();
    out.end_object();
    return 0;
}

// The options of each command (--iso goes with all of them). Numbers are checked here, before the command reads them.
struct CommandOptions {
    std::string_view command, flags, text, whole, decimal; // without a value, and by the kind of value
    std::string_view optional;                              // text that may be left out (it is empty then)
};
constexpr CommandOptions kCommands[] = {
    {"selftest", "", "", "", "", ""},
    {"verify", "", "", "", "", ""},
    {"extract", "", "file to", "", "", ""},
    {"census", "movies", "", "", "", ""},
    {"inspect", "vu-programs", "address function vu data callers file", "count", "", ""},
    {"recompile", "", "stage promote flags safe-points", "shard-kib", "", ""},
    {"movie", "", "file frames dir", "", "", ""},
    {"cpu", "unicorn unicorn-functions model mmi bench signatures leaf-only detail", "only",
     "cases sample seed iterations repeat", "", ""},
    {"boot", "plan", "", "top", "", ""},
    {"mods", "", "dir", "", "", ""},
    {"run",
     "headless trace-calls stop-on-opaque stop-on-timer-overflow no-render warp d3d-debug skip-opening widescreen fxaa vu-usage "
     "vu-census vu-check vu-listing vu-dump-constants motion-trace check-timing profile no-profile-render "
     "no-fingerprint no-zones",
     "input card-seed mods selftest audio-capture perf-capture perf-name profile-lines hash-presents",
     "frames ticks fps-from screenshot-every vu-check-from vu-check-every vu-check-length scale anisotropy msaa",
     "seconds virtual-seconds fps profile-hz profile-seconds", "screenshots frame-audit"},
    {"perf", "", "file baseline", "top", "", ""},
    {"bench", "quick warp no-profile widescreen fxaa", "scenario baseline out", "repeat scale anisotropy msaa",
     "profile-hz", ""},
};

bool lists(std::string_view names, std::string_view name) {
    return std::ranges::any_of(names | std::views::split(' '),
                               [&](const auto& word) { return !name.empty() && std::string_view(word) == name; });
}

Args parse_args(int argc, const char* const* argv) {
    Args a;
    if (argc < 2) throw UsageError("no command");
    a.command = argv[1];
    if (a.command == "help" || a.command == "--help") return a;
    const auto* takes = std::ranges::find(kCommands, a.command, &CommandOptions::command);
    if (takes == std::end(kCommands)) usage_error("unknown command {}", a.command);
    for (int i = 2; i < argc; ++i) {
        const std::string_view k = argv[i];
        if (!k.starts_with("--")) usage_error("unexpected argument {}", k);
        const std::string_view name = k.substr(2);
        const bool whole = lists(takes->whole, name), decimal = lists(takes->decimal, name);
        const bool optional = lists(takes->optional, name);
        const bool value = whole || decimal || optional || name == "iso" || lists(takes->text, name);
        if (!value && !lists(takes->flags, name)) usage_error("{} has no option {}", a.command, k);
        std::string v;
        if (value && i + 1 < argc && !std::string_view(argv[i + 1]).starts_with("--")) v = argv[++i];
        else if (value && !optional) usage_error("{} wants a value", k);
        if (whole && whole_number(v, k) > UINT32_MAX) usage_error("{} wants a number below 2^32, not '{}'", k, v);
        if (decimal) (void)decimal_number(v, k);
        a.options[std::string(name)] = v;
    }
    return a;
}

}  // namespace

// The command line in UTF-8 on Windows: a path in the ANSI one has lost what the code page cannot hold.
#ifdef _WIN32
int wmain(int argc, wchar_t** wide) {
    std::vector<std::string> text;
    std::vector<const char*> pointers;
    text.reserve(argc);
    for (int i = 0; i < argc; ++i) pointers.push_back(text.emplace_back(display(wide[i])).c_str());
    const char* const* argv = pointers.data();
#else
int main(int argc, char** argv) {
#endif
    JsonWriter out;
    int code = 0;
    std::string command = argc >= 2 ? argv[1] : "";
    const auto started = std::chrono::steady_clock::now();
    try {
        const Args args = parse_args(argc, argv);
        if (args.command == "selftest") {
            code = selftest(out);
        } else if (args.command == "verify") {
            verify_command(paths_for(args), out);
        } else if (args.command == "extract") {
            if (args.has("file")) {
                const std::string spec = args.get("file");
                const size_t colon = spec.find(':');
                if (colon == std::string::npos || !args.has("to"))
                    throw UsageError("extract --file <container>:<path> --to <file>");
                extract_one(paths_for(args), spec.substr(0, colon), spec.substr(colon + 1), utf8_path(args.get("to")));
                out.begin_object().field("ok", true).field("written", args.get("to")).end_object();
            } else {
                extract_command(paths_for(args), out);
            }
        } else if (args.command == "census") {
            code = census(args, out);
        } else if (args.command == "inspect") {
            code = inspect(args, out);
        } else if (args.command == "recompile") {
            const std::string stage = args.get("stage", "analysis");
            if (stage != "analysis" && stage != "generate" && stage != "all" && stage != "tests")
                throw UsageError("recompile --stage wants analysis, generate, all or tests");
            RecompileOptions options;
            options.generate = stage == "generate" || stage == "all";
            options.tests = stage == "tests";
            options.shard_kib = static_cast<u32>(std::stoul(args.get("shard-kib", "32")));
            const std::string promote = args.get("promote", "on"), flags = args.get("flags", "lazy");
            if (promote != "on" && promote != "off") throw UsageError("recompile --promote wants on or off");
            if (flags != "lazy" && flags != "exact") throw UsageError("recompile --flags wants lazy or exact");
            options.promote = promote == "on";
            options.exact_flags = flags == "exact";
            const std::string points = args.get("safe-points", "back-edges");
            if (points != "back-edges" && points != "blocks")
                throw UsageError("recompile --safe-points wants back-edges or blocks");
            options.block_safe_points = points == "blocks";
            code = recompile_command(paths_for(args), options, out);
        } else if (args.command == "boot") {
            if (!args.has("plan")) throw UsageError("boot wants --plan");
            code = boot_command(paths_for(args), args.options, out);
        } else if (args.command == "mods") {
            if (!args.has("dir")) throw UsageError("mods requires --dir <folder>");
            const auto paths = paths_for(args);
            const auto result = mods::load_packages(paths.iso.empty() ? find_iso(paths.root) : paths.iso, utf8_path(args.get("dir")));
            JsonWriter analysis;
            const bool valid = !result.patches.code || !recompile_command(paths, {.patches = &result.patches}, analysis);
            code = valid && result.warnings.empty() && !result.files.empty() ? 0 : 1;
            out.begin_object().field("ok", code == 0);
            mods::report(result, out.key("mods"));
            if (result.patches.code) out.key("translation").json(analysis.text());
            out.end_object();
        } else if (args.command == "run") {
            code = run_command(paths_for(args), args.options, out);
        } else if (args.command == "movie") {
            if (!args.has("file")) throw UsageError("movie wants --file <path in a CVM archive>");
            code = movie_command(paths_for(args), args.options, out);
        } else if (args.command == "perf") {
            code = perf_command(paths_for(args), args.options, out);
        } else if (args.command == "bench") {
            code = bench_command(paths_for(args), args.options, out);
        } else if (args.command == "cpu") {
            if (std::ranges::none_of(std::array{"unicorn", "unicorn-functions", "model", "mmi", "bench", "signatures"},
                                     [&](const char* check) { return args.has(check); }))
                throw UsageError("cpu wants one of --unicorn, --unicorn-functions, --model, --mmi, --bench, --signatures");
            if (args.has("only")) (void)parse_hex32(args.get("only"));
            code = cpu_command(paths_for(args), args.options, out);
        } else {
            std::print("{}", kUsage);
            return 0;
        }
    } catch (const UsageError& e) {
        out = JsonWriter();
        out.begin_object().field("ok", false).field("usage_error", e.what()).end_object();
        std::println(stderr, "{}\n\n{}", e.what(), kUsage);
        code = 2;
    } catch (const cpu::GuestStop& e) {
        // A guest stop unwinds out of translated code to here (src/cpu/stop.h).
        out = JsonWriter();
        const std::string report = cpu::stop_report_json(e);
        out.begin_object().field("ok", false).key("stop").json(std::string_view(report).substr(0, report.size() - 1));
        out.end_object();
        std::println(stderr, "guest stop: {} at 0x{:08x}", cpu::stop_reason_name(e.reason), e.pc);
        code = 1;
    } catch (const Failure& e) {
        out = JsonWriter();
        out.begin_object().field("ok", false).field("error", e.what()).end_object();
        std::println(stderr, "error: {}", e.what());
        code = 1;
    } catch (const std::exception& e) {
        out = JsonWriter();
        out.begin_object().field("ok", false).field("internal_error", e.what()).end_object();
        std::println(stderr, "internal error: {}", e.what());
        code = 3;
    }
    std::print("{}", out.text());
    try {
        const Paths p = default_paths();
        if (std::ranges::contains(kCommands, command, &CommandOptions::command)) write_text(p.local / "reports" / (command + ".json"), out.text());
    } catch (...) {
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::println(stderr, "{} finished in {:.1f} s", command, seconds);
    return code;
}
