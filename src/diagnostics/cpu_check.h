#pragma once
// Shared by the CPU checks (p3fes-tool cpu): a deterministic random source, input value lists, and the list of
// mismatches every check reports (form, inputs, translated result, oracle result).

#include <map>
#include <set>

#include "common/json.h"
#include "install/install.h"
#include "recompiler/ee_analysis.h"

namespace p3fes {

// xorshift64*: deterministic across hosts.
class Rng {
public:
    explicit Rng(u64 seed) : state_(seed ? seed : 0x9E37'79B9'7F4A'7C15ull) {}
    u64 next() {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return state_ * 0x2545'F491'4F6C'DD1Dull;
    }
    u32 below(u32 n) { return static_cast<u32>((next() >> 32) % n); }

private:
    u64 state_;
};

struct Mismatch {
    std::string check;       // the form or function
    std::string inputs;
    std::string translated;
    std::string oracle;
};

// What one check found. Only the first mismatches are kept for the report; the count is exact.
class Findings {
public:
    void add(Mismatch m) {
        ++count_;
        if (kept_.size() < kLimit) kept_.push_back(std::move(m));
    }
    u64 count() const { return count_; }
    const std::vector<Mismatch>& kept() const { return kept_; }
    void write(JsonWriter& out, std::string_view key) const {
        out.key(key).begin_array();
        for (const Mismatch& m : kept_)
            out.begin_object()
                .field("check", m.check)
                .field("inputs", m.inputs)
                .field("translated", m.translated)
                .field("oracle", m.oracle)
                .end_object();
        out.end_array();
    }

private:
    static constexpr size_t kLimit = 20;
    u64 count_ = 0;
    std::vector<Mismatch> kept_;
};

struct CpuOptions {
    u32 cases = 100;
    u32 sample = 200;
    std::optional<u32> only;  // --only <hex address>
    u64 seed = 1;
    u32 iterations = 100'000;  // --bench: the most calls in one timed run
    u32 repeat = 5;            // --bench: timed runs per function, the fastest counts
    bool detail = false;       // --bench: list every function's time
    bool leaf_only = false;    // --bench: skip the functions that are not leaves
};

// A function the whole-function checks can run: only the integer instructions MIPS III and IV share, branches
// inside the function, and `jr ra` (see not_a_candidate in cpu_unicorn.cpp). `r2` is set when it needs the
// MIPS64R2 oracle model (MOVZ, MOVN, MADD, MADDU). `rejected` counts the other functions by reason.
struct LeafCandidate {
    u32 start;
    bool r2;
};
// Functions that native code stands in for (knowledge/platform-bindings.tsv) are not candidates: their translated
// form is a thunk, not the original's code.
std::vector<LeafCandidate> leaf_candidates(const ee::Analysis& analysis, std::map<std::string, u32>& rejected,
                                           const std::set<u32>& bound = {});
std::set<u32> bound_function_addresses(const Paths& paths);

// The checks; each writes its JSON object into `out` (an open object's body) and returns the number of
// mismatches.
u64 run_unicorn_forms(const Paths& paths, const CpuOptions& options, JsonWriter& out);
u64 run_unicorn_functions(const Paths& paths, const CpuOptions& options, JsonWriter& out);
u64 run_model_checks(const Paths& paths, const CpuOptions& options, JsonWriter& out);
u64 run_mmi_checks(const CpuOptions& options, JsonWriter& out);
// Reference checks for the R5900 instructions no oracle covers (LQ, SQ, LQC2, SQC2, LWC1, SWC1, MTSAB, MTSAH, EI, DI,
// MFC0, the no-ops and the stops by design).
u64 run_r5900_checks(const CpuOptions& options, JsonWriter& out);
// What every function leaves behind, run once from fixed inputs, as a hash of its registers and of the memory it
// changed: two builds of the generated code (promotion on and off, say) must give the same answers. Not a check by
// itself: always returns 0; the two runs' output is compared outside. A function that loops on is ended after a fixed number
// of loop back-edges, so the output is the same on a busy host.
u64 run_signatures(const Paths& paths, const CpuOptions& options, JsonWriter& out);
// Timings, not a check: always returns 0.
u64 run_bench(const Paths& paths, const CpuOptions& options, JsonWriter& out);

std::string h64(u64 v);  // "0x...", no padding

}  // namespace p3fes
