#pragma once
// Which arithmetic flags reached code can ever read (DESIGN.txt section 2: flags are computed only where they
// are consumed). The EE FPU and VU0 keep flags that arithmetic sets as a side effect: the FPU's cause and
// sticky bits and condition bit (FCR31), VU0's MAC, status and clip flags. Guest code can see them only through
// CFC1 $31, BC1T and BC1F (the condition bit), and CFC2 of the status, MAC and clip registers. This finds
// those instructions, the classes they read, and what the value is used for.

#include <map>

#include "recompiler/ee_analysis.h"

namespace p3fes::ee {

// A reached instruction that reads or writes a flag register.
struct FlagSite {
    u32 pc = 0;
    u32 function = 0;
    unsigned reg = 0;  // the control register number (CFC1, CFC2, CTC1, CTC2)
    std::string use;   // what happens to the value read: "andi 0x...", "stored", "returned", ...
};

struct FlagConsumers {
    std::vector<FlagSite> fcr31_reads;        // CFC1 $31: every FCR31 bit
    std::vector<FlagSite> fcr31_writes;       // CTC1 $31
    std::vector<FlagSite> fp_condition_reads;  // BC1T, BC1F and their likely forms: the condition bit
    std::vector<FlagSite> vu_status_reads;    // CFC2 status (16)
    std::vector<FlagSite> vu_mac_reads;       // CFC2 MAC (17)
    std::vector<FlagSite> vu_clip_reads;      // CFC2 clip (18)
    std::vector<FlagSite> vu_status_writes;   // CTC2 status, clip or FBRST (reset)
    std::map<unsigned, u32> cfc2_by_register;  // every CFC2 and CTC2 site, by control register number
    std::map<unsigned, u32> ctc2_by_register;
    u32 fp_condition_writes = 0;              // C.cond.S sites
    u32 fp_arithmetic_sites = 0;              // FPU instructions that update the cause and sticky bits
    u32 vu_flag_sites = 0;                    // VU0 instructions that update MAC and status
    u32 vu_clip_sites = 0;                    // VCLIP sites
    u32 vu_division_sites = 0;                // VDIV, VSQRT and VRSQRT sites (they set the status flag's I and D)
};

// The classes the generated code must compute: a class that nothing reads is skipped.
struct FlagPlan {
    bool fpu_exceptions = true;  // FCR31's cause and sticky bits (the condition bit is always exact)
    bool vu_mac = true;
    bool vu_status = true;
    bool vu_clip = true;
};

FlagConsumers find_flag_consumers(const Analysis& analysis);
FlagPlan plan_flags(const FlagConsumers& consumers);

}  // namespace p3fes::ee
