# EE kernel, interrupt and clock rules in src/system/

The native kernel (`src/system/kernel.cpp`, `kernel_calls.cpp`, `natives.cpp`) is written from documentation,
because there is no PS2 to test on (DESIGN.txt section 6). This file records the source of every rule and marks the
ones no documentation settles, as `fp_semantics.md` does for the float rules. Hand-written; the generators never
touch it.

## What was read

- **ps2tek** (https://psi-rockin.github.io/ps2tek/), the EE BIOS section: the syscall table with each call's
  behaviour and, where it says so, its return value; the scheduler description ("scheduling is only invoked by
  syscalls and relies on absolute priority", 128 priorities, 256 threads and semaphores); the INTC and DMAC interrupt
  registers; the NTSC video timing (262 lines, 9370 bus clocks a line, VBOFF 240, VBON 22). Statements found there
  are marked **ps2tek**. The page gives no GS CSR bit table.
- **PS2SDK** (https://github.com/ps2dev/ps2sdk, `ee/kernel/include/kernel.h`, `syscallnr.h`, and
  `common/include/sifrpc-common.h`, `sifcmd-common.h`): the structures `ee_thread_t`, `ee_thread_status_t` and
  `ee_sema_t`, the thread status constants, the INTC and DMAC cause numbers, the call numbers and names, the SIF
  command ids and the RPC packet layouts. Marked **ps2sdk**.
- The game's own code, read in the disassembly (`p3fes-tool inspect`): how libkernl calls the kernel and what it
  does with the results. Marked **observed**.
- Anything else is **recalled** (from memory of those documents or of other homebrew code, not checked against a
  text) or **own choice**. Both are **UNVERIFIED**. No emulator source was read.

A rule marked UNVERIFIED must be checked against the game's observed behaviour first when a difference appears.

## Scheduling

| ID | Rule | Source | Status |
|---|---|---|---|
| K-SCHED | Strict priority, 0 highest, 128 levels. The highest-priority ready thread runs until it waits, sleeps, exits, rotates the queue or a higher-priority thread becomes ready. No time slicing between equal priorities. | ps2tek | documented |
| K-QUEUE | The running thread stays at the head of its priority's queue; a thread that is preempted keeps its place; a thread that becomes ready (started, woken, resumed, released) goes to the tail; `RotateThreadReadyQueue(p)` moves the head of queue p to its tail. | ps2tek ("rotates that priority's list") for the rotation; the rest **recalled** | UNVERIFIED |
| K-PRIO-TAIL | `ChangeThreadPriority` of a ready or running thread puts it at the tail of its new priority's queue, even when the priority is unchanged. It returns the old priority. | old priority: ps2tek (2Ah); the tail: **own choice** | UNVERIFIED |
| K-RESCHED | The non-interrupt forms of the calls that can ready a thread reschedule before they return (StartThread, WakeupThread, SignalSema, ResumeThread, ChangeThreadPriority, RotateThreadReadyQueue, DeleteSema, TerminateThread). The `i` forms do not: in an interrupt handler the reschedule happens when the handler chain returns. | ps2tek | documented |
| K-IFORM-RESCHED | An `i` form called from thread context (not from a handler) reschedules at the end of the call anyway. ps2tek says the `i` forms do not reschedule; the difference only shows in code that readies a higher-priority thread with an `i` form outside an interrupt. | **own choice** | UNVERIFIED |
| K-SUSPEND | `SuspendThread` removes a ready or running thread from the queues and does **not** reschedule: a thread that suspends itself keeps running until something reschedules (an interrupt handler's return, or a call that waits, which then makes it WAITSUSPEND). It returns the thread id, -1 for a thread that is not READY, RUN or WAIT. | ps2tek (37h, "BUG: This function does NOT force a thread reschedule!") | documented |
| K-THREAD-ID | Thread ids are 1 to 256, the lowest free slot first; the program's first thread has id 1. Id 0 means the running thread for `ChangeThreadPriority`, `ReferThreadStatus` and `iWakeupThread`. The real kernel's own system threads may hold the lowest ids. | ps2sdk (TH_SELF); the numbering **own choice** | UNVERIFIED |
| K-THREAD-START | `StartThread(id, arg)` makes a DORMANT thread READY with `$a0 = arg`, `$gp` the thread's gp, `$sp = stack + stack_size` and `$ra` a return address in the kernel: the thread function's `jr ra` ends the thread (ExitThread). The thread's priority is its initial priority again. | ps2tek (22h) for the state change; the registers **recalled** | UNVERIFIED |
| K-WAKEUP | `WakeupThread` on a sleeping thread readies it (a WAITSUSPEND thread becomes SUSPEND); on a thread that is READY, RUN, SUSPEND or waiting on a semaphore it counts a pending wakeup, which the next `SleepThread` uses up. DORMANT: -1. `CancelWakeupThread` returns the old count. | ps2tek (33h, 35h) | documented |
| K-REFER-RESULT | `ReferThreadStatus` fills `ee_thread_status_t` (12 words: status, func, stack, stack_size, gp, initial priority, current priority, attr, option, wait type 1 sleep or 2 semaphore, wait id, wakeup count) and returns the status code (RUN 1, READY 2, WAIT 4, SUSPEND 8, WAITSUSPEND 12, DORMANT 16); -1 for a thread that does not exist. | the struct: ps2sdk; the result on success **own choice** (ps2tek gives only -1 for failure) | UNVERIFIED |
| K-SEMA | Semaphores: `CreateSema` takes the count from `init_count`; waiters are released first in, first out; `SignalSema` hands the count to the first waiter, otherwise increments up to `max_count` (more than that: -1); `PollSema` takes one or returns -1; `DeleteSema` releases every waiter (their `WaitSema` returns -1) and reschedules. Calls return the semaphore id on success. | ps2tek (40h-45h) for the behaviour; the FIFO order and the id result **recalled** | UNVERIFIED |
| K-ISIGNAL-RESULT | `iSignalSema` returns -2 when it releases a waiting thread. | ps2tek (43h) | documented |
| K-DELETE | `DeleteThread` needs a DORMANT thread that is not the caller; `TerminateThread` does nothing to the running thread and returns -1; `ExitThread` ends the caller; `ExitDeleteThread` also frees it. A thread whose function returns is ended as by ExitThread. | ps2tek (21h-25h) | documented |
| K-SETUPTHREAD | `SetupThread(gp, stack, size, args, root)` (the program's first call) returns `stack + size`, or the end of RAM for stack -1, records gp, stack and size for `ReferThreadStatus`, and writes the argument block: `args[0]` = argc (1), then 16 argv pointers (argv[0] at `args + 0x44`, the rest 0), then the NUL-terminated boot path `cdrom0:\SLUS_216.21;1`. The game calls it with stack 0x01F60000, size 0xA0000: sp 0x02000000. | ps2tek (3Ch) for the result; **observed** call arguments; the argument block layout **recalled** | UNVERIFIED (layout) |
| K-HEAP | `SetupHeap(heap, size)` records the heap and returns its end: `heap + size`, or the thread's stack base for size -1. `EndOfHeap` returns that end (ps2tek calls it the base; every use of the name in PS2SDK's libc is a limit). | ps2tek (3Dh, 3Eh) | UNVERIFIED |

## Interrupts

| ID | Rule | Source | Status |
|---|---|---|---|
| K-INTC | `AddIntcHandler(cause, handler, next, arg, flag)` returns an id (1 up) or -1; `next` 0 queues the handler first, -1 last, any other value before the handler with that id. `RemoveIntcHandler(cause, id)` returns 0, or -1 for an unknown id. `_EnableIntc` and `_DisableIntc` return 1 when the mask bit changed, 0 otherwise. The same for the DMAC calls with the channel number. INTC causes are ps2sdk's (0 GS, 1 SBUS, 2 VBLANK start, 3 VBLANK end, 4-8 VIF0 to IPU, 9-12 timers, 13 SFIFO, 14 VU0 watchdog). | ps2tek (10h-17h); ps2sdk (cause numbers); the success value of Remove **own choice** | UNVERIFIED (Remove) |
| K-IRQ-MASK | The INTC mask starts at 0: a handler runs only after its cause is enabled. The pending bit is set whether or not the cause is enabled and waits for the enable. | ps2tek (I_STAT, I_MASK) | documented |
| K-IRQ-CALL | A handler is called as `handler(cause, arg, pc)`: `$a0` the cause (the DMA channel for a DMAC handler), `$a1` the `arg` it was registered with, `$a2` the guest address of the safe point that was interrupted. `$gp` is the program's gp (the value SetupThread was given), `$sp` the top of a kernel interrupt stack at 0x0007FFF0, `$ra` a return address in the kernel. The registers of the interrupted thread are not the handler's: the handler runs on a context of its own. | **observed** (the SDK's timer handler 0x0050e250 reads `$a2` and forwards it) for `$a2`; the rest **own choice** | UNVERIFIED |
| K-IRQ-ORDER | The pending bit is acknowledged before the chain runs; the chain runs in order until a handler returns a negative value (K-INTC-CHAIN); a cause with no handler is acknowledged and counted. Lower cause numbers are delivered first, INTC before DMAC before alarms. Handlers run with EIE clear and are not nested; a handler that waits is a KernelError stop. | **own choice** | UNVERIFIED |
| K-INTC-CHAIN | A handler's return value decides whether the chain goes on: 0 runs the next handler, a negative value (the game returns -1) ends the chain for this interrupt (the same for DMAC chains). The game depends on it: its VBLANK gate 0x0019d320, added first (`AddIntcHandler(2, 0x0019d320, 0)` at 0x0019d378 during boot, 0x00197b2c), reads CSR's FIELD and returns -1 on even fields, so RenderWare's flip handler 0x004d47f0 and the handler 0x00197fe0 queued after it run only at every second VBLANK: the display flips at 29.97 Hz and the main loop, which waits for the flip, runs one game frame per two blanks (the game's 30 frames a second; the Journey input script, keyed to presents, still reaches the same scenes at the same presents). With the return value ignored the game ran twice as fast. `run --selftest threads` checks a gate and a counter. | ps2sdk's AddIntcHandler convention (0 continues, -1 stops), **recalled**; the game's own gate is the **observed** evidence (it does nothing else) | UNVERIFIED whether a positive value also stops (the game returns only 0 and -1) |
| K-IRQ-POINT | Interrupts are delivered at safe points (loop back-edges when the slice runs out, function entries that were asked for a stop) and at the end of kernel calls, while the running thread's Status has IE and EIE set and neither EXL nor ERL. An interrupt that waits for EI shortens the slice so the next look is soon. When nothing runs, the scheduler delivers to the idle context. | DESIGN.txt section 3 | documented |
| K-VSYNC | The kernel's own VSYNC handler runs at every VBLANK start whether or not a user handler is registered: `SetVSyncFlag(flag, csr)` names a word that is set to 1 and a doubleword that receives the GS status. | ps2tek (73h) | documented |
| K-VSYNC-CSR | The status stored is `(FIELD << 13) | (1 << 3)`: the field parity of the vertical blank that just started and VSINT. (The GS CSR layout is recalled: SIGNAL 0, FINISH 1, HSINT 2, VSINT 3, EDWINT 4, FIELD 13.) | **recalled** | UNVERIFIED |
| K-GS-IMR | `GsPutIMR` returns the old value, `GsGetIMR` the current one; the reset value is 0xFF00. VSMSK is bit 11 (recalled: SIGMSK 8, FINISHMSK 9, HSMSK 10, VSMSK 11, EDWMSK 12); when it is clear the vertical blank also raises INTC cause 0 (GS). | ps2tek (70h, 71h); the bits **recalled** | UNVERIFIED |

## The clock and the display

| ID | Rule | Source | Status |
|---|---|---|---|
| K-TIME | Virtual time counts EE cycles (294.912 MHz) and is exactly reproducible: a loop back-edge is 16 cycles, a kernel call 200, and when every thread waits the clock jumps to the next event. COP0 Count reads the virtual cycle count. The cycle costs are not measurements. | DESIGN.txt sections 2 and 3; the costs **own choice** | UNVERIFIED (costs) |
| K-FIELD | A field lasts 24,600,576 / 5 EE cycles (4,920,115.2: 59.94 Hz, 60000/1001 a second). The vertical blank starts 240 of 262 lines into the field and ends where the next field begins. The field parity alternates every vertical blank. | ps2tek (NTSC 262 lines, VBOFF 240, VBON 22; 9370 bus clocks a line gives 59.95 Hz, the NTSC colour rate 59.94 Hz is used) | documented / UNVERIFIED (the 60/1.001 choice) |
| K-SETGSCRT | `SetGsCrt(interlace, mode, frame)` records the three values in the virtual display. The clock stays NTSC; a PAL request is recorded and reported, not followed. | ps2sdk (prototype) | UNVERIFIED |
| K-DXDY | `_GetGsDxDyOffset(mode, *dx, *dy, *dw, *dh)` writes four zeros: the virtual console has no board variation. | ps2sdk ("board-specific offsets") | UNVERIFIED |
| K-OSD-LAYOUT | `GetOsdConfigParam(addr)` stores one word laid out as PS2SDK's `ConfigParam`: spdif bit 0, screen type bits 1-2 (0 is 4:3), video output bit 3, Japanese language bit 4, PS1 driver bits 5-12, version bits 13-15 (2), language bits 16-20 (1 is English), time zone offset bits 21-31. `SetOsdConfigParam` replaces it. The values come from the settings defaults. | [PS2SDK osd_config.h](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/osd_config.h) | documented |
| K-MEMORY | `GetMemorySize` returns 0x02000000. | ps2tek (7Fh) | documented |
| K-TLB | There is no TLB: the guest window is the console's map. `_InitTLB` and `_SetTLBEntry` return 0, are counted and change nothing. The game calls them only from its exit path. | **observed**; own choice | UNVERIFIED |
| K-ALARM | libkernl's timer and alarm module is bound at its five public functions onto the virtual clock; see "Alarms" below for the rules. | **observed** | documented by the code |

## Ending the run

| ID | Rule | Source | Status |
|---|---|---|---|
| K-EXIT | `KExit(status)` ends the run with the `exit` stop and the status. `_LoadExecPS2`, `_ExecPS2` and `_ExecOSD` end it with `load_exec_ps2`, naming the file. | ps2tek (04h, 06h, 07h, 7Bh) | documented |
| K-SIF-KERNEL | The SIF DMA and register calls (107, 118-122) stop with `iop_reached`: nothing in the native kernel stands behind them. The SIF layer's functions above them (`sceSifInitRpc`, `sceSifBindRpc`, `sceSifCallRpc`, `sceSifSendCmd`) are bound to the same stop and name the RPC server id and function number where they are known. | DESIGN.txt section 3 | documented |
| K-PATCH | libkernl repairs the console kernel at start-up with `Copy`, `SetSyscall`, `GetEntryAddress` and `FindAddress` (kernel memory, 0x80000000 and up). The four installers are bound empty (platform-bindings.tsv gives the evidence for each); the four kernel calls are not implemented and stop if anything else calls them. | **observed** | documented |
| K-DECI2 | `Deci2Call` (the link to the host's debugging tool) returns -1 for every request: no tool is attached, so the DECI2 manager has nothing to open. The game's TTY open (0x00504b00 calls 0x00504440 with protocol 0x210) tests the result for a negative value and goes on without a connection. What the real kernel returns when no tool is attached is not documented in what was read. | **observed** (the caller) | UNVERIFIED (the value) |

## Return values the earlier rules left open

- **K-SLEEP-RESULT** `SleepThread` returns 0 when the thread runs again, and at
  once (also 0) when a wakeup was already pending. ps2tek lists the call (32h)
  with no result and ps2sdk declares `int SleepThread(void)` without
  documenting one; no caller in the game reads it (the SDK's helper thread
  0x00503e60 and the ADX server thread ignore it). Source: own choice.
  UNVERIFIED.
- **K-HEAP** `SetupHeap` fixes the end of the program's heap and `EndOfHeap`
  returns it to whichever thread asks. The first version kept the end in the
  thread that called `SetupHeap` and answered 0 to every other thread. The C
  library's `sbrk` (0x00503860) asks `EndOfHeap` to bound its growth, so a
  `malloc` that had to grow the heap on the game's loader thread (the worker
  thread 7, entry 0x0010c7d0) failed, and the first RenderWare clump the
  field loader read after the contract movie (the geometry of
  `FIELD/PACK/F007_002.FPC`, `RpGeometryCreate` at 0x00493710) got a null
  allocation: the game's own message `malloc ERROR` (0x00103da0) and a null
  pointer dereference at 0x0048ee80 followed. The heap end is now the
  kernel's (`Kernel::heap_end_global`). Source: recalled (ps2tek 3Dh and 3Eh
  name no thread), evidence: the failing run and its fix. UNVERIFIED.
- **K-TRACE** Diagnostics, not rules: `P3FES_TRACE_THREADS=1` prints every
  `SuspendThread`, `ResumeThread`, `SleepThread`, `WakeupThread` and
  `CancelWakeupThread` with the virtual cycle count, the calling thread and
  the target (stderr); `P3FES_HEAP_TRACE=<n>` prints the game's allocation
  counter every n presents; `P3FES_TRACE_CD=1` prints every `sceCdRead` and
  `P3FES_DISC_LATENCY_US=<n>` replaces the 1 ms completion time;
  `P3FES_TTY=1` echoes the bytes the game writes to its console. They change nothing
  the game sees and cost a test of a cached flag at most.

## EE timers (T0-T3)

The timers are never emulated (DESIGN.txt section 2): a counter is a view of
the guest clock, and a word load or store the analysis proved to be a timer
register is turned by the generator into a runtime call
(`src/system/timers.cpp`). A store of another width, or an address the analysis
did not prove, keeps the `hardware_access` stop. The register layout is
ps2tek's: T0 to T3 at 0x10000000 + 0x800 * n, COUNT at +0x00, MODE at +0x10,
COMP at +0x20, HOLD at +0x30 (T0 and T1 only); the kseg0 and kseg1 aliases are
the same registers. The MODE bit positions below are recalled from ps2tek, not
checked against a text: CLKS 0-1, GATE 2, GATS 3, GATM 4-5, ZRET 6, CUE 7, CMPE
8, OVFE 9, EQUF 10, OVFF 11.

- **K-TIMER-COUNT** A load of COUNT reads the virtual cycle count in the units
  CLKS selects and returns the low 16 bits, so the counter wraps. CLKS 0 is the
  bus clock (two EE cycles), 1 a sixteenth of it (32 cycles), 2 a 256th (512
  cycles) and 3 HBLANK, one of the 262 lines of the virtual NTSC field
  (24,600,576 / 5 / 262 EE cycles, about 18,779). Source: ps2tek for the units;
  the HBLANK period follows K-FIELD and is **own choice**. UNVERIFIED (HBLANK
  period).
- **K-TIMER-CUE** The counter runs only while CUE is set. Clearing it freezes
  the count; setting it again continues from the frozen count; changing CLKS
  keeps the count and counts in the new units from there. Source: ps2tek.
  Documented.
- **K-TIMER-STORE** A store to COUNT keeps the low 16 bits and later reads
  continue from them (also while frozen). Source: ps2tek. Documented.
- **K-TIMER-MODE** A store to MODE keeps bits 0-9. A 1 in bit 11 clears the
  overflow flag, which is set whenever the counter has wrapped since it was
  last cleared, whether or not the interrupt is enabled; a read of MODE returns
  the stored bits and that flag. The compare flag (bit 10) is never set:
  nothing models a compare. Source: ps2tek (flags clear when written with 1).
  UNVERIFIED (the compare flag, and that the overflow flag is set with the
  interrupt disabled).
- **K-TIMER-STOPS** A MODE with GATE, ZRET or CMPE set stops the run with
  HardwareReached naming the register (`T0_MODE`): gating, zero return and a
  compare interrupt would need the timer itself. A store to COMP or HOLD is
  recorded and a load returns it (the boot path stores zero in T0's COMP and
  HOLD at 0x00197110 and 0x00197114; they matter only with CMPE or ZRET, which
  stop). HOLD of T2 and T3 does not exist and stops. Source: DESIGN.txt section
  2; **own choice** for the recording. UNVERIFIED.
- **K-TIMER-OVF** A MODE with OVFE set raises the timer's INTC cause (9 + n) on
  the virtual clock each time the counter wraps, but only for the timers
  `KernelOptions::timer_overflow_interrupts` names, which is timer 0. This is
  an exception to DESIGN.txt section 2's stop rule, taken because the game
  needs it: the IOP boot function 0x00197030 stores MODE 0x281 (CLKS 1, CUE,
  OVFE) at 0x0019711c and enables INTC cause 9 with the handler at 0x00196fe0,
  which reads MODE (bit 11), writes it back to clear the flag and adds 0x10000
  to a 64-bit counter at gp-0x4c58: the game's software time base (9.216 MHz /
  65,536 is 140.6 interrupts a second). The main loop 0x001984c0 and 0x004241d0
  read COUNT. `run --stop-on-timer-overflow` restores the stop. **Own
  decision**, UNVERIFIED; the report asks for it to be confirmed.

## Alarms (libkernl's timer module)

The module at 0x0050dc10-0x0050f1bc runs EE timer 2 as a free-running 64-bit
counter, keeps a pool of alarm nodes sorted by due time and runs the timer 2
interrupt handler 0x0050e250. It is bound at its five public functions
(platform-bindings.tsv): `InitTimer` 0x0050dcb0, `StartTimerSystemTime`
0x0050def0, the microseconds to bus clocks conversion 0x0050eee0 and `SetAlarm`
in its two forms 0x0050f090 and 0x0050f1c0. Everything else in the module is
reached only through them; after the binding no translated code touches the
SDK's user alarm nodes (0x0096d3c0), free-list head (0x0096d7c0), timer state (0x00780b48) or timer 2 or 3 (the kernel patch
installer that read timer 3's MODE is bound empty). 0x0050f2b0-0x0050f470 (the
release functions and a handler registrar) have no callers and are not
translated.

- **K-ALARM-UNITS** An alarm time is a count of bus clocks (147.456 MHz, two EE
  cycles) whatever clock source the service was started with: the time read
  0x0050e508 shifts the timer's own count by 0, 4 or 8 bits to bus clocks, and
  DelayThread converts microseconds with 0x0050eee0 (times 147,456,000 over
  1,000,000). The SIF retry paths ask for 0x800 bus clocks (13.9 microseconds).
  The phase A native took the unit for the timer's ticks (256 bus clocks); that
  was wrong. Source: **observed**.
- **K-ALARM-HANDLER** The handler is called in interrupt context as
  `handler(id, delay, elapsed, argument)` with the gp of the caller of
  SetAlarm, times in bus clocks (the trampoline 0x0050f030 under the timer
  handler). A zero return releases both the user node and the timer. Returning
  -1 directly retires the timer while the user node stays allocated. Other
  return values are unsigned 64-bit repeat intervals. The handler adds at least
  14,745 bus clocks to the scheduled delay. The comparison and addition are at
  0x0050e3a8 through 0x0050e3f0. **Observed**.
- **K-ALARM-ID** The initializer at 0x0050efe0 links 64 consecutive 16-byte
  user nodes starting at 0x0096d3c0. Released nodes return to the front.
  The user ID is `(node_address << 4) | (timer_id & 0xfe) | 1`.
  The timer allocator increments a counter at 0x0050e620 before packing
  the generation. SetAlarm returns 0x80000016 for a missing handler and
  0x80008005 for an exhausted pool. **Observed**.
- **K-TIMER-SERVICE** InitTimer records the clock source and StartTimer returns
  0 the first time, 1 after (the SDK returns 1 when the counter was already
  enabled). The virtual clock always runs. Source: **observed**.

## Waiting, deadlock and diagnostics

- **K-DEADLOCK** When no thread is ready the run stops with Deadlock, and the
  report's `threads` is the dump (state, priority, wait object, address), when
  every thread waits or is dormant, no alarm or native event is pending, no I/O
  is in flight (`Kernel::io_in_flight`: a disc read counts until its completion
  is delivered) and no enabled interrupt cause has a handler. VBLANK events
  alone do not count: they cannot wake a thread without a handler. Source:
  DESIGN.txt section 8 (hang diagnostics) and the brief; **own choice**.
  UNVERIFIED.
- **K-NATIVE-WAIT** A native that must wait (sceCdSync(0)) blocks the thread on
  an event (`WaitKind::Event`); the completion releases it. A host thread never
  wakes a guest thread: the disc reader's result is collected by the EE thread
  when the completion falls due on the virtual clock (see iop_services.md
  S-CDVD-TIME). **Own choice**.
- **K-BLOCKS** `recompile --safe-points blocks` puts the safe point's slow path
  at the start of every basic block (the first statement of a function, every
  branch target and every statement after a branch or call), so an interrupt
  that is pending is delivered at the first block after it is raised and
  enabled instead of at the next back-edge or kernel call. The slow path
  advances the clock only by the back-edges counted, but it ends a slice
  early, so virtual time differs from the default build (about 1% at the
  first stop). `run --selftest threads` runs its interrupt scenarios with the
  same check at every stand-in block. Source: DESIGN.txt section 3.

## VU control registers

- **K-VU-CONTROL** The game's reset routine at 0x004d6b10 reads and writes FBRST (28).
  The D/T enable bits survive a readback. Break and reset commands read back as zero.
  An all-ones write resets both units and reads back as zero on the recorded console.
  Mixed enable/reset combinations for a single unit are **unverified**.
  VPU_STAT (29) and the BC2 operating condition see an idle VU1 because drawing runs natively.
  TPC is read-only. Writing CMSAR1 still stops at the attempted microprogram start.
  [Sony VU User's Manual, sections 5.1.3 and 5.5.1](https://docs.alexrp.com/mips/ee_vu.pdf#page=201) · [Hardware control-register readback](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/vu0_macro/transfer.expected)

## COP0

- **K-COP0-READ** The reached MFC0 forms read Status (12) and TagLo (28).
  Status comes from the running thread. The native guest window is coherent and
  has no dirty cache lines, so the reset TagLo value is zero. Count (9) reads the
  guest clock with the kernel installed. Other reads stop with the register,
  instruction and PC until their native semantics are established.

- **K-COP0-STATUS** `mtc0 Status` that changes only the coprocessor-usable bits
  (CU0 to CU3, bits 28-31) is stored: the game sets CU2 at 0x004e01d0 before it
  uses VU0's macro mode, which this recompilation never gates. A write that
  changes any other bit (IE, EXL, ERL, KSU, EIE, the interrupt masks) and every
  other `mtc0` stops with UnsupportedInstruction, naming the register. Source:
  ps2tek ($12 COP0.Status); the stop for the rest is **own choice**.
  UNVERIFIED.

## Play: the host clock (step 5)

Headless and benchmark runs have no pacer: everything above is exactly as
written. In play (`p3fes`) the kernel calls `KernelOptions::vblank_hook` at
each VBLANK start, before the interrupt is raised, and `FramePacer`
(`src/system/pacer.cpp`) decides when the host lets it happen.

- **K-PACE** Blank n is due at `anchor + (n - anchor_field) * 1001/60000` s of
  host time. The first blank sets the anchor. The EE thread sleeps until the
  due time on a high-resolution waitable timer (the last 0.3 ms spun). A blank
  that is late by less than one period is delivered at once (the lateness is
  recovered as the guest goes on); one that is late by a whole period or more
  is a hitch: it is delivered at once, counted, and the schedule restarts from
  now, so the guest is never given a burst of blanks to catch up. The
  virtual clock itself is unchanged (it counts what the guest does and jumps
  to the next event when every thread waits), so the guest cannot tell a
  slept blank from a busy one. Source: DESIGN.txt section 3 ("Frame pacing");
  the one-period hitch threshold is **own choice**.
- **K-FRAME-RATE** The game shows a new frame every second blank (29.97 Hz)
  because of K-INTC-CHAIN, not because of the pacer: the pacer only holds the
  blanks at 59.94 Hz. Headless, 1,500 presents take 3,390 blanks (the boot's
  first 187 blanks show nothing); before the fix 37,000 presents took 37,231.
  RenderWare's own flip limiter (the byte at gp - 0x4390, read by 0x004d47f0)
  stays 0: only 0x004d6a50 writes it, with 0. Higher frame rates belong to the
  enhancement behind the Original switch (DESIGN.txt section 12). **observed**.
- **K-PAUSE** Opening the overlay parks the EE thread inside the hook at the
  next blank; closing it restarts the schedule from that blank, so the time
  that passed is not seen (the virtual clock did not advance, and the next
  blank is due one period after the resume). Audio is paused at the same
  time. `FramePacer::shutdown()` releases a parked or sleeping thread for the
  end of the run. Source: DESIGN.txt section 11; own implementation.
- **K-CONFIG** The system configuration is answered from the settings when
  the game starts: the time zone offset into `GetOsdConfigParam`'s word
  (K-OSD-LAYOUT), language English and screen 4:3 fixed, and the date and time
  notation into bits 12 through 15 of `Kernel::osd_config2`. Its upper bytes
  hold version 2 and the language, as defined in PS2SDK's `Config2Param`. The executable calls no `sceCdReadClock` and no
  `GetOsdConfigParam2` (`iop_services.md` S-CDVD-API; no stub for syscalls 110
  and 111 is in `syscall_sites.tsv`), so no game code reads the date format:
  it is carried for the day a build binds them. The one visible clock is the
  time on memory card entries (`memory_cards.md` M-TIME). In play the clock
  is the host's local time in the settings' time zone; headless keeps
  2007-01-01.
