#pragma once
// One Unicorn MIPS64 engine for the CPU checks: registers in, registers out, memory in and out, run.

#include <array>

#include "cpu/unicorn_api.h"

namespace p3fes {

// The architectural state the checks compare: the 32 general registers and HI and LO (64 bits each).
struct MipsState {
    std::array<u64, 32> gpr{};
    u64 hi = 0, lo = 0;
};

class Oracle {
public:
    Oracle(const fs::path& library, int cpu_model);
    ~Oracle();
    Oracle(const Oracle&) = delete;
    Oracle& operator=(const Oracle&) = delete;

    std::string version_text() const;
    void map(u64 address, u64 size);
    // Maps `size` bytes of `host` memory at `address`. The same memory can be mapped at several addresses (the
    // PS2's RAM mirrors), and the caller reads and fills it directly; it must outlive the oracle.
    void map_host(u64 address, u64 size, void* host);
    // A new engine with the same CPU model and the same mapped ranges, all zero, and every register zero. A run
    // that stops inside a branch delay slot leaves the engine in the middle of that branch: the next run's first
    // instruction would be taken as the slot (QEMU keeps the branch state across uc_emu_start), so the checks that
    // can stop there start from a new engine.
    void restart();
    void write(u64 address, const void* bytes, u64 size);
    void read(u64 address, void* bytes, u64 size);
    void write_state(const MipsState& state);
    MipsState read_state();
    u64 read_pc();
    // Runs from `begin` until the pc reaches `until` or `count` instructions have run (0: no limit). Returns the
    // uc_err; 0 is success.
    int run(u64 begin, u64 until, u64 count);
    std::string error_text(int error) const;
    // True when the engine stopped for an exception the architecture raises (a trap, an overflow, a reserved
    // instruction), as opposed to a fault in the harness's own memory map.
    static bool is_exception(int error) { return error == uc::kErrException || error == uc::kErrInsnInvalid; }
    // The architecture's address error for a misaligned load or store, which Unicorn tells apart (UC_ERR_READ_UNALIGNED and
    // UC_ERR_WRITE_UNALIGNED).
    static bool is_unaligned(int error) { return error == 16 || error == 17; }

private:
    struct Region {
        u64 address, size;
        void* host;  // null: memory Unicorn allocates
    };
    void open();
    void map_region(const Region& region);

    const uc::Api& api_;
    const int cpu_model_;
    void* engine_ = nullptr;
    std::vector<Region> mapped_;
};

}  // namespace p3fes
