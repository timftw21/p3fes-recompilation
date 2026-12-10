# knowledge/

Facts about the supported build (Shin Megami Tensei: Persona 3 FES, NTSC-U,
SLUS-21621, version 1.00), read from the verified disc image. `p3fes-tool
extract` and `p3fes-tool census` regenerate every data file here; do not edit
them by hand. The output is deterministic, so a diff shows exactly what
changed. Findings go in this README.

| File | Contents |
|---|---|
| `supported_target.json` | the disc's identity (size, sectors, SHA-256, primary volume descriptor), SYSTEM.CNF, the root files with SHA-256, the three CVM archives (headers, volumes, file counts), the executable's layout and the IOP modules the game loads |
| `disc_index.tsv` | every file of the disc and of the CVM archives: container, path, LBA, offset in the ISO, size, SHA-256 |
| `iop_modules.tsv` | every IOP module on the disc (LIB31, the IOPRP310 image's entries, DATA.CVM's IRX_NEW and FTP_IRX): module name and version, exported libraries with their slot counts, imported libraries with the function numbers used |
| `census.json` | census summary: code, functions, instruction classes, indirect jumps, kernel calls, hardware accesses, VU microcode, library stamps, where ADX is decoded, assets |
| `functions.tsv` | every function found: start, end, reached instructions, how it was found, whether a direct path leads to it from the entry point, and the name, library and evidence when something names it |
| `instruction_mnemonics.tsv` | instructions in reached code by mnemonic: class, count, functions using it |
| `syscall_sites.tsv` | every reached `syscall`, its number and kernel call name (PS2SDK's numbering) |
| `hardware_sites.tsv` | every load, store or address in reached code that is an EE hardware register: unit, register, function |
| `indirect_jumps.tsv` | every `jr` other than `jr ra`: jump tables (table, entries, whether a bound check sizes it) and tail calls through pointers |
| `undecodable_words.tsv` | reached words that do not decode as R5900 instructions (none) |
| `vu_code.tsv` | every VU microprogram upload (DMA packets whose VIF stream holds MPG commands): chunks, DMA tags, instructions, load addresses, SHA-256, E bits, XGKICKs |
| `vu_instructions.tsv` | the uploads' instructions by slot and mnemonic |
| `library_stamps.tsv` | Sony SDK stamps and CRI version strings in the executable, with the functions that reference them |
| `strings_of_interest.tsv` | save names, IOP module paths, archive names, host paths and display strings, with the functions that reference them |
| `call_arguments.tsv` | constant arguments at calls to the display set-up (`SetGsCrt` and `sceGsResetGraph`) |
| `platform-bindings.tsv` | **hand-written, never generated:** every guest function and kernel call native code stands in for (native, intentionally empty, IOP frontier or unbound), the registers it writes and the evidence that identifies it |
| `kernel_semantics.md` | **hand-written:** the native kernel's, interrupt controller's, clock's, timers' and alarms' rules, each with its source and, where no documentation settles it, UNVERIFIED |
| `iop_services.md` | **hand-written:** the native services that stand in for the IOP (SIF, heap, module loads, fileio, cdvd, pad, memory cards, the sound kit, PS2RNA): each rule with its source and, where nothing settles it, UNVERIFIED |
| `asset_extensions.tsv`, `asset_directories.tsv`, `asset_magics.tsv` | CVM files by extension, top directory and first bytes |
| `texture_formats.tsv` | TMX textures, standalone and embedded in other files: pixel and palette formats, counts, sizes |
| `renderware_chunks.tsv` | RenderWare chunks in the assets (validated: a container chunk that opens with a struct of the same stamp), by type and library version |
| `renderware_material_effects.tsv` | RenderWare MatFX material data (chunk 0x120, read whole as RenderWare's stream layout) by effect and slot types, with example files and texture names |
| `graphics_bindings.md` | **hand-written:** what each graphics binding means (the virtual display and its presents, the registers the services answer, libgraph, libdma, the RenderWare driver's DMA queue and raster functions, the draw list), each rule with its source and, where nothing settles it, UNVERIFIED |
| `renderware.tsv` | **hand-written:** RenderWare 3.7.0.2's PS2 driver as the game links it: the device, its 28 standard functions, the driver's queue functions, the pipelines and the plugins, each with its evidence, its status (observed, bound, translated) and its calls before the first present |
| `render_rules.md` | **hand-written:** the renderer's rules (src/render/): how the draw list becomes pixels (the formats, the GS's pixel pipeline in the pixel shader, texture sampling, the frame mask and clamps, presentation) and the reinterpretations, each rule with its source and, where nothing settles it, UNVERIFIED |
| `vu1_programs.md` | **hand-written:** the 118 VU1 microprograms by shape, the pipelines they probably serve, which have an HLSL equivalent (none yet) and what their HLSL is fed |
| `audio_streams.tsv` | ADX streams (files and AFS entries) by version, encoding, channels and rate, with total length |
| `audio_rules.md` | **hand-written:** the mixer, the sound kit's banks and sequences, the voices and PS2RNA's output (step 5): each rule with its source and, where nothing settles it, UNVERIFIED |
| `movies.tsv` | every Sofdec movie: MPEG version, frame size, frame rate, audio streams, last GOP time code |
| `references.json` | **hand-written:** the visual references (DESIGN.txt section 6): real-hardware videos, the frames taken from them (kept locally in `screenshots/references/`), the scene each shows and the input script and present that reach it |

## Remaining work (audited 2026-12-09)

Steps 1 to 5 of DESIGN.txt's implementation order are done; step 6 (both campaigns in scenarios, visual parity,
performance, PGO) is under way and step 7 (enhancements) has not started. Checked against the build of 7b96056: the
release build is current, `selftest` and `boot --plan` pass, and The Journey's script runs 37,000 presents to the
school lobby with no stop. In order of work:

1. **Done 2026-12-09: VSync never slows the game.** The presenter polls the swap chain's frame latency waitable object
   and skips a frame the display is not ready for (section "Findings from step 5 (window, input, settings)").
2. **Done 2026-12-09: streams no longer drop.** PS2RNA's PCM reaches the mixer as it is transferred and plays from
   the play switch (`audio_rules.md` A-RNA-PCM); a movie whose audio is muxed late is decoded further ahead
   (`movies.md` M-AUDIO). Both campaigns' scripts: 0 stream underruns (154 on the Journey's before).
3. **Done 2026-12-09: ThinLTO and PGO** (DESIGN.txt section 7): release builds use ThinLTO, and `Build.cmd pgo` trains a
   profile on the benchmark (station -4%, movie -5%, lobby -2.5%); see "Performance and the benchmark", round 3.
4. **Settled 2026-12-09: the "undrawn" hallway region is correct.** The owner confirmed that the map's geometry cuts a
   wall down when the camera is near it (`vu1_programs.md`, "A region nothing submits").
5. **Point and spot lights** (`vu1_programs.md` V-PS2ALL-LIGHTING): counted, not applied. Neither campaign's
   37,000-present script meets one (`ps2all_local_lights_not_applied` 0), so no scene yet shows what they do.
6. **Scenario coverage** (step 6): `run --card-seed` starts a run from a copy of a save, and the bench now has `tartarus`
   (the 1F Entrance from the owner's 4/20 save, with a walk). Still missing: a battle and a Tartarus floor (a save inside a
   block would reach them), and the accuracy scenarios cover the two openings only. The movie scenario's 99th percentile (9 ms, the render thread's handling of each picture) is
   fixed: 2.4 ms (round 3).
7. **The 118 VU1 programs one by one** (DESIGN.txt section 4): one generic vertex shader stands in for PS2All and
   the Atlus bridges. Since 2026-12-09 `run --vu-census` and `run --vu-check` run the game's own microprograms in a
   tool-only reference machine and compare the shader with them vertex by vertex (`vu1_programs.md`, "Checks"). With the
   rules it found (normals quantized to trunc(n * 127) / 128 and never renormalized, colours truncated as FTOI0) colour is
   exact for 95% of vertices and within 1 for 99.9%, fog exact; the unmatched ones are the programs' near-plane clipper.
   Checked through the dormitory, the walk to school, the school entrance, Tartarus and The Answer's opening; a scaled
   atomic's lighting (V-PS2ALL-LIGHT-SCALE) was the last real difference found. What remains is matching noise. Open: a
   program's own HLSL only where a later scene shows the generic shader cannot match; program 1121 (31,364 unmatched
   vertices in The Answer) is still to be looked at. Native (instanced-only) geometry: none met yet.
8. **A renderer without rasterizer ordered views** and the fixed-function mapping (`render_rules.md`, "Remaining
   implementation work").
9. **Done 2026-12-09, unverified: raw memory card images** (`.ps2`): import and export in the overlay, a round trip in
   `run --selftest cards`; the format is recalled and no image made by PCSX2 or a console has been read yet
   (`memory_cards.md` M-RAW-*).
10. **Enhancements** (step 7: higher frame rates, widescreen), then the Proton decision.

## Findings from step 1 (2026-12-06)

- **Integrity:** the image's SHA-256 is the supported one. Its size, MD5
  (`4b16317a11f3089090748b7eca2acbaf`) and SHA-1
  (`0c596450c0fd021bde3120748ba448a25ffe5fa7`) match Redump's verified dump of
  SLUS-21621 (disc 4125, CRC-32 `9e15fb39`, DVD-5, 2,243,312 sectors). Every
  one of the 12,047 files (28 in the root, 12,019 in the CVM archives) has its
  SHA-256 in `disc_index.tsv`.
- **CVM archives:** CRI ROFS images built 2006-11-01 by ROFSBLD 1.52. Each is a
  CVMH chunk, a ZONE chunk and, at 0x1800, an unencrypted ISO 9660 volume
  (system "CRI ROFS", volume "SAMPLE_GAME_TITLE"). The game mounts them as
  `CDV:data.cvm`, `CDV:bgm.cvm` and `CDV:btl.cvm` (function 0x198010).
- **Executable:** MIPS R5900, EABI64, CodeWarrior MIPS C 2.4.1.01. One LOAD
  segment maps 0x00100000-0x009ACC80; entry 0x00100008, gp 0x007D2CF0. No
  symbols, relocations or unwind tables; code and data share the one section.
- **Code:** reached code spans 0x00100008-0x005A1CEC: 561,407 instructions in
  7,725 functions (5,961 call targets, 299 tail-jump targets, 699 addresses
  built in code, 765 found in data words). No reached word fails to decode and
  no branch leaves the image. 3,975 functions have a direct path from the entry
  point; the rest are reached through pointers (3,610 `jalr` sites, 1,393 data
  words holding function starts: RenderWare's device and plugin tables, CRI's
  callbacks, the game's own tables).
- **Indirect jumps:** 176 jump tables (2,221 entries, each sized by its switch's
  bound check) and 15 tail calls through a pointer (a variable or a structure
  member). None is unresolved.
- **Instructions:** 223 mnemonics. 2,341 VU0 macro instructions, 1,387 MMI,
  28,016 FPU, 261 COP0. There is no `vcallms` or `vcallmsr`: VU0 runs only in
  macro mode, so there are no VU0 microprograms to translate.
- **Kernel calls:** 68 reached `syscall` sites use 59 kernel calls (threads,
  semaphores, interrupt and DMA handlers, alarms, SIF DMA, GS IMR and CRT,
  `Deci2Call`, `SetSyscall` and others; `syscall_sites.tsv`).
- **Hardware frontier:** 1,252 direct register accesses in 134 functions. DMAC
  831, mostly the scratchpad channels (D8 and D9) and the IPU channels (D3,
  D4); IPU 221 (CRI's MPEG decoder); timers 80; GS 51 (CSR and the display
  registers); VIF1 36; GIF 14; INTC 11. Each is a step 3 binding decision.
- **VU1 microcode:** 118 uploads between 0x005A1D80 and 0x0077DA00, each a DMA
  packet chain whose VIF stream carries MPG commands: 123,879 instructions, all
  distinct, none undecodable, 200 E bits and 505 XGKICKs. This is far more than
  RenderWare's stock pipelines: most of it is the game's own microcode. Step 4
  sizes the HLSL work from it (DESIGN.txt section 4).
- **Libraries:** Sony SDK 3.1.0 stamps for libgraph, libdma, libipu, libkernl,
  libcdvd, libpad, libsdr, libmc2, libdbc and spu2mem. CRI builds of
  2005-02-28 to 2005-03-02 (ADXT 9.44, ADXF 7.30, PS2RNA 1.32, CVFS 2.39, ROFS
  1.77, MWSFD 3.50, SFD/MPV/M2V 1.958 and more; `library_stamps.tsv`).
  RenderWare Graphics 3.7.0.2 (asset chunks of builds 0x37 and 0x2D; the PS2All,
  PS2AllMat and Im3D pipeline names in the executable). Atlus's engine calls
  itself "kwln" (`kwlnRoot.c`).
- **Named functions:** 198 so far: 64 kernel-call stubs by their number, 134 by
  the messages they print (CRI ADX 47, CRI Sofdec 34, CRI CVFS 7, libgraph 3,
  libdbc 3, RenderWare 1, the game 39).
- **IOP:** the game reboots the IOP with `cdrom0:\LIB31\IOPRP310.IMG` (SDK 3.1
  modules: SYSMEM 2.3, LOADCORE 2.6, CDVDMAN 2.38, SIFCMD 2.8 and others), then
  loads 14 modules in this order (function 0x197030): SIO2MAN, SIO2D, PADMAN,
  DBCMAN, MC2_S1, LIBSD, CRI_ADXI (with `sdinit=0 spucore=1`), SDRDRV,
  MODHSYN, MODMSIN, MODSESQ, SKSOUND, SKHSYNTH and SKSESQ. MODMIDI, SKMIDI,
  SKMSIN and MSIFRPC are on the disc, but the executable never names them.
  Sound effects therefore go through the sound kit's SE sequencer and hardware
  synthesizer; no MIDI player runs.
- **ADX decoding happens on the EE.** The executable holds CRI's decoder
  (`ADXB_DecodeHeader`, `adxsjd_decode_prep`) and its PS2RNA output layer.
  CRI_ADXI.IRX holds no decoder: only IOPRNA, the PSM mixer, DTX transfer and
  `sceSdBlockTrans` to the SPU2.
- **Display mode:** RenderWare's PS2 driver sets it (function 0x004E1060) from
  the video mode the game selects: flags at 0x00965754, width and height at
  0x00965748 and 0x0096574C, depth at 0x00965750 (16 selects PSMCT16S).
  `sceGsResetGraph` (0x004F8EB0) is called there with interlace and frame/field
  arguments (1, frame), (0, frame) and (1, field). Which mode the game picks,
  and its update rate, come from the step 3 boot run.
- **Development leftovers:** `\FTP_IRX\` and `\IRX_NEW\` appear only in a data
  table (0x005CE734, 0x005CE740); no code builds their addresses. The
  BASLUS-99998 and -99999 save names are not referenced. `host:` is referenced
  by 0x004C0870, part of CRI's host file device. Step 3 confirms at run time
  that none is reached.
- **Saves:** function 0x00191260 builds the BASLUS-21621Save%d,
  BASLUS-21621SaveG%d and BASLUS-21569Save%d (Persona 3 carry-over) paths.
- **Assets:** 12,019 files, 4.55 GB. RenderWare: 2,090 clumps, 50 worlds, 7,435
  geometries and 10,231 native textures in 1,240 texture dictionaries. TMX: 645
  files (580 PSMT8 and 65 PSMT4, all with PSMCT32 palettes) and 8,477 TMX
  textures counting those inside other files. ADX: 12,797 streams, 11.4 hours:
  223 BGM streams (24 kHz and 48 kHz stereo), 378 other ADX files and 12,196
  voice entries in 366 AFS archives (mostly 24 kHz mono). Movies: 42 Sofdec
  files, 39 MPEG-1 and 3 MPEG-2 (P3CTOP, P3FCT003, STAFF_ROLL_F), 640x368 or
  640x448 at 29.97 fps with one 48 kHz stereo ADX stream each; one
  (SOUND/P3CT003.SFD) is 512x448 at 30 fps with no audio.

## Findings from step 2 (2026-12-06)

- **Generated code:** `p3fes-tool recompile --stage all` translates the 7,725
  functions and 69 extra entry points (addresses inside a function that 83
  branches from other functions land on) into 7,794 C++ functions in 68
  shards: 43.2 MB of source, a 20.6 MB `p3fes_guest` library, about a minute
  to build with three jobs. Generation is deterministic: run again, it
  rewrites no file. Nothing is unsupported. The forms that stop by design are
  the 68 `syscall` sites (until step 3 binds the kernel), 201 `bc0f` loops,
  164 `break`, 5 `mtc0` and 1 `eret`.
- **Control flow:** 176 jump tables become `switch` statements; 3,610 `jalr`
  calls and 15 tail calls through pointers go through the sorted function
  table. 7,238 returns check that `$ra` holds the caller's return address
  (`P3FES_CHECK_RETURNS`). 7,540 loop back edges are safe points. 7 functions
  fall through into the next one, which is called as a tail call. 870 loads
  and stores whose address the analysis knows is a hardware register stop
  with `hardware_access` when they run.
- **Registers in locals:** each function keeps the registers it uses in
  locals, loaded at entry and written back before calls, kernel calls, tail
  calls, returns and a safe point's slow path. After a call it loads only
  what the callee (with everything it calls) can change and later code uses;
  a call through a register or a kernel call counts as changing everything.
  Static context accesses fall from 517,528 loads and 370,968 stores to
  425,850 and 353,674; in leaf functions from 26.7 loads and 16.2 stores per
  function to 6.0 and 9.2. `cpu --bench` (fixed inputs, translated side
  only) measured leaf functions at a median 0.74 of the unpromoted time and
  all functions under 1 ms at 0.69 in total. A few long loops that call
  functions are up to 1.5 times slower: every call in a loop stores the
  registers the loop changed and reloads about ten.
- **Flags nobody reads:** no reached instruction reads FCR31's cause or
  sticky bits (no `cfc1 $31`; the start-up code has one `ctc1 $31`) or VU0's
  MAC, status or clip flags (`cfc2` reads only Q, 6 sites, and registers 28
  and 29, 8 sites, which stop). The default build therefore never computes
  them: 13,144 FPU arithmetic sites, 1,669 VU0 FMAC sites and 25 VU0 divide
  and square-root sites. FCR31's condition bit, read by 878 `bc1t`/`bc1f`
  branches, is always computed. `--flags exact` computes everything; see
  `fp_semantics.md` for what changes if a reader ever appears.
- **Checks** (all pass in the default build and with `--promote off --flags
  exact`):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `cpu --unicorn`: 350 instruction forms and 52 branch and delay-slot groups against Unicorn | 35,013 and 3,402 | 0 |
  | `cpu --unicorn-functions`: all 1,468 leaf functions Unicorn can run, from the original bytes | 5,826 | 0 (5 explained by F-INT-EA) |
  | `cpu --model`: every FPU and VU0 fast path against the exact model | 4,745,494 | 0 |
  | `cpu --mmi`: 178 MMI forms against a separate scalar implementation | 17,800 | 0 |
  | 52 quadword, COP1/COP2 memory, SA, EI/DI, MFC0 and no-op forms against their definitions | 5,200 | 0 |

  Every reached instruction form is now checked by one of these except MFSA
  and MTSA (not reached; they stop) and the `bc0f`/`bc0t`/`bc2f`/`bc2t`
  conditions (they stop through a hook). The checks found no error in the
  translated instruction semantics. They found one generator error (an
  unbraced conditional call for `bltzal`), fixed.
- **Unverified rules:** `fp_semantics.md` records 37 rules for the float,
  VU0 flag and integer behaviour; 31 are UNVERIFIED (recalled from manuals
  not at hand, derived from emulators' documented results, or chosen where
  nothing says). The whole-function comparisons confirmed two of the
  R5900's own choices against MIPS64 behaviour: LWR's upper bits (F-INT-LWR)
  and 32-bit address wrap (F-INT-EA).
- **Headless run:** `run --headless` starts at 0x00100008 and stops at the
  first kernel call: `syscall` 60 (`SetupThread`) at 0x001001C8. Step 3
  starts there.
- **What step 3 must keep true:**
  - Whatever runs at a safe point or inside a kernel call (an interrupt
    handler, another guest thread) leaves the thread's context as it found
    it (`src/cpu/runtime.h`): each guest thread has its own context, and an
    interrupt handler saves and restores what it uses.
  - A native binding that replaces a guest function must be marked as
    changing every register (or must declare what it changes) where the
    generator computes what a call changes; a call site reloads only what
    the original function's translated code could write.
  - A stop raised inside a helper (an address error, a memory fault, an
    unknown call target) reports the registers as of the last write-back;
    `recompile --promote off` gives the exact registers when debugging.
  - The compiler may remove a load whose value is never used, so a bad
    address there is not reported, and may report a later misaligned access
    before an earlier faulting load (46 functions on random inputs). Loads
    and stores at known hardware addresses keep their explicit check.
  - Open questions carried from step 1 and the translation: the `SetSyscall`
    and `FindAddress` kernel scans, the 201 `bc0f` wait loops, VU0 control
    registers 28 and 29, COP0 Status writes, the display mode and its
    update rate, and confirming at run time that the development leftovers
    above are never reached.

## Findings from step 3, phase A (2026-12-06)

- **What is in:** the native EE kernel (`src/system/kernel.cpp`,
  `kernel_calls.cpp`): threads on host stacks of their own with an in-tree
  context switch (`fiber.cpp`), strict-priority scheduling, semaphores,
  sleep and wakeup, INTC and DMAC handlers delivered at safe points, a
  deterministic virtual clock with the NTSC display's VBLANK start and end
  (59.94 Hz), and a host-clock watchdog that dumps every thread. The
  binding framework: `platform-bindings.tsv` is read by `recompile`, which
  turns each bound function into a thunk (13 functions, 902 guest
  instructions not translated, 560,741 are; 7,804 C++ functions in 68
  shards) and by `boot --plan`.
  `kernel_semantics.md` gives the 35 rules, 21 of them UNVERIFIED.
- **A gap in the analysis, fixed:** the first run stopped in `printf`'s
  flush: the stdio write function 0x00523cc0 was never found. Its address is
  built in code, but the function before it ends in a branch (`b`) and not
  in `jr ra` or `j`, and `plausible_function_start` required one of those.
  An address built in code now also qualifies after an unconditional branch
  and its delay slot; the same rule for words in data took 258 switch case
  labels for functions, so it is not applied there. Ten functions were
  added (7,735 in all): 0x0051f9e0, 0x00523cc0 and 0x00523da8 by their
  addresses and seven that only they call, among them the C library's TTY
  and DECI2 code (0x00503728, 0x005048b8). Nothing else in the census
  changed except counts.
- **The boot sequence seen from the kernel:** the entry function clears
  `.bss`, calls SetupThread (stack 0x01F60000, size 0xA0000, so sp
  0x02000000) and SetupHeap (the end of `.bss`, size -1), then libkernl's
  start-up function 0x0050d658:
  - four **kernel patch installers** (0x0050cc78, 0x0050d548, 0x0050d780,
    0x0050db38) copy the SDK's own MIPS code into kernel memory
    (0x80074000, 0x80075000, 0x80076000, 0x00082000) with `Copy`, replace
    kernel entries with `SetSyscall`, and scan kernel memory with
    `FindAddress`: they repair defects of the console's kernel. The native
    kernel has none and no kernel memory, so all four are bound empty
    (`platform-bindings.tsv` gives each one's evidence); `Copy`,
    `GetEntryAddress`, `SetSyscall` and `FindAddress` are therefore not
    implemented and nothing on the boot path calls them;
  - two semaphores, then an **alarm service** on EE timer 2 (a 64-bit
    free-running count with overflow interrupts, `SetAlarm` at 0x0050f1c0).
    The kernel's own alarm calls are never made. The three functions the
    boot path uses (init, start, SetAlarm) are bound natively onto the
    virtual clock, so no timer is programmed;
  - a **helper thread** (priority 0, a 1 KB stack at 0x00965D00, function
    0x00503E60) that waits on a semaphore and does WakeupThread,
    RotateThreadReadyQueue or SuspendThread for others: SCE's workaround for
    the console kernel's iWakeupThread defect (ps2sdk's kernel.h mentions
    it). Then `ChangeThreadPriority(self, 1)`: the main thread runs at
    priority 1 from here on, which the scheduler must keep true;
  - back in the entry function: FlushCache(0), EI, then `main` prints the
    banner `jpx235` with `printf`. The C library's stdout goes to a DECI2
    TTY (protocol 0x210, `Deci2Call`); with no debugging tool the open
    returns -1 and the game goes on without a connection. `main` then runs
    its loop function 0x001984C0, whose first call is the IOP boot function
    0x00197030, which calls `sceSifInitRpc` first.
- **First stop that is not phase A's:** `iop_reached` at `sceSifInitRpc`
  (0x005068A8), called from 0x00197044. Before it the run made 16 kernel
  calls (CreateThread, StartThread, ChangeThreadPriority, GetThreadId,
  ReferThreadStatus, SetupThread, SetupHeap, EndOfHeap 2, CreateSema 3,
  WaitSema, FlushCache 2, Deci2Call), switched threads 3 times and used
  6.7 ms of virtual time: no VBLANK yet, no handler registered, two threads
  (main READY at priority 1, the helper WAIT on semaphore 3). No hardware
  was touched and nothing was unbound.
- **`boot --plan`** (static, 0.2 s): 3,959 of the 7,735 functions are on the
  boot path (240,848 instructions translated); 44 kernel calls (38 bound,
  6 IOP frontier); 13 RPC servers with their bind sites, 32 call or bind
  sites whose client or number is not a constant; the hardware frontier is
  23 functions with 112 sites (DMAC 85, TIMER 18, GIF 3, GS 2, VIF1 2,
  MISC 2), and 79 functions with 1,087 sites are off the path. Four
  functions with 11 sites leave the frontier because they are bound. The
  ranks are first visits of a depth-first walk in code order, so they say
  roughly when the boot path reaches something; `next_stops` merges the
  three queues.
- **Checks** (all pass; the generated library was rebuilt with the new
  back-edge budget):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | 252 | 0 (one new: the bindings file loads and agrees with the kernel) |
  | `run --selftest fault` | 6 | 0 |
  | `run --selftest threads` | 19 | 0 |
  | `cpu --unicorn`: 350 forms and 52 branch groups | 35,013 and 3,402 | 0 |
  | `cpu --unicorn-functions --sample 2000`: all 1,469 leaf functions | 5,830 | 0 (5 explained by F-INT-EA) |
  | `cpu --model` | 4,745,494 | 0 |
  | `cpu --mmi` | 17,800 | 0 |

  The 19 thread cases cover scheduling order, preemption, rotation,
  semaphores, a hardware fault, a stop and a stack overflow on a second
  guest thread, 20,000 frames of recursion and a stop 3,000 frames deep on a
  guest stack, a busy-wait loop reaching VBLANK, a handler that wakes a
  higher-priority thread, the interrupted thread's registers, an exactly
  reproducible clock, an idle clock jump, DMAC delivery gated by DI and EI,
  COP0 Count, SetVSyncFlag and the field parity, a wait in a handler, and
  both watchdogs (virtual and host).
- **Cost of the budget:** a loop back-edge now also counts down
  `Context::budget` (the clock advances when it runs out). `cpu --bench`
  against the step 2 build: leaf functions' median 1.07 to 1.10 ns, the
  median of the per-function ratios for functions that loop 1.05 (90th
  percentile 1.31).
- **Open for the next phases:**
  - EE timer 0 is used by the game itself: 0x00197030 and 0x001983A0 set
    T0_COUNT and T0_MODE, 0x00199140 stores T0_COUNT and 0x004241D0 and the
    main loop 0x001984C0 read it (the loop reads it inline, twice per
    iteration, to seed the random number generator). The functions cannot
    all be bound (the loop is `main`). DESIGN.txt section 2 says timer
    counters read bus clocks as configured; section 3 says never to emulate
    the timers. The generated code stops at these loads today
    (`hardware_reached`, register T0_COUNT). Decided: a counter load reads
    the guest clock in the units the mode selects, mode writes are
    recorded, and a mode that enables a compare or overflow interrupt stops
    the run (DESIGN.txt section 2, system registers).
  - The first hardware frontier by rank (0x00504BC0, MISC) is on the DECI2
    TTY path, which the failed open skips.
  - The scratchpad transfers (D8, D9) and the IPU channels are 85 of the
    112 sites; the 201 `bc0f` wait loops are inside them.
  - `iSignalSema`'s result -2, `SuspendThread`'s missing reschedule and the
    interrupt handler convention come from ps2tek and recalled code, not
    from a console; `kernel_semantics.md` marks which.
  - The handler convention for the game's own INTC and DMAC handlers is
    checked the first time one runs (no handler was registered before the
    IOP boot).

## Findings from step 3, phase B (2026-12-06)

- **A gap in the analysis, fixed (again):** the first run that got past the IOP boot stopped on the timer 0 interrupt handler: the address 0x00196fe0 is built in code (`lui`, `addiu`, then `AddIntcHandler(9, ...)` at 0x001970f0) but the function was never found. `plausible_function_start` skips zero words before a function as padding, and the `nop` in the delay slot of the previous function's `jr ra` counts as one when that function was itself never reached, so the check looked at the wrong word. An address built in code now also qualifies when the zero word is that delay slot (the same rule for words in data took float tables for code and doubled the code, so it is not applied there). The census moves from 7,735 to 10,565 functions (5,897 reached from the entry point through calls, tail jumps and code pointers), 561,407 to 862,623 instructions, 176 to 337 jump tables, 3,610 to 4,290 `jalr` sites; there is still no undecodable word, no unresolved jump and no new unsupported form (the by-design forms are `syscall` 68, `bc0f` 201, `break` 165, `eret` 1). The functions were previously reachable only through registered callbacks (handlers, RenderWare and CRI tables, thread entries); a function the generator did not have would have stopped the run with UnknownIndirectTarget when it was first called. `p3fes-tool inspect` gained `--callers <hex>` (every reference to a function with the constant arguments at each call) and `--data <hex>` (the image's bytes).
- **Fixes from the phase A review:** (1) libkernl's timer and alarm module is bound at its five public functions (InitTimer 0x0050dcb0, StartTimerSystemTime 0x0050def0, the microseconds to bus clocks conversion 0x0050eee0, SetAlarm 0x0050f090 for threads and 0x0050f1c0 for interrupt context); alarm times are bus clocks, not the timer's ticks (the phase A native took them for 256 bus clocks: the SIF retry alarms ask for 0x800 bus clocks, 13.9 microseconds), a handler result of 0 releases the alarm, and one id format serves every alarm. Nothing translated touches the SDK's alarm pool or timer 2 or 3, and the handler 0x0050e250 is off the boot path. (2) EE timer counters: the generator turns each word load or store of T0-T3 COUNT, MODE, COMP and HOLD into a runtime call (`timer_load`, `timer_store`; `src/system/timers.cpp`): a load reads the guest clock in the units MODE selects, honouring the count enable, with a 16-bit wrap and a stored base; MODE stores are recorded with the overflow flag cleared by writing 1; gating, zero return and a compare interrupt stop with HardwareReached naming the register. These sites left the boot plan's hardware frontier. (3) `SleepThread`'s result has a rule (K-SLEEP-RESULT, UNVERIFIED). (4) Deadlock fires when every thread waits or is dormant, no alarm or native event is pending, nothing is in flight and no enabled interrupt cause has a handler; the report's thread list is the dump. (5) `recompile --safe-points blocks` puts the safe point's slow path at the start of every basic block; `run --selftest threads` runs its interrupt scenarios with the check at every stand-in block, and a whole build in that mode passes the same checks and stops in the same place.
- **A conflict with DESIGN.txt section 2, resolved by an exception (approved by the project owner on 2026-12-06):** the boot function 0x00197030 stores MODE 0x281 into timer 0 (bus clock / 16, count enable, **overflow interrupt enable**) at 0x0019711c and enables INTC cause 9 with the handler at 0x00196fe0: it tests MODE bit 11, writes it back to clear it and adds 0x10000 to a 64-bit counter at gp-0x4c58. The main loop 0x001984c0 and 0x004241d0 read COUNT. The game's software time base is timer 0's overflow interrupt, 140.6 a second. The rule that a mode enabling an overflow interrupt stops the run would end the run at the first line of the timer set-up, so timer 0's overflow interrupt is raised from the guest clock at each wrap (K-TIMER-OVF); any other timer, and a compare interrupt, still stop. `run --stop-on-timer-overflow` restores the stop. DESIGN.txt section 2 was reworded to say so.
- **The IOP boot as the game runs it** (0x00197030, called first by `main`): `sceSifInitRpc`, `sceSifInitIopHeap`, `sceCdInit(0)`, `sceCdMmode(2)`, `sceSifRebootIop("cdrom0:\LIB31\IOPRP310.IMG;1")` retried until it returns nonzero, `sceSifSyncIop` spun until nonzero, the same four calls again, timer 0 set-up, then fifteen `sceSifLoadModule` calls each retried while negative (SKHSYNTH twice), then pad initialisation (0x00103000) and the memory-card library's (0x0018f100: `sceDbcInit`, `sceMc2Init`, `sceMc2CreateSocket`). The two later users of the IOP before the first frame are the main initialisation 0x00198010 (`PS2RNA_SetupVoice(5, 5)`, ADXT and CVFS initialisation, the three CVM mounts with `sceCdLayerSearchFile`, the sound initialisation 0x0010cac0) and the boot tasks.
- **What is bound** (142 rows of `platform-bindings.tsv`: 72 functions bound natively in phase B on top of the kernel calls): libkernl 24 (the SIF layer 11: `sceSifInitRpc`, `sceSifInitCmd`, `sceSifRebootIop`, `sceSifSyncIop`, `sceSifLoadModule`, the IOP heap's four calls and `sceSifSetDma`; fileio 8: `sceOpen`, `sceClose`, `sceRead`, `sceLseek`, `sceIoctl`, `sceDopen`, `sceDclose`, `sceDread`; the timer module 5), libcdvd 9, libpad 9, libdbc 1, libmc2 10, libsdr 3, the Standard Kit's wrappers 8, CRI's PS2RNA 8. `sceWrite`, `sceSync` and `sceLseek64` are `unbound` (development devices); `sceSifSendCmd`, `sceSifBindRpc` and `sceSifCallRpc` stay `iop`. `boot --plan` finds no RPC server and no unresolved site any more.
- **What the research found about the libraries** (details with addresses in `iop_services.md`): libcdvd is small: nine functions, no streaming (`sceCdSt*`), no clock, no callbacks; the game reads the disc with one `sceCdRead` under CRI's SRD and mounts the three CVM archives with `sceCdLayerSearchFile`. libmc2 is not an RPC client: it is a whole memory-card file system on the EE over raw page I/O through libdbc, so it is bound at the ten functions the game calls. libdbc has nothing to do with pads (the only client is libmc2's IOP module). The sound kit has no RPC server of its own: every kit command is a 0x40-byte packet through `sceSdRemote`'s user command 0x90f0, behind eight wrapper functions. The game polls nothing from the sound hardware. PS2RNA's whole IOP side (DTR, DTX, SJX) is replaced by one consumption counter driven by the virtual clock, which is what ADXT's start decision, playback position and end of play are computed from.
- **Determinism:** the disc is read by an I/O thread (positional, read-only); a read completes a fixed 1 ms of virtual time after the request, at which the EE thread collects the sectors (it waits for the thread if it is not done) and only then do they appear in guest memory. Two `run --headless` reports are identical apart from `host_seconds`.
- **`run --headless` now:** the first stop is `hardware_reached`, a store to VIF1_FBRST (0x10003c10) at 0x004d6b28, in the function 0x004d6b10 that resets VU0, VIF0, VIF1 and the GIF (stores to 0x10003810, 0x10003c10 and 0x10003000); thread 1, virtual time 2,002,584 EE cycles (6.8 ms), no vertical blank yet. It is the start of graphics hardware initialisation, which phase C binds. The stop before it, `cfc2 $vi28` (VU0's FBRST), was not graphics: VU0 control registers 28 and 29 now read 0 and a write to 28 is accepted (K-VU-CONTROL, UNVERIFIED) because no microprogram runs on VU0 or VU1; `mtc0 Status` that only changes the coprocessor-usable bits (the game sets CU2 at 0x004e01d0) is stored, any other COP0 write stops (K-COP0-STATUS). `boot --plan` has no IOP frontier and no RPC server left; its hardware frontier is 14 functions with 94 sites on the path (DMAC 85, GIF 3, GS 2, VIF1 2, MISC 2), all graphics but the two MISC sites (0x00504bc0, the C library's last-resort serial write, which the failed DECI2 open skips).
- **Checks** (all pass in the default build, with `recompile --promote off --flags exact`, and with `recompile --safe-points blocks`; the three builds stop at the same place, the block build at 2,026,360 cycles because its slices end earlier):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | 252 | 0 |
  | `run --selftest fault` | 6 | 0 |
  | `run --selftest threads` | 24 (phase A had 19; new: the Deadlock stop, a pending alarm, I/O in flight, the interrupt scenarios with the check at every block; the two cases that waited for ever now have a handler that could end the wait) | 0 |
  | `run --selftest services` | 71: the IOP boot and module loads, the heap and SIF DMA, fileio, cdvd (512 sectors of DATA.CVM against an independent read of the image, the busy rules, an abort, two runs identical), pad, the scratch memory card, the sound kit, PS2RNA, the timers | 0 |
  | `cpu --unicorn`: 355 forms and 52 branch groups | 35,519 and 3,402 | 0 (96 explained by F-INT-LWR) |
  | `cpu --unicorn-functions --sample 2000`: all 1,978 leaf functions | 7,858 | 0 (5 explained by F-INT-EA) |
  | `cpu --model` | 4,745,494 | 0 |
  | `cpu --mmi`: 179 forms | 17,900 | 0 |

  `recompile --stage all` twice writes nothing the second time (106 files unchanged: 103 shards of 64.1 MB of source for 10,634 functions), `extract` and `census` leave `knowledge/` unchanged, and two `run --headless` reports are identical apart from `host_seconds`. The Unicorn check's division-by-zero oracle now reads a `$zero` operand as 0 (a form `divu zero, zero, a0` is in the newly found code; the translated code was right).
- **What the real boot has not exercised yet**, because it stops at graphics first: everything after the graphics initialisation, that is the main initialisation 0x00198010 (`PS2RNA_SetupVoice`, `ADXT_Init` and PS2RNA, CRI's file system initialisation and the three CVM mounts with their `sceCdLayerSearchFile` and reads, the sound initialisation 0x0010cac0 and its bank loads through the IOP heap, SIF DMA and `VoiceTrans`), the boot tasks (the memory-card check, the pad state machine and reads, the DVD check task's directory listing), `rom0:ROMVER` in the display set-up (0x004f90b8), the first overflow of timer 0 (due at 7.1 ms, after the stop) and the alarm service's retry paths. These are covered by `run --selftest services` through the generated thunks and by nothing else: the native services' rules are as UNVERIFIED as `iop_services.md` marks them, and the first full boot will test the pad timeline, the kit's ids and PS2RNA's start decision against the game's own code.
- **UNVERIFIED rules added** (the list is in `kernel_semantics.md` and `iop_services.md`): K-SLEEP-RESULT, K-TIMER-COUNT (HBLANK period), K-TIMER-MODE (the compare flag), K-TIMER-STOPS, K-TIMER-OVF, K-ALARM-ID, K-DEADLOCK, K-COP0-STATUS, K-VU-CONTROL; S-SIF-MODULES (the second SKHSYNTH load), S-IOP-MEMORY, S-FIO-ROMVER, S-FIO-DIR, S-CDVD-TIME, S-CDVD-BREAK, S-CDVD-SEARCH, S-PAD-TIME, S-PAD-DATA, S-MC2-ACCOUNTING (8,135 clusters), S-SOUND-PARAMS, S-KIT-OBJECTS, S-RNA-EXEC.
- **Open for the next phase:** the graphics hardware from VIF1_FBRST on (libdma 0x004d4350-0x004d6250, libgraph, the scratchpad transfers on D8 and D9 and their 201 `bc0f` loops); the sound kit's sequences (their end, the voices, the mixer) and PS2RNA's samples, which reach a mixer only in step 5.

## Findings from step 3, phase C (2026-12-07)

- **Done:** `run --headless --frames 1` ends with the first frame presented (reason `frames`, exit 0) after 919,648,402 EE cycles (3.118 s of virtual time, vertical blank 187) and reports that frame's summary and the display mode. `boot --plan` has no kernel call, IOP call or hardware access left on the boot path (frontier 0 functions and 0 sites; 34 kernel calls bound; no RPC server). The run needs 0.44 s of host time; two runs give identical reports apart from `host_seconds`.
- **What is bound** (164 rows of `platform-bindings.tsv`, 22 new): the RenderWare PS2 driver's DMA queue (runner 0x004d4350, vertical blank handler 0x004d47f0, and the VU, VIF and GIF reset 0x004d6b10) 3; the game's scratchpad copy wrappers 3 (0x00580f10, 0x00580fe8, 0x00581070); libdma 5 (`sceDmaReset`, `sceDmaSend`, `sceDmaSendN`, `sceDmaRecvN`, `sceDmaSync`); libgraph 4 (`sceGsPutDrawEnv`, `sceGsSyncPath` native, `sceGsResetPath` empty, `sceGsExecStoreImage` unbound); the IPU reset 0x00500a20 empty; the C library's serial write 0x00504bc0 native; and five RenderWare device functions **observed** (a new row kind: the function stays translated and a native runs first and records the call): `RasterCreate`, `RasterDestroy`, `RasterLock`, `RasterUnlock` and `RwDevice.fpRenderStateSet`. The libgraph functions that only write privileged registers (`sceGsResetGraph`, `sceGsPutDispEnv`, `sceGsSyncV`) and the DMAC helpers that only touch constant addresses (`sceDmaPutEnv`, `sceDmaPause`) stay translated: the registers are answered.
- **Registers the services answer** (`graphics_bindings.md` G-FLOW, G-INTC, G-DMAC, G-SPR, G-GS-REGISTERS): a load or store the generator proves is at a constant address of INTC's `I_STAT` and `I_MASK`, the DMAC's global registers, the scratchpad channels 8 and 9 (a CHCR store copies at once), the VIF error masks or a GS privileged register becomes a runtime call, as the timers do; `bc0f` and `bc0t` answer "idle". The generator found those addresses only within a basic block; a forward flow over each function (`Analysis::flow_hardware_refs`) now finds the accesses after a branch, which the census does not list (`hardware_sites.tsv` is unchanged). 280 of the census's 1,253 sites in 50 functions stay stops: the IPU and its channels (movies, step 5), the GS paths of the bound functions above, and the two SIO sites of the bound serial write.
- **A gap in the analysis, fixed (a third time):** the run stopped at indirect calls to 0x0055e320 and 0x0058c308, functions that only tables of function pointers name (CRI's object method tables, the engine's callback tables) and that follow a function's delay slot. Words in data now qualify when they lie in a run of four or more candidate pointers (up to three zero words between them) and every one is a known function or a plausible start by the delay-slot rule: a jump table's case labels are runs of code pointers too, and the all-entries check, dropping a label another function's flow reaches, exploring the lowest pending address first and a jump table resolution that no longer stops at the root of the exploration that reached it keep them out. The census moves from 10,565 to 12,154 functions (5,896 reached from the entry point; 1,002,000 instructions; 463 jump tables with 5,492 entries; 2,047 functions from data words; no undecodable word, no unresolved jump, no unsupported form; the by-design forms are `syscall` 68, `bc0f` 201, `break` 166, `eret` 1, and `bc0f` no longer stops).
- **The boot to the first present:** after the IOP boot, SetGsCrt (interlace 1, NTSC mode 2, frame), the RenderWare driver's display set-up 0x004e1060 (the register packet at 0x00965770, the VIF1 chain at 0x007b5080, the DMA queue's initialisation, the double buffer), 350 `RasterCreate` calls (344 textures, 6 camera and depth rasters), 86 locks and unlocks (44 uploads), 686 render state sets, 30 camera begin and end updates, 14 camera clears, 3 `RasterShowRaster` and two display flips through the vertical blank handler. The timer 0 overflow handler, the sound and memory card state machines and the disc reads run as before; 23,704 `ChangeThreadPriority` and 43,939 `ReferThreadStatus` calls come from the game's own waiting loops.
- **The first present:** frame 1, 409 commands: 344 textures, 9 render targets, 44 uploads, 1 state change (the draw environment: frame buffer page 140, depth buffer page 280, 640 x 448, scissor, tests), 3 waits, 6 opaque transfers of 21 quadwords (3 from the DMA queue, 2 from the display set-up, 1 from the double buffer swap), 0 draws, 0 vertices, no VU1 program. The display mode: PMODE 0x8067 (both circuits, alpha 0x80), interlaced field mode (SMODE2 1), DISPLAY 2,560 x 448 (MAGH 4) at (636, 50), frame buffers at pages 0 and 140, 640 pixels wide, PSMCT32, circuit 2 one line down; the driver's variables say 640 x 448 at 32 bits (flags 0x203). The scratchpad channels moved 276,240 bytes from and 235,648 bytes to the scratchpad in 94 and 85 transfers before it.
- **What the run found about RenderWare** (`renderware.tsv`): the device is at 0x0077f0f0 (gamma 1.0, `fpSystem` 0x004e2b70, `fpRenderStateSet` 0x004d6b90, `fpRenderStateGet` 0x004d78b0, the Im2D and Im3D slots filled at run time) and its 28 standard functions are the table at 0x0077f010, in RenderWare 3's id order. The queue and the packet buffer (0x004d4000 to 0x004d6b60) are the driver's, not Atlus's: the display set-up initialises them and `RasterShowRaster` queues the flip. The raster structure's width, height and depth are at +0xc, +0x10 and +0x14 (the camera rasters read 640 x 448 x 32). Before the first present the game calls `RasterShowRaster` 3 times and no Im2D, Im3D or pipeline render callback; the packets in the queue come from builders nothing is bound for yet (`opaque_transfer_senders`).
- **Checks** (all pass in the default build; the `--promote off --flags exact` and the `--safe-points blocks` builds pass the same and reach the same first present with the same frame summary and the same virtual time; the blocks build needs `--seconds 1200`, 116 s of host time):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | 252 | 0 |
  | `run --selftest fault` | 6 | 0 |
  | `run --selftest threads` | 24 | 0 |
  | `run --selftest services` | 71 | 0 |
  | `run --selftest graphics` (new: the virtual display, presents and display mode, CSR, the DMAC's registers and the scratchpad copies, the library wrappers, `sceGsPutDrawEnv`, the libdma calls, the queue with its completion interrupts, the observed RenderWare functions and render states, `--frames`, the stops for a chain mode copy, a GIF channel store, a VIF1 register, an unknown DMA channel and an unbound function) | 49 | 0 |
  | `cpu --unicorn`: 355 forms and 52 branch groups | 35,519 and 3,402 | 0 (89 explained by F-INT-LWR) |
  | `cpu --unicorn-functions --sample 2000`: 2,000 of 2,156 leaf functions | 7,949 | 0 (5 explained by F-INT-EA) |
  | `cpu --model` | 4,745,494 | 0 |
  | `cpu --mmi`: 179 forms | 17,900 | 0 |

  `recompile --stage all` twice writes nothing the second time (123 files unchanged: 120 shards of 74.3 MB of source for 12,226 functions), and `extract` plus `census` leave `knowledge/` unchanged.
- **UNVERIFIED rules added** (`graphics_bindings.md`): G-INTC (the mask toggles), G-DMAC (D_STAT's toggles, the enable register's reset value), G-SPR (the status bit set), G-CSR (the revision 0x1B, FINISH always set, VSINT), G-PRESENT (which circuit counts, a first selection is the set-up, a flip to the same page never presents), G-TRANSFER-TIME (512 cycles), G-QUEUE's command names, G-RW-RASTER (the pixel format mapping, the lock argument order), G-RW-STATE (RenderWare 3's state numbers and the blend pairs).
- **Left off the path and unbound:** the IPU and its two channels (libipu and CRI's decoder, 41 functions; the first movie starts about 8.4 s in and stops at 0x004ffdb8 on `IPU_CTRL`); `sceGsExecStoreImage` (the read lock's GS readback), `sceWrite`, `sceSync` and `sceLseek64` (unbound rows); Im2D, Im3D and the PS2All, PS2AllMat, skin and material-effects pipelines' instance and render callbacks, which draw after the first present; every packet builder (the opaque transfers); the camera functions of the device, observed in step 4.

## Findings from step 4 (2026-12-07)

- **What is built** (`src/render/`, `knowledge/render_rules.md`): a Direct3D 11 renderer that consumes the native draw lists on a render thread with the immediate context. Frame and depth buffers are `R32_UINT` textures holding the GS's own words and the whole GS pixel pipeline (texture function and TCC, fog, alpha test with its four fail modes, destination alpha test, depth test, blend with FIX and PABE, colour clamp or wrap, frame mask, FBA, 16- and 24-bit frame buffers) is one pixel shader on rasterizer-ordered views, so every operation is the GS's integer arithmetic; textures are `R32_UINT` or, for PSMT8 and PSMT4, `R8_UINT` indexes looked up in a 256-entry palette texture in the shader (CSM1 order un-swizzled at upload), cached by content hash. HLSL is compiled by FXC at build time (CMake, `build/release/shaders/`) and embedded; every shader and state is created and warmed in `Renderer::create`; nothing compiles at run time. This changes DESIGN.txt section 4's "render targets are 16-bit float": the exact path came first and a fixed-function mapping is added only where it is proven bit-exact against it (DESIGN.txt now says so, and its section 9 names `src/render/`). The device must have rasterizer-ordered views (the RTX 5060 Ti and WARP both do); the copy-of-the-target fallback is not built.
- **`run` gained** `--screenshots <n,n,...|last>` and `--screenshot-every <n>` (PNGs of the presented display buffer in `data/local/screenshots/`: `frame_NNNNNN.png` at 4:3, 640 x 480 for the boot's 640 x 448, and `frame_NNNNNN_native.png` at 1x), `--input <file>` (port 1's DualShock 2 follows a script, `src/system/input_script.h`: `<frame> press cross start for 3 frames`, `<frame> hold up`, `<frame> release all`, `<frame> stick lx 255`; frame N is the frame the Nth present shows; the pad binding answers with it, in digital and analog mode), `--stop-on-opaque` (a new stop reason `opaque_transfer` names the function that builds a GS packet nothing accounts for, or sends a transfer nothing is bound for), `--no-render`, `--warp` and `--d3d-debug`. The report's graphics section gained a `renderer` block (the device, the totals and the first four and last frames' statistics: draws, expanded vertices, state changes, texture uploads and cache hits, palette uploads, render-target switches, clears, uploads, skipped draws and the GPU time of the list from timestamp queries, the screenshots written), the packet builders (in total and per frame, each flagged accounted or not), the opaque senders per frame, the camera calls and clear colours, and the RwDevice's words. Two runs with the same `--frames` and `--screenshots` write byte-identical PNGs on one device.
- **What the boot to the first movie draws:** 314 presents to 8.411 s of virtual time (the stop at `IPU_CTRL`, 0x004ffdb8, is step 5's, as before), 1.2 s of host time with rendering on. Every frame is black. The game calls the device's camera functions through the camera's pointers: about ten `CameraBeginUpdate` and `CameraEndUpdate` pairs and four `CameraClear` calls a frame (3,170 and 1,270 in all, 319 of them clearing colour: 251 to 0x80000000 and 68 to 0, both black). Nothing else draws: no raster render, no Im2D (the RwDevice's Im2D and Im3D slots are still zero at the stop), no pipeline callback, no texture is sampled, no VU1 microprogram is uploaded (`vu1_programs_uploaded` is empty), no readback. The 344 textures and 44 uploads before the first present are never drawn. So the frames before the movie need exactly the three camera functions, now bound (`graphics_bindings.md` G-RW-CAMERA): `CameraClear` is a Clear of the camera's frame and depth targets (a camera texture raster has its page in the driver's extension; the display camera draws into the back buffer its double buffer's flip parity selects), `CameraBeginUpdate` records the camera's targets.
- **Who builds the packets** (new, `graphics_bindings.md` G-PACKET-OPEN): the driver's three packet open functions are observed and their callers ranked. Before the movie they are the render state setter (50,612 packets: its GS register writes are what `rw_render_state_set` records as state), the camera begin update and clear, 0x004d7f60 (5,898), the flip queue, the raster unlock's upload (once) and two builders outside the driver, 0x004ec100 (3,696) and 0x004f1020 (3,101), that run once or twice per camera begin update. All are accounted, so `run --headless --stop-on-opaque` runs the whole boot to the movie stop without stopping. The other callers of the open function are the builders it will name after the movie: twenty functions at 0x0046b8e0 to 0x0047a710, four at 0x003294d0, three at 0x004a0e00 to 0x004a2790 and three at 0x004f0c70 to 0x004f1b30 (the Atlus 2D drawing is the likeliest).
- **The opaque transfers:** 320 in 314 frames, all sent by 0x004d4350, the queue runner, which hands over what the accounted builders enqueued: the packet buffer closes once a frame, in 0x004d53f0 (the wait for the queue that the camera begin update and clear call). The packets are never read (DESIGN.txt section 4), so "nothing else is in them" rests on the call counts and the black screenshots: UNVERIFIED in the strict sense. The display set-up's two packets are accounted and the double buffer swap's second draw environment is decoded into `state2` (G-GS-DEFAULTS, G-DRAWENV-2); their raw words were read once by hand: a start-up clear of the first 1,024 x 1,024 pixels and the driver's default GS state (TEXA TA0 0, TA1 0x80, AEM off; ALPHA_1 source alpha over; TEST_1 alpha test GEQUAL 0x40 failing to FB_ONLY and depth GEQUAL), which `GsState`'s defaults now follow.
- **What cannot be shown before the movie work is merged:** everything the game draws after 8.4 s: the logos, the opening, the title. So no texture, blend, text or sprite of the game was rendered from a real call; those semantics are proved by `run --selftest render` instead (below) and the test card (`data/local/screenshots/render_testcard.png`, written by the selftest: gradient, nearest and bilinear textures, a palette texture, a modulated repeat, three alpha-blended discs over a checkerboard, additive triangles, fog, two crossing triangles under the depth test). An experiment that skipped the game's movie start function (0x001023f0, bound empty for one run and removed) still stopped at the same IPU read, so the decoder initialises the IPU before the game starts the movie (when the player is created): the movie cannot be skipped by binding that wrapper, only by binding Sofdec's player (step 5).
- **Bindings added** (`platform-bindings.tsv`, 9 rows, all `observe`): `CameraBeginUpdate`, `CameraEndUpdate`, `CameraClear`, `RasterLockPalette`, `RasterUnlockPalette`, the driver's packet close (0x004d4df0) and its three packet opens (0x004d59d0, 0x004d54e0, 0x004d5fe0). A write unlock now copies the raster's pixels into the draw list (they were a guest address before) and a palette unlock records a CreatePalette and an Upload. Not bound, because no call reaches them yet and a binding written blind would be a guess: RasterRender, RasterRenderScaled and RasterRenderFast (0x004e53e0, 0x004e6d60, 0x004e8610: (raster, position pointer) with the destination offset of the current camera raster at gp-0x4200 added), Im2D and Im3D, the pipelines' instance and render callbacks, every Atlus packet builder, and `sceGsExecStoreImage` (a read lock).
- **VU1 programs:** none implemented (`vu1_programs.md`): no draw in the reached frames runs one. The 118 uploads are grouped by shape there.
- **Checks** (all pass; `render` is new and the camera, palette, scripted input and clear cases are added to `graphics`):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | 252 | 0 |
  | `run --selftest fault` | 6 | 0 |
  | `run --selftest threads` | 24 | 0 |
  | `run --selftest services` | 71 | 0 |
  | `run --selftest graphics` (new: the camera functions, a camera texture and the display camera's targets, the palette unlock, scripted input) | 59 | 0 |
  | `run --selftest render` (new: coverage, Gouraud and flat triangles, six blend equations, the four alpha fail modes, depth tests, frame mask, scissor, texel centres, the four texture functions with TCC, PSMT8, PSMT4 and PSMCT16 palettes, CSM1 order, addressing modes, bilinear, fog, 16-bit and 24-bit frame buffers, FBA, PABE, destination alpha, 3 x 4,096 random states against the exact model, a target sampled as a texture, the presentation pass, PNG, the test card, the render thread; also on WARP with `P3FES_WARP=1`) | 58 | 0 |
  | `cpu --unicorn`: 355 forms and 52 branch groups | 35,519 and 3,402 | 0 |
  | `cpu --unicorn-functions --sample 2000` | 7,949 | 0 |
  | `cpu --model` | 4,745,494 | 0 |
  | `cpu --mmi` | 17,900 | 0 |

  `recompile --stage all` twice writes nothing the second time (123 files unchanged), `extract` plus `census` leave `knowledge/` unchanged, and two runs with the same `--frames` and `--screenshots` write identical PNGs.
- **UNVERIFIED rules added** (`render_rules.md`, `graphics_bindings.md`): R-COVERAGE (pixel centres, D3D11's snapping), R-COLOUR-ROUND (interpolants round, the GS probably truncates), R-TFX (the clamp), R-TEXA (the TEXA values are the driver's start-up ones; the game's packets may set others), R-SAMPLING (bilinear weights, the 1/512 bias), R-FOG (0x100 - F), R-ATEST (what AFAIL's writes still go through), R-DATE and R-BLEND (a 24-bit buffer reads alpha 0x80), R-ZTEST (ZTE = 0), R-FB16, R-PRESENT (no circuit blend, 4:3 by height 3/4), R-POINT-LINE, G-RW-CAMERA, G-RW-LOCK (linear pixels), G-RW-PALETTE (alpha halved), G-PACKET-OPEN (two builders accounted by rate), G-GS-DEFAULTS (the VU1 set-up codes unread).
- **Open for the next phase:** the first movie (step 5), then `run --headless --stop-on-opaque` names the first unaccounted packet builder: bind it at its meaning (read its code and arguments, record Draw and SetState commands), with a `run --selftest graphics` case that calls the native on prepared guest memory and a `run --selftest render` case for any pixel rule it needs, then run again for the next one, and give each VU1 program a pipeline's draw uploads its HLSL equivalent (`vu1_programs.md`). The fixed-function mapping, the copy-of-the-target fallback, mipmaps, dithering, the high-bit indexed formats, the second context's draws and the DXGI swap chain are listed in `render_rules.md`.
## Findings from step 5 (movies and drawing) (2026-12-07)

- **Done, Part 1 (movies):** the boot gets past Sofdec. The game's player API is bound (`movies.md`): ten of CRI's mwPly functions the game calls (`mwply_*` natives in `src/system/movie.cpp`, rows in `platform-bindings.tsv`), and CRI's decoder, the IPU and DMA channels 3 and 4 are never reached. The movies decode with FFmpeg 8.1.3 (`src/media/movie.cpp`: the mpeg demuxer over an AVIOContext on the disc image through the CVM volume, the MPEG video parser and the mpeg2video decoder, adpcm_adx, a worker thread six frames ahead), frames reach the game as RGBA8 in the work area it gave the player at the movie's rate on the virtual clock, and the game's own draw (the upload 0x00191d70 and an Im2D strip) shows them: `run --screenshots` frames of the opening (`VOL:P3CTOP2.SFD`, 2,670 frames) and title (`VOL:P3CTOP.SFD`) movies are the movie. `p3fes-tool movie --file <path> --frames a,b` writes frames straight from FFmpeg to `data/local/screenshots/movies/` and counts frames and audio (P3CTOP2: 2,670 frames, 4,276,288 audio sample frames, 640 x 448, 29.97 fps). Movie audio is decoded and handed to `media::AudioSink`, which drops it until the mixer is merged.
- **What the audio work found, adopted:** FFmpeg's demuxer leaves Sofdec's video stream without a codec id (the parser and mpeg2video decoder are used); the game's first movie is `VOL:P3CTOP2.SFD`, found by file name in the CVM archives; the frame object's +0x14 and +0x18 are sizes in macroblocks.
- **Done, Part 2 (the 2D drawing):** Im2D's four functions (RenderPrimitive, Line, Triangle, Indexed; the device's slots in the engine instance at 0x00960098 are what the driver's open fills, now in the report as `engine_device_words`), the raster upload 0x004efa00, the render states SHADEMODE and VERTEXALPHAENABLE, the texture raster size at the next powers of two, and the pixel format flags of indexed rasters (PAL8 0x2000 and PAL4 0x4000: step 4 had them swapped and every indexed texture was noise). With `run --input` the game now shows, headless: the opening and title movies, the campaign select (The Journey, The Answer), the title menu (LOAD GAME, NEW GAME, CONFIG, RETURN TO TITLE), the Load Data screen (NO DATA slots, text, icons, blends), the Config screen and the Press Any Button screen. No VU1 microprogram, PS2All pipeline callback or frame buffer reinterpretation ran in any of them (`vu1_programs.md`).
- **Two builders step 4 had accounted by rate were not what it thought:** 0x004ec100 and 0x004f1020 are packet helpers run by the driver's camera functions and also by the engine's Im2D handlers and drawing functions, told apart by their caller (`rw_helper_enter`, `graphics_bindings.md` G-HELPERS). `--stop-on-opaque` now names the caller.
- **Analysis gaps found:** the engine's state tables hold {enter, update, leave} triples with a name beside them (0x005e4d00): a rule for three code pointers in a row finds 124 more functions (this tree); the script-command tables (stride-8 {function, argument count} entries at 0x007b92b0 and 0x007b9660) and an address built in code right after `jr ra` and zero padding (0x00100230) are two more rules (written by the 3D work, `ee_analysis.cpp`): 12,154 functions became 12,426. With them NEW GAME runs on.
- **Where it stops now:** after NEW GAME is confirmed the first stop of `--stop-on-opaque` is the packet helper 0x004ec2b0, run by 0x0047a710, a RenderWare pipeline render callback (`vu1_programs.md`): the 3D path, which another agent does. Without the flag a run goes on through the opening events with 2D only (a dialogue window over black).
- **Unresolved, text:** the glyph rasters of the dialogue window (32 x 32, PAL4 with depth 4, flags 0x4504, written by the font code and uploaded at write unlocks) look like a GS PSMT4 swizzle (the pixels of a stroke are spread 4 apart over two alternate rows; a column-table decode of the dump turns strokes into three-pixel edges but not a legible glyph), so the dialogue text is noise. Other 4-bit textures (the time-of-day labels, 256 x 128) are linear and legible. Not understood: which layout the font code writes. `P3FES_DUMP_UPLOADS` writes the raw glyph bytes (`up_NNN.bin`) for whoever continues.
- **How to reach a scene:** the scripts in the report's list (`run --input`); the menus take one press per `press ... for 1 frames`, and the title menu appears about 1,450 presents in after Start (skip the opening), Start, cross at the campaign select. The Press Any Button screen ignored cross and Start in every timing tried, and a run of other buttons (circle, square, triangle, select) got past it; not understood.
- **Checks** (all pass in the default build; `run --selftest graphics` gained the 2D drawing scenario (the Im2D functions, the image upload, the raster upload, the packet helpers) and the Sofdec scenario on a real movie of the disc (state, frame clock, the frame object, the audio sink, the error states)):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | 253 | 0 |
  | `run --selftest fault` | 7 | 0 |
  | `run --selftest threads` | 25 | 0 |
  | `run --selftest services` | 72 | 0 |
  | `run --selftest graphics` | 80 | 0 |
  | `run --selftest render` | 59 | 0 (no new pixel rule: the render rules are unchanged) |
  | `cpu --unicorn` | 35,619 and 3,402 | 0 |
  | `cpu --unicorn-functions --sample 2000` | 7,949 | 0 |
  | `cpu --model` | as before | 0 |
  | `cpu --mmi` | as before | 0 |

  `recompile --stage all` twice writes nothing the second time (127 files unchanged), `extract` plus `census` leave `knowledge/` unchanged, and two runs with the same `--frames`, `--input` and `--screenshots` write identical PNGs (`run --seconds 60` no longer stops at the movie: it ends on the time limit in the opening and title loop).
- **UNVERIFIED rules added** (`movies.md`, `graphics_bindings.md`): M-CLOCK (the 100 ms preparation, skipping late frames), M-PIXELS (the IPU colour conversion's rounding, chroma placement and alpha 0x80), M-STATUS beyond what the game reads, G-IM2D-COLOUR (the 128 / 255 scale of Im2D colour), G-BLEND-UNMAPPED (source blend 5 with destination 9 drawn as source alpha over), G-RW-POW2, G-RW-RESIDENT (no direct store bypasses the residency call), G-RW-VERTEXALPHA (blending only with VERTEXALPHAENABLE; SHADEMODE flat is 1; render states 16 and 20 (fog type and cull mode) are counted and ignored: `unmapped_render_states` in the report).
## Findings from step 5, audio (2026-12-07)

- **What sounds:** one native mixer (`src/audio/mixer.cpp`: 48 kHz, stereo,
  float, a windowed-sinc resampler) and the sound kit as a synthesizer
  (`src/audio/sound_kit.cpp`, `spu.cpp`). ADX through PS2RNA: the PCM the
  translated decoder leaves in the SJRBF rings reaches the mixer as the
  consumption counter advances, at the stream's rate (24 or 48 kHz), with the
  handle's volume and each channel's pan; the counter stays the game's source
  of truth. The kit: the HD, BD and SQ files the game loads (COMSE, BSE and
  the MIDI bank) are parsed when the game creates its banks and sequence data;
  `sesq_ctl` starts a sequence, the sequencer turns it into timed voice
  commands on the virtual clock, and the voices (PS-ADPCM, ADSR, a cubic
  interpolator, 48 of them with stealing, a small reverb) play them. Status
  queries answer from the sequencer. The rules and their sources are in
  `audio_rules.md`.
- **What does not sound yet:** nothing reaches a sound device (the interface
  below is for the p3fes executable's SDL3 stream); the movies' audio and
  video are not bound in this tree (see below); the reverb, the voice
  allocation, the gain structure and the pan laws are approximations
  (UNVERIFIED); the SE sequences' `B0` and `C0` events are skipped; MIDI
  loops and live pitch bends are not played; the game's boot does not start a
  sound-kit sequence before the first movie, so the kit is exercised by the
  self-test with the game's own files and not yet by the game.
- **The mixer's interface** (`src/audio/mixer.h`): `Mixer::pull(float* out,
  u32 frames)` returns the next `frames` stereo frames, interleaved float at
  48 kHz, and never allocates, blocks or logs (the audio device's callback
  calls it; `MixerThread` calls it for a device that wants pushes, handing
  each block to an `AudioSink`); `Mixer::set_position` lines its clock up
  with the EE's virtual time. `Mixer::queue_pcm(slot, channels, rate,
  samples, frames)` appends interleaved 16-bit PCM of one or two channels at
  `rate` Hz to a stream slot (the movie player's is `kMovieSlot`; four slots
  from it are free) and `close_pcm(slot)` ends it. Headless runs drive the
  mixer from the virtual clock (`Mixer::advance_to`), so
  `run --audio-capture <file.wav>` is reproducible.
- **Where the boot stops:** the audio copy still stops at the first movie
  (virtual 8.41 s, `IPU_CTRL` at 0x004ffdb8) with nothing played, so the
  captures come from the self-test, which drives the kit and PS2RNA with the
  game's own bank, sequence and ADX files.
- **Formats found** (details and offsets in `audio_rules.md`): the sound
  kit's HD, BD and SQ files are chunked ("SCEI" chunks stored byte-reversed,
  so `IECSsreV` is Vers). Sound-effect tones are 50-byte records, 128 in a
  set, ADSR words at +18 and +20; a sequence event `90 hi lo velocity`
  triggers tone hi * 128 + lo and `A0` releases it; delta times are in
  1/1000 s. All 372 sequences of the three SE banks parse to their ends.
  The MIDI bank has one program of 29 splits.
- **Movie work set aside** (the movie player was written and checked in this
  copy, then left out of the build when the movie binding moved to the main
  tree): `src/media/movie.{h,cpp}`, `src/media/png.{h,cpp}`,
  `src/system/sofdec.{h,cpp}`, `src/media/sofdec_hooks.txt` (the edits to
  shared files and what was learned) and
  `src/media/run_selftest_sofdec.fragment.txt` (its self-test cases). Facts
  the other binding needs: the game plays `VOL:P3CTOP2.SFD` first (found by
  file name in DATA.CVM's `SFD/`); mwPlyGetCurFrm's frame object holds the
  picture's address, width and height in pixels at +0, +0xc and +0x10 and
  its size in 16 x 16 macroblocks at +0x14 and +0x18 (the game's upload
  function multiplies them by 16, and pixel sizes there overran the heap);
  FFmpeg's mpegps demuxer leaves the SFD video stream without a codec id, so
  the video needs `av_parser_init(AV_CODEC_ID_MPEG2VIDEO)` and the mpeg2video
  decoder (which also decodes MPEG-1).
- **Checks** (all pass in the audio copy):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | 252 | 0 |
  | `run --selftest fault` | 6 | 0 |
  | `run --selftest threads` | 24 | 0 |
  | `run --selftest services` | 71 | 0 |
  | `run --selftest graphics` | 49 | 0 |
  | `run --selftest audio` (new: PS-ADPCM blocks, ADSR shapes, the resampler, the mixer's gain, pan and command timing, `queue_pcm`, sequence timing, voices and pitch, the game's three SE banks and MIDI bank, real ADX through PS2RNA, the kit's wrappers with COMSE) | 52 | 0 |
  | `cpu --model` | 4,745,494 | 0 |
  | `cpu --mmi` | 17,900 | 0 |

- **UNVERIFIED rules added** (`audio_rules.md`): A-RESAMPLE (against the
  console's filter), A-PAN, A-RNA-VOLUME (the unit), A-ADSR (for the PS2's
  chip), A-INTERP (a cubic instead of the chip's Gaussian table), A-VOICES,
  A-VOLUME, A-REVERB, F-SETB (the unused fields; the pitch fields by their
  values), F-PROG-SMPL-SSET, F-SE-EVENTS (`B0` and `C0`), F-MIDI, A-KIT-START
  (the meaning of the set and sequence numbers), A-KIT-STOP (the query
  selectors), A-KIT-MISSING, A-KIT-END.

## Findings from step 5 (window, input, settings) (2026-12-07)

- **What is built** (`src/play.cpp`, `src/ui/`, `src/system/pacer.*`, `memcard.*`, `console_clock.*`, `audio_source.*`, `live_pad.h`): `p3fes.exe` shares `p3fes_core` and the generated guest library with `p3fes-tool` (which still links no SDL3). The main thread owns the SDL3 window and its events; the EE thread runs the guest (`system::run_program`, no watchdog); the render thread draws the lists and, as the renderer's `FrameSink` (`render/renderer.h`, the presenter in `ui/presenter.cpp`), composes the window: the renderer's presentation pass into a 4:3 texture, a pillarbox pass into a DXGI flip-model swap chain (3 buffers, tearing when VSync is off), Dear ImGui over it, then Present. The renderer's own change is small: a sink with four calls (before and after each list, idle every 8 ms, closed), `d3d_device`, `d3d_context`, `presented_size`, `draw_presented`, `capture_presented`, `recent_stats`, and the presentation pass split so its drawing half can target a caller's view. The swap chain, the window and the overlay are in new files. After the game stops and its services are torn down the presenter keeps its own copy of the last image and the main thread composes from it, so a stop is shown in the window with the last frame behind it.
- **Frame pacing** (`knowledge/kernel_semantics.md` K-PACE, K-PAUSE): measured by `p3fes --smoke-test`: 59.940 blanks per host second over 4 s (228 blanks) and over 11 s (504 blanks, the run that reaches the movie stop), 0 hitches, the latest blank never late (the boot to the first movie costs the host about 0.16 ms of guest time per blank, so there is slack). Opening the overlay parks the EE thread at the next blank (checked: `ee_thread_parked_while_open: true`, 2.0 s of pause, and 60 blanks in the second after closing it) and pauses the audio stream.
- **Input** (`ui/input_map.*` is pure and checked by `run --selftest input`; `ui/input_device.*` is the SDL side): the keyboard and the first gamepad become port 1's frame (16 buttons, both sticks with a radial dead zone and the round host gate stretched onto a DualShock 2's square one so that a full diagonal reaches 0x00 and 0xFF on both axes (the game runs only at a stick length of 125 of 128, `iop_services.md` S-PAD-STICK), keys that move a stick all the way, triggers as L2 and R2 past half travel) stored in one atomic word that `scePadRead` answers from (`iop_services.md` S-PAD-LIVE). Pressure values are computed (0xFF when pressed) but the game never enters pressure mode, so none is read. Rumble follows `scePadSetActDirect` through the alignment bytes to SDL's two motors with a strength setting (S-PAD-RUMBLE-LIVE, UNVERIFIED). Bindings are remappable for both devices with PlayStation labels or positions; a key or button taken from another control unbinds it there.
- **Settings** (`ui/settings.*`, `data/user/settings.json`, checked by `run --selftest play`): display (mode, monitor, scale 1, VSync, window size), system (time zone from the host or an offset, date format, 12 or 24 hours), enhancements (the Original switch), audio (volume, device), controls (labels, rumble, dead zone, the 24 bindings as SDL scancodes and gamepad button numbers). A missing file is the defaults; values are clamped; unknown keys are ignored; saving writes a temporary file and renames it. A changed setting is applied by the main loop and saved a second later.
- **System configuration**: the executable asks the console for neither the clock nor the date notation: it calls no `sceCdReadClock` (no `sceCdRead*` clock call at all, `iop_services.md` S-CDVD-API) and none of syscalls 110 and 111 (`GetOsdConfigParam2`). The settings are answered where the code asks: `GetOsdConfigParam`'s time zone word (K-OSD-LAYOUT, from the settings; language English and 4:3 stay fixed), the date and time notation into `Kernel::osd_config2` (nothing reads it), and the time on memory card entries (host local time in play, 2007-01-01 headless). Not wired to anything the game reads, so a player cannot see an effect of the date format yet.
- **Memory cards** (`knowledge/memory_cards.md`, checked by `run --selftest cards`): in play both slots are formatted cards in `data/user/memcards/slot1` and `slot2`; the overlay lists each save with its icon.sys title (Shift-JIS through code page 932), imports and exports .psu files and deletes saves. libmc2's free-space counting and the overlay's share `memcard::free_clusters`. Raw card images (.ps2) are not done. The .psu layout is recalled from the public tools' descriptions (no copy was available; nothing is downloaded) and is UNVERIFIED against a real file; the round trip and the refusals are checked.
- **Audio device** (`ui/audio_device.*`, `system/audio_source.*`): an SDL3 stream at 48 kHz, stereo, float, pulled from `system::pull_audio`; the mixer connects with `system::set_audio_source(fn, user)` and disconnects with a null function before it is destroyed (the call returns when no pull of the old source is still running). Until then it plays silence. Volume and device are settings; the stream pauses with the overlay. Checked for torn buffers while the source is replaced from another thread (`run --selftest play`).
- **Installer** (`ui/installer.*`): `p3fes --install`, shown when the files are missing and by `Install.cmd` after its first build. It copies the image while hashing it (the original is never written; an image already in the game folder is only read), explains a file that is not a disc image, a different game or region (from the boot file: SLES is the European release, SLPM and SLPS Japanese, SLUS another American game), a wrong size, a hash that differs and a full disk, and runs `selftest`, `extract`, `census` and `recompile --stage all` as child processes with their last line as status. Tested against a 6 MiB dummy file with `--target` into a scratch folder: `--copy-only` copied it and showed the SHA-256; the checked run refused it with "not a usable PS2 disc image" and copied nothing. The wrong-region and wrong-game messages are written but not exercised (no such disc image is at hand).
- **Captures** (`ui/capture.*`): F9 copies the next list on the render thread (its commands, states and vertices go to `draw_list.json` and `vertices.bin`, with `frame.png`, written by a thread of its own), F10 records five seconds of per-present EE, render and GPU time (the GPU time of the list three back, which is when the queries resolve), lateness and hitches into a fixed buffer, written as `performance_<time>.json` with the median and 99th percentile. Until a key is pressed the cost is two relaxed atomic loads a frame. Measured on the black boot frames: EE 0.16 ms, render 0.10 ms, GPU 0.08 ms (medians), 160 frames in 5 s.
- **Checks** (all pass in this copy; `cards`, `input` and `play` are new):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | 252 | 0 |
  | `run --selftest fault`, `threads`, `services`, `graphics`, `render` | as before | 0 |
  | `run --selftest cards` (the folder model, icon.sys, .psu export and import byte-identical, refusals, the clock helpers) | 26 | 0 |
  | `run --selftest input` (the tables, mapping, remapping, packing, rumble, names) | 21 | 0 |
  | `run --selftest play` (the pacer on a clock of its own, pause and shutdown, the audio pull interface, settings) | 20 | 0 |
  | `cpu --model` | 4,745,494 | 0 |
  | `cpu --mmi` | 17,900 | 0 |

  `recompile --stage all` twice writes nothing the second time (123 files unchanged), and `run --headless --frames 1` twice gives the same report apart from `host_seconds` and the GPU time (`gpu_ms`, a host timing); it also matches the report from before this step. `p3fes --smoke-test` exits 0 with the pacing above; with 11 seconds it reaches the movie stop (`hardware_reached`, `IPU_CTRL` at 0x004ffdb8) and shows it in the window instead of crashing (exit code 1).
- **Open for the owner:** the controller shortcut and F-keys are chosen here (F1, F9, F10 are DESIGN.txt's; F11 and Alt+Enter and the Guide button or Back + Start + L1 + R1 are mine). VSync never holds the render thread (2026-12-09): the swap chain's frame latency waitable object is polled before each composition, and a frame the display is not ready for is skipped (`frames_skipped` in the smoke report) and the newest image composed at the next list or idle tick. Before, a display slower than the game's frames would have held the render thread in Present and, through the submit queue, the game. `P3FES_SYNC_INTERVAL=2..4` presents every second to fourth refresh to stand in for a slower display (on the 144 Hz reference display, 4 gives 36 Hz: 59.94 blanks a second, 415 frames composed in 20 s, 1 skipped). The real-hardware date format, 12-hour clock and daylight saving have no consumer in the executable (above).

## Findings from step 5 (text and the opening events) (2026-12-07)

- **The dialogue text is legible** (`data/local/screenshots/step5_text/`). Cause and fix (`render_rules.md` R-REINTERPRET-T4 and -T8): the font code 0x003b3f90 locks each 32 x 32 glyph raster with mode 9 (write plus rwRASTERLOCKRAW) and writes the 4-bit pixels through a 128-halfword table at 0x006a28f0 that is exactly the GS's PSMT4 layout seen through a half-size (16 x 16) PSMCT16 upload, the way RenderWare's PS2 driver uploads every 4-bit raster (0x004efa00: extension flags at +0x36, bit 2 with a PSMT4 TEX0; the prebuilt packet chain of a file raster says the same, DPSM 2 and TRXREG w/2 x h/2; PSMT8 is the same with PSMCT32). `render/gs_layout.h` is the pure conversion, applied once at the unlock (raw locks only: a plain write lock gives linear pixels that the driver converts itself afterwards, which is why every other texture was always right) and at the residency upload. The table matches the layout for all 1,024 texels (`run --selftest render`). The PSMT8 layout is recalled from ps2tek and only checked as a one-to-one mapping: UNVERIFIED, and no raw 8-bit lock has happened yet.
- **Palette alpha is verbatim** (`graphics_bindings.md` G-RW-PALETTE): the driver copies the entries (0x004f0c70) and the game's palettes already hold the GS's 0 to 0x80 alpha; step 5's halving dimmed every blended indexed texture (the campaign select now shows its silhouette and the blue swirl, the dialogue window is solid). Only 0xFF is still read as 0x80 (UNVERIFIED).
- **"Press Any Button" is not stuck.** In scripted runs (opening skipped at frame 400) cross, circle, start and square leave it at the same frame whatever the press length (1 or 3 frames); a press before about frame 620 lands during the logos and restarts them. The game's pad reader (0x00103110) reads the 4-byte digital frame (or 8 bytes in modes 0x73 and 0x79) and the buttons from bytes 2 and 3, active low: nothing the binding gives differs. The pad binding is unchanged. (The name entry ignores start until a first-name letter exists: its "End" is enabled then.)
- **How far `data/local/step5_text_input.txt` gets** (headless, 30 s of host time for 29,600 presents): NEW GAME of The Journey, the new-features text, Load Data (circle), "Continue the game without transferring any data?", the butterfly and city movies, the contract's name entry (eight letters in the last name move on to the first name; start is End), the "Proceed?" Yes/No, a movie, then the dorm scene with the calendar (date, "Late Night", moon) and Yukari's dialogue and choices. It stops at present 29,611 with `unknown_indirect_target` 0x0032b990 from 0x00332350 (the 3D work's record-table analysis rule). With `--stop-on-opaque` the first stop is 0x004ec2b0 (the 3D pipelines', not bound here); no Atlus 2D builder was named: every 2D screen in the run is Im2D plus the bound upload. The 3D areas are blank grey where the field would be.
- **K-HEAP** (from the 3D work): EndOfHeap answers the program's heap end, not the calling thread's (`Kernel::heap_end_global`), so a worker thread's malloc grows the heap.
- **UNVERIFIED rules added:** R-REINTERPRET-T8 (the PSMT8 column layout), G-RW-PALETTE (0xFF alpha read as 0x80, entries otherwise verbatim).
- **The Answer** (`data/local/step5_answer_input.txt`): the campaign select's second entry opens a title menu whose NEW GAME is drawn dimmed (the real game wants a cleared Journey save) but still starts; the script (down at the select, down and cross at the menu, then cross every 90 frames) plays the intro movies, Junpei's and Aigis's dialogue and the calendar (3/31 W, Evening) and stops at present 27,933 with `unknown_indirect_target` 0x004a4060 from 0x0049f69c (the PS2All setup callback, the 3D work's). `--stop-on-opaque` names only 0x004ec2b0 (3D). No 2D builder is unbound.
- **Audio on the Journey script** (`run --audio-capture`, 34,988 presents, 587.6 s of virtual time): the first sound starts at 8.66 s (the opening movie's audio; RMS 0.060 in its first second, 0.089 in the next), RMS over the sounding part 0.137, whole run 0.125, peak 0.985, 217 stream underruns (the decode keeps pace only on the virtual clock). The sound kit plays in the dorm scene: between present 26,500 (445.7 s) and 34,900 (586.1 s) the report's `sequences_started` goes 24 to 160 and `voice_triggers` 89 to 243; `tones_missing` and `events_unknown` stay 0.

## Findings from step 5 (RenderWare 3D) (2026-12-07)

- **What renders:** the game's 3D, from the PS2All pipeline's bridge callback. In the scripted run (title, The Journey, New Game, the opening text, the name entry, the contract movie, 28,000 presents in) the dormitory renders in 3D: the second-floor hallway at 4/7 Late Night (doors, sconces, stained-glass windows, carpet), the first-floor main lobby at 4/7 Early Morning (stairs, pillars, plants, curtains, the protagonist and another student, with the 2D text on top) and the lobby from the bulletin board's camera. Screenshots: `data/local/screenshots/step5_3d/`. Not drawn: geometry that has only its PS2 clusters (native), skinned characters' deformation, PS2AllMat, Im3D and the particle tank (none of them is called in what the run reaches), lights (see below).
- **How the 3D reaches the screen** (`graphics_bindings.md` G-PS2ALL-BRIDGE, `vu1_programs.md` V-PS2ALL-TRANSFORM, `render_rules.md` R-MESH): every pipeline that draws in the run ends in the stock bridge 0x004a0e00 (`renderware.tsv` has the node definitions, the callback set and the pipe data's layout). `rw_probe_4a0e00` records each mesh as a `DrawMesh` command from the RpGeometry's standard arrays (decoded once and cached by a hash of their sources: 806 decodes for 937,515 draws), and `src/render/shaders/vu1_ps2all.hlsl` (FXC at build time) transforms them with the atomic's frame, the camera's view matrix, its projection constants and the GS depth `zScale / z + zShift`. D3D11 clips against the camera plane. The pixel shader is the step 4 one, unchanged. No VIF code or packet is read; the bridge's own packet is still built and ignored.
- **Four stops on the way, three of them gaps in the analysis** (the code the static analysis could not reach): (1) the script command table at 0x007b92b0 ({function, argument count} records, 8 bytes) hid 0x001c2160 and 300 more functions; (2) 0x00100230, a function after a non-returning syscall stub, named only by an address built in code; (3) record tables of two to eight words ({function, function, size, size} at 0x0069c520 and the pipelines' {0x131, kind, function, 0 ...} records, one at a time: 0x004a2560); (4) 0x001c8620, a function of 1,500 instructions whose first return is further than the 4,096-instruction limit of `plausible_function_start` (now 32,768). The census moves from 12,154 to 12,883 functions (729 new, none removed or moved; the ones checked start with `addiu sp` in 79% of the cases and are short leaf callbacks in the rest). A rule that filled every gap in the code was tried and dropped (24,927 functions, 90% of them dead basic blocks).
- **One bug in the kernel** (`kernel_semantics.md` K-HEAP): `EndOfHeap` answered per thread. The loader's worker thread (entry 0x0010c7d0) grows the C heap through `sbrk`, which asks it, got 0 and failed: the first RenderWare clump of the field F007_002 got a null geometry, the game printed `malloc ERROR` and dereferenced it (a memory fault at 0x0048ee80, 28,074 presents in). Found with the game's own messages (its printf was traced), the RenderWare stream reads (RpGeometryCreate at 0x00493710) and the allocation counter. The heap end is now the kernel's.
- **UNVERIFIED rules added:** V-PS2ALL-TRANSFORM (the projection and the y sign: the game's view matrix already flips y, found from a picture that came out upside down; the depth formula; source alpha over; MODULATE; no fog), K-HEAP, the PS2All callback names by their order in the set (`renderware.tsv`), the rule that unlit meshes are white and prelit meshes use their prelit colours: no RpLight exists in the lobby (a scan of memory for RpLight objects found none), so whatever lights the real game applies are Atlus's own in its microcode and are not modelled; the lobby may be darker than the console's.
- **Skin and custom bridges** (`vu1_programs.md`): the five skin stubs (0x00472130 to 0x00472230) upload a bone palette with 0x0046b8e0 and then call the stock bridge, so skinned characters are drawn in their bind pose (bones not applied); six Atlus bridges (0x00472970, 0x00472270, 0x0046e170, 0x0046c5b0, 0x0046cd90, 0x0046d6f0) are bound like the stock one as an EXPERIMENT (UNVERIFIED: they add curtains, windows and walls to the lobby). Some lobby views (presents 41,500 and 51,000, from the reception desk) have a black area on the left with a slanted edge: it persists for thousands of presents, so it is not a transition; with every mesh drawn red nothing covers it, so a draw path that is not bound yet (or an object the bridges skip) is missing there (UNVERIFIED which). Two similar black halves at 35,500 are the 2D scene wipe. A mesh's clip planes are the camera's near and far planes (depth clip on for a `DrawMesh`).
- **Pending:** reading the VU1 microprograms (the 118 are individually unidentified; `vu --model` and `vu --check` do not exist yet), native (VIF-only) geometry in its unpack formats, skinning, material effects, PS2AllMat, Im3D, the particle tank, lighting, back-face culling, renderer-side immutable mesh buffers (the draw list still carries the vertices each frame, from the cache).
- **Diagnostics left in, all off unless their environment variable is set:** `P3FES_PIPE_DUMP` and `P3FES_PIPE_DEEP` (the bridge's pipe data), `P3FES_PS2ALL_DEBUG` (meshes drawn as red), `P3FES_DUMP_ON_STOP`, `P3FES_HEAP_TRACE`, `P3FES_TRACE_THREADS`, `P3FES_TRACE_CD`, `P3FES_DISC_LATENCY_US`, `P3FES_TTY` (see `kernel_semantics.md` K-TRACE). The probes on the other pipeline callbacks were removed.

## Findings from step 5 (references, portraits, projection) (2026-12-07)

- **References** (`references.json`): the first catalogued video is a capture of the game on a real PlayStation 2 (EWA Gamesroom, "recorded on original hardware via ELGATO game capture HD", 720p, the 4:3 picture stretched to 16:9). Six frames from 4/7 are saved in `screenshots/references/` with the input script and present that reach the same scene. Two corrections to the section above follow from them: the 4/7 Early Morning "lobby" is the school's main lobby (Gekkoukan), not the dormitory's, and the grey right half behind the dialogue at present 35,500 is not a scene wipe but the speaker's portrait.
- **The portraits** (`graphics_bindings.md` G-RW-ADOPT): the Atlus sprite code fills RwRasters in itself (only the first of its array comes from RwRasterCreate), so the 512 x 512 portrait rasters had no texture handle and drew as a flat grey quad. The bindings now take such a raster from its own header. Yukari's portrait at 35,500 matches the reference (13:03). 20 rasters are adopted by 4/7.
- **The projection** (`vu1_programs.md` V-PS2ALL-TRANSFORM): RenderWare's camera view matrix already maps the view window to 0 to 1, and the first rule applied the view window again. That magnified the 3D about 2.4 x 3.2 times around the view's top left corner, which explains the empty black left part of the lobby views: what lay there was outside the real view and culled. A check of every mesh one frame submits found 116 of 209 projected wholly off the right edge before the change and 6 of 77 (small, at the edges) after. The framing now matches the references: the tour's end at the shoe lockers, the bulletin board, the lobby, the dormitory hallway's carpet. The shadow camera's parallel projection is drawn without a divide.
- **The draw-list mesh count** is 32 bits (`Command::d`): an expanded strip of more than 65,535 vertices was cut at 16 bits.
- **The darkness is lighting.** The school's meshes are prelit (average 92 of 255 in the lobby's largest) and flagged for lights (`rpGEOMETRYLIGHT` with normals), with a material colour of 0.71; the console adds the lights on top. Floors and pedestals that are near white in the references are dark grey here. Lighting is the next 3D step. Skinned characters still stand in their bind pose.
- **Open:** in the first-floor hallway (`lobby_walk_in21.txt`, 45,600) the right third of the view is the clear colour; the game submits nothing there (the reference shows a wall from a camera further left). The second PS2All callback set's bridge 0x004a2790 is observed and draws a small fixed mesh not drawn yet.
- **Diagnostics added** (off unless set): `P3FES_DUMP_DRAWS_AT=<present>` now lists clears and meshes with the draws; the run report's `unknown_texture_rasters` and `adopted_rasters`.
- **Lighting** (`vu1_programs.md` V-PS2ALL-LIGHTING): the lights are standard RenderWare lights in the current world (the 3D section above was wrong that none exist: they are reached through the world at 0x00960074, not found by a memory scan). The shader now adds the ambient and directional lights to the prelit colour for lit geometry; 575,736 of 591,514 meshes in the Journey run are lit. The school hallway's brightness matches the reference.
- **Palettes in the GS's order** (`graphics_bindings.md` G-RW-PAL-CSM1): the map and character textures' 256-entry palettes are CSM1-ordered like their pixels; they were uploaded as linear, which speckled every such texture.
- **The colour unit** (V-PS2ALL-LIGHTING): the bridge scales the material colour by 128 / 255 / 255 for a textured draw and by 1 / 255 for an untextured one, so 1.0 is the GS's 128 or 255; untextured meshes (the school's plain walls) had been drawn at half brightness. Against the references, after the capture's own 1.27 brightening (measured on the 2D banner), the lit hallway is within about 20%.
- **Still flat:** the school lobby's floor, which the reference shows as reflective marble (translucent floor meshes are drawn; the reflection pass is not identified).
## Findings from step 5 (the owner's six reports) (2026-12-07)

The owner played `p3fes.exe` and reported six problems (their pictures are in
`data/local/references/user-2026-12-07/`). Each is fixed at a software interface;
nothing new reads a packet, a VIF code or a microprogram.

- **The game ran twice as fast (30 frames a second is the console's).** The EE
  kernel ends an interrupt handler chain when a handler returns a negative value,
  and the game depends on it: its VBLANK gate 0x0019d320, queued first at boot,
  returns -1 on even fields, so RenderWare's flip handler 0x004d47f0 and 0x00197fe0
  after it run at every second VBLANK. The native kernel ignored the return value,
  so the game flipped and ran its main loop at every blank (37,000 presents in
  37,231 blanks). Now a new frame comes every second blank: 300 presents in exactly
  600 blanks on the title, 600 in 1,202 in the room, 29.97 a second; the pacer was
  right all along (59.94 blanks a host second, 0 hitches in `p3fes --smoke-test`).
  `kernel_semantics.md` K-INTC-CHAIN, K-FRAME-RATE; `run --selftest threads` has a
  gate case; the report counts `handler_chains_stopped`. The input scripts are
  keyed to presents and still work: the game advances one frame per present as
  before, but movies and loads now take half as many presents (the 4/7 room is at
  present 28,800 of `journey_to_lobby.txt`, the walk-to-school movie from about
  29,500, the school lobby still at 36,500).
- **The stop `unknown_indirect_target` at 0x002a3a54.** The call goes through the
  engine's state table at 0x006939f0: 40 records of 20 bytes {enter, leave, flag,
  flag, name string}, indexed by the state number (0x002a38f0; a second table at
  0x00699280, blocks of 40 records with no name, is used through 0x002f8840). The
  record rule of the analysis (step 5, RenderWare 3D) allowed only small numbers
  beside the pointers, so the name pointers hid 27 enter and leave functions
  (0x002b3690 and others). A record's other words may now also be the address of
  something in the image outside the code range, and every record table is judged
  before pointers are taken from it (a record whose optional function is zero made
  the run look too short). The census moves from 12,883 to 13,016 functions (135
  new, 106 of them starting with `addiu sp`, the rest short leaves; two one-word
  padding entries that a data word named are gone), 1,162,354 instructions, 552
  jump tables. All 27 targets are translated; the owner's path to the stop is not
  known, so it was not replayed headless.
- **The movie before school did not play.** DATA.CVM has two P3CT003.SFD: `SFD/`
  (640 x 368, the movie) and `SOUND/` (512 x 448, silent). The player opened the
  file by name alone and got the second, whose pictures did not fit the 640 x 368
  player, and said so at every frame. The game's movie start wrapper 0x001023f0 is
  now observed for the full path (`movies.md` M-PATH); a misfit is judged by bytes
  and said once per movie (M-FIT). The movie plays all 1,180 frames.
- **The room had no textures and no fog.** Its walls and floor are
  `rpGEOMETRYTEXTURED2` geometry (two coordinate sets) without
  `rpGEOMETRYTEXTURED`, which the bridge recording required (`vu1_programs.md`
  V-PS2ALL-UV); the school lobby's floor and carpets were the same. Fog is now
  RenderWare's linear fog from the constants the driver's camera update 0x004eec20
  gives the program (V-PS2ALL-FOG, in the shader and its model). The room matches
  the owner's reference; the second coordinate set (a light map?) is still not
  drawn.
- **The title screen.** Every RenderWare 2D draw was drawn as source alpha over:
  the blend pairs were recalled, and blending followed VERTEXALPHAENABLE only. The
  driver's setter keeps images of PRIM, ALPHA_1 and TEST_1 (`graphics_bindings.md`
  G-RW-BLEND): its 6 x 6 blend table at 0x0077ef80, blending also for textures with
  alpha, and the alpha test from ALPHATESTFUNCTION. The draws now read those images.
  The logo shows, the black ellipse and the box behind "PRESS ANY BUTTON" are gone.
- **Characters stood in the T-pose.** The bridge recording now skins on the CPU
  with RpSkin's indices and weights and the matrix cache RenderWare's skin set-up
  0x0046b510 fills (observed), so the 3D transform is unchanged
  (V-PS2ALL-SKIN). 672,490 meshes are skinned in the Journey run.
- **Checks** (all pass):

  | Check | Cases | Mismatches |
  |---|---|---|
  | `selftest` | as before | 0 |
  | `run --selftest threads` | 25 (new: a handler chain ended by -1) | 0 |
  | `run --selftest services`, `audio`, `cards`, `input`, `play`, `fault` | 71, 52, 26, 21, 20, 6 | 0 |
  | `run --selftest graphics` | 86 (the 2D draw case now checks the driver's register images) | 0 |
  | `run --selftest render` | 77 (new: four fog cases, three skin cases) | 0 |
  | `cpu --unicorn` | 39,110 | 0 |
  | `cpu --unicorn-functions --sample 2000` | 7,956 | 0 (5 explained) |
  | `cpu --model` | 9,514,788 | 0 |

  `recompile --stage all` twice writes nothing the second time (141 files
  unchanged), `extract` and `census` leave `knowledge/` unchanged, two runs to
  the room with screenshots and `--audio-capture` give identical files, the
  Journey script still reaches the school lobby, and `p3fes --smoke-test 12` holds
  59.94 blanks a host second with no hitch.
- **UNVERIFIED rules added:** K-INTC-CHAIN (whether a positive value also stops),
  M-FIT (what CRI's player does with an oversized stream), V-PS2ALL-FOG (the
  clamp and the distance used), V-PS2ALL-SKIN (vertices with no weight).
- **Open:** the second texture coordinate set of the rooms (light maps or a
  detail pass), skinning in the vertex shader (DESIGN.txt section 4) instead of the
  CPU, and the PS2All meshes' own blend (still source alpha over).

## Findings from step 5 (the three open issues) (2026-12-07)

- **The second texture coordinate set is MatFX's.** The six "Atlus bridges" of
  the table at 0x006b4ee4 are RenderWare MatFX's PS2 bridges, one per effect type
  (0 none, 1 bump, 2 environment, 3 bump and environment, 4 dual, 5 UV transform, 6
  dual with UV transform), picked by the material's MatFX data; each effect slot
  caches its pass's ALPHA, FOGCOL and TEST. The dual pass draws the second texture
  with the second coordinate set in the GS's second context: the dormitory room's
  light maps (`f007_002_k1` to `k3`) and shadow maps, the school lobby's floor
  emblem and the light on the entrance's floor and lockers, all visible in the
  reference frames. Meshes without an effect never read the second set (their
  program loads the coordinates as `.xy`). The binding records the dual pass as a
  second DrawMesh and applies the UV transforms (`vu1_programs.md`
  V-PS2ALL-MATFX, V-PS2ALL-UV); 82,649 dual passes in the Journey run. The
  environment map (the school's `env01`, additive) and the bump maps are PENDING.
- **The PS2All meshes' blend** is the bridges' own: ABE when the material colour's
  alpha is not 255 or the texture has alpha (two rules, by bridge), the alpha test
  with it, ALPHA_1 from the render state, CLAMP and TEX1 from the RwTexture's own
  address modes and filter (`vu1_programs.md` V-PS2ALL-BLEND).
- **Skinning runs in the vertex shader** (`VSMeshSkin`): the bones and weights of
  each vertex go in a second vertex stream and the matrices RenderWare's skin
  set-up leaves in its cache in a constant buffer, uploaded once per set-up
  (V-PS2ALL-SKIN). The CPU skinning of the first fix is gone; `run --selftest
  render` checks that the GPU's skinned triangle covers exactly the model's pixels.
- **Diagnostics added** (off unless set): `P3FES_EXT_DEBUG` dumps each material's
  MatFX data once; the report's `ps2all_bridge_index` counts meshes by effect and
  by whether the geometry has two coordinate sets, and `ps2all_dual_passes`,
  `ps2all_uv_transformed`, `ps2all_blended`, `ps2all_opaque`, `ps2all_bone_sets`
  and the renderer's `skinned_draws` and `bone_uploads` count the new work.
- **Checks** (all pass): `selftest`; `run --selftest` threads 25, services 71,
  audio 52, cards 26, input 21, play 20, graphics 86, fault 6, render 80 (new: the
  skinned vertex shader against the model); `cpu --unicorn`, `cpu --unicorn-functions
  --sample 2000` and `cpu --model` with 0 mismatches; `recompile --stage all` writes
  nothing new; `extract` and `census` leave `knowledge/` unchanged; two runs to the
  school lobby with screenshots and `--audio-capture` give identical files; the
  Journey script still reaches the lobby; `p3fes --smoke-test 30` holds 59.94 blanks
  a host second with no hitch.

## Findings from step 5 (environment maps) (2026-12-07)

- **MatFX's environment map is drawn** (`vu1_programs.md` V-PS2ALL-ENVMAP): the
  second pass of effect 2, with texture coordinates from the normal through the
  environment matrix (the atomic's LTM times the inverse of the camera's, or of the
  effect's own frame) as the program group at 0x006d16d0 computes them, s = (1 -
  n'.x) / 2 and t = (1 - n'.y) / 2, and the first pass's colour times the effect's
  coefficient, blended additively as the effect's cached ALPHA says. The C++ model
  and four `run --selftest render` cases check it.
- **Where it shows:** the dormitory's env materials are off screen on the Journey's
  path to the school (drawn every frame from presents 25,956 to 26,274 and 28,346
  to 29,510, but outside the view); in The Answer the dormitory window's glass has
  one from present 5,156 to 13,263, which now gets a faint additive sheen. No
  reference frame of that scene is catalogued, so it is not compared.
- **Not drawn:** MatFX's bump maps (effects 1 and 3); none is met in the runs.
- **Checks** (all pass): `selftest`; `run --selftest` threads 25, services 71, audio 52, cards 26, input 21, play 20, graphics 86, fault 6, render 84 (new: four environment map cases); `cpu --unicorn`, `cpu --unicorn-functions --sample 2000` and `cpu --model` with 0 mismatches; `recompile --stage all` writes nothing new; `extract` and `census` leave `knowledge/` unchanged; two runs to the school lobby give identical screenshots and audio (and the same files as before this change: the Journey's env meshes are off screen); the Journey script reaches the lobby; `p3fes --smoke-test 30` holds 59.94 blanks a host second with no hitch.

## Findings from step 5 (bump maps and the field shadow) (2026-12-07)

- **No bump maps on the disc.** The census now reads every MatFX material chunk
  (0x120) in the files it reads whole (`renderware_material_effects.tsv`): 321
  environment map materials (92 files), 60 dual (21), 357 UV transform (195) and 463
  dual with UV transform (140), and no bump map (1) or bump and environment map (3).
  The bridges 0x0046c5b0 and 0x0046d6f0 are RenderWare's MatFX code, linked in
  whole; they stay undrawn (`vu1_programs.md` V-PS2ALL-MATFX).
- **No floor reflection.** The earlier note that the school lobby's floor is
  reflective marble came from a blurred 720p frame; the owner's sharper frame of
  the same scene shows plain tiles. What it does show is the protagonist's shadow
  on the carpet, which was missing.
- **The protagonist's shadow** (`vu1_programs.md` "the field shadow",
  `graphics_bindings.md` G-RW-IM3D, G-RW-CAMTEX, G-RW-DATE): the game renders the
  protagonist each frame with a parallel 128 x 128 shadow camera into a camera
  texture raster, masks it with three Im2D quads (the upper rows cleared, the legs
  given an alpha gradient through the destination alpha test) and lays it on the
  floor with one RenderWare Im3D draw whose coordinates it projects itself. Im3D's
  bridge 0x004a2790 (the "second callback set") was only observed and drew nothing;
  `im3d_record` now draws the engine stash's triangles. The raster was read through
  RasterCreate's handle instead of the target the camera draws into, and at the
  whole 640 x 448 target's size; and `rw_draw_state` dropped TEST_1's DATE and DATM,
  which the game sets with the driver's register setter 0x004d7f60. With all four
  fixed the legs' shadow lies at the protagonist's feet and fades upward, as in the
  reference; the other students have none there either.
- **Checks** (all pass): `selftest`; `run --selftest` threads 25, services 71, audio 52, cards 26, input 21, play 20, graphics 92 (new: six Im3D checks and the destination alpha test), fault 6, render 85 (new: a camera texture read at its own size); `cpu --unicorn`, `cpu --unicorn-functions --sample 2000` and `cpu --model` with 0 mismatches; `recompile --stage all` writes nothing new; `extract` and `census` leave `knowledge/` unchanged; two runs to the school lobby give identical screenshots and audio (the pictures differ from before by the shadow, the audio is the same file); the Journey script reaches the lobby with 4,635 Im3D draws and none skipped; `p3fes --smoke-test 30` holds 59.94 blanks a host second with no hitch.

## CPU correctness audit, 2026-12-07

The review covered all 19 files in `src/cpu`. The ISO comparison used five 128-byte reads from the indexed game executable and the corresponding extracted bytes. They matched. Its loadable image starts at guest address `0x00100000`, contains 9,096,320 bytes and has a second, empty LOAD entry. The generator translated 13,016 reachable functions.

| Files reviewed | Findings and repairs |
|---|---|
| `arena.cpp`, `arena.h`, `layout.h`, `context.h`, `guest.h` | Fixed a wraparound in accessible-range checks and cleanup of allocations split into differently protected regions. The loader now validates all LOAD ranges before writing and handles zero-filled segments. Guest reads whose results are discarded still fault. Partial stores write only their selected bytes. COP2 quadword transfers check alignment. Return checks use the 32-bit guest address. Corrected the shift-amount register and the secondary HI/LO results of packed halfword multiplies. |
| `ps2float.cpp`, `ps2float.h`, `fpfast.h`, `vu0.cpp`, `vu0.h` | Corrected finite exponent-255 results, adder alignment and underflow, operand-dependent multiplier rounding, division and square root, and accumulator overflow and exception flags. Register promotion and flag elision now preserve the overflow history that later instructions read. Fixed control-register reads and writes and the VU1 condition used by COP2 branches. [Arithmetic rules and hardware evidence](fp_semantics.md) · [VU control-register evidence](kernel_semantics.md) |
| `runtime.cpp`, `runtime.h`, `fault.cpp`, `fault.h`, `stop.cpp`, `stop.h` | Stop requests now survive guest thread switches and startup without a cross-thread pointer to a guest context. Fixed empty function-table lookups, incorrect fault attribution, mistaken host-exception reports, and details lost from frame-limit and unsupported-instruction reports. COP0 reads outside the implemented registers now report the attempted instruction. Ambiguous host instruction addresses have an unknown guest PC. |
| `selftest.cpp`, `selftest.h`, `unicorn_api.h` | Checked the existing test coverage and the declarations against the pinned Unicorn headers. Added regression cases to the existing suites for memory faults, ELF loading, integer lanes, floating-point results and flags. Corrected the diagnostic comparisons that had accepted the same errors as the implementation. |

Direct comparisons matched 901 floating-point results from public EE hardware fixtures, 36 independently published floating-point result and flag combinations on an SCPH-75001, and 2,445 packed-integer cases across 90 instruction forms. The packed cases check destination registers and HI/LO where the capture supplies them. [EE and multimedia hardware captures](https://github.com/unknownbrackets/ps2autotests/tree/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu) · [SCPH-75001 capture](https://github.com/PCSX2/pcsx2/pull/15228)

Both release configurations passed `selftest` (270 checks), the fault (9), thread (25) and service (71) suites, and the 1,700-present New Game script. One configuration stored guest registers in the context and computed every flag. The default promoted registers to locals and omitted unread flags.

| CPU comparison | Cases per configuration | Mismatches |
|---|---:|---:|
| Floating-point model and generated code | 4,496,681 | 0 |
| Packed-integer reference | 18,000 | 0 |
| R5900-specific instruction reference | 5,200 | 0 |
| Instruction cases against Unicorn | 35,619 | 0 |
| Branch cases against Unicorn | 3,402 | 0 |
| Whole functions against Unicorn | 9,234 across all 2,322 eligible leaf functions | 0 |

Unicorn covers the shared integer instruction set. Its whole-function report separately identifies 54 inputs that looped in the original and six effective-address cases where MIPS64 and the EE differ. The hardware captures cover specific inputs and console revisions. Exhaustive low-bit floating-point agreement, writes to undocumented FPU control aliases and mixed-unit VU reset sequencing remain unverified.

The optimized build reached the requested 36,500 presents in both campaign scripts. The Journey recorded 10,722 movie frames and 4,635 immediate-mode 3D draws. The Answer recorded 7,772 movie frames and 3,556,692 mesh draws. Both stopped at the frame limit. In a separate startup run, a 50 ms watchdog produced the expected time-limit report. These runs cover the campaign openings. Full playthroughs and direct measurements on a local PS2 were outside the verification.

## Audio and movie correctness audit, 2026-12-07

The audit covered all seven files in `src/audio` and both files in `src/media`.
It followed their callers through the Sony sound kit, PS2RNA, the movie player,
the live audio callback and the headless capture path.

- The mixer now keeps both stereo channels on the same source sample during
  starvation, resets resampling history at stream boundaries and orders commands
  by their scheduled sample. Sound transfers publish complete ADPCM blocks to
  the audio thread. A voice stops at the end of its VAG or when its bank is retired.
- The four shipped HD/SQ pairs account for 372 SE sequences and 17 Sony MIDI
  sequences. The MIDI sequences play 59 notes. COMSE set 0, sequence 10 plays
  two notes 23 times. The sequencer now implements that counted jump, pitch
  slides and the Sony MIDI running-status and delta rules. Bank and sequence
  replacement validates the new file before changing active state.
  [Bank, sequence and synthesizer evidence](audio_rules.md)
- All 42 Sofdec files decoded through the movie command, totalling 107,893
  pictures and 171,599,441 audio sample frames. Each movie matched its indexed
  dimensions and MPEG version. The 41 audio tracks matched their individual
  ADX header lengths exactly. The other movie is silent. Packet boundaries
  explain the former multi-track counts. The corrected table can be regenerated
  with `p3fes-tool census --movies`. [Movie rules and sources](movies.md)
- The release build, general self-test and all nine runtime self-test suites
  passed. Two headless Journey runs with the same input produced identical
  5,000-present WAV captures. An Answer run reached the same present count.
  These checks cover the software paths and disc data. Physical PS2 sound and
  picture parity, including voice stealing and the pitch-slide update interval,
  remain unverified.

## System correctness audit, 2026-12-07

Reviewed all 35 source and header files in `src/system`, including their callers
in the translated game, the renderer, the mixer and the card manager. The disc
checks used the NTSC-U 1.00 image and targeted ranges in its executable,
directory records and sound modules.

- The kernel now accounts for guest time at context switches, removes cancelled
  events, preserves floating-point control across fibers and reports faults from
  the interrupt handler that raised them. The SDK initializer at 0x0050efe0
  builds 64 alarm nodes. Its timer handler uses 64-bit repeat intervals and
  enforces a minimum of 14,745 bus clocks. [Kernel rules](kernel_semantics.md)
  [Windows x64 calling convention](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)
- The disc root has eight entries, including LIB31. Directory reads now
  preserve their on-disc order and sizes. Disc cancellation retires outstanding
  completions, SIF copies accept the accelerated RAM mirror, and repeated
  controller initialization clears the port table as the executable does at
  0x005112d0. [IOP service rules](iop_services.md)
- The raster create and destroy routines take their raster in a1 at 0x004db370
  and 0x004dd2f4. The renderer now releases the matching texture and palette,
  honors zero-valued blend and test registers and sees edits inside mesh and
  texture source arrays. Scratchpad copies wrap at every 16 KiB boundary.
  [Graphics binding evidence](graphics_bindings.md)
- Card imports credit the space they replace, validate names and archive data,
  and preserve the old save on a failed replacement. Creation and modification
  times survive export and import. A card change reaches the affected slot.
  [Memory-card model and archive references](memory_cards.md)
- SKHSYNTH deletes the bank header and sample body independently. Its command
  handler at module offsets 0x0c5c through 0x0d94 clears the selected parts.
  PS2RNA releases outstanding ring transfers when a stream closes. Movie
  playback follows the selected archive and advances on status-only polling.
  [Audio rules](audio_rules.md) [Movie rules](movies.md)

The release build passed 270 general checks and 412 runtime checks. Scripted
headless runs reached 36,500 presents in each campaign, with 10,722 movie
pictures delivered in The Journey and 7,772 in The Answer. Neither run
reported a movie picture that exceeded its player buffer. After checking the
texture-filter table against the disc, the final build repeated both openings
to 5,000 presents. Full-campaign and physical-console parity remain unverified.

## Renderer correctness audit

All eight source files under `src/render` were checked, including both HLSL shaders.

- The disc's glyph-address table at `0x006a28f0` matched all 64 words in the renderer fixture.
  It checks 1,024 texels. The raster upload paths at `0x004efd70` and `0x004f01d8` pass half
  the raster width and height to the image transfer builder. A narrow upload can no longer
  read a different row. The environment-map constants at `0x006b5150` also matched the mesh model.
- GPU readback checks cover fractional sprite edges, flat lighting, fixed-point filtering,
  palette views of a target, 16-bit depth sampled as colour, alpha tests and dither ordering.
  Camera clears preserve all 32 depth bits. Both the RTX 5060 Ti and WARP passed all 96 renderer checks, including a draw whose
  depth exceeded the 16-bit buffer maximum.
  [Pixel rules and references](render_rules.md)
- The Journey opening exposed 290 indexed mesh draws whose palette was unavailable at draw time.
  The native bridge now makes the material raster resident before recording its first draw.
  The same upload path serves the translated driver's residency call. Palette entries retain the
  alpha byte stored by the game, including values above 128.
- Readbacks, window idle callbacks and frame submission now serialize access to the D3D11 immediate
  context. Uploads have individual bounds, the texture cache checks contents on a hash match,
  and invalid reads and screenshot dimensions report failure.

The release build passed 270 general checks and 423 runtime checks. Scripted runs reached
36,500 presents in each campaign. The renderer recorded 4,958,858 draw calls in The Journey
and 6,736,546 in The Answer, with zero skipped draws or renderer errors in either run.
Full-campaign playthroughs and visual parity with a physical console remain unverified.

## Dormitory sun shafts on 4/7

In capture `frame_20261207_204256`, draw-list command 123 draws the 52 triangles of
the window shafts. Replaying the same dialogue with `journey_to_lobby.txt` identifies
the material texture as `f007_001glow01` and the RenderWare cull mode as 2. Drawing
each winding separately showed that the hard white bands came from the back faces
adding light over the front faces. The mesh rasterizer now honors the game's cull mode.

On the pillar between the windows, from (520, 115) to (525, 115) in the 640 × 480
picture, the red channel jumped by 64 levels in the capture. It rises by 3 levels
in the corrected replay at present 28,506 and by 4 in the supplied reference at
the corresponding positions. [Mesh rasterization rules](render_rules.md)

## School entrance lighting on 4/7

In capture `frame_20261207_210623`, draw-list command 96 draws the tiled floor.
Its VU1 program caps each vertex's accumulated light at 255 before multiplying
by the material colour. The native shader applied only a final output cap, so
the school's stronger blue light carried through to the floor and lockers.

At the same line of Yukari's dialogue (present 30,974 in `journey_to_lobby.txt`),
a 5 × 5 floor patch centered at (330, 309) averaged RGB (134, 151, 176) in the
capture, (119, 119, 117) after the correction and (118, 119, 118) in the supplied
reference. [Vertex lighting and instruction addresses](vu1_programs.md#v-ps2all-lighting-renderwares-lights-in-the-same-vertex-shader)

## Dark Hour shadows on 4/8

In capture `frame_20261207_221610`, draw 286 paints the effect's red mask into
the visible picture. The game disables RGB writes for that draw, then restores
them for draw 288, which uses the mask's alpha to darken a sample of the screen.
The untextured quads starting at draw 204 also shaded the edges too weakly.
The Im2D driver uses full vertex colour for those quads.

At Shuji's “He's still sleeping” line, a 7 × 7 patch of the upper-left bookshelf
centered at (10, 26) averaged RGB (31, 22, 26) in the capture, (0, 10, 16) in
the corrected replay and (1, 8, 14) in the supplied reference. The center floor
patch at (290, 325) stayed at (97, 103, 66). [Effect masking and Im2D colour](graphics_bindings.md)

## Tartarus battle tutorial

Capture `frame_20261208_131632` shows the characters, shadows and dialogue over
a bare arena. At Mitsuru's “Takeba has informed me” line in encounter `0x1d2`,
the game submits 32 floor and wall meshes across four world sectors. The native
renderer tried to read each sector as an atomic and skipped it. Mitsuru's
radio display uses a separate RenderWare path-fill callback that had no native
draw. The corrected encounter shows the checkerboard, the floor emblem, the
walls and Mitsuru's portrait with its green scan lines. [World sectors and 2D path fills](vu1_programs.md#battle-world-sectors-and-2d-path-fills)

On the 4/20 Tartarus 2F route, the encounter transition copies the field image
and blends enlarged copies over it. Reading the display buffer's alpha erased
the picture during those draws. Honouring the raster's RGB texture mode keeps
the strike, floor and HUD visible through the blur. [Texture state](graphics_bindings.md)

Capture `frame_20261209_154245` shows the All-Out Attack's expanding ring
without its central smoke or lettering. The particle tank bridge submitted
no native draw. In a replay of the third encounter the corrected bridge drew
the overlapping clouds, stars and animated THUMP and WHAM textures together
with the ring. [Battle particle tanks](vu1_programs.md#battle-particle-tanks)

## Classroom 2-F window reflections

In capture `frame_20261209_161356`, draw 143 paints the hall-side panes
and draw 145 adds the reflection. The reflection texture `f006_003env01`
has four authored mip levels. The renderer always sampled the 64 × 64 image,
so small camera turns swept its contrasting details across an entire pane.
The material requests trilinear filtering with a bias of −4. At the replayed
camera distance this selects the 8 × 8 level.

Replaying the 4/23 after-school camera turn, a 5 × 5 patch tracked on the
same pane peaked at a red-channel change of 28 between samples taken every
two presents from 9656 to 9674. With the authored mip levels, the largest
change was 10. The reflection still moves as the camera turns. [Raster storage and filtering](graphics_bindings.md)

## Performance and the benchmark (2026-12-08)

The measuring tools for DESIGN.txt section 7. The reference machine is the one the numbers below come from: Ryzen 5 5600X
(TSC 3.69 GHz), GeForce RTX 5060 Ti, Windows 11, a release build.

- **The capture** (`src/diagnostics/perf_capture.*`, `perf_recorder.*`, `perf_sampler.*`, `perf_zones.h`; schema `p3fes-perf`
  version 1): `run --headless --perf-capture <first>[:<count>]` records one sample per present of a window: the wall time
  since the previous present, the EE thread's own time split by zone (guest = translated code and the library helpers it calls,
  kernel, graphics = the bindings that build draw lists, mesh = RenderWare's PS2All bridges, audio, movie, disc, other, and the
  two waits: the render queue and the disc reader), the render thread's CPU time for the list, the GPU time, and the renderer's
  draws, state changes, texture uploads and vertices. The window starts at the present before `first` (its baseline) and the run
  ends at the last present. F10 in the game writes the same file through the same code (`ui/capture.cpp` fills `perf::Sample`
  and calls `perf::capture_json`), without wall time, zones or a profile: its wall is the pacer's. `p3fes --smoke-test 16
  --smoke-captures --smoke-captures-at 8` takes F10 once the game presents (it presents nothing before about second 6, so the
  default second 1 gives an empty capture).
- **Zones** are exclusive: one is current at any time and a scope (`perf::ZoneScope`) switches it with one time stamp read. The
  recompiler wraps every bound native's thunk in a scope of the zone `zone_for_native` names (by its name in `natives.h`), the
  kernel wraps kernel calls and safe points, and a handler runs in the guest zone. Off outside a capture window (a relaxed load).
  Measured on `station`: 4.827 ms with zones, 4.836 ms without (`--no-zones`): below the noise.
- **The profiler** (`--profile`, `--profile-hz`, default 1,000): a thread suspends the EE and render threads, reads the
  instruction pointer and walks up to seven return addresses with the unwind data (`RtlVirtualUnwind`, structured exception
  handling around it), buffer made beforehand. Addresses become a guest function (the generated function table's host
  pointers; `knowledge/functions.tsv` names where it has them), a native function (dbghelp against `build/release/*.pdb`: the
  build now has `/Z7` with line tables only and links with `/DEBUG /OPT:REF /OPT:NOICF`, which changes no code) or a module. The
  report lists self samples, the "nearest guest frame" (`guest_inclusive`: the native time charged to the translated function
  that called it) and, for each native, who called it (`from`). **A profiled run is slower**: each sample stands the thread
  still about 20 microseconds and costs much more than that in lost cache and scheduling: +17% wall at 1 kHz, +12% at 250 Hz, +1%
  at 50 Hz on `station`. Take timings from runs without it (bench does: its timed runs are unprofiled and one more run profiles).
  Code with no debug records (the D3D driver, system libraries) shows as its module or the nearest export; `_NLG_Return2` in
  VCRUNTIME140.dll is the C runtime's `memcpy`/`memset` (dbghelp names the export before it). `run --profile-lines <name>` also
  lists the samples inside the native functions whose symbol contains `<name>` (`run_fmac`) or inside one translated function
  (`f_0046b510`) by source line, from the PDB's line tables: inline helpers are charged to the line of the function they were
  inlined into (the generated code's lines are the guest instructions' statements).
- **The fingerprint** is what must stay identical when only speed changes: SHA-256 of the displayed image (RGBA8, 4:3 at the
  buffer's width) at three presents of the window (`first + count/4`, `first + count/2`, the last) and of the mixer's 16-bit
  output between the baseline present and the last one (`Mixer::set_hash_window`). The three presents are left out of the
  statistics (reading an image back stalls the pipeline). Checked: every scenario's four runs (three timed, one profiled, in
  separate processes) and a later `bench --baseline` run gave identical hashes. `bench` fails (exit 1) when runs of one scenario
  disagree, and `bench --baseline <file>` / `perf --baseline <file>` fail when a fingerprint differs from the baseline's. The
  hashes are of this GPU and driver: a different adapter may change the image hashes.
- **bench** (`bench [--scenario <name>] [--quick] [--repeat <n>] [--warp] [--no-profile] [--baseline <file>] [--out <file>]`):
  each run is a child process of `p3fes-tool run --headless --input <script> --perf-capture ...`, so every run starts from the
  same state and has its own memory peak. `knowledge/bench_scenarios.tsv` (hand-written) names the scenarios; their input
  scripts are local-only (`data/local/input/journey_to_lobby.txt`, not committed). The report is `data/local/reports/bench.json`
  with a timestamped copy in `data/local/bench/`; each run's capture is `data/local/reports/perf_bench_<scenario>_<n>.json`
  (`_profile` for the profiled one). Windows were found by running with `--screenshots` and looking at the pictures.
  - `title` (quick): presents 1100-1399, the main menu over its animated background. `station` (quick): 24100-24499, the
    dormitory entrance hall at night, the first real-time 3D scene after NEW GAME (the game does not open at Iwatodai station on
    this path: the arrival is a movie). `movie` (quick): 7000-7299, the opening cutscene P3CT001_01.SFD. `lobby`: 36500-37099, the
    school's main lobby (about 95 s of host time to reach). `tartarus` (quick, added 2026-12-09): 4230-4529, Tartarus's 1F
    Entrance at the Dark Hour on 4/20, loaded from a save (`run --card-seed`, the scenario's `card` column: a copy of the
    owner's saves in `data/local/cards/`; the script `tartarus_walk.txt` picks LOAD GAME, file 2), the party standing, then the
    protagonist walking while the camera turns: 7 s of host time to reach, 2.26 / 2.66 ms, 311 draws, GPU 1.55 ms (the
    heaviest GPU load of the five), limited by the EE thread (guest 76%).
  - Gaps: no battle and no Tartarus floor (the stairs to the gate defeated a scripted walk: the camera turns as the player
    moves; a save inside a block would reach one at once), no first-versus-repeated-run comparison, no movie-start or load-time
    scenario, F10 has no zones or profile.
- **Baseline** (`data/local/reports/bench_baseline.json`, three repeats of all four, 2026-12-08, build of that day; ms per present,
  median / 99th percentile):

  | scenario | wall | EE thread | render CPU | GPU span | presents/s | draws | peak private | spread of the wall median |
  | --- | --- | --- | --- | --- | --- | --- | --- | --- |
  | title | 1.234 / 1.272 | 1.230 / 1.267 | 0.191 / 0.219 | 0.708 / 0.850 | 810 | 111 | 548 MB | 0.13% |
  | station | 4.845 / 5.551 | 4.840 / 5.546 | 1.118 / 1.527 | 1.169 / 1.399 | 206 | 275 | 866 MB | 0.8% |
  | movie | 1.416 / 8.113 | 0.463 / 0.732 | 1.406 / 8.108 | 0.219 / 0.334 | 647 | 18 | 772 MB | 9.0% |
  | lobby | 8.845 / 10.244 | 8.840 / 10.238 | 1.915 / 2.292 | 1.451 / 1.611 | 112 | 305 | 1,034 MB | 3.2% |

  The target is 2.778 ms. `title` is under it; `station` is 1.7 times over and `lobby` 3.2 times; `movie` is under at the median but
  its 99th percentile is 8 ms. VRAM in use at the end: 165-286 MB. Warm-up host time: 2.1, 25.6, 6.8 and 94.4 s. A change is
  real when it is larger than the spread: about 1% for `title` and `station`, 4% for `lobby`, 10% for `movie` (its render thread
  uploads each movie frame and is not steady). The 99th percentile varies by 3-7% between runs. GPU time is the span from a
  list's first command to its last: a GPU that waits for the CPU to record counts the gaps, so it overstates the work.
- **What limits the frame** (profile of `station` and `lobby`): the EE thread, in every 3D scene (render thread 80% idle, GPU
  16-25% busy). Of its samples only 11-13% are inside translated guest functions; 87% are in host code the guest calls:
  mesh recording (`ps2all_record` 15-25%, and the vertices it copies into the draw list, `memcpy` 12-24%), VU0 macro-mode float
  arithmetic (`vu0::run_fmac` 15-20% plus `ps2f::mul`, `div` and `sqrt` 6-8%, called from the skin set-up 0x0046b510 and the
  matrix code 0x004c2f30), and `record_raster_residency` (9-16%: a byte-at-a-time FNV hash of each raster's pixels at every
  residency call, from 0x004f02e0). The audio mixer (4% in `station`, 15% in `title`) runs on the EE thread in headless runs and on
  the audio thread in play, so the EE numbers over-count it. Zone shares (percent of EE time): `station` guest 35, mesh 42,
  graphics 17, audio 4; `lobby` guest 42, mesh 44, graphics 10.5, audio 3.5. First targets: stop copying vertices into the draw
  list each frame (draw cached meshes by handle), make the VU0 float helpers wide and exact (SIMD with a fast path when no operand
  is denormal or near overflow), replace the residency hash with a dirty flag or a fast hash.
- **Round 1: the mesh path and the residency hash** (2026-12-08, against the baseline above; ms per present, median / 99th
  percentile, wall, unprofiled runs, three repeats, every fingerprint identical): `station` 4.845 / 5.551 to 2.121 / 2.254
  (-56%), `lobby` 8.845 / 10.244 to 4.110 / 4.575 (-54%); `title` and `movie` unchanged (below the noise). Attribution (station,
  lobby): the wide hash alone 3.113 and 7.113 ms, by-reference meshes 2.156 and 4.158, reused list buffers 2.110 (a further 2%,
  station only). The render thread's CPU fell with it (station 1.118 to 0.406 ms, lobby 1.915 to 0.440: the list no longer
  carries or expands each mesh's vertices). Costs: GPU memory for the meshes' vertex buffers (lobby VRAM 165 to 310 MB,
  bounded at 256 MB of mesh buffers), 64 bytes a vertex. What stays: `station` and `lobby` are still limited by the EE thread, now
  48% and 58% in the VU0 float helpers (`run_fmac`, `ps2f::mul`, `div`, called from the skin set-up 0x0046b510 and the matrix code
  0x004c2f30), then the mixer in headless runs (6 to 7%) and the mesh key's hash (3 to 6%, `ps2all_record`). The rules the round
  relies on: `graphics_bindings.md` G-RW-MESHCACHE and G-RW-RESIDENT.
- **Round 2: the VU0 and FPU float helpers** (2026-12-08, against round 1's reports; wall median / 99th percentile, unprofiled
  runs, three repeats, every fingerprint identical to the baseline's): `station` 2.121 / 2.254 to 1.589 / 1.848 ms (-25% / -18%),
  `lobby` 4.110 / 4.575 to 2.766 / 4.020 (-33% median; the 99th percentile of three lobby runs spans 3.1 to 4.2 ms, so it is not
  a result); `title` -3%, `movie` +10% in a scenario whose frame is the render thread's upload (render CPU 1.40 to 1.55 ms, EE
  idle 68%: not the float code, unexplained). `run --profile-lines run_fmac` put the time in the multiply and add stages (22%
  of the EE thread's samples), the entry of a function that takes vectors by pointer (6%: Windows x64 passes a `__m128i` by
  reference and saves xmm6-15) and `ps2f::mul` for the Booth candidates (10%, four scalar calls per group of four lanes).
  Changes: generated code calls header-inline templates (`vu0::fmac_inline<Op, Dest, WritesAcc>`, `src/cpu/vu0_fast.h`), so the
  operation, the mask and the accumulator write fold at compile time, vector locals stay in registers and a VF0 destination emits
  nothing (the flag-computing forms stay out of line: the plan proves the flags dead in all reached code); the multiply reads
  the exact double product's exponent and fraction directly, the add aligns and adds the significands as integers and takes its
  exponent from the float conversion of the truncated sum (both equal the model lane by lane: `cpu --model`, with coverage
  counts); lanes where the Booth carry can matter go to `vu0::detail::mul_exact` (the multiplier in integer vector arithmetic),
  operands with exponent field 0 never do (the model returns the signed zero first), and a multiplicand whose low 16 bits are
  zero (1.0, 0.5, 129.5) reads the carry from `ps2f::kBoothShort` (F-MUL in `fp_semantics.md`); the scalar `fastf::mul` does the
  same. `ps2f::div` and `sqrt` are unchanged: the trial digit reads the carry-save form of the remainder, which no value-only
  formula reproduces. Costs: generated code +366 bytes and +2.7 ms of compile time per call site (2,274 sites; `p3fes.exe`
  34.0 to 35.1 MB), a full rebuild is 115 s on three jobs. What stays: `lobby` is still the EE thread (guest 61%: the skin set-up
  0x0046b510 13%, the scalar FPU code 0x004f7560 and 0x004f7470 12%, the matrix code 0x004c2f30 7.5%; `ps2f::div` 3%, the Booth
  array 2%, the mixer 9% in headless runs).
- **Round 3: ThinLTO, PGO and streaming textures** (2026-12-09, the build after the recompiler audit, 7b96056, with the
  stream fixes of the same day, which change the audio fingerprints of `title`, `station` and `lobby` and nothing else; wall
  median / 99th percentile, three repeats, unprofiled, every image fingerprint identical to round 2's):
  - ThinLTO alone (`-flto=thin`, three backend jobs a link, a cache in `build/release/lto-cache`) is inside the noise: `title`
    -1%, `station` -0.3%, `movie` -4% (one run each). The hot helpers were already header-inline (round 2), so cross-module
    inlining has little left to do. A full link of both executables is about 120 s; a relink after a small change takes
    seconds, as the cache keeps every unchanged module's code.
  - PGO on top (`Build.cmd pgo`: an instrumented build trained on the four scenarios, one run each, 4.3 MB of profile):
    `title` 1.180 to 1.185 ms (noise), `station` 1.589 to 1.524 (-4%), `movie` 1.555 to 1.474 (-5%), `lobby` 2.765 / 3.260 to
    2.697 / 3.056 (-2.5% / -6%). The executables shrink about 7% (cold code is optimized for size). With a profile or LTO,
    clang turns some `unsigned __int128` divisions (the pacer, `timer_usec_to_bus`) into calls to `__udivti3`, which only
    `clang_rt.builtins` provides: the build links it.
  - `movie`'s 99th percentile (8 to 9 ms) was the render thread: each picture was a new immutable texture, found in the content
    cache by a hash and a full comparison, after a copy of the previous texels for each partial upload (41% of its samples in
    that copy, 21% in `sync_texture`, 8% in freeing). Spikes of 10 ms every 65 presents filled the submit queue and held the EE
    thread. A texture whose content changes three times after reaching the GPU now streams: it keeps its texels and one
    DEFAULT texture of its own, updated in place (`sync_streaming`), and a CT32 upload copies whole rows. `movie` 1.474 / 9.129
    to 1.183 / 2.366 ms, render thread 1.468 to 0.223 ms, same fingerprints. It is now limited by the FFmpeg worker (61% of the
    EE thread waits for its pictures: about 0.7 ms a picture at 640 x 448).

## Recompiler correctness audit

The audit covered all 27 files in `src/recompiler`, from loading the retail executable and discovering functions to emitting C++ and generating the comparison fixtures. The build under review was the NTSC-U SLUS-21621 1.00 disc.

- A generated instruction's disassembly comment could swallow the transfer to the next function. The corrected emitter preserves that transfer, its register writeback, the destination of a return whose delay slot changes it, and the return address of an indirect call with an alternate link register. The existing branch fixtures now exercise these paths and direct entry into a delay slot. [Sony EE instruction set](https://docs.alexrp.com/mips/ee_insns.pdf)
- On the disc, the switch at `0x00532340` changes its index in a branch-likely delay slot that runs only on the default path. At `0x0021589c`, a nested switch reuses the outer switch's scaled index. The analyzer now follows those values, checks the guard and each destination, and distinguishes a case label from an independently referenced function. A table with an unproven bound or an invalid entry fails translation.
- The executable loader now validates the header and mapped ranges and keeps copied images independent. Binding rows reject malformed addresses and register lists. The corrected hardware register table distinguishes the implemented DMA channels and timer HOLD registers, and the offline VU upload census follows NEXT tags and rejects incomplete chains. [ELF program headers](https://gabi.xinuos.com/elf/07-pheader.html) · [PS2SDK EE registers](https://github.com/ps2dev/ps2sdk/blob/master/common/include/ee_regs.h) · [DMA chain rules](https://psi-rockin.github.io/ps2tek/#dmacchainmode)
- Instruction analysis now distinguishes general, floating-point and vector destinations. Vector integer register fields select one of 16 registers, while vector floating-point operands and the signed immediate keep all five bits. All 148 named kernel calls were checked against the SDK's numbers. [Sony VU manual](https://studylib.net/doc/25815876/vuusersmanual.158394566) · [PS2SDK syscall definitions](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/syscallnr.h)

The regenerated census contains 13,008 functions and 1,162,354 reached instructions. All 552 switch guards and their 6,686 table entries were checked against the disc. Translation reported zero undecodable instructions, invalid targets, or unresolved jumps. The VU census recovered all 118 uploads and decoded every instruction pair.

Both the optimized release and the build with all flags computed and register promotion disabled passed the same comparisons. The instruction oracles covered 35,619 cases across 356 forms and 3,402 cases across 52 branch groups. Unicorn compared all 2,316 eligible leaf functions over 9,210 cases with zero mismatches. Another 54 inputs were skipped because the original code looped. The floating-point and vector models passed 64,726,614 cases, the packed integer model passed 18,000, and the R5900 reference checks passed 5,200. The optimized build also passed 273 general checks and 445 runtime checks. Regeneration reproduced all 141 generated files byte for byte.

The title, station and movie scenarios produced identical hashes for all nine sampled images and all three audio captures in the two builds. The optimized build ran The Journey to the lobby and The Answer's opening script for 36,500 presents each. It issued 4,958,858 and 6,768,864 draws respectively, with zero skipped draws or renderer errors. These scripted runs cover the openings. Full campaigns and comparisons on a physical PS2 remain unverified.
