#include "system/fiber.h"

#include <windows.h>

#include <intrin.h>

#include <array>
#include <atomic>
#include <cstdlib>

#include "cpu/fault.h"

namespace p3fes::system {

// The switch. Layout of what it leaves on the old stack, from the saved stack pointer up: ten XMM registers
// and the MXCSR and x87 control words (0xA8 bytes total), then r15, r14, r13, r12, rsi, rdi, rbx, rbp and the return address.
// A new fiber's stack is built to look like that, with the return address pointing at p3fes_fiber_start and
// rbx holding the fiber: the first switch "returns" into the start stub.
extern "C" void p3fes_fiber_switch(void** save_sp, void* new_sp);
extern "C" void p3fes_fiber_start();
extern "C" [[noreturn]] void p3fes_fiber_main(Fiber* fiber);

// clang-cl assembles module-level assembly in Intel syntax by default; this is written in AT&T syntax.
__asm__(".att_syntax prefix\n"
        ".text\n"
        ".def p3fes_fiber_switch\n .scl 2\n .type 32\n .endef\n"
        ".globl p3fes_fiber_switch\n"
        ".p2align 4\n"
        "p3fes_fiber_switch:\n"
        "    pushq %rbp\n"
        "    pushq %rbx\n"
        "    pushq %rdi\n"
        "    pushq %rsi\n"
        "    pushq %r12\n"
        "    pushq %r13\n"
        "    pushq %r14\n"
        "    pushq %r15\n"
        "    subq $0xA8, %rsp\n"
        "    movaps %xmm6,  0x00(%rsp)\n"
        "    movaps %xmm7,  0x10(%rsp)\n"
        "    movaps %xmm8,  0x20(%rsp)\n"
        "    movaps %xmm9,  0x30(%rsp)\n"
        "    movaps %xmm10, 0x40(%rsp)\n"
        "    movaps %xmm11, 0x50(%rsp)\n"
        "    movaps %xmm12, 0x60(%rsp)\n"
        "    movaps %xmm13, 0x70(%rsp)\n"
        "    movaps %xmm14, 0x80(%rsp)\n"
        "    movaps %xmm15, 0x90(%rsp)\n"
        "    stmxcsr 0xA0(%rsp)\n"
        "    fnstcw 0xA4(%rsp)\n"
        "    movq %rsp, (%rcx)\n"
        "    movq %rdx, %rsp\n"
        "    ldmxcsr 0xA0(%rsp)\n"
        "    fldcw 0xA4(%rsp)\n"
        "    movaps 0x00(%rsp), %xmm6\n"
        "    movaps 0x10(%rsp), %xmm7\n"
        "    movaps 0x20(%rsp), %xmm8\n"
        "    movaps 0x30(%rsp), %xmm9\n"
        "    movaps 0x40(%rsp), %xmm10\n"
        "    movaps 0x50(%rsp), %xmm11\n"
        "    movaps 0x60(%rsp), %xmm12\n"
        "    movaps 0x70(%rsp), %xmm13\n"
        "    movaps 0x80(%rsp), %xmm14\n"
        "    movaps 0x90(%rsp), %xmm15\n"
        "    addq $0xA8, %rsp\n"
        "    popq %r15\n"
        "    popq %r14\n"
        "    popq %r13\n"
        "    popq %r12\n"
        "    popq %rsi\n"
        "    popq %rdi\n"
        "    popq %rbx\n"
        "    popq %rbp\n"
        "    retq\n"
        ".def p3fes_fiber_start\n .scl 2\n .type 32\n .endef\n"
        ".globl p3fes_fiber_start\n"
        ".p2align 4\n"
        "p3fes_fiber_start:\n"
        "    movq %rbx, %rcx\n"
        "    subq $0x20, %rsp\n"
        "    callq p3fes_fiber_main\n"
        "    int3\n"
        ".intel_syntax noprefix\n");

extern "C" [[noreturn]] void p3fes_fiber_main(Fiber* fiber) {
    fiber->entry(fiber->arg);
    // A fiber's entry hands control back for good instead of returning; there is nothing to return to.
    std::abort();
}

namespace {

constexpr size_t kPage = 0x1000;
constexpr size_t kBottomGuard = kPage;  // never touched
constexpr size_t kRedZone = 16 * kPage; // room for the exception dispatcher after the guard page fires
constexpr size_t kGuardPage = kPage;    // PAGE_GUARD

// The host stacks, for classifying a fault by address (any thread may fault; only atomics are read).
struct Slot {
    std::atomic<u64> low{0}, high{0}, bytes{0};
};
std::array<Slot, 1024> g_slots;

int claim_slot(u64 low, u64 high, u64 bytes) {
    for (size_t i = 0; i < g_slots.size(); ++i) {
        u64 expected = 0;
        if (g_slots[i].low.compare_exchange_strong(expected, UINT64_MAX)) {
            g_slots[i].high.store(high);
            g_slots[i].bytes.store(bytes);
            g_slots[i].low.store(low);
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool classify(u64 address, u64* bytes) {
    for (const Slot& s : g_slots) {
        const u64 low = s.low.load();
        if (!low || address < low || address >= s.high.load()) continue;
        const u64 size = s.bytes.load();
        if (s.low.load() == low) {
            *bytes = size;
            return true;
        }
    }
    return false;
}

NT_TIB* tib() { return reinterpret_cast<NT_TIB*>(NtCurrentTeb()); }
// TEB.DeallocationStack (x64): not part of NT_TIB, at a documented-by-use offset of the TEB.
u64& deallocation_stack() { return *reinterpret_cast<u64*>(reinterpret_cast<u8*>(NtCurrentTeb()) + 0x1478); }

void save_teb(Fiber& f) {
    f.teb_base = reinterpret_cast<u64>(tib()->StackBase);
    f.teb_limit = reinterpret_cast<u64>(tib()->StackLimit);
    f.teb_deallocation = deallocation_stack();
}

void load_teb(const Fiber& f) {
    tib()->StackBase = reinterpret_cast<void*>(f.teb_base);
    tib()->StackLimit = reinterpret_cast<void*>(f.teb_limit);
    deallocation_stack() = f.teb_deallocation;
}

bool g_classifier_installed = false;

} // namespace

bool HostStack::allocate(size_t usable) {
    release();
    if (!g_classifier_installed) {
        cpu::set_stack_fault_classifier(classify);
        g_classifier_installed = true;
    }
    if (!usable || usable > SIZE_MAX - (kBottomGuard + kRedZone + kGuardPage + kPage - 1)) return false;
    usable_ = (usable + kPage - 1) & ~(kPage - 1);
    total_ = kBottomGuard + kRedZone + kGuardPage + usable_;
    void* memory = VirtualAlloc(nullptr, total_, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory) return false;
    DWORD old = 0;
    u8* bytes = static_cast<u8*>(memory);
    if (!VirtualProtect(bytes, kBottomGuard, PAGE_NOACCESS, &old) ||
        !VirtualProtect(bytes + kBottomGuard + kRedZone, kGuardPage, PAGE_READWRITE | PAGE_GUARD, &old)) {
        VirtualFree(memory, 0, MEM_RELEASE);
        return false;
    }
    base_ = bytes;
    slot_ = claim_slot(reinterpret_cast<u64>(base_),
                       reinterpret_cast<u64>(base_) + kBottomGuard + kRedZone + kGuardPage, usable_);
    if (slot_ < 0) {
        release();
        return false;
    }
    return true;
}

void HostStack::release() {
    if (!base_) return;
    if (slot_ >= 0) {
        g_slots[static_cast<size_t>(slot_)].low.store(0);
    }
    VirtualFree(base_, 0, MEM_RELEASE);
    base_ = nullptr;
    total_ = usable_ = 0;
    slot_ = -1;
}

void fiber_adopt_current(Fiber& f) { save_teb(f); }

bool fiber_prepare(Fiber& f, size_t usable, Fiber::Entry entry, void* arg) {
    if (!f.stack.allocated() && !f.stack.allocate(usable)) return false;
    f.entry = entry;
    f.arg = arg;
    u8* top = f.stack.top();
    // The frame described above: sp = top - 0x100 holds the XMM area, then the eight registers and the return
    // address at top - 0x18, so that after the `ret` the stack pointer is 16-byte aligned.
    u8* sp = top - 0x100;
    std::memset(sp, 0, 0x100 - 0x10);
    __asm__ volatile("stmxcsr %0" : "=m"(*reinterpret_cast<u32*>(sp + 0xA0)));
    __asm__ volatile("fnstcw %0" : "=m"(*reinterpret_cast<u16*>(sp + 0xA4)));
    auto slot = [&](size_t below) { return reinterpret_cast<u64*>(top - below); };
    *slot(0x18) = reinterpret_cast<u64>(&p3fes_fiber_start);
    *slot(0x28) = reinterpret_cast<u64>(&f); // rbx
    f.sp = sp;
    // The TEB values this stack has while it runs: the whole allocation counts as committed stack, so the
    // dispatcher accepts every address on it.
    f.teb_base = reinterpret_cast<u64>(top);
    f.teb_limit = f.stack.allocation_base() + kBottomGuard;
    f.teb_deallocation = f.stack.allocation_base();
    return true;
}

void fiber_switch(Fiber& from, Fiber& to) {
    save_teb(from);
    load_teb(to);
    p3fes_fiber_switch(&from.sp, to.sp);
    // Resumed: whoever switched back to us set the TEB to our values already.
}

} // namespace p3fes::system
