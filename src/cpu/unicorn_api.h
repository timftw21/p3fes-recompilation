#pragma once
// The few Unicorn 2.1.4 declarations p3fes-tool uses (DESIGN.txt sections 6 and 8: the independent MIPS
// reference for the CPU checks).
//
// Unicorn is GPL-2.0 software. It is loaded at run time from data/local/unicorn/ (built by
// third_party/unicorn/build.cmd), never linked into p3fes-tool or p3fes, and its headers are not included here:
// the constants below are copied from its public headers (include/unicorn/unicorn.h and mips.h, API 2.1.4) and
// the loaded library's version is checked.
//
// Models. Unicorn emulates MIPS with QEMU's translator, which has one model per CPU:
//  - UC_CPU_MIPS64_R4000 is a MIPS III CPU (64-bit registers, branch-likely, LWL/LWR/LDL/LDR, MULT/DIV with
//    HI/LO, traps). It rejects MIPS IV and MIPS32/64 instructions, so it covers exactly the MIPS III subset the
//    R5900 shares and cannot hide an instruction that MIPS III lacks.
//  - UC_CPU_MIPS64_MIPS64R2_GENERIC adds MOVZ and MOVN (MIPS IV) and MADD and MADDU (MIPS32/64 SPECIAL2), which
//    the R5900 also has; the R4000 model raises a reserved-instruction exception for them.

#include <cstddef>
#include <cstdint>

#include "common/file.h"

namespace p3fes::uc {

// Architecture and mode: UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_LITTLE_ENDIAN.
inline constexpr int kArchMips = 3;
inline constexpr int kModeMips64 = 8;
inline constexpr int kCpuMips64R4000 = 0;          // uc_cpu_mips64: UC_CPU_MIPS64_R4000
inline constexpr int kCpuMips64R2Generic = 5;      // UC_CPU_MIPS64_MIPS64R2_GENERIC

// Memory permissions.
inline constexpr uint32_t kProtRead = 1, kProtWrite = 2, kProtExec = 4, kProtAll = 7;

// uc_err values the harness tells apart (0 is success).
inline constexpr int kErrOk = 0;
inline constexpr int kErrReadUnmapped = 6, kErrWriteUnmapped = 7, kErrFetchUnmapped = 8, kErrInsnInvalid = 10;
inline constexpr int kErrException = 21;

// uc_ctl: UC_CTL_WRITE(UC_CTL_CPU_MODEL, 1).
inline constexpr int kCtlWriteCpuModel = 7 | (1 << 26) | (1 << 30);

// uc_mips_reg: PC is 1, $0 to $31 are 2 to 33, HI and LO are 129 and 130.
inline constexpr int kRegPc = 1, kRegGpr0 = 2, kRegHi = 129, kRegLo = 130;

// The exported functions the harness calls, resolved by name from the library (see unicorn_oracle.cpp). All of
// them are plain C functions returning a uc_err (an int) except version.
struct Api {
    unsigned release{};
    unsigned (*version)(unsigned* major, unsigned* minor);
    int (*open)(int arch, int mode, void** engine);
    int (*close)(void* engine);
    int (*ctl)(void* engine, int control, ...);
    const char* (*strerror)(int error);
    int (*reg_write_batch)(void* engine, const int* regs, void* const* values, int count);
    int (*reg_read_batch)(void* engine, const int* regs, void** values, int count);
    int (*mem_map)(void* engine, uint64_t address, uint64_t size, uint32_t perms);
    int (*mem_map_ptr)(void* engine, uint64_t address, uint64_t size, uint32_t perms, void* host);
    int (*mem_read)(void* engine, uint64_t address, void* bytes, size_t size);
    int (*mem_write)(void* engine, uint64_t address, const void* bytes, size_t size);
    int (*emu_start)(void* engine, uint64_t begin, uint64_t until, uint64_t timeout, size_t count);
};

// Loads the library at `path` (LoadLibraryW, by full path) and resolves every function. Fails with a message
// that says to run third_party/unicorn/build.cmd when the file is missing or is not Unicorn 2.1.4 final.
const Api& load_api(const fs::path& path);

// Where the build script leaves the library.
fs::path library_path(const fs::path& local);

}  // namespace p3fes::uc
