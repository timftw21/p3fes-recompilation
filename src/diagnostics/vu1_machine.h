#pragma once
// A reference VIF1 + VU1 machine for p3fes-tool only (DESIGN.txt section 4: the VU1 programs' equivalents are checked
// against a model in the tool; the owner chose an interpreter of the game's own microprograms as that model on
// 2026-12-09). It is never linked into p3fes and never runs while the game plays: a headless run hands it the VIF1 DMA
// chains the driver's queue sends (which the game itself never has processed), and it walks them as the DMAC and VIF1
// would, runs each MSCAL'd microprogram on its VU1 state and decodes what XGKICK sends to the GS. Its results are what
// the game's VU1 code computes, so the renderer's own vertex shader can be compared with them (knowledge/vu1_programs.md,
// "The reference machine"). Rules it relies on that are recalled rather than read are listed there and UNVERIFIED.

#include <array>
#include <map>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "cpu/context.h"
#include "recompiler/vu.h"

namespace p3fes::vu1check {

// A vertex as the GS receives it from a kick: the drawing-kick registers' values at the moment XYZ2 or XYZF2 is written.
struct GifVertex {
    u16 x = 0, y = 0;   // 12.4 fixed point, before XYOFFSET
    u32 z = 0;
    u8 r = 0, g = 0, b = 0, a = 0, fog = 0;
    u32 s = 0, t = 0, q = 0; // floats as words (ST packed sets Q)
    bool drawing = true;     // false for XYZ3 / XYZF3 (ADC set: no drawing kick)
    u16 prim = 0;            // PRIM as this vertex is kicked
    u32 queued = 0;          // vertices kicked since PRIM was written, this one included
};

// One XGKICK: the program that sent it (the instruction index MSCAL started at) and what its packet drew.
struct Kick {
    u32 program = 0;     // the MSCAL address (instruction index)
    u32 upload = 0;      // the current upload, captured before this slot is overwritten
    u32 code_source = 0; // guest address the instruction at `program` was uploaded from (0: unknown)
    u64 run = 0;         // the program run it belongs to (counts MSCALs)
    u64 xyoffset = 0;    // XYOFFSET_1 as the GS held it at the kick (0: no write seen yet), from any path
    u32 prim = 0;        // PRIM's value when the first vertex was kicked
    std::array<u32, 4> view_axis{}; // PS2All input W axis, before projection or clipping
    std::vector<GifVertex> vertices;
    std::vector<std::pair<u8, u64>> registers; // A+D and PRIM writes, in order
    std::vector<u32> constants; // VU1 data memory from quadword 960 to 1023 at the kick, when capture_constants is on
};

struct ProgramStats {
    u32 source = 0;
    u64 runs = 0, kicks = 0, vertices = 0, cycles = 0, efu_ops = 0, unsupported = 0, overruns = 0;
};

class Machine {
public:
    Machine();
    // A DMA source chain on VIF1's path, starting at the tag at `address`, as the driver's queue starts it.
    void send_chain(u32 address);
    // A normal-mode transfer: `qwc` quadwords at `address`, no tags.
    void send_normal(u32 address, u32 qwc);
    // A GIF-path transfer (PATH3: chain or normal mode, no tags transferred): only its register writes are kept (XYOFFSET).
    void send_gif(u32 address, u32 qwc);
    using Entry = std::pair<u32, u32>; // upload header, entry PC
    // Kicks since the last take (the caller compares and discards them).
    std::vector<Kick> take_kicks();
    const std::map<Entry, ProgramStats>& programs() const { return programs_; }
    // The VIF commands are visible even when execution is disabled between samples.
    struct Usage { u64 loads = 0, starts = 0, resumes = 0; };
    const std::map<u32, Usage>& usage() const { return usage_; }
    u64 chains() const { return chains_; }
    u64 vif_unsupported() const { return vif_unsupported_; }
    std::string last_problem() const { return problem_; }
    // The instructions each entry point executed (pc -> the code word as first run, its source, how often), when enabled
    // (run --vu-listing): what to read of a program, since entries dispatch through registers set by earlier runs.
    struct Executed {
        u64 code = 0;
        u32 source = 0;
        u64 count = 0;
    };
    void enable_listing(bool on) { listing_ = on; }
    // With false, MSCAL and MSCNT start no program (the VIF codes and uploads still run): a sampled check skips the
    // programs between its windows.
    void set_running(bool on) { running_ = on; }
    void capture_constants(bool on) { capture_constants_ = on; }
    const std::map<Entry, std::map<u32, Executed>>& listing() const { return executed_; }

    // For the checks: run the program at `pc` on the present state (as MSCAL does), and access VU1's memories.
    void run_program(u32 pc, u32 stop_before = 2048);
    u32 next_pc() const { return program_; }
    std::array<u8, 16384>& data() { return mem_; }
    std::array<u64, 2048>& code() { return code_; }
    cpu::Context& registers() { return vu_; }

private:
    // VIF1
    void vif_run(const std::vector<u32>& words, const std::vector<u32>& phase, const std::vector<u32>& source);
    size_t vif_unpack(const std::vector<u32>& w, size_t at, u32 code);
    // VU1
    void step(u32& pc, bool& ending, u32& end_countdown, bool& branch_pending, u32& branch_target);
    void xgkick(u32 address);
    void gif_registers(const std::vector<u32>& words, size_t first, size_t qwords);
    void register_write(u8 reg, u64 value);
    u64 xyoffset_ = 0;
    u32* vf(u32 r) { return vu_.vf[r & 31]; }

    std::array<u8, 16384> mem_{};
    std::array<u64, 2048> code_{};
    std::array<u32, 2048> code_from_{};
    // All uploads in the census start at slot zero, 16 bytes past their header.
    u32 current_upload() const { return code_from_[0] >= 16 ? code_from_[0] - 16 : 0; }
    std::map<u32, Usage> usage_;
    cpu::Context vu_{};
    // VIF1's registers
    u32 cycle_cl_ = 1, cycle_wl_ = 1, mode_ = 0, mask_ = 0, base_ = 0, offset_ = 0, tops_ = 0, top_ = 0, itops_ = 0,
        itop_ = 0;
    bool dbf_ = false;
    std::array<u32, 4> row_{}, col_{};
    // VU1 timing: the cycle, when each VF field and Q and P become valid, the flag history (FMAC results reach the flags
    // four cycles after issue).
    u64 cycle_ = 0;
    std::array<std::array<u64, 4>, 32> vf_ready_{};
    u64 q_ready_ = 0, p_ready_ = 0;
    u32 q_pending_ = 0, p_pending_ = 0, p_ = 0;
    std::array<u64, 16> vi_ready_{}; // when an ILW's register can be tested
    u32 late_vi_ = 0;                // the register the previous pair's integer operation wrote,
    u16 late_value_ = 0;             // its value before that
    u64 late_cycle_ = 0;             // and the one cycle in which a branch still reads it
    static constexpr u8 kMac = 1, kStatus = 2, kClip = 4;
    struct Flags {
        u64 at;
        u32 mac, status, clip;
        u8 set; // which of the three the op wrote
    };
    std::vector<Flags> flags_; // newest last; the first holds the state before any op
    Flags visible_flags() const;
    void push_flags(u8 set);
    // GIF state carried between kicks
    u64 prim_ = 0;
    u32 queued_ = 0;
    u32 q_gif_ = 0x3F80'0000;
    GifVertex current_;
    // results
    u64 run_serial_ = 0, chains_ = 0, vif_unsupported_ = 0;
    u32 program_ = 0;
    std::vector<Kick> kicks_;
    std::map<Entry, ProgramStats> programs_;
    Entry entry_{};
    std::string problem_;
    bool listing_ = false;
    std::array<vu::Pair, 2048> decoded_{};
    std::array<bool, 2048> decoded_ok_{};
    ProgramStats* stats_ = nullptr;
    bool running_ = true, capture_constants_ = false;
    std::map<Entry, std::map<u32, Executed>> executed_;
};

} // namespace p3fes::vu1check
