#include "diagnostics/unicorn_oracle.h"

#include <windows.h>

namespace p3fes {

namespace uc {

namespace {

// A function pointer from a library symbol (a plain cast between the two is not portable C++).
template <class F>
F symbol(void* library, const char* name) {
    void* address = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
    if (!address)
        fail("the Unicorn library does not export {}: it is not Unicorn 2.1.4 (run third_party/unicorn/build.cmd)",
             name);
    F function;
    static_assert(sizeof function == sizeof address);
    std::memcpy(&function, &address, sizeof function);
    return function;
}

}  // namespace

fs::path library_path(const fs::path& local) { return local / "unicorn" / "unicorn.dll"; }

const Api& load_api(const fs::path& path) {
    static Api api;
    static bool loaded = false;
    if (loaded) return api;
    if (!fs::exists(path))
        fail("Unicorn is not built: {} is missing; run third_party\\unicorn\\build.cmd", display(path));
    void* library = LoadLibraryW(fs::absolute(path).c_str());  // by full path, so no other copy is found
    if (!library) fail("cannot load {}: run third_party\\unicorn\\build.cmd again", display(path));
    api.version = symbol<decltype(api.version)>(library, "uc_version");
    unsigned major = 0, minor = 0;
    api.release = api.version(&major, &minor);
    if (api.release != 0x020104ff) {
        FreeLibrary(static_cast<HMODULE>(library));
        fail("{} has Unicorn version 0x{:08x}; expected 2.1.4 final", display(path), api.release);
    }
    api.open = symbol<decltype(api.open)>(library, "uc_open");
    api.close = symbol<decltype(api.close)>(library, "uc_close");
    api.ctl = symbol<decltype(api.ctl)>(library, "uc_ctl");
    api.strerror = symbol<decltype(api.strerror)>(library, "uc_strerror");
    api.reg_write_batch = symbol<decltype(api.reg_write_batch)>(library, "uc_reg_write_batch");
    api.reg_read_batch = symbol<decltype(api.reg_read_batch)>(library, "uc_reg_read_batch");
    api.mem_map = symbol<decltype(api.mem_map)>(library, "uc_mem_map");
    api.mem_map_ptr = symbol<decltype(api.mem_map_ptr)>(library, "uc_mem_map_ptr");
    api.mem_read = symbol<decltype(api.mem_read)>(library, "uc_mem_read");
    api.mem_write = symbol<decltype(api.mem_write)>(library, "uc_mem_write");
    api.emu_start = symbol<decltype(api.emu_start)>(library, "uc_emu_start");
    loaded = true;
    return api;
}

}  // namespace uc

namespace {

// Register ids: $0..$31, HI, LO.
constexpr int kRegisters = 34;
std::array<int, kRegisters> register_ids() {
    std::array<int, kRegisters> ids{};
    for (int n = 0; n < 32; ++n) ids[n] = uc::kRegGpr0 + n;
    ids[32] = uc::kRegHi;
    ids[33] = uc::kRegLo;
    return ids;
}

}  // namespace

Oracle::Oracle(const fs::path& library, int cpu_model) : api_(uc::load_api(library)), cpu_model_(cpu_model) { open(); }

void Oracle::open() {
    int error = api_.open(uc::kArchMips, uc::kModeMips64, &engine_);
    if (error != uc::kErrOk) fail("Unicorn: uc_open failed: {}", api_.strerror(error));
    // The CPU model has to be chosen before the engine starts.
    error = api_.ctl(engine_, uc::kCtlWriteCpuModel, cpu_model_);
    if (error != uc::kErrOk) fail("Unicorn: cannot select CPU model {}: {}", cpu_model_, api_.strerror(error));
}

void Oracle::restart() {
    api_.close(engine_);
    engine_ = nullptr;
    open();
    for (const Region& region : mapped_) map_region(region);
}

void Oracle::map_region(const Region& region) {
    const int error = region.host ? api_.mem_map_ptr(engine_, region.address, region.size, uc::kProtAll, region.host)
                                  : api_.mem_map(engine_, region.address, region.size, uc::kProtAll);
    if (error != uc::kErrOk)
        fail("Unicorn: cannot map 0x{:x}+0x{:x}: {}", region.address, region.size, api_.strerror(error));
}

Oracle::~Oracle() {
    if (engine_) api_.close(engine_);
}

std::string Oracle::version_text() const {
    return std::format("{}.{}.{}", api_.release >> 24, (api_.release >> 16) & 255, (api_.release >> 8) & 255);
}

std::string Oracle::error_text(int error) const { return api_.strerror(error); }

void Oracle::map(u64 address, u64 size) { map_host(address, size, nullptr); }

void Oracle::map_host(u64 address, u64 size, void* host) {
    const Region region{address, size, host};
    map_region(region);
    mapped_.push_back(region);
}

void Oracle::write(u64 address, const void* bytes, u64 size) {
    const int error = api_.mem_write(engine_, address, bytes, size);
    if (error != uc::kErrOk) fail("Unicorn: cannot write 0x{:x}+0x{:x}: {}", address, size, api_.strerror(error));
}

void Oracle::read(u64 address, void* bytes, u64 size) {
    const int error = api_.mem_read(engine_, address, bytes, size);
    if (error != uc::kErrOk) fail("Unicorn: cannot read 0x{:x}+0x{:x}: {}", address, size, api_.strerror(error));
}

void Oracle::write_state(const MipsState& state) {
    static const std::array<int, kRegisters> ids = register_ids();
    std::array<u64, kRegisters> values{};
    std::array<void*, kRegisters> pointers{};
    for (int n = 0; n < 32; ++n) values[n] = state.gpr[n];
    values[32] = state.hi;
    values[33] = state.lo;
    for (int n = 0; n < kRegisters; ++n) pointers[n] = &values[n];
    const int error = api_.reg_write_batch(engine_, ids.data(), pointers.data(), kRegisters);
    if (error != uc::kErrOk) fail("Unicorn: cannot write the registers: {}", api_.strerror(error));
}

MipsState Oracle::read_state() {
    static const std::array<int, kRegisters> ids = register_ids();
    std::array<u64, kRegisters> values{};
    std::array<void*, kRegisters> pointers{};
    for (int n = 0; n < kRegisters; ++n) pointers[n] = &values[n];
    const int error = api_.reg_read_batch(engine_, ids.data(), pointers.data(), kRegisters);
    if (error != uc::kErrOk) fail("Unicorn: cannot read the registers: {}", api_.strerror(error));
    MipsState state;
    for (int n = 0; n < 32; ++n) state.gpr[n] = values[n];
    state.hi = values[32];
    state.lo = values[33];
    return state;
}

u64 Oracle::read_pc() {
    int id = uc::kRegPc;
    u64 pc = 0;
    void* value = &pc;
    const int error = api_.reg_read_batch(engine_, &id, &value, 1);
    if (error != uc::kErrOk) fail("Unicorn: cannot read the pc: {}", api_.strerror(error));
    return pc;
}

int Oracle::run(u64 begin, u64 until, u64 count) { return api_.emu_start(engine_, begin, until, 0, count); }

}  // namespace p3fes
