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
    if (options.services.packages) options.services.packages->mount(arena.host(0));
    struct FunctionTableScope {
        size_t size = 0;
        const cpu::FunctionEntry* previous = cpu::function_table(size);
        ~FunctionTableScope() { cpu::set_function_table(previous, size); }
    } function_table_scope;
    cpu::set_function_table(table, table_size);

    KernelOptions kernel_options = options.kernel;
    if (const auto* packages = options.services.packages; packages && !packages->patches.writes.empty()) {
        kernel_options.data_patches = &packages->patches;
        packages->patches.apply_data(arena.host(0), true);
    }
    kernel_options.gp = image.gp();
    // Play, whose memory card times are the host's too: a different random seed at every start, as on the console.
    if (options.services.host_clock)
        kernel_options.timer_boot_ticks = static_cast<u32>(
            (std::chrono::steady_clock::now().time_since_epoch() / std::chrono::nanoseconds(108)) & 0xFFFF);
    Kernel kernel(kernel_options);
    kernel.entry_address = image.entry();

    const auto started = std::chrono::steady_clock::now();
    ProgramOutcome outcome;
    {
        Services services(kernel, options.services);
        Watchdog watchdog(options.real_seconds);
        outcome.result = kernel.run(entry);
        watchdog.finish();
        outcome.watchdog_fired = watchdog.fired();
        // Both front ends format the stop after the arena is gone. The target can be a bad
        // pointer, so check the complete range before copying one instruction's worth of bytes.
        if (auto& stop = outcome.result.stop; stop && stop->reason == cpu::StopReason::UnknownIndirectTarget) {
            const u32 address = static_cast<u32>(stop->arg0);
            if (arena.accessible(address, 4)) std::memcpy(stop->target_bytes.emplace().data(), arena.host(address), 4);
            else stop->target_unreadable = true;
        }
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
                if (!arena.accessible(base, bytes)) continue;
                for (u64 k = 0; k < bytes; k += 16) {
                    const auto address = base + static_cast<u32>(k);
                    std::string line = std::format("DUMP {:08x}:", address);
                    for (u32 m = 0; m < 16 && k + m < bytes;) {
                        if (k + m + 4 <= bytes) {
                            line += std::format(" {:08x}", rd32(address + m));
                            m += 4;
                        } else {
                            line += std::format(" {:02x}", guest_read<u8>(address + m++));
                        }
                    }
                    std::fprintf(stderr, "%s\n", line.c_str());
                }
            }
        }
        services.finish();
        if (options.on_finish) options.on_finish(services);
        JsonWriter report;
        services.write_report(report);
        outcome.services_json = report.text();
    }
    outcome.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return outcome;
}

} // namespace p3fes::system
