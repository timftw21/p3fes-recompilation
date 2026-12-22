#pragma once
// p3fes-tool perf and bench (DESIGN.txt section 8).
//
//   perf --file <perf json> [--baseline <other perf json>] [--top <n>]
//        reads a capture (F10's, or `run --perf-capture`'s data/local/reports/perf_<name>.json): frame times, the EE
//        thread's time by runtime zone, the sampling profile, the fingerprint and a verdict on what limits the frame;
//        with --baseline the same for a second capture, metric by metric, and a changed fingerprint is a failed check (two
//        captures without one, F10's, compare their times only).
//   bench [--scenario <name>] [--quick] [--repeat <n>] [--warp] [--no-profile] [--baseline <bench json>] [--out <file>]
//        runs the scenarios of knowledge/bench_scenarios.tsv headless (each in a process of its own, virtual clock, no
//        pacing, a real GPU unless --warp) and reports per scenario the frame times, counts, noise between repeats, the
//        profiler's top functions and the fingerprint.

#include <map>
#include <string>
#include <vector>

#include "common/json.h"
#include "common/json_read.h"
#include "install/install.h"

namespace p3fes {

// What differs between two captures' fingerprints, a missing one or a missing part included. Empty: they are the same.
std::vector<std::string> fingerprint_differences(const JsonValue* a, const JsonValue* b);

int perf_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);
int bench_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);

} // namespace p3fes
