#pragma once
// Guest threads as user-mode contexts on one host thread (DESIGN.txt section 3): an in-tree context switch, not
// Win32 fibers. Each guest thread gets its own host stack; a switch saves the callee-saved registers of the
// Windows x64 ABI (rbx, rbp, rdi, rsi, r12-r15, xmm6-xmm15, MXCSR and the x87 control word) on the old stack, swaps the stack pointer and
// restores them from the new one. It also points the TEB's StackBase, StackLimit and DeallocationStack at the
// new stack: structured exception dispatch and C++ exceptions check the stack pointer against them and fail
// when it lies outside, so without this no exception could be thrown on a guest stack.
//
// Exceptions never cross stacks. A thread's first function is a trampoline that catches everything (cpu/fault.h
// run_guest_catching) and hands the result to the host side by switching back; nothing unwinds past it.

#include "common/bytes.h"

namespace p3fes::system {

// A host stack: one allocation, fully committed. From the bottom: a page nothing may touch, a red zone of
// committed pages, one guard page, then the usable stack up to `top()`. A stack that grows down into the guard
// page raises a guard-page exception while the red zone still gives the exception dispatcher room to run, which
// cpu/fault.cpp turns into a StackOverflow stop. Only touched pages take physical memory.
class HostStack {
public:
    HostStack() = default;
    ~HostStack() { release(); }
    HostStack(const HostStack&) = delete;
    HostStack& operator=(const HostStack&) = delete;
    HostStack(HostStack&& other) noexcept { *this = std::move(other); }
    HostStack& operator=(HostStack&& other) noexcept {
        if (this != &other) {
            release();
            base_ = other.base_, total_ = other.total_, usable_ = other.usable_, slot_ = other.slot_;
            other.base_ = nullptr, other.total_ = other.usable_ = 0, other.slot_ = -1;
        }
        return *this;
    }

    // `usable` bytes between the guard page and the top, rounded up to a page. False when the system refuses.
    bool allocate(size_t usable);
    void release();
    bool allocated() const { return base_ != nullptr; }
    u8* top() const { return base_ + total_; }
    size_t usable() const { return usable_; }
    u64 allocation_base() const { return reinterpret_cast<u64>(base_); }

private:
    u8* base_ = nullptr;
    size_t total_ = 0, usable_ = 0;
    int slot_ = -1;
};

struct Fiber {
    using Entry = void (*)(void*);

    void* sp = nullptr; // the saved stack pointer while the fiber is not running
    HostStack stack;    // empty for the fiber that stands for the thread's own stack
    Entry entry = nullptr;
    void* arg = nullptr;
    // What the TEB holds while the fiber runs. Saved when it stops running (the thread's own stack grows by
    // itself, so its limit moves).
    u64 teb_base = 0, teb_limit = 0, teb_deallocation = 0;
};

// Makes `f` stand for the stack the caller is running on (the scheduler's).
void fiber_adopt_current(Fiber& f);
// Gives `f` a host stack of `usable` bytes (when it has none) and builds the frame that makes the first switch
// to it call entry(arg). It can be called again to restart a fiber that ended or was abandoned.
bool fiber_prepare(Fiber& f, size_t usable, Fiber::Entry entry, void* arg);
// Runs `to` until it switches back; returns when something switches to `from`.
void fiber_switch(Fiber& from, Fiber& to);

} // namespace p3fes::system
