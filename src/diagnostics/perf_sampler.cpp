#include "diagnostics/perf_sampler.h"

#include <algorithm>
#include <map>
#include <memory>
#include <unordered_map>

#include <windows.h>

#include <dbghelp.h>

#include "common/file.h"

namespace p3fes::perf {

namespace {

// Walks up to `max` frames from `ctx` (the sampled thread is suspended, so its stack stands still): the instruction
// pointer, then each return address the unwind data gives. A frame without unwind data is a leaf, whose return address
// is at the stack pointer. Reading a stack that is not one (a context switch caught half done) faults: the handler ends
// the walk. This function holds no object with a destructor, so it may use structured exception handling.
int walk_stack(CONTEXT* ctx, u64* out, int max) {
    int n = 0;
    __try {
        for (;;) {
            out[n++] = ctx->Rip;
            if (n >= max) break;
            DWORD64 image = 0;
            RUNTIME_FUNCTION* entry = RtlLookupFunctionEntry(ctx->Rip, &image, nullptr);
            if (entry) {
                void* handler_data = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx->Rip, entry, ctx, &handler_data, &frame, nullptr);
            } else {
                if (ctx->Rsp < 0x10000) break;
                ctx->Rip = *reinterpret_cast<DWORD64*>(ctx->Rsp);
                ctx->Rsp += 8;
            }
            if (ctx->Rip < 0x10000) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return n;
}

LONGLONG qpc() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

} // namespace

void* duplicate_current_thread() {
    HANDLE out = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &out,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        return nullptr;
    return out;
}

void* duplicate_thread_handle(void* handle) {
    HANDLE out = nullptr;
    if (!handle || !DuplicateHandle(GetCurrentProcess(), static_cast<HANDLE>(handle), GetCurrentProcess(), &out,
                                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        return nullptr;
    return out;
}

void close_handle(void* handle) {
    if (handle) CloseHandle(static_cast<HANDLE>(handle));
}

Sampler::Sampler(const SamplerOptions& options, void* ee_thread, void* render_thread) : options_(options) {
    const auto capacity = static_cast<size_t>(std::max(1.0, options.hz * options.max_seconds));
    const auto add = [&](void* handle, const char* name) {
        if (!handle) return;
        auto t = std::make_unique<Target>();
        t->handle = handle;
        t->name = name;
        t->samples.resize(capacity);
        targets_.push_back(std::move(t));
    };
    add(ee_thread, "ee");
    if (options.render_thread) add(render_thread, "render");
    else close_handle(render_thread);
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    thread_ = std::thread([this] { loop(); });
}

Sampler::~Sampler() {
    exit_.store(true);
    running_.store(false);
    SetEvent(static_cast<HANDLE>(wake_));
    if (thread_.joinable()) thread_.join();
    CloseHandle(static_cast<HANDLE>(wake_));
    for (auto& t : targets_) close_handle(t->handle);
}

void Sampler::start() {
    running_.store(true);
    SetEvent(static_cast<HANDLE>(wake_));
}

void Sampler::stop() {
    running_.store(false);
    while (busy_.load()) Sleep(1);
}

void Sampler::take(Target& t) {
    const u64 index = t.count.load(std::memory_order_relaxed);
    if (index >= t.samples.size()) return;
    Raw& slot = t.samples[index];
    const LONGLONG began = qpc();
    HANDLE h = static_cast<HANDLE>(t.handle);
    if (SuspendThread(h) == static_cast<DWORD>(-1)) {
        ++t.failed;
        return;
    }
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    const bool got = GetThreadContext(h, &ctx) != 0;
    if (got) {
        slot.zone = &t == targets_.front().get() ? g_zones.current.load(std::memory_order_relaxed) : 255;
        slot.depth = static_cast<u32>(walk_stack(&ctx, slot.pc, kDepth));
    }
    ResumeThread(h);
    const LONGLONG ended = qpc();
    if (!got) {
        ++t.failed;
        return;
    }
    static const double us_per_tick = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1e6 / static_cast<double>(f.QuadPart);
    }();
    t.pause_us += static_cast<double>(ended - began) * us_per_tick;
    t.count.store(index + 1, std::memory_order_relaxed);
}

void Sampler::loop() {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    const LONGLONG period = std::max<LONGLONG>(1, static_cast<LONGLONG>(static_cast<double>(freq.QuadPart) / options_.hz));
    for (;;) {
        WaitForSingleObject(static_cast<HANDLE>(wake_), INFINITE);
        if (exit_.load()) break;
        busy_.store(true);
        LONGLONG next = qpc() + period;
        while (running_.load() && !exit_.load()) {
            for (auto& t : targets_) take(*t);
            const LONGLONG now = qpc();
            if (next > now && timer) {
                LARGE_INTEGER due;
                due.QuadPart = -static_cast<LONGLONG>(static_cast<double>(next - now) * 1e7 / static_cast<double>(freq.QuadPart));
                if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
            } else if (!timer) {
                Sleep(1);
            }
            next += period;
            if (const LONGLONG after = qpc(); next < after) next = after; // fell behind: do not catch up
        }
        busy_.store(false);
    }
    if (timer) CloseHandle(timer);
}

// ---------------------------------------------------------------------------------------------------------
// Naming the addresses
// ---------------------------------------------------------------------------------------------------------

namespace {

struct Info {
    u32 guest = 0;       // the translated guest function the address is in (0: none)
    std::string symbol;  // the host symbol (empty: none known)
    std::string module;  // the module's file name
    u64 rva = 0;         // the address's offset in the module
    bool idle = false;   // a wait in the system library
};

class Namer {
public:
    explicit Namer(const ResolveOptions& options) {
        process_ = GetCurrentProcess();
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
        wchar_t path[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
        exe_ = reinterpret_cast<u64>(GetModuleHandleW(nullptr));
        std::wstring dir = path;
        if (const size_t slash = dir.find_last_of(L"\\/"); slash != std::wstring::npos) dir.resize(slash);
        // The search path is the program's own folder only: no symbol server, nothing from the network.
        ready_ = SymInitializeW(process_, dir.c_str(), TRUE) != 0;
        for (size_t i = 0; i < options.table_size; ++i)
            guest_by_host_.emplace(reinterpret_cast<u64>(options.table[i].function), options.table[i].address);
    }
    ~Namer() {
        if (ready_) SymCleanup(process_);
    }

    const Info& info(u64 pc) {
        const auto it = cache_.find(pc);
        if (it != cache_.end()) return it->second;
        return cache_.emplace(pc, make(pc)).first->second;
    }
    bool symbols() const { return ready_ && any_symbol_; }

    // "file:line" of an address (the file's name without its folders), empty when the PDB has no line for it.
    std::string line(u64 pc) {
        if (!ready_) return {};
        IMAGEHLP_LINEW64 found{};
        found.SizeOfStruct = sizeof(found);
        DWORD displacement = 0;
        if (!SymGetLineFromAddrW64(process_, pc, &displacement, &found) || !found.FileName) return {};
        std::wstring file = found.FileName;
        if (const size_t slash = file.find_last_of(L"\\/"); slash != std::wstring::npos) file.erase(0, slash + 1);
        return std::format("{}:{}", display(fs::path(file)), found.LineNumber);
    }

private:
    Info make(u64 pc) {
        Info out;
        HMODULE module = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(pc), &module)) {
            wchar_t file[MAX_PATH] = {};
            GetModuleFileNameW(module, file, MAX_PATH);
            std::wstring name = file;
            if (const size_t slash = name.find_last_of(L"\\/"); slash != std::wstring::npos) name.erase(0, slash + 1);
            out.module = display(fs::path(name));
            out.rva = pc - reinterpret_cast<u64>(module);
        } else {
            out.module = "(unknown)";
        }
        if (ready_) {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME] = {};
            SYMBOL_INFO* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = MAX_SYM_NAME;
            DWORD64 displacement = 0;
            if (SymFromAddr(process_, pc, &displacement, symbol)) {
                out.symbol = symbol->Name;
                // A symbol with a size is exact. One without (a public symbol of code that has no debug records:
                // assembly, a library built without them) only says what comes before the address, so the offset,
                // in 256-byte steps, tells the regions apart.
                if (symbol->Size == 0 && displacement > 64)
                    out.symbol += std::format(" (no size: +0x{:x})", displacement & ~DWORD64{0xFF});
                else if (symbol->Size != 0 && displacement >= symbol->Size)
                    out.symbol = std::format("(after {}: +0x{:x})", symbol->Name, displacement);
                any_symbol_ = true;
                if (const auto g = guest_by_host_.find(symbol->Address);
                    g != guest_by_host_.end() && displacement < (symbol->Size ? symbol->Size : 1u << 16))
                    out.guest = g->second;
            }
        }
        if (!out.guest && out.symbol.empty() && reinterpret_cast<u64>(module) == exe_) {
            // No symbols at all: the nearest generated function at or below the address, if the table has one close by.
            u64 best = 0;
            u32 guest = 0;
            for (const auto& [host, address] : guest_by_host_)
                if (host <= pc && host > best) best = host, guest = address;
            if (best && pc - best < (1u << 16)) out.guest = guest;
        }
        const std::string& s = out.symbol;
        out.idle = s.starts_with("NtWait") || s.starts_with("ZwWait") || s.starts_with("NtDelayExecution") ||
                   s.starts_with("NtRemoveIoCompletion") || s.find("SleepConditionVariable") != std::string::npos ||
                   s.starts_with("WaitOnAddress") || s.starts_with("RtlWaitOnAddress") ||
                   s.starts_with("NtAlertThread") || s.starts_with("ZwAlert");
        return out;
    }

    void* process_ = nullptr;
    u64 exe_ = 0;
    bool ready_ = false, any_symbol_ = false;
    std::unordered_map<u64, u32> guest_by_host_;
    std::unordered_map<u64, Info> cache_;
};

std::vector<ProfileRow> top_rows(std::vector<ProfileRow> rows, size_t top, u64 total) {
    for (ProfileRow& r : rows) r.percent = total ? 100.0 * static_cast<double>(r.samples) / static_cast<double>(total) : 0;
    std::ranges::sort(rows, [](const ProfileRow& a, const ProfileRow& b) {
        return a.samples != b.samples ? a.samples > b.samples : (a.guest != b.guest ? a.guest < b.guest : a.name < b.name);
    });
    if (rows.size() > top) rows.resize(top);
    return rows;
}

} // namespace

Profile Sampler::resolve(const ResolveOptions& options, double window_seconds) {
    Profile p;
    p.hz = options_.hz;
    p.stack_depth = kDepth;
    p.window_seconds = window_seconds;
    Namer namer(options);
    double pause_total = 0;
    u64 pause_count = 0;
    for (const auto& target : targets_) {
        ThreadProfile tp;
        tp.thread = target->name;
        const u64 count = std::min<u64>(target->count.load(), target->samples.size());
        tp.samples = count;
        p.samples += count;
        p.failed += target->failed;
        pause_total += target->pause_us;
        pause_count += count;
        std::map<u32, u64> guest_self, guest_inclusive;
        std::map<std::string, u64> native_self, modules;
        std::map<std::string, std::string> native_at; // an address in the function, as module+offset (for objdump)
        std::map<std::string, std::map<std::string, u64>> native_from; // who called it, by the next frame up
        std::map<std::string, std::pair<u64, std::string>> line_samples; // source line -> samples, the function
        const auto guest_row = [&](u32 address, u64 samples) {
            ProfileRow r;
            r.guest = address;
            r.samples = samples;
            r.name = std::format("guest::f_{:08x}", address);
            if (options.guest_name) r.detail = options.guest_name(address);
            return r;
        };
        for (u64 i = 0; i < count; ++i) {
            const Raw& s = target->samples[i];
            if (s.depth == 0) continue;
            const Info& top = namer.info(s.pc[0]);
            if (s.zone < kZoneCount) ++tp.zone_samples[s.zone];
            ++modules[top.module];
            if (top.idle) ++tp.idle;
            if (top.guest) {
                ++tp.in_guest;
                ++guest_self[top.guest];
                // A translated function named by --profile-lines (guest::f_0046b510) reports its lines too: the
                // generated code's line is the guest instruction's statement.
                if (!options.lines_of.empty() &&
                    std::format("guest::f_{:08x}", top.guest).find(options.lines_of) != std::string::npos) {
                    std::string line = namer.line(s.pc[0]);
                    if (line.empty()) line = std::format("(no line) +0x{:x}", top.rva);
                    auto& entry = line_samples[line];
                    ++entry.first;
                    entry.second = std::format("guest::f_{:08x}", top.guest);
                }
            } else {
                ++tp.in_native;
                if (!top.idle) {
                    const std::string name = top.symbol.empty() ? top.module : top.symbol;
                    ++native_self[name];
                    native_at.emplace(name, std::format("{}+0x{:x}", top.module, top.rva));
                    if (!options.lines_of.empty() && name.find(options.lines_of) != std::string::npos) {
                        std::string line = namer.line(s.pc[0]);
                        if (line.empty()) line = std::format("(no line) +0x{:x}", top.rva);
                        auto& entry = line_samples[line];
                        ++entry.first;
                        entry.second = name;
                    }
                    if (s.depth > 1) {
                        const Info& caller = namer.info(s.pc[1] - 1);
                        ++native_from[name][caller.guest ? std::format("guest::f_{:08x}", caller.guest)
                                           : caller.symbol.empty() ? caller.module : caller.symbol];
                    }
                }
            }
            if (top.idle) continue;
            u32 nearest = top.guest;
            for (u32 f = 1; !nearest && f < s.depth; ++f) nearest = namer.info(s.pc[f] - 1).guest;
            if (nearest) ++guest_inclusive[nearest];
        }
        std::vector<ProfileRow> rows;
        for (const auto& [address, n] : guest_self) rows.push_back(guest_row(address, n));
        tp.guest = top_rows(std::move(rows), options.top, count);
        rows.clear();
        for (const auto& [name, n] : native_self) {
            ProfileRow r;
            r.name = name;
            r.detail = native_at[name];
            r.samples = n;
            {
                std::vector<std::pair<u64, std::string>> from;
                for (const auto& [caller, count] : native_from[name]) from.emplace_back(count, caller);
                std::ranges::sort(from, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
                for (size_t i = 0; i < from.size() && i < 3; ++i)
                    r.from += std::format("{}{} ({})", i ? "; " : "", from[i].second, from[i].first);
            }
            rows.push_back(std::move(r));
        }
        tp.native = top_rows(std::move(rows), options.top, count);
        rows.clear();
        for (const auto& [name, n] : modules) {
            ProfileRow r;
            r.name = name;
            r.samples = n;
            rows.push_back(std::move(r));
        }
        tp.modules = top_rows(std::move(rows), options.top, count);
        rows.clear();
        for (const auto& [line, entry] : line_samples) {
            ProfileRow r;
            r.name = line;
            r.detail = entry.second;
            r.samples = entry.first;
            rows.push_back(std::move(r));
        }
        tp.lines = top_rows(std::move(rows), std::max<size_t>(options.top, 60), count);
        rows.clear();
        for (const auto& [address, n] : guest_inclusive) rows.push_back(guest_row(address, n));
        tp.guest_inclusive = top_rows(std::move(rows), options.top, count);
        p.threads.push_back(std::move(tp));
    }
    p.pause_us_mean = pause_count ? pause_total / static_cast<double>(pause_count) : 0;
    if (window_seconds > 0 && !targets_.empty())
        p.achieved_hz = static_cast<double>(std::min<u64>(targets_.front()->count.load(), targets_.front()->samples.size())) / window_seconds;
    return p;
}

} // namespace p3fes::perf
