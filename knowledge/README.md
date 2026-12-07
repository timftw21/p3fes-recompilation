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
| `asset_extensions.tsv`, `asset_directories.tsv`, `asset_magics.tsv` | CVM files by extension, top directory and first bytes |
| `texture_formats.tsv` | TMX textures, standalone and embedded in other files: pixel and palette formats, counts, sizes |
| `renderware_chunks.tsv` | RenderWare chunks in the assets (validated: a container chunk that opens with a struct of the same stamp), by type and library version |
| `audio_streams.tsv` | ADX streams (files and AFS entries) by version, encoding, channels and rate, with total length |
| `movies.tsv` | every Sofdec movie: MPEG version, frame size, frame rate, audio streams, last GOP time code |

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
  640x448 at 29.97 fps with one to nine 48 kHz stereo ADX streams; one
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
