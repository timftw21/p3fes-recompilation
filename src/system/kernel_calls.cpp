// The EE kernel's system calls (DESIGN.txt section 3): every number the game's libkernl stubs use, native, on
// the scheduler in kernel.cpp. Semantics come from ps2tek's EE BIOS section and PS2SDK's kernel.h; where
// they are silent the choice is recorded in knowledge/kernel_semantics.md with the rule's ID (K-...) and
// marked UNVERIFIED there. The call numbers' names are PS2SDK's (src/recompiler/ps2_tables.cpp).

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "recompiler/ps2_tables.h"
#include "system/guest_memory.h"
#include "system/kernel.h"

namespace p3fes::system {

namespace {

using cpu::Context;

constexpr u32 kThsRun = 0x01, kThsReady = 0x02, kThsWait = 0x04, kThsSuspend = 0x08, kThsWaitSuspend = 0x0C,
              kThsDormant = 0x10;

u32 status_code(const Kernel& k, const Thread& t) {
    switch (t.state) {
    case ThreadState::Ready:
        return &t == const_cast<Kernel&>(k).current() ? kThsRun : kThsReady;
    case ThreadState::Waiting:
        return kThsWait;
    case ThreadState::Suspended:
        return kThsSuspend;
    case ThreadState::WaitingSuspended:
        return kThsWaitSuspend;
    case ThreadState::Dormant:
        return kThsDormant;
    case ThreadState::Free:
        break;
    }
    return 0;
}

// The thread an id names: 0 is the running thread where the call allows it.
Thread* target(Kernel& k, s32 id, bool self_allowed) {
    if (id == 0) return self_allowed ? k.current() : nullptr;
    return k.thread_by_id(id);
}

// ---- threads ----

// A handler can run while the scheduler is idle, or with an interrupted
// thread still selected. It must never block, exit or reinitialise that thread.
Thread& calling_thread(Kernel& k, u32 pc) {
    if (k.in_handler() || !k.current()) k.kernel_error(pc, "this call requires a running thread");
    return *k.current();
}

// SetupThread(gp, stack, stack_size, args, root): initialises the thread the program starts in and returns its
// stack pointer, stack + stack_size (ps2tek 3Ch). For stack == -1, which the game does not pass, the stack goes at the
// end of RAM (K-SETUPTHREAD).
// The kernel also fills the argument block: argc, then the argv pointers and the strings (K-ARGS, recalled).
void sys_SetupThread(Kernel& k, Context& c, u32 pc) {
    Thread& t = calling_thread(k, pc);
    const u32 gp = arg32(c, 0);
    u32 stack = arg32(c, 1);
    const u32 size = arg32(c, 2);
    const u32 args = arg32(c, 3);
    const u32 root = arg32(c, 4);
    u32 sp;
    if (stack == 0xFFFF'FFFFu) {
        sp = k.options().ram_size;
        stack = sp - size;
    } else {
        sp = stack + size;
    }
    t.gp = gp;
    t.stack = stack;
    t.stack_size = size;
    t.entry = root ? root : t.entry;
    k.main_gp = gp;
    if (args) {
        const std::string& path = k.options().boot_path;
        wr32(args, 1); // argc
        for (u32 i = 0; i < 16; ++i) wr32(args + 4 + 4 * i, i == 0 ? args + 0x44 : 0);
        u32 at = args + 0x44;
        for (const char ch : path) guest_write<u8>(at++, static_cast<u8>(ch));
        guest_write<u8>(at, 0);
    }
    c.gpr[28].lo = gp;
    set_result(c, static_cast<s32>(sp));
}

// SetupHeap(heap, size) returns the end of the heap; size -1 means up to the thread's stack (ps2tek 3Dh).
void sys_SetupHeap(Kernel& k, Context& c, u32 pc) {
    Thread& t = calling_thread(k, pc);
    const u32 heap = arg32(c, 0), size = arg32(c, 1);
    k.heap_end_global = size == 0xFFFF'FFFFu ? t.stack : heap + size;
    t.heap_start = heap;
    t.heap_end = size == 0xFFFF'FFFFu ? t.stack : heap + size;
    set_result(c, static_cast<s32>(t.heap_end));
}

// EndOfHeap returns the end of the program's heap whatever thread asks (K-HEAP: a thread re-uses its parent's heap).
// A worker thread's malloc grows the heap through sbrk, which asks for it: a per-thread answer of 0 made every growth fail.
void sys_EndOfHeap(Kernel& k, Context& c, u32) {
    set_result(c, static_cast<s32>(k.heap_end_global));
}

void sys_CreateThread(Kernel& k, Context& c, u32) {
    const u32 p = arg32(c, 0);
    // ee_thread_t (ps2sdk kernel.h): status +0, func +4, stack +8, stack_size +0xC, gp +0x10, initial_priority
    // +0x14, current_priority +0x18, attr +0x1C, option +0x20.
    set_result(c, k.create_thread(rd32(p + 4), rd32(p + 8), rd32(p + 12), rd32(p + 16), rd32(p + 20), rd32(p + 28),
                                  rd32(p + 32)));
}

void sys_DeleteThread(Kernel& k, Context& c, u32) {
    Thread* t = k.thread_by_id(static_cast<s32>(arg32(c, 0)));
    if (!t || t->state != ThreadState::Dormant || t == k.current()) return set_result(c, -1);
    const s32 id = static_cast<s32>(t->id);
    k.release_thread(*t);
    set_result(c, id);
}

void sys_StartThread(Kernel& k, Context& c, u32) {
    Thread* t = k.thread_by_id(static_cast<s32>(arg32(c, 0)));
    if (!t || t == k.current() || !k.start_thread(*t, arg32(c, 1))) return set_result(c, -1);
    set_result(c, static_cast<s32>(t->id));
    k.request_reschedule();
}

void sys_ExitThread(Kernel& k, Context&, u32 pc) {
    calling_thread(k, pc);
    k.exit_current(false);
}
void sys_ExitDeleteThread(Kernel& k, Context&, u32 pc) {
    calling_thread(k, pc);
    k.exit_current(true);
}

void terminate(Kernel& k, Context& c, bool reschedule) {
    Thread* t = k.thread_by_id(static_cast<s32>(arg32(c, 0)));
    if (!t || t == k.current() || t->state == ThreadState::Dormant) return set_result(c, -1);
    k.remove_ready(*t);
    if (t->wait == WaitKind::Sema)
        if (Semaphore* s = k.semaphore_by_id(static_cast<s32>(t->wait_id))) k.wait_queue_remove(*s, *t);
    t->state = ThreadState::Dormant;
    t->wait = WaitKind::None;
    t->wait_id = 0;
    t->wakeups = 0;
    set_result(c, static_cast<s32>(t->id));
    if (reschedule) k.request_reschedule();
}
void sys_TerminateThread(Kernel& k, Context& c, u32) { terminate(k, c, true); }
void sys_iTerminateThread(Kernel& k, Context& c, u32) { terminate(k, c, false); }

void change_priority(Kernel& k, Context& c, bool reschedule) {
    Thread* t = target(k, static_cast<s32>(arg32(c, 0)), true);
    const u32 priority = arg32(c, 1);
    if (!t || t->state == ThreadState::Dormant || priority >= kPriorityCount) return set_result(c, -1);
    const u32 old = t->priority;
    if (t->in_ready_queue) {
        k.remove_ready(*t);
        t->priority = priority;
        k.make_ready(*t); // the tail of its new priority's queue (K-PRIO-TAIL)
    } else {
        t->priority = priority;
    }
    set_result(c, static_cast<s32>(old));
    if (reschedule) k.request_reschedule();
}
void sys_ChangeThreadPriority(Kernel& k, Context& c, u32) { change_priority(k, c, true); }
void sys_iChangeThreadPriority(Kernel& k, Context& c, u32) { change_priority(k, c, false); }

void rotate(Kernel& k, Context& c, bool reschedule) {
    const u32 priority = arg32(c, 0);
    if (priority >= kPriorityCount) return set_result(c, -1);
    k.rotate_queue(priority);
    set_result(c, static_cast<s32>(priority));
    if (reschedule) k.request_reschedule();
}
void sys_RotateThreadReadyQueue(Kernel& k, Context& c, u32) { rotate(k, c, true); }
void sys__iRotateThreadReadyQueue(Kernel& k, Context& c, u32) { rotate(k, c, false); }

void sys_GetThreadId(Kernel& k, Context& c, u32) { set_result(c, static_cast<s32>(k.current_thread_id())); }

// ReferThreadStatus(id, status): ee_thread_status_t is ee_thread_t plus waitType, waitId and wakeupCount (ps2sdk
// kernel.h). The result is the status code, -1 for a thread that does not exist (K-REFER-RESULT).
void sys_ReferThreadStatus(Kernel& k, Context& c, u32) {
    Thread* t = target(k, static_cast<s32>(arg32(c, 0)), true);
    const u32 out = arg32(c, 1);
    if (!t || t->state == ThreadState::Free) return set_result(c, -1);
    const u32 status = status_code(k, *t);
    if (out) {
        wr32(out + 0x00, status);
        wr32(out + 0x04, t->entry);
        wr32(out + 0x08, t->stack);
        wr32(out + 0x0C, t->stack_size);
        wr32(out + 0x10, t->gp);
        wr32(out + 0x14, t->initial_priority);
        wr32(out + 0x18, t->priority);
        wr32(out + 0x1C, t->attr);
        wr32(out + 0x20, t->option);
        wr32(out + 0x24, t->wait == WaitKind::Sleep ? 1u : t->wait == WaitKind::Sema ? 2u : 0u);
        wr32(out + 0x28, t->wait_id);
        wr32(out + 0x2C, t->wakeups);
    }
    set_result(c, static_cast<s32>(status));
}

// A diagnostic: P3FES_TRACE_THREADS=1 prints the thread-control calls (suspend, resume, sleep, wakeup) to stderr.
void trace_thread_call(const char* what, Kernel& k, u32 target_id) {
    static const bool on = std::getenv("P3FES_TRACE_THREADS") != nullptr;
    if (!on) return;
    std::fprintf(stderr, "THREAD t=%llu %s by=%u target=%u\n", static_cast<unsigned long long>(k.now()), what,
                 k.current_thread_id(), target_id);
}
void sys_SleepThread(Kernel& k, Context& c, u32 pc) {
    trace_thread_call("sleep", k, 0);
    Thread& t = calling_thread(k, pc);
    if (t.wakeups > 0) {
        --t.wakeups;
    } else {
        k.block_current(WaitKind::Sleep, 0);
    }
    set_result(c, 0);
}

void sys_WakeupThread(Kernel& k, Context& c, u32) {
    trace_thread_call("wakeup", k, arg32(c, 0));
    const s32 id = static_cast<s32>(arg32(c, 0));
    if (id == 0) return set_result(c, -1); // THS_SELF is for iWakeupThread only (ps2sdk kernel.h)
    set_result(c, k.i_wakeup_thread(static_cast<u32>(id)));
    k.request_reschedule();
}
void sys__iWakeupThread(Kernel& k, Context& c, u32) { set_result(c, k.i_wakeup_thread(arg32(c, 0))); }

void sys_CancelWakeupThread(Kernel& k, Context& c, u32) {
    trace_thread_call("cancel-wakeup", k, arg32(c, 0));
    Thread* t = target(k, static_cast<s32>(arg32(c, 0)), false);
    if (!t || t->state == ThreadState::Dormant) return set_result(c, -1);
    const u32 old = t->wakeups;
    t->wakeups = 0;
    set_result(c, static_cast<s32>(old));
}

// SuspendThread does not reschedule on the real kernel, so a thread that suspends itself goes on running
// (ps2tek, 37h: "BUG: This function does NOT force a thread reschedule!").
void suspend(Kernel& k, Context& c) {
    trace_thread_call("suspend", k, arg32(c, 0));
    Thread* t = k.thread_by_id(static_cast<s32>(arg32(c, 0)));
    if (!t) return set_result(c, -1);
    switch (t->state) {
    case ThreadState::Ready:
        k.remove_ready(*t);
        t->state = ThreadState::Suspended;
        break;
    case ThreadState::Waiting:
        t->state = ThreadState::WaitingSuspended;
        break;
    default:
        return set_result(c, -1);
    }
    set_result(c, static_cast<s32>(t->id));
}
void sys_SuspendThread(Kernel& k, Context& c, u32) { suspend(k, c); }

void resume(Kernel& k, Context& c, bool reschedule) {
    trace_thread_call("resume", k, arg32(c, 0));
    Thread* t = k.thread_by_id(static_cast<s32>(arg32(c, 0)));
    if (!t) return set_result(c, -1);
    if (t->state == ThreadState::Suspended)
        k.make_ready(*t);
    else if (t->state == ThreadState::WaitingSuspended)
        t->state = ThreadState::Waiting;
    else
        return set_result(c, -1);
    set_result(c, static_cast<s32>(t->id));
    if (reschedule) k.request_reschedule();
}
void sys_ResumeThread(Kernel& k, Context& c, u32) { resume(k, c, true); }
void sys_iResumeThread(Kernel& k, Context& c, u32) { resume(k, c, false); }

// ---- semaphores ----

void sys_CreateSema(Kernel& k, Context& c, u32) {
    const u32 p = arg32(c, 0);
    // ee_sema_t: count +0, max_count +4, init_count +8, wait_threads +0xC, attr +0x10, option +0x14.
    for (u32 i = 0; i < kMaxSemaphores; ++i) {
        Semaphore& s = k.semaphores[i];
        if (s.used) continue;
        s = Semaphore{};
        s.used = true;
        s.max_count = static_cast<s32>(rd32(p + 4));
        s.init_count = static_cast<s32>(rd32(p + 8));
        s.count = s.init_count;
        s.attr = rd32(p + 0x10);
        s.option = rd32(p + 0x14);
        return set_result(c, static_cast<s32>(i + 1));
    }
    set_result(c, -1);
}

void delete_sema(Kernel& k, Context& c, bool reschedule) {
    Semaphore* s = k.semaphore_by_id(static_cast<s32>(arg32(c, 0)));
    if (!s) return set_result(c, -1);
    const s32 id = static_cast<s32>(arg32(c, 0));
    while (Thread* waiter = k.wait_queue_pop(*s)) k.release_waiter(*waiter, -1);
    *s = Semaphore{};
    set_result(c, id);
    if (reschedule) k.request_reschedule();
}
void sys_DeleteSema(Kernel& k, Context& c, u32) { delete_sema(k, c, true); }
void sys_iDeleteSema(Kernel& k, Context& c, u32) { delete_sema(k, c, false); }

void sys_SignalSema(Kernel& k, Context& c, u32) {
    set_result(c, k.i_signal_sema(arg32(c, 0)));
    k.request_reschedule();
}
// ps2tek (43h): iSignalSema returns -2 when it releases a waiting thread (K-ISIGNAL-RESULT).
void sys_iSignalSema(Kernel& k, Context& c, u32) {
    Semaphore* s = k.semaphore_by_id(static_cast<s32>(arg32(c, 0)));
    const bool releases = s && s->waiting > 0;
    const s32 result = k.i_signal_sema(arg32(c, 0));
    set_result(c, releases && result >= 0 ? -2 : result);
}

void sys_WaitSema(Kernel& k, Context& c, u32 pc) {
    Thread& t = calling_thread(k, pc);
    const s32 id = static_cast<s32>(arg32(c, 0));
    Semaphore* s = k.semaphore_by_id(id);
    if (!s) return set_result(c, -1);
    if (s->count > 0) {
        --s->count;
        return set_result(c, id);
    }
    k.wait_queue_push(*s, t);
    k.block_current(WaitKind::Sema, static_cast<u32>(id));
    set_result(c, t.wait_result);
}

void poll_sema(Kernel& k, Context& c) {
    const s32 id = static_cast<s32>(arg32(c, 0));
    Semaphore* s = k.semaphore_by_id(id);
    if (!s || s->count <= 0) return set_result(c, -1);
    --s->count;
    set_result(c, id);
}
void sys_PollSema(Kernel& k, Context& c, u32) { poll_sema(k, c); }

void sys_ReferSemaStatus(Kernel& k, Context& c, u32) {
    const s32 id = static_cast<s32>(arg32(c, 0));
    Semaphore* s = k.semaphore_by_id(id);
    const u32 out = arg32(c, 1);
    if (!s) return set_result(c, -1);
    if (out) {
        wr32(out + 0x00, static_cast<u32>(s->count));
        wr32(out + 0x04, static_cast<u32>(s->max_count));
        wr32(out + 0x08, static_cast<u32>(s->init_count));
        wr32(out + 0x0C, s->waiting);
        wr32(out + 0x10, s->attr);
        wr32(out + 0x14, s->option);
    }
    set_result(c, id);
}

// ---- interrupts ----

// AddIntcHandler(cause, handler, next, arg, flag): `next` 0 queues the handler at the front, -1 at the back, any
// other value before the handler with that id; the result is the handler's id or -1 (ps2tek, 10h).
s32 add_handler(Kernel& k, std::vector<InterruptHandler>& chain, Context& c) {
    InterruptHandler h;
    if (k.next_handler_id == INT32_MAX) return -1;
    h.id = k.next_handler_id;
    h.function = arg32(c, 1);
    h.argument = arg32(c, 3);
    const s32 next = static_cast<s32>(arg32(c, 2));
    if (next == 0) {
        chain.insert(chain.begin(), h);
    } else if (next == -1) {
        chain.push_back(h);
    } else {
        const auto at = std::ranges::find_if(chain, [&](const InterruptHandler& e) { return e.id == next; });
        if (at == chain.end()) return -1;
        chain.insert(at, h);
    }
    ++k.next_handler_id;
    k.handler_snapshot.reserve(chain.size());
    return h.id;
}

void sys_AddIntcHandler(Kernel& k, Context& c, u32) {
    const u32 cause = arg32(c, 0);
    if (cause >= intc::Count) return set_result(c, -1);
    set_result(c, add_handler(k, k.intc_handlers[cause], c));
}
void sys_AddDmacHandler(Kernel& k, Context& c, u32) {
    const u32 channel = arg32(c, 0);
    if (channel >= 16) return set_result(c, -1);
    set_result(c, add_handler(k, k.dmac_handlers[channel], c));
}

void remove_handler(std::vector<InterruptHandler>& chain, Context& c) {
    const s32 id = static_cast<s32>(arg32(c, 1));
    const auto at = std::ranges::find_if(chain, [&](const InterruptHandler& e) { return e.id == id; });
    if (at == chain.end()) return set_result(c, -1);
    chain.erase(at);
    set_result(c, 0);
}
void sys_RemoveIntcHandler(Kernel& k, Context& c, u32) {
    const u32 cause = arg32(c, 0);
    if (cause >= intc::Count) return set_result(c, -1);
    remove_handler(k.intc_handlers[cause], c);
}
void sys_RemoveDmacHandler(Kernel& k, Context& c, u32) {
    const u32 channel = arg32(c, 0);
    if (channel >= 16) return set_result(c, -1);
    remove_handler(k.dmac_handlers[channel], c);
}

// _EnableIntc and the others return true when the mask bit changed (ps2tek, 14h-17h).
void set_mask_bit(u32& mask, u32 bit, bool on, Context& c) {
    if (bit >= 32) return set_result(c, 0);
    const bool was = (mask >> bit) & 1u;
    mask = on ? mask | (1u << bit) : mask & ~(1u << bit);
    set_result(c, was != on ? 1 : 0);
}
void sys__EnableIntc(Kernel& k, Context& c, u32) { set_mask_bit(k.intc_mask, arg32(c, 0), true, c); }
void sys__DisableIntc(Kernel& k, Context& c, u32) { set_mask_bit(k.intc_mask, arg32(c, 0), false, c); }
void sys__EnableDmac(Kernel& k, Context& c, u32) { set_mask_bit(k.dmac_mask, arg32(c, 0), true, c); }
void sys__DisableDmac(Kernel& k, Context& c, u32) { set_mask_bit(k.dmac_mask, arg32(c, 0), false, c); }

// ---- GS, display and system ----

void sys_SetGsCrt(Kernel& k, Context& c, u32) {
    DisplayState& d = k.display();
    d.configured = true;
    d.interlace = static_cast<s16>(arg32(c, 0));
    d.mode = static_cast<s16>(arg32(c, 1));
    d.frame = static_cast<s16>(arg32(c, 2));
}

void sys_GsPutIMR(Kernel& k, Context& c, u32) {
    const u64 old = k.gs_imr;
    k.gs_imr = arg64(c, 0);
    set_result64(c, old);
}
void sys_GsGetIMR(Kernel& k, Context& c, u32) { set_result64(c, k.gs_imr); }

void sys_SetVSyncFlag(Kernel& k, Context& c, u32 pc) {
    // The scheduler can fire a blank outside the guest fault handler.
    const u32 flag = arg32(c, 0), csr = arg32(c, 1);
    const auto writable = [](u32 address, u32 bytes) {
        return guest_ram_range(address, bytes) || address - layout::kScratchpad <= layout::kScratchpadSize - bytes ||
               address - layout::kVu0Micro <= layout::kVu0MicroSize - bytes ||
               address - layout::kVu0Data <= layout::kVu0DataSize - bytes;
    };
    if (!writable(flag, sizeof(u32)) || !writable(csr, sizeof(u64)))
        k.kernel_error(pc, "SetVSyncFlag destination outside guest memory");
    k.vsync_flag_pointer = flag;
    k.vsync_csr_pointer = csr;
}

// The board-specific display offsets a later kernel reports (K-DXDY): the virtual console has no board
// variation, so all four are zero.
void sys__GetGsDxDyOffset(Kernel&, Context& c, u32) {
    for (unsigned i = 1; i <= 4; ++i)
        if (const u32 p = arg32(c, i)) wr32(p, 0);
}

void sys_FlushCache(Kernel&, Context& c, u32) { set_result(c, 0); }

void sys_GetMemorySize(Kernel& k, Context& c, u32) { set_result(c, static_cast<s32>(k.options().ram_size)); }

void sys_SetOsdConfigParam(Kernel& k, Context& c, u32) {
    if (const u32 p = arg32(c, 0)) k.osd_config = rd32(p);
}
void sys_GetOsdConfigParam(Kernel& k, Context& c, u32) {
    if (const u32 p = arg32(c, 0)) wr32(p, k.osd_config);
}

// There is no TLB: the guest window maps memory the way the console's kernel does (src/cpu/layout.h). The
// SDK's exit path puts the standard mapping back; the calls are counted and change nothing (K-TLB).
void sys__InitTLB(Kernel& k, Context& c, u32) {
    ++k.tlb_entries_set;
    set_result(c, 0);
}
void sys__SetTLBEntry(Kernel& k, Context& c, u32) {
    ++k.tlb_entries_set;
    set_result(c, 0);
}

void sys_KExit(Kernel&, Context& c, u32 pc) {
    cpu::GuestStop s(cpu::StopReason::Exit, pc, arg32(c, 0), 0, "KExit");
    s.function = cpu::function_containing(pc);
    throw s;
}

[[noreturn]] void exec_stop(u32 pc, u32 argc, std::string_view name) {
    cpu::GuestStop s(cpu::StopReason::LoadExecPS2, pc, argc, 0, name);
    s.function = cpu::function_containing(pc);
    throw s;
}
void sys__LoadExecPS2(Kernel&, Context& c, u32 pc) {
    const u32 file = arg32(c, 0);
    exec_stop(pc, arg32(c, 1), file ? guest_string(file) : "_LoadExecPS2");
}
void sys__ExecPS2(Kernel&, Context& c, u32 pc) {
    exec_stop(pc, arg32(c, 2), std::format("_ExecPS2 entry 0x{:08x}", arg32(c, 0)));
}
void sys__ExecOSD(Kernel&, Context& c, u32 pc) { exec_stop(pc, arg32(c, 0), "_ExecOSD"); }

void sys_Deci2Call(Kernel&, Context& c, u32) { set_result(c, -1); }

// The SIF DMA and register calls talk to the IOP: nothing in the native kernel stands behind them, so reaching
// one is the IOP frontier (phase B binds the SIF layer above them).
[[noreturn]] void reach_iop(Context& c, u32 pc, const char* name) {
    cpu::GuestStop s(cpu::StopReason::IopReached, pc, 0xFFFF'FFFFu, 0xFFFF'FFFFu, name);
    s.function = cpu::function_containing(pc);
    s.caller = static_cast<u32>(c.gpr[31].lo);
    throw s;
}
void sys_sceSifStopDma(Kernel&, Context& c, u32 pc) { reach_iop(c, pc, "sceSifStopDma"); }
// sceSifDmaStat(id): a transfer started by the native sceSifSetDma has already finished (system/iop_sif.cpp), which the
// call reports as a negative result (queued or running would be >= 0).
void sys_sceSifDmaStat(Kernel&, Context& c, u32) { set_result(c, -1); }
void sys_sceSifSetDma(Kernel&, Context& c, u32 pc) { reach_iop(c, pc, "sceSifSetDma"); }
void sys_isceSifSetDma(Kernel&, Context& c, u32 pc) { reach_iop(c, pc, "isceSifSetDma"); }
void sys_sceSifSetDChain(Kernel&, Context& c, u32 pc) { reach_iop(c, pc, "sceSifSetDChain"); }
void sys_isceSifSetDChain(Kernel&, Context& c, u32 pc) { reach_iop(c, pc, "isceSifSetDChain"); }
void sys_sceSifSetReg(Kernel&, Context& c, u32 pc) { reach_iop(c, pc, "sceSifSetReg"); }
void sys_sceSifGetReg(Kernel&, Context& c, u32 pc) { reach_iop(c, pc, "sceSifGetReg"); }

constexpr Kernel::CallEntry kCalls[] = {
    {2, "SetGsCrt", sys_SetGsCrt},
    {4, "KExit", sys_KExit},
    {6, "_LoadExecPS2", sys__LoadExecPS2},
    {7, "_ExecPS2", sys__ExecPS2},
    {16, "AddIntcHandler", sys_AddIntcHandler},
    {17, "RemoveIntcHandler", sys_RemoveIntcHandler},
    {18, "AddDmacHandler", sys_AddDmacHandler},
    {19, "RemoveDmacHandler", sys_RemoveDmacHandler},
    {20, "_EnableIntc", sys__EnableIntc},
    {21, "_DisableIntc", sys__DisableIntc},
    {22, "_EnableDmac", sys__EnableDmac},
    {23, "_DisableDmac", sys__DisableDmac},
    {-26, "_iEnableIntc", sys__EnableIntc},
    {-27, "_iDisableIntc", sys__DisableIntc},
    {-28, "_iEnableDmac", sys__EnableDmac},
    {-29, "_iDisableDmac", sys__DisableDmac},
    {32, "CreateThread", sys_CreateThread},
    {33, "DeleteThread", sys_DeleteThread},
    {34, "StartThread", sys_StartThread},
    {35, "ExitThread", sys_ExitThread},
    {36, "ExitDeleteThread", sys_ExitDeleteThread},
    {37, "TerminateThread", sys_TerminateThread},
    {-38, "iTerminateThread", sys_iTerminateThread},
    {41, "ChangeThreadPriority", sys_ChangeThreadPriority},
    {-42, "iChangeThreadPriority", sys_iChangeThreadPriority},
    {43, "RotateThreadReadyQueue", sys_RotateThreadReadyQueue},
    {-44, "_iRotateThreadReadyQueue", sys__iRotateThreadReadyQueue},
    {47, "GetThreadId", sys_GetThreadId},
    {-47, "_iGetThreadId", sys_GetThreadId},
    {48, "ReferThreadStatus", sys_ReferThreadStatus},
    {-49, "iReferThreadStatus", sys_ReferThreadStatus},
    {50, "SleepThread", sys_SleepThread},
    {51, "WakeupThread", sys_WakeupThread},
    {-52, "_iWakeupThread", sys__iWakeupThread},
    {53, "CancelWakeupThread", sys_CancelWakeupThread},
    {-54, "iCancelWakeupThread", sys_CancelWakeupThread},
    {55, "SuspendThread", sys_SuspendThread},
    {-56, "_iSuspendThread", sys_SuspendThread},
    {57, "ResumeThread", sys_ResumeThread},
    {-58, "iResumeThread", sys_iResumeThread},
    {60, "SetupThread", sys_SetupThread},
    {61, "SetupHeap", sys_SetupHeap},
    {62, "EndOfHeap", sys_EndOfHeap},
    {64, "CreateSema", sys_CreateSema},
    {65, "DeleteSema", sys_DeleteSema},
    {66, "SignalSema", sys_SignalSema},
    {-67, "iSignalSema", sys_iSignalSema},
    {68, "WaitSema", sys_WaitSema},
    {69, "PollSema", sys_PollSema},
    {-70, "iPollSema", sys_PollSema},
    {71, "ReferSemaStatus", sys_ReferSemaStatus},
    {-72, "iReferSemaStatus", sys_ReferSemaStatus},
    {-73, "iDeleteSema", sys_iDeleteSema},
    {74, "SetOsdConfigParam", sys_SetOsdConfigParam},
    {75, "GetOsdConfigParam", sys_GetOsdConfigParam},
    {86, "_SetTLBEntry", sys__SetTLBEntry},
    {100, "FlushCache", sys_FlushCache},
    {-104, "iFlushCache", sys_FlushCache},
    {107, "sceSifStopDma", sys_sceSifStopDma},
    {112, "GsGetIMR", sys_GsGetIMR},
    {-112, "iGsGetIMR", sys_GsGetIMR},
    {113, "GsPutIMR", sys_GsPutIMR},
    {-113, "iGsPutIMR", sys_GsPutIMR},
    {115, "SetVSyncFlag", sys_SetVSyncFlag},
    {118, "sceSifDmaStat", sys_sceSifDmaStat},
    {119, "sceSifSetDma", sys_sceSifSetDma},
    {-119, "isceSifSetDma", sys_isceSifSetDma},
    {120, "sceSifSetDChain", sys_sceSifSetDChain},
    {-120, "isceSifSetDChain", sys_isceSifSetDChain},
    {121, "sceSifSetReg", sys_sceSifSetReg},
    {122, "sceSifGetReg", sys_sceSifGetReg},
    {123, "_ExecOSD", sys__ExecOSD},
    {124, "Deci2Call", sys_Deci2Call},
    {127, "GetMemorySize", sys_GetMemorySize},
    {128, "_GetGsDxDyOffset", sys__GetGsDxDyOffset},
    {130, "_InitTLB", sys__InitTLB},
};

const std::array<const Kernel::CallEntry*, 600>& call_index() {
    static const auto index = [] {
        std::array<const Kernel::CallEntry*, 600> table{};
        for (const Kernel::CallEntry& e : kCalls) table[static_cast<size_t>(e.number + 300)] = &e;
        return table;
    }();
    return index;
}

} // namespace

const Kernel::CallEntry* Kernel::find_call(s32 number) {
    if (number < -299 || number > 299) return nullptr;
    return call_index()[static_cast<size_t>(number + 300)];
}

std::span<const Kernel::CallEntry> Kernel::all_calls() { return kCalls; }

} // namespace p3fes::system
