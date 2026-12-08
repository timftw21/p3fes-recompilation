#pragma once
// Starting the guest program (DESIGN.txt section 3, "process start"): the guest window with the executable
// loaded, the native kernel, the main thread at the entry point, and a watchdog on the host clock. Shared by
// `p3fes-tool run` and the game.

#include <functional>

#include "cpu/runtime.h"
#include "recompiler/elf.h"
#include "system/kernel.h"
#include "system/services.h"

namespace p3fes::system {

struct ProgramOptions {
    KernelOptions kernel;
    ServiceOptions services;
    double real_seconds = 10; // a host-time limit; the run ends with TimeLimit and a thread dump
    // Called on the EE thread once the run has ended and the services have finished, before they are destroyed (the
    // capture collects the renderer's numbers there).
    std::function<void(Services&)> on_finish;
};

struct ProgramOutcome {
    RunResult result;
    std::string services_json; // what the native services did (Services::write_report), a JSON object
    double seconds = 0; // host time
    bool watchdog_fired = false;
};

// Reserves the guest window, loads `image` into it, registers the call table and runs the program from
// `entry` (the function at the image's entry point) until a stop ends the run. Fails (Failure) when the guest
// window cannot be reserved.
ProgramOutcome run_program(const EeImage& image, const cpu::FunctionEntry* table, size_t table_size, cpu::GuestFn entry,
                           const ProgramOptions& options);

} // namespace p3fes::system
