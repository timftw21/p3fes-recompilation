#include "system/program.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>

#include "system/guest_memory.h"

#include "cpu/arena.h"
#include "system/watchdog.h"

namespace p3fes::system {

ProgramOutcome run_program(const EeImage& image, const cpu::FunctionEntry* table, size_t table_size, cpu::GuestFn entry,
                           const ProgramOptions& options) {
    cpu::Arena arena;
    arena.load_image(image);
    cpu::set_function_table(table, table_size);

    KernelOptions kernel_options = options.kernel;
    kernel_options.gp = image.gp();
    Kernel kernel(kernel_options);
    kernel.entry_address = image.entry();

    const auto started = std::chrono::steady_clock::now();
    ProgramOutcome outcome;
    {
        Services services(kernel, options.services);
        Watchdog watchdog(kernel, options.real_seconds);
        outcome.result = kernel.run(entry);
        // A diagnostic: P3FES_DUMP_ON_STOP="<hex address>:<hex bytes>;..." prints those guest bytes to stderr when the
        // run ends (the guest window is still mapped here).
        if (const char* dump = std::getenv("P3FES_DUMP_ON_STOP")) {
            const std::string spec = dump;
            for (size_t at = 0; at < spec.size();) {
                const size_t end = std::min(spec.find(';', at), spec.size());
                const std::string item = spec.substr(at, end - at);
                at = end + 1;
                const size_t colon = item.find(':');
                if (colon == std::string::npos) continue;
                const u32 base = static_cast<u32>(std::stoul(item.substr(0, colon), nullptr, 16));
                const u32 bytes = static_cast<u32>(std::stoul(item.substr(colon + 1), nullptr, 16));
                for (u32 k = 0; k < bytes; k += 16) {
                    std::string line = std::format("DUMP {:08x}:", base + k);
                    for (u32 m = 0; m < 16 && k + m < bytes; m += 4) line += std::format(" {:08x}", rd32(base + k + m));
                    std::fprintf(stderr, "%s\n", line.c_str());
                }
            }
        }
        watchdog.finish();
        outcome.watchdog_fired = watchdog.fired();
        services.finish();
        JsonWriter report;
        services.write_report(report);
        outcome.services_json = report.text();
    }
    outcome.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    cpu::set_function_table(nullptr, 0);
    return outcome;
}

} // namespace p3fes::system
