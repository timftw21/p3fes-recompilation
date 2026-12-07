#include "cpu/arena.h"

#include <windows.h>

#include <memoryapi.h>

// VirtualAlloc2 and MapViewOfFile3 (Windows 10 version 1803) live in the OneCore umbrella library.
#pragma comment(lib, "onecore.lib")

namespace p3fes::cpu {

namespace {

constexpr u64 kBase = layout::kWindowBase;

[[noreturn]] void fail_windows(const char* what, u64 address = 0) {
    fail("guest window: cannot {} at 0x{:x} (Windows error {})", what, address, GetLastError());
}

// What occupies the window when the reservation fails, so the message says what is in the way.
std::string first_occupant() {
    for (u64 at = kBase; at < kBase + layout::kWindowSize;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info) == 0) break;
        if (info.State != MEM_FREE)
            return std::format("0x{:x}+0x{:x} is {} memory ({})", reinterpret_cast<u64>(info.BaseAddress),
                               static_cast<u64>(info.RegionSize),
                               info.Type == MEM_IMAGE ? "image" : info.Type == MEM_MAPPED ? "mapped" : "private",
                               info.State == MEM_RESERVE ? "reserved" : "committed");
        at = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
    }
    return "nothing was found in the range";
}

// Splits [at, at + size) off the placeholder that holds it so the range can be replaced on its own.
void isolate(u64 at, u64 size) {
    if (!VirtualFree(reinterpret_cast<void*>(at), size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
        fail_windows("split a placeholder", at);
}

// Private memory for one 64 KiB block, committed read and write. The caller makes the pages it does not
// want reachable inaccessible.
void commit_block(u32 guest) {
    const u64 at = kBase + guest;
    isolate(at, layout::kAllocationGranularity);
    if (!VirtualAlloc2(GetCurrentProcess(), reinterpret_cast<void*>(at), layout::kAllocationGranularity,
                       MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0))
        fail_windows("replace a placeholder with private memory", at);
    if (!VirtualAlloc(reinterpret_cast<void*>(at), layout::kAllocationGranularity, MEM_COMMIT, PAGE_READWRITE))
        fail_windows("commit private memory", at);
}

void make_inaccessible(u32 guest, u64 size) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(kBase + guest), size, PAGE_NOACCESS, &old))
        fail_windows("protect pages", kBase + guest);
}

// Gives back everything inside the window: views of the RAM section, the private blocks and the remaining
// placeholders are all ours.
void release_window(HANDLE ram) {
    // Private blocks can contain several protection regions. Find the entire allocation's end
    // while we still own it, so cleanup never queries freed space or needs a heap allocation.
    for (u64 at = kBase; at < kBase + layout::kWindowSize;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info)) break;
        const auto base = info.AllocationBase;
        const bool mapped = info.Type == MEM_MAPPED;
        do {
            at = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
        } while (at < kBase + layout::kWindowSize &&
                 VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info) && info.AllocationBase == base);
        if (mapped) UnmapViewOfFile2(GetCurrentProcess(), base, 0);
        else if (base) VirtualFree(base, 0, MEM_RELEASE);
    }
    if (ram) CloseHandle(ram);
}

}  // namespace

Arena::Arena() {
    if (!VirtualAlloc2(GetCurrentProcess(), reinterpret_cast<void*>(kBase), layout::kWindowSize,
                       MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) {
        const DWORD error = GetLastError();
        fail("cannot reserve the guest window at 0x{:x} ({} GiB): the address range is taken or unavailable "
             "(Windows error {}); {}",
             kBase, layout::kWindowSize >> 30, error, first_occupant());
    }
    try {
        // One pagefile-backed section is main RAM; every mirror maps all of it, so aliases are the same pages.
        HANDLE section =
            CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, layout::kRamSize, nullptr);
        if (!section) fail_windows("create the RAM section");
        ram_ = section;
        for (const u32 mirror : layout::kRamMirrors) {
            isolate(kBase + mirror, layout::kRamSize);
            if (!MapViewOfFile3(section, GetCurrentProcess(), reinterpret_cast<void*>(kBase + mirror), 0,
                                layout::kRamSize, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0))
                fail_windows("map main RAM", kBase + mirror);
        }

        // The scratchpad and VU0's memories are smaller than an allocation block: commit the block and make
        // the pages the EE cannot reach inaccessible.
        static_assert(layout::kScratchpad % layout::kAllocationGranularity == 0);
        static_assert(layout::kScratchpadSize <= layout::kAllocationGranularity);
        commit_block(layout::kScratchpad);
        make_inaccessible(layout::kScratchpad + layout::kScratchpadSize,
                          layout::kAllocationGranularity - layout::kScratchpadSize);

        constexpr u32 vu0_block = layout::kVu0Micro;
        constexpr u32 micro_end = layout::kVu0Micro + layout::kVu0MicroSize;
        constexpr u32 data_end = layout::kVu0Data + layout::kVu0DataSize;
        static_assert(vu0_block % layout::kAllocationGranularity == 0);
        static_assert(micro_end <= layout::kVu0Data && data_end <= vu0_block + layout::kAllocationGranularity);
        commit_block(vu0_block);
        make_inaccessible(micro_end, layout::kVu0Data - micro_end);
        make_inaccessible(data_end, vu0_block + layout::kAllocationGranularity - data_end);
    } catch (...) {
        release_window(static_cast<HANDLE>(ram_));
        throw;
    }
}

Arena::~Arena() { release_window(static_cast<HANDLE>(ram_)); }

bool Arena::accessible(u32 guest, u64 size) const {
    if (size > layout::kWindowSize - guest) return false;
    const u64 end = kBase + guest + size;
    for (u64 at = kBase + guest; at < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info) == 0) return false;
        if (info.State != MEM_COMMIT || info.Protect != PAGE_READWRITE) return false;
        at = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
    }
    return true;
}

void Arena::write(u32 guest, std::span<const u8> bytes) {
    if (!accessible(guest, bytes.size())) fail("guest memory 0x{:08x}+0x{:x} is not accessible", guest, bytes.size());
    if (!bytes.empty()) std::memcpy(host(guest), bytes.data(), bytes.size());
}

void Arena::load_image(const EeImage& image) {
    // Validate every LOAD range before modifying RAM, including segments that only reserve zeroed memory.
    for (const ElfSegment& s : image.segments()) {
        if (s.type != 1) continue;
        u32 offset;
        if (s.filesz > s.memsz || (s.memsz && (!layout::ram_offset(s.vaddr, offset) ||
                                                s.memsz > layout::kRamSize - offset)))
            fail("the executable's segment 0x{:08x}+0x{:x} does not fit main RAM", s.vaddr, s.memsz);
    }
    for (const ElfSegment& s : image.segments()) {
        if (s.type != 1 || !s.memsz) continue;
        if (s.filesz) write(s.vaddr, image.image());
        if (s.memsz > s.filesz) std::memset(host(s.vaddr) + s.filesz, 0, s.memsz - s.filesz);
    }
}

}  // namespace p3fes::cpu
