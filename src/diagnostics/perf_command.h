#pragma once
// p3fes-tool perf and bench (DESIGN.txt section 8).
//
//   perf --file <perf json> [--baseline <other perf json>] [--top <n>]
//        reads a capture (F10's, or `run --perf-capture`'s data/local/reports/perf_<name>.json): frame times, the EE
//        thread's time by runtime zone, the sampling profile, the fingerprint and a verdict on what limits the frame;
//        with --baseline the same for a second capture, metric by metric, and a changed fingerprint is a failed check.
//   bench [--scenario <name>] [--quick] [--repeat <n>] [--warp] [--no-profile] [--baseline <bench json>] [--out <file>]
//        runs the scenarios of knowledge/bench_scenarios.tsv headless (each in a process of its own, virtual clock, no
//        pacing, a real GPU unless --warp) and reports per scenario the frame times, counts, noise between repeats, the
//        profiler's top functions and the fingerprint.

#include <map>

#include "common/json.h"
#include "install/install.h"

namespace p3fes {

int perf_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);
int bench_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);

} // namespace p3fes
