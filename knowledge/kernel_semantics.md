# EE kernel, interrupt and clock rules in src/system/

The native kernel (`src/system/kernel.cpp`, `kernel_calls.cpp`, `natives.cpp`) is written from documentation, because
there is no PS2 to test on (DESIGN.txt section 6). This file gives the source of every rule and marks the ones no
documentation settles, as `fp_semantics.md` does for the float rules. Hand-written; the generators never touch it.

## What was read

- **ps2tek** (https://psi-rockin.github.io/ps2tek/), EE BIOS section: the syscall table (behaviour, and the return
  value where given); the scheduler ("scheduling is only invoked by syscalls and relies on absolute priority"; 128
  priorities, 256 threads and semaphores); the INTC and DMAC registers; NTSC timing (262 lines, 9370 bus clocks a line,
  VBOFF 240, VBON 22). It has no GS CSR bit table.
- **ps2sdk** (https://github.com/ps2dev/ps2sdk: `ee/kernel/include/kernel.h`, `syscallnr.h`,
  `common/include/sifrpc-common.h`, `sifcmd-common.h`): `ee_thread_t`, `ee_thread_status_t`, `ee_sema_t`, the thread
  status constants, the INTC and DMAC causes, call numbers and names, SIF command ids and RPC packet layouts.
- **observed**: the game's code in the disassembly (`p3fes-tool inspect`): how libkernl calls the kernel and uses the
  results.
- **recalled** (from memory of those documents or of homebrew code, unchecked) and **own choice** are both
  **UNVERIFIED**, and are the first to check when a difference appears. No emulator source was read.

## Scheduling

| ID | Rule | Source | Status |
|---|---|---|---|
| K-SCHED | Strict priority, 0 highest, 128 levels. The highest-priority ready thread runs until it waits, sleeps, exits, rotates the queue or a higher-priority thread becomes ready. No time slicing between equal priorities. | ps2tek | documented |
| K-QUEUE | The running thread stays at the head of its priority's queue; a preempted thread keeps its place; a thread that becomes ready (started, woken, resumed, released) goes to the tail; `RotateThreadReadyQueue(p)` moves the head of queue p to its tail. | ps2tek ("rotates that priority's list") for the rotation; the rest **recalled** | UNVERIFIED |
| K-PRIO-TAIL | `ChangeThreadPriority` of a ready or running thread puts it at the tail of its new priority's queue, even when the priority is unchanged, and returns the old priority. | old priority: ps2tek (2Ah); the tail: **own choice** | UNVERIFIED |
| K-RESCHED | The non-interrupt forms of the calls that can ready a thread reschedule before they return (StartThread, WakeupThread, SignalSema, ResumeThread, ChangeThreadPriority, RotateThreadReadyQueue, DeleteSema, TerminateThread). The `i` forms do not: in a handler the reschedule happens when the handler chain returns. | ps2tek | documented |
| K-IFORM-RESCHED | The scheduler checks the ready queues on return from interrupt delivery, including resume, priority change, rotation and semaphore deletion. In thread context `iWakeupThread` and a successful wake by `iSignalSema` request a check before returning. Other interrupt forms leave the check until the next scheduling point. | **own choice** for calls from thread context | UNVERIFIED |
| K-HANDLER-CONTEXT | A handler cannot sleep, wait for a semaphore, exit or set up a thread or its heap. The run stops with KernelError before changing a queue, wake count or interrupted thread. | native diagnostic | own choice |
| K-SUSPEND | `SuspendThread` removes a ready or running thread from the queues and does **not** reschedule: a thread that suspends itself keeps running until something reschedules (a handler's return, or a call that waits, which then makes it WAITSUSPEND). It returns the thread id, -1 for a thread that is not READY, RUN or WAIT. | ps2tek (37h, "BUG: This function does NOT force a thread reschedule!") | documented |
| K-THREAD-ID | Thread ids are 1 to 256, lowest free slot first; the program's first thread has id 1. Id 0 means the running thread for `ChangeThreadPriority`, `ReferThreadStatus` and `iWakeupThread` (which then fails, K-WAKEUP). The real kernel's own system threads may hold the lowest ids. | ps2sdk (TH_SELF); the numbering **own choice** | UNVERIFIED |
| K-THREAD-START | `StartThread(id, arg)` makes a DORMANT thread READY with `$a0 = arg`, `$gp` the thread's gp, `$sp = stack + stack_size` and `$ra` a kernel return address, so the function's `jr ra` ends the thread (ExitThread). The priority returns to the initial priority. | ps2tek (22h) for the state change; the registers **recalled** | UNVERIFIED |
| K-WAKEUP | `WakeupThread` readies a sleeping thread (a WAITSUSPEND one becomes SUSPEND); on a thread that is READY, SUSPEND or waiting on a semaphore it counts a pending wakeup, which the next `SleepThread` uses up. The running thread and a DORMANT one: no effect and -1. libkernl's `iWakeupThread` (0x00504028) therefore hands a wakeup of the running thread to its helper thread 0x00503e60. `CancelWakeupThread` returns the old count. | ps2tek (33h to 35h); PS2SDK kernel.h (TH_SELF: the kernel cannot wake the running thread); **observed** (the workaround) | documented |
| K-SLEEP-RESULT | `SleepThread` returns 0 when the thread runs again, and at once (also 0) when a wakeup was pending. No caller in the game reads it (the SDK's helper thread 0x00503e60 and the ADX server thread ignore it). | ps2tek (32h) and ps2sdk (`int SleepThread(void)`) give no result: **own choice** | UNVERIFIED |
| K-REFER-RESULT | `ReferThreadStatus` fills `ee_thread_status_t` (12 words: status, func, stack, stack_size, gp, initial priority, current priority, attr, option, wait type 1 sleep or 2 semaphore, wait id, wakeup count) and returns the status code (RUN 1, READY 2, WAIT 4, SUSPEND 8, WAITSUSPEND 12, DORMANT 16); -1 for a thread that does not exist. | the struct: ps2sdk; the success result **own choice** (ps2tek gives only -1 for failure) | UNVERIFIED |
| K-SEMA | `CreateSema` takes the count from `init_count`; waiters are released first in, first out; `SignalSema` hands the count to the first waiter, otherwise increments up to `max_count` (beyond it: -1); `PollSema` takes one or returns -1; `DeleteSema` releases every waiter (their `WaitSema` returns -1) and reschedules. Calls return the semaphore id on success. | ps2tek (40h-45h) for the behaviour; the FIFO order and the id result **recalled** | UNVERIFIED |
| K-ISIGNAL-RESULT | `iSignalSema` returns -2 when it releases a waiting thread. | ps2tek (43h) | documented |
| K-DELETE | `DeleteThread` needs a DORMANT thread that is not the caller; `TerminateThread` does nothing to the running thread and returns -1; `ExitThread` ends the caller; `ExitDeleteThread` also frees it. A thread whose function returns ends as by ExitThread. | ps2tek (21h-25h) | documented |
| K-SETUPTHREAD | `SetupThread(gp, stack, size, args, root)` (the program's first call) returns `stack + size`, or the end of RAM for stack -1, records gp, stack and size for `ReferThreadStatus`, and writes the argument block: `args[0]` = argc (1), then 16 argv pointers (argv[0] at `args + 0x44`, the rest 0), then the NUL-terminated boot path `cdrom0:\SLUS_216.21;1`. The game passes stack 0x01F60000, size 0xA0000: sp 0x02000000. | ps2tek (3Ch) for the result; **observed** arguments; the block layout **recalled** | UNVERIFIED (layout) |
| K-HEAP | `SetupHeap(heap, size)` fixes the end of the program's heap and returns it: `heap + size`, or the thread's stack base for size -1. `EndOfHeap` returns that end to any thread (`Kernel::heap_end_global`; ps2tek calls it the base, but PS2SDK's libc uses it as a limit): a new thread re-uses its parent's heap, so every thread has the one the program set up. The C library's `sbrk` (0x00503860) bounds its growth with it: an end kept per thread (0 for the others) made `malloc` fail on loader thread 7 (entry 0x0010c7d0) in `RpGeometryCreate` (0x00493710, `FIELD/PACK/F007_002.FPC`): `malloc ERROR` (0x00103da0), then a null dereference at 0x0048ee80. | ps2tek (3Dh, 3Eh; 20h for the parent's heap); the failing run | documented / UNVERIFIED (a heap set up again by a later thread) |

## Interrupts

| ID | Rule | Source | Status |
|---|---|---|---|
| K-INTC | `AddIntcHandler(cause, handler, next, arg, flag)` returns an id (1 up) or -1; `next` 0 queues the handler first, -1 last, any other value before the handler with that id. `RemoveIntcHandler(cause, id)` returns 0, or -1 for an unknown id. `_EnableIntc` and `_DisableIntc` return 1 when the mask bit changed, 0 otherwise. The DMAC calls are the same with the channel number. INTC causes are ps2sdk's (0 GS, 1 SBUS, 2 VBLANK start, 3 VBLANK end, 4-8 VIF0 to IPU, 9-12 timers, 13 SFIFO, 14 VU0 watchdog). | ps2tek (10h-17h); ps2sdk (cause numbers); Remove's success value **own choice** | UNVERIFIED (Remove) |
| K-IRQ-MASK | The INTC mask starts at 0: a handler runs only after its cause is enabled. The pending bit is set whether or not the cause is enabled and waits for the enable. | ps2tek (I_STAT, I_MASK) | documented |
| K-IRQ-CALL | A handler is called as `handler(cause, arg, pc)`: `$a0` the cause (the DMA channel for a DMAC handler), `$a1` the registered `arg`, `$a2` the guest address of the interrupted safe point; `$gp` the program's gp (SetupThread's), `$sp` the top of a kernel interrupt stack at 0x0007FFF0, `$ra` a kernel return address. The handler runs on a context of its own, not on the interrupted thread's registers. | **observed** for `$a2` (the SDK's timer handler 0x0050e250 reads and forwards it); the rest **own choice** | UNVERIFIED |
| K-IRQ-ORDER | The pending bit is acknowledged before the chain runs; the chain runs in order until a handler returns a negative value (K-INTC-CHAIN); a cause with no handler is acknowledged and counted. Lower cause numbers are delivered first, INTC before DMAC before alarms. Handlers run with EIE clear and are not nested; a handler that waits is a KernelError stop. | **own choice** | UNVERIFIED |
| K-INTC-CHAIN | A handler's return value decides whether the chain goes on: 0 runs the next handler, a negative value (the game returns -1) ends the chain for this interrupt (DMAC chains too). The game's VBLANK gate 0x0019d320 (`AddIntcHandler(2, 0x0019d320, 0)` at 0x0019d378, from 0x00197b2c: added after the flip handler, and `next` 0 queues it in front) reads CSR's FIELD and returns -1 on even fields, so RenderWare's flip handler 0x004d47f0 and the handler 0x00197fe0 after it run every second VBLANK: the display flips at 29.97 Hz and the main loop, which waits for the flip, runs one game frame per two blanks (ignoring the return value doubled the game's speed). `run --selftest threads` checks a gate and a counter. | ps2sdk's AddIntcHandler convention (0 continues, -1 stops), **recalled**; the gate is the **observed** evidence (it does nothing else) | UNVERIFIED whether a positive value also stops (the game returns only 0 and -1) |
| K-IRQ-POINT | Interrupts are delivered at safe points (loop back-edges when the slice runs out, function entries asked for a stop) and at the end of kernel calls, while the running thread's Status has IE and EIE set and neither EXL nor ERL. An interrupt waiting for EI shortens the slice so the next look is soon. When nothing runs, the scheduler delivers to the idle context. | DESIGN.txt section 3 | documented |
| K-VSYNC | The kernel's VSYNC handler runs at every VBLANK start. `SetVSyncFlag(flag, csr)` registers a word set to 1 and a doubleword that receives GS status, for the next blank only: the kernel then forgets both. The status is stored when both are given; a zero flag disables both outputs. Both destinations must fit in mapped memory when registered. | ps2tek (73h: the outputs); [PS2SDK kernel.h](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/kernel.h) (the widths); one blank: **observed** (the only caller, 0x00503680, gives addresses on its own stack and never withdraws them) and the Play! emulator's kernel | documented / UNVERIFIED (one blank); validation is a native diagnostic |
| K-VSYNC-CSR | The status stored is `(FIELD << 13) | (1 << 3)`: the field parity of the vertical blank that just started, and VSINT. (Recalled CSR layout: SIGNAL 0, FINISH 1, HSINT 2, VSINT 3, EDWINT 4, FIELD 13.) | **recalled** | UNVERIFIED |
| K-GS-IMR | `GsPutIMR` returns the old value, `GsGetIMR` the current one; the reset value is 0xFF00. VSMSK is bit 11 (recalled: SIGMSK 8, FINISHMSK 9, HSMSK 10, VSMSK 11, EDWMSK 12); when it is clear the vertical blank also raises INTC cause 0 (GS). | ps2tek (70h, 71h); the bits **recalled** | UNVERIFIED |

## The clock and the display

| ID | Rule | Source | Status |
|---|---|---|---|
| K-TIME | Virtual time counts EE cycles (294.912 MHz) and is exactly reproducible: a loop back-edge is 16 cycles, a kernel call 200, and when every thread waits the clock jumps to the next event. COP0 Count reads the virtual cycle count. The cycle costs are not measurements. Play adds one value from the host, once (K-TIMER-SEED). | DESIGN.txt sections 2 and 3; the costs **own choice** | UNVERIFIED (costs) |
| K-FIELD | A field lasts 24,600,576 / 5 EE cycles (4,920,115.2: 59.94 Hz, 60000/1001 a second). The game asks for the interlaced mode (`SetGsCrt` 1, 2), whose field is 262.5 lines (525 in two). The vertical blank starts after 240 of them (4,498,391 cycles) and ends where the next field begins. The field parity alternates every vertical blank. | ps2tek (VBOFF 240; 9370 bus clocks a line, which gives 59.95 Hz over 262.5 lines; the NTSC colour rate 59.94 Hz is used); the half line of interlaced NTSC | documented / UNVERIFIED (the 60/1.001 choice) |
| K-SETGSCRT | `SetGsCrt(interlace, mode, frame)` records the three values in the virtual display. The clock stays NTSC; a PAL request is recorded and reported, not followed. | ps2sdk (prototype) | UNVERIFIED |
| K-DXDY | `_GetGsDxDyOffset(mode, *dx, *dy, *dw, *dh)` writes four zeros: the virtual console has no board variation. | ps2sdk ("board-specific offsets") | UNVERIFIED |
| K-OSD-LAYOUT | `GetOsdConfigParam(addr)` stores one word laid out as PS2SDK's `ConfigParam`: spdif bit 0, screen type bits 1-2 (0 is 4:3), video output bit 3, Japanese language bit 4, PS1 driver bits 5-12, version bits 13-15 (2), language bits 16-20 (1 is English), time zone offset bits 21-31. `SetOsdConfigParam` replaces it. The values come from the settings defaults. | [PS2SDK osd_config.h](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/osd_config.h) | documented |
| K-MEMORY | `GetMemorySize` returns 0x02000000. | ps2tek (7Fh) | documented |
| K-TLB | The fixed guest map survives SDK shutdown. The 32 MiB routine writes Wired (6) twice, first zero at `0x0050ce90`, then 31 at `0x0050cf68`. A defined six-bit index (0–47) updates Wired and resets the stored Random index to 47. `_InitTLB` and `_SetTLBEntry` are counted without remapping memory. Random replacement is outside the native interface. | [EE Core User’s Manual, pp. 64, 68](https://docs.alexrp.com/mips/ee.pdf#page=68) · [PS2SDK table setup](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/ee/kernel/src/tlbfunc.c#L135-L177) | The translated CRT path from `0x0051f6a0` set 48 entries and passed 37 to KExit at `0x00502d84` in the services check. |
| K-ALARM | libkernl's timer and alarm module is bound at its five public functions onto the virtual clock ("Alarms" below). | **observed** | documented by the code |

## Ending the run and the IOP frontier

| ID | Rule | Source | Status |
|---|---|---|---|
| K-EXIT | `KExit(status)` ends the run with the `exit` stop and the status. `_LoadExecPS2`, `_ExecPS2` and `_ExecOSD` end it with `load_exec_ps2`, naming the file. | ps2tek (04h, 06h, 07h, 7Bh) | documented |
| K-SIF-KERNEL | The SIF DMA and register calls 107 and 119-122 stop with `iop_reached`: nothing in the native kernel stands behind them. `sceSifBindRpc`, `sceSifCallRpc` and `sceSifSendCmd` stop the same way, naming the RPC server id and function number where known (`iop_services.md` S-RPC-STOPS). `sceSifInitRpc` and `sceSifInitCmd` (S-SIF-INIT) and `sceSifDmaStat`, call 118 (S-SIF-DMA), are native. | DESIGN.txt section 3 | documented |
| K-PATCH | libkernl repairs the console kernel at start-up with `Copy`, `SetSyscall`, `GetEntryAddress` and `FindAddress` (kernel memory, 0x80000000 and up). The four installers are bound empty (platform-bindings.tsv gives the evidence for each); the four kernel calls are not implemented and stop if anything else calls them. | **observed** | documented |
| K-DECI2 | `Deci2Call` (the link to the host's debugging tool) returns -1 for every request: no tool is attached. The game's TTY open (0x00504b00 calls 0x00504440 with protocol 0x210) tests for a negative result and goes on without a connection. The real kernel's value with no tool is not in what was read. | **observed** (the caller) | UNVERIFIED (the value) |

## EE timers (T0-T3)

The timers are never emulated (DESIGN.txt section 2): a counter is a view of the guest clock. The generator turns a word
load or store that the analysis proved to be a timer register into a runtime call (`src/system/timers.cpp`); another
width, or an unproven address, keeps the `hardware_access` stop. Layout (ps2tek): T0 to T3 at 0x10000000 + 0x800 * n,
COUNT at +0x00, MODE at +0x10, COMP at +0x20, HOLD at +0x30 (T0 and T1 only); the kseg0 and kseg1 aliases are the same
registers. MODE bits, recalled from ps2tek and not checked against a text: CLKS 0-1, GATE 2, GATS 3, GATM 4-5, ZRET 6,
CUE 7, CMPE 8, OVFE 9, EQUF 10, OVFF 11.

- **K-TIMER-COUNT** A load of COUNT returns the low 16 bits of the virtual cycle count in the units CLKS selects, so the
  counter wraps: CLKS 0 is the bus clock (two EE cycles), 1 a sixteenth of it (32 cycles), 2 a 256th (512 cycles), 3
  HBLANK, one of the 262.5 lines of the virtual NTSC field (24,600,576 / 5 / 262.5 EE cycles, about 18,743). Source:
  ps2tek for the units; the HBLANK period follows K-FIELD, **own choice**. UNVERIFIED (HBLANK period).
- **K-TIMER-SEED** The game clears timer 0's COUNT while it boots the IOP (0x0019710c) and seeds its two random number
  generators from it once the modules are loaded and the engine is up (0x001984f8 into 0x00488dd0, 0x00198508 into
  0x00488c70). On the console that time varies with the drive and the IOP; here the loads take no time. In play the
  first store to timer 0's COUNT therefore adds a value from the host's clock (`KernelOptions::timer_boot_ticks`,
  0 to 65,535 ticks of 32 cycles), so every start has other random numbers. Later stores, the other timers and the
  virtual clock are unaffected. Headless and benchmark runs add zero and repeat exactly. Source: **observed**; the
  range **own choice**. UNVERIFIED (the console's spread).
- **K-TIMER-CUE** The counter runs only while CUE is set. Clearing it freezes the count; setting it again continues
  from there; changing CLKS keeps the count and counts on in the new units. Source: ps2tek. Documented.
- **K-TIMER-STORE** A store to COUNT keeps the low 16 bits, and later reads continue from them (also while frozen).
  Source: ps2tek. Documented.
- **K-TIMER-MODE** A store to MODE keeps bits 0-9; a 1 in bit 11 clears the overflow flag. The flag is set whenever the
  counter has wrapped since it was last cleared, whether or not the interrupt is enabled; a read of MODE returns the
  stored bits and the flag. The compare flag (bit 10) is never set: nothing models a compare. Source: ps2tek (flags
  clear when written with 1). UNVERIFIED (the compare flag, and the overflow flag set with the interrupt disabled).
- **K-TIMER-STOPS** A MODE with GATE, ZRET or CMPE set stops the run with HardwareReached naming the register
  (`T0_MODE`): gating, zero return and a compare interrupt would need the timer itself. A store to COMP or HOLD is
  recorded and a load returns it (the boot path stores zero in T0's COMP and HOLD at 0x00197110 and 0x00197114; they
  matter only with CMPE or ZRET, which stop). HOLD of T2 and T3 does not exist and stops. Source: DESIGN.txt section 2;
  **own choice** for the recording. UNVERIFIED.
- **K-TIMER-OVF** A MODE with OVFE set raises the timer's INTC cause (9 + n) on the virtual clock at each wrap, but only
  for the timers `KernelOptions::timer_overflow_interrupts` names: timer 0. OVFE on any other timer stops as
  K-TIMER-STOPS. This exception to DESIGN.txt section 2's stop rule was approved by the owner on 2026-12-06 because the
  game needs it: the IOP boot function 0x00197030 stores MODE 0x281 (CLKS 1, CUE, OVFE) at 0x0019711c and enables INTC
  cause 9 with the handler 0x00196fe0, which reads MODE (bit 11), writes it back to clear the flag and adds 0x10000 to
  a 64-bit counter at gp-0x4c58: the game's software time base (9.216 MHz / 65,536 is 140.6 interrupts a second). The
  main loop 0x001984c0 and 0x004241d0 read COUNT. `run --stop-on-timer-overflow` restores the stop. **Owner decision**;
  UNVERIFIED.

## Alarms (libkernl's timer module)

The module at 0x0050dc10-0x0050f1bc runs EE timer 2 as a free-running 64-bit counter, keeps a pool of alarm nodes sorted
by due time and runs the timer 2 handler 0x0050e250. It is bound at its five public functions (platform-bindings.tsv):
`InitTimer` 0x0050dcb0, `StartTimerSystemTime` 0x0050def0, the microseconds to bus clocks conversion 0x0050eee0 and
`SetAlarm` in its two forms 0x0050f090 and 0x0050f1c0. The rest of the module is reached only through them, so no
translated code touches the SDK's user alarm nodes (0x0096d3c0), free-list head (0x0096d7c0), timer state (0x00780b48)
or timers 2 and 3 (the kernel patch installer that read timer 3's MODE is bound empty). 0x0050f2b0-0x0050f470 (the
release functions and a handler registrar) have no callers and are not translated.

- **K-ALARM-UNITS** An alarm time is a count of bus clocks (147.456 MHz, two EE cycles), not timer ticks, whatever
  clock source the service was started with: the time read 0x0050e508 shifts the timer's count by 0, 4 or 8 bits to bus
  clocks, and DelayThread converts microseconds with 0x0050eee0 (times 147,456,000 over 1,000,000). The SIF retry paths
  ask for 0x800 bus clocks (13.9 microseconds). Source: **observed**.
- **K-ALARM-HANDLER** The handler is called in interrupt context as `handler(id, delay, elapsed, argument)` with the gp
  of SetAlarm's caller, times in bus clocks (the trampoline 0x0050f030 under the timer handler). A zero return releases
  both the user node and the timer; -1 retires the timer while the user node stays allocated; any other value is an
  unsigned 64-bit repeat interval. The handler adds at least 14,745 bus clocks to the scheduled delay (the comparison
  and addition at 0x0050e3a8-0x0050e3f0). **Observed**.
- **K-ALARM-ID** The initializer 0x0050efe0 links 64 consecutive 16-byte user nodes from 0x0096d3c0; released nodes
  return to the front. The user id is `(node_address << 4) | (timer_id & 0xfe) | 1`; the timer allocator increments a
  counter at 0x0050e620 before packing the generation. SetAlarm returns 0x80000016 for a missing handler and 0x80008005
  for an exhausted pool. **Observed**.
- **K-TIMER-SERVICE** InitTimer records the clock source; StartTimer returns 0 the first time, 1 after (the SDK returns
  1 when the counter was already enabled). The virtual clock always runs. Source: **observed**.

## Waiting, deadlock and diagnostics

- **K-DEADLOCK** The run stops with Deadlock, the report's `threads` holding the dump (state, priority, wait object,
  address), when every thread waits or is dormant, no alarm or native event is pending, no I/O is in flight
  (`Kernel::io_in_flight`: a disc read counts until its completion is delivered) and no enabled interrupt cause has a
  handler. VBLANK events alone do not count: without a handler they cannot wake a thread. Source: DESIGN.txt section 8
  (hang diagnostics); **own choice**. UNVERIFIED.
- **K-NATIVE-WAIT** A native that must wait (sceCdSync(0)) blocks the thread on an event (`WaitKind::Event`) that the
  completion releases. A host thread never wakes a guest thread: the EE thread collects the disc reader's result when
  the completion falls due on the virtual clock (`iop_services.md` S-CDVD-TIME). **Own choice**.
- **K-BLOCKS** `recompile --safe-points blocks` puts the safe point's slow path at the start of every basic block (a
  function's first statement, every branch target, every statement after a branch or call), so a pending interrupt is
  delivered at the first block after it is raised and enabled, not at the next back-edge or kernel call. The clock
  still advances only by the back-edges counted, but slices end early, so virtual time differs from the default build
  (about 1% at the first stop). `run --selftest threads` runs its interrupt scenarios with the check at every stand-in
  block. Source: DESIGN.txt section 3.
- **K-TRACE** Diagnostics, not rules; each prints to stderr: `P3FES_TRACE_THREADS=1` every `SuspendThread`,
  `ResumeThread`, `SleepThread`, `WakeupThread` and `CancelWakeupThread` with the virtual cycle count, the caller and
  the target; `P3FES_HEAP_TRACE=<n>` the game's allocation counter every n presents; `P3FES_TRACE_CD=1` every
  `sceCdRead`; `P3FES_TTY=1` the bytes the game writes to its console. `P3FES_DISC_LATENCY_US=<n>` replaces the 1 ms
  disc completion time. None changes what the game sees; each costs a test of a cached flag at most.

## VU control registers

- **K-VU-CONTROL** The disc resets VU1 at `0x004d6b34`, then VU0 at `0x004d6b40`.
  The bound display setup completes both resets. The path reset at `0x004f9080` affects VU1 alone.
  FBRST (24 or 28) retains D/T enables under mask `0x0c0c`. Forced breaks latch VPU_STAT
  (25 or 29) bits 3 and 11 until each unit is reset. Both units are idle for drawing.
  On the measured SCPH-30001 an immediate read can still see enables written with reset.
  Straight-line reads use the aligned pair containing the write and the next two pairs.
  The saved thread and loop budget guard this short window. Stalls and cache misses can
  shorten it on a PS2. Their timing is **unverified**. TPC (26 or 30) varies after reset on
  hardware. The idle native model has no running microprogram and reads zero for both.
  CMSAR (27 or 31) shares one 16-bit address. Writing 31 would launch VU1 and still stops.
  See the [Sony VU User’s Manual](https://docs.alexrp.com/mips/ee_vu.pdf#page=201),
  [227 control-register measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/vu-hardware.md#L177-L212)
  and [ps2autotests readback](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/vu0_macro/transfer.expected).

## COP0

- **K-COP0-READ** The reached MFC0 forms read Status (12) and TagLo (28). Status comes from the running thread. The
  guest window is coherent with no dirty cache lines, so TagLo reads its reset value, zero. Count (9) reads the guest
  clock when the kernel is installed. Wired reads its stored index (K-TLB). Other reads stop with the register, instruction and PC until their native
  semantics are established.
- **K-COP0-STATUS** `mtc0 Status` that changes only the coprocessor-usable bits (CU0 to CU3, bits 28-31) is stored:
  the game sets CU2 at 0x004e01d0 before it uses VU0's macro mode, which this recompilation never gates. A write that
  changes any other Status bit, and any other `mtc0` outside K-TLB, stops with
  UnsupportedInstruction naming the register. Source: ps2tek ($12 COP0.Status); the stop for the rest **own choice**.
  UNVERIFIED.

## Play: the host clock (step 5)

Headless and benchmark runs have no pacer: everything above holds exactly. In play (`p3fes`) the kernel calls
`KernelOptions::vblank_hook` at each VBLANK start, before the interrupt is raised, and `FramePacer`
(`src/system/pacer.cpp`) decides when the host lets it happen.

- **K-PACE** On launch and restart, the game runs the blanks before its first picture without waiting on the host.
  The guest clock, interrupts and achievement checks still run at every blank. Audio advances on the virtual clock.
  The first blank after the EE submits a visible frame connects the mixer at that sample position and sets the pacing
  anchor. Using the EE output count keeps the schedule independent of window visibility or GPU delays.
  Blank n is then due at `anchor + (n - anchor_field) * 1001/60000` s of host time.
  The EE thread sleeps until then on a high-resolution waitable timer, spinning the last 0.3 ms. A blank late
  by less than one period is delivered at once (the lateness is recovered as the guest goes on); one late by a period
  or more is a hitch: delivered at once, counted, and the schedule restarts from now, so the guest never gets a burst
  of catch-up blanks. The virtual clock is unchanged (it counts what the guest does and jumps to the next event when
  every thread waits), so the guest cannot tell a slept blank from a busy one. Source: DESIGN.txt section 3 ("Frame
  pacing"); the one-period hitch threshold is **own choice**.
- **K-FRAME-RATE** K-INTC-CHAIN makes the game show a new frame every second blank (29.97 Hz). The pacer holds
  the blanks at 59.94 Hz. In `run --headless --frames 5` the first frame arrives at blank 366 (6.10 virtual seconds).
  RenderWare's own flip limiter (the byte at gp - 0x4390, read by 0x004d47f0) stays 0: only 0x004d6a50 writes
  it, with 0. Higher frame rates belong to the enhancement behind the Original switch (DESIGN.txt section 12).
  **observed**.
- **K-PAUSE** Nothing pauses the game: it runs on while the settings overlay is open (the owner's choice, 2026-12-10;
  until then the overlay parked the EE thread at the next blank and paused audio). The overlay has the keyboard and
  gamepad, so port 1 reads a neutral frame and rumble stops until it closes; the blanks (59.94 a second), the pictures
  and the sound go on. While the settings or the stop window are open the presenter composes once a display refresh
  (2026-12-18; before, the settings moved at the game's 29.97 frames a second), each composition with the game's
  newest image, and a game frame waits at most one refresh for the display. The technical overlay and messages ride on
  the game's presents and are composed by themselves only when the game has shown nothing for 100 ms (the boot, a load).
  The overlay's memory card jobs hold the cards' lock (S-MC2-PERSISTENT). `FramePacer::shutdown()` stops the pacing at
  the end of the run. Source: DESIGN.txt section 11; own implementation.
- **K-RESTART** Restart requests a stop at the next safe point. The window continues processing events while the
  services, renderer, mixer and card files close. After the EE thread ends, the window draws the restart indicator
  and mod progress on its own device. The new renderer takes over the same D3D11 device after mod preparation.
  Its first successful draw of a new game picture clears the indicator. A failed start returns to the stop window.
  The new run starts at the executable entry with a fresh arena, kernel, services, digital pad and updated settings.
  `--smoke-restart` reports the observed time from request to first new game present in `restart.first_frame_ms`
  (−1 if none was seen).
- **K-CONFIG** The system configuration comes from the settings when the game starts: the time zone offset into
  `GetOsdConfigParam`'s word (K-OSD-LAYOUT), language English and screen 4:3 fixed, and the date and time notation into
  bits 12-15 of `Kernel::osd_config2`, whose upper bytes hold version 2 and the language (PS2SDK's `Config2Param`). The
  executable calls neither `sceCdReadClock` nor `GetOsdConfigParam2` (`iop_services.md` S-CDVD-API; `syscall_sites.tsv`
  has no stub for syscalls 110 and 111), so no game code reads the date format; it is kept for a build that binds them.
  The one visible clock is the time on memory card entries (`memory_cards.md` M-TIME): in play the host's local time in
  the settings' time zone, headless 2007-01-01.
