# knowledge/

Facts about the supported build (Shin Megami Tensei: Persona 3 FES, NTSC-U,
SLUS-21621, version 1.00), read from the verified disc image. `p3fes-tool
extract` and `p3fes-tool census` regenerate every data file here; do not edit
them by hand. The output is deterministic, so a diff shows exactly what
changed. Findings go in this README, by topic and kept current; the
hand-written rule files hold each rule with its source and status (observed,
recalled, own choice, owner-approved or UNVERIFIED).

| File | Contents |
|---|---|
| `supported_target.json` | the disc's identity (size, sectors, SHA-256, volume descriptor), SYSTEM.CNF, the root files, the three CVM archives, the executable's layout, the IOP modules the game loads |
| `disc_index.tsv` | every file of the disc and the CVM archives: container, path, LBA, ISO offset, size, SHA-256 |
| `iop_modules.tsv` | every IOP module on the disc (LIB31, IOPRP310's entries, DATA.CVM's IRX_NEW and FTP_IRX): version, exports, imports |
| `census.json` | Summary of code, functions, instructions, indirect jumps, kernel calls, hardware accesses, VU programs, libraries, ADX decoding and assets, including the RenderWare light count, types and file offsets |
| `functions.tsv` | every function: range, reached instructions, how it was found, whether the entry point reaches it directly, name, library and evidence where known |
| `instruction_mnemonics.tsv` | reached instructions by mnemonic: class, count, functions |
| `syscall_sites.tsv` | every reached `syscall`, its number and kernel call name (PS2SDK's numbering) |
| `hardware_sites.tsv` | every reached load and store of an EE hardware register, and every address of one the code builds (the `kind` column): unit, register, function |
| `indirect_jumps.tsv` | every `jr` other than `jr ra`: jump tables and tail calls through pointers |
| `undecodable_words.tsv` | reached words that do not decode as R5900 instructions (none) |
| `vu_code.tsv`, `vu_instructions.tsv` | every VU microprogram upload (DMA packets whose VIF stream holds MPG commands) and its instructions by slot and mnemonic |
| `library_stamps.tsv`, `strings_of_interest.tsv` | Sony SDK stamps, CRI version strings, save names, module paths, archive names, host paths and display strings, with the functions that reference them |
| `call_arguments.tsv` | constant arguments at calls to `SetGsCrt` and `sceGsResetGraph` |
| `asset_extensions.tsv`, `asset_directories.tsv`, `asset_magics.tsv` | CVM files by extension, top directory and first bytes |
| `texture_formats.tsv` | TMX textures, standalone and embedded: pixel and palette formats, counts, sizes |
| `renderware_chunks.tsv`, `renderware_material_effects.tsv` | validated RenderWare chunks by type and version; MatFX material data (chunk 0x120) by effect and slot types |
| `audio_streams.tsv`, `movies.tsv` | ADX streams by version, encoding, channels and rate; Sofdec movies by MPEG version, size, rate and audio |
| `platform-bindings.tsv` | **hand-written:** every guest function and kernel call native code stands in for (native, empty, observe, IOP frontier, unbound), the registers it writes and its evidence |
| `renderware.tsv` | **hand-written:** RenderWare 3.7.0.2's PS2 driver as linked: the device, its 28 standard functions, the queue, pipelines and plugins, each with evidence and status |
| `kernel_semantics.md` | **hand-written:** the native kernel, interrupts, clock, timers, alarms and the play clock (K-…) |
| `iop_services.md` | **hand-written:** the native IOP services: SIF, heap, module loads, fileio, cdvd, pad, memory cards, the sound kit, PS2RNA (S-…) |
| `graphics_bindings.md` | **hand-written:** the virtual display, the registers the services answer, libgraph, libdma, the driver's queue, rasters and render states, the draw list (G-…) |
| `render_rules.md` | **hand-written:** the renderer: formats, the GS pixel pipeline in the pixel shader, sampling, presentation, reinterpretations (R-…) |
| [`render_accuracy_audit.md`](render_accuracy_audit.md) | Renderer audit at `477a3d7`, with [subsequent fixes and verification](render_accuracy_audit.md#follow-up) |
| `vu1_programs.md` | Shader selection for the 118 VU1 uploads, offline checks and comparisons with the reference machine (V-…) |
| `audio_rules.md` | **hand-written:** the mixer, the sound kit's files, sequences and voices, PS2RNA's output (A-…; F-… for the kit's files) |
| [`audio_accuracy_audit.md`](audio_accuracy_audit.md) | Audio audit at `c142d0d`, with [fixes and verification](audio_accuracy_audit.md#results-after-the-fixes) |
| [`cpu_media_accuracy_audit.md`](cpu_media_accuracy_audit.md) | CPU and movie audit at `6148c1d`, with [corrections and measurements](cpu_media_accuracy_audit.md#results-after-the-fixes) |
| `movies.md`, `memory_cards.md` | **hand-written:** the Sofdec player binding and movie draw; the host card model, .psu and raw images (M-…) |
| `fp_semantics.md` | **hand-written:** R5900 and VU0 float, flag, integer and MMI results (F-…) |
| `bench_scenarios.tsv` | **hand-written:** the benchmark's scenarios |
| `references.json` | **hand-written:** the real-hardware visual references (DESIGN.txt section 6): videos, frames (kept in `screenshots/references/`), scenes, and the script and present that reach each |

## Remaining work (audited 2026-12-09)

Steps 1 to 5 of DESIGN.txt's implementation order are done; step 6 (both campaigns in scenarios, visual parity,
performance, PGO) is under way and step 7 (enhancements) has begun with the internal resolution. Checked against the build of 7b96056: the
release build is current, `selftest` and `boot --plan` pass, and The Journey's script runs 37,000 presents to the
school lobby with no stop. In order of work:

1. **Done 2026-12-09: VSync never slows the game** (section "Play: window, input, settings and cards").
2. **Done 2026-12-09: streams no longer drop** (`audio_rules.md` A-RNA-PCM, `movies.md` M-AUDIO): 0 stream underruns
   in both campaigns' scripts (154 in the Journey's before).
3. **Done 2026-12-09: ThinLTO and PGO** (DESIGN.txt section 7; "Performance and the benchmark", round 3).
4. **Settled 2026-12-09: the "undrawn" hallway region is correct.** The owner confirmed that the map's geometry cuts a
   wall down when the camera is near it (`vu1_programs.md`, "A region nothing submits").
5. **Point and spot lights are unused in NTSC-U 1.00.** Startup creates one ambient and two
   directional lights. All three lights in the disc's RenderWare assets are ambient. The
   [light usage audit](vu1_programs.md#light-usage-in-slus-21621) traces the constructor,
   world lists and draws. The renderer retains support for all three local light types.
6. **Scenario coverage** (step 6): `run --card-seed` starts a run from a copy of a save, and the bench has `tartarus`
   (the 1F Entrance from the owner's 4/20 save, with a walk). The bench still stops before combat.
   The separate [4/23 replay](#thebel-2f-in-widescreen) reaches 2F and five fights.
   The accuracy scenarios cover the two openings only. (The movie scenario's 99th
   percentile is fixed: 2.4 ms, round 3.)
7. **VU1 programs** (DESIGN.txt section 4). `inspect --vu-programs` accounts for 166 table slots
   selecting 90 of the 118 uploads. One ends without drawing. The tool checks selected arithmetic
   in the other 89. The [28 unused uploads](vu1_programs.md#unused-uploads-in-slus-21621) have
   no selector in this build. `run --headless --vu-usage` counts loads, starts and resumes
   without executing VU code. The bridges select each draw's shader by the same program
   address as RenderWare. `run --vu-check` compares the native model with the tool-only reference
   machine by upload and entry point. See [program coverage](vu1_programs.md) for the remaining
   effects and clipping differences. Native (instanced-only) geometry has not been observed yet.
8. **A renderer without rasterizer ordered views** and the fixed-function mapping (`render_rules.md`, "Remaining
   implementation work").
9. **Done 2026-12-09, unverified: raw memory card images** (`.ps2`; `memory_cards.md` M-RAW-*): the format is recalled
   and no image made by PCSX2 or a console has been read yet.
10. **Enhancements** (step 7). Done 2026-12-10: internal resolution, 1x to 8x (`render_rules.md` R-SCALE), and
    widescreen 16:9 ([graphics_bindings.md](graphics_bindings.md) G-WIDE, [render_rules.md](render_rules.md) R-WIDE).
    Shop panels keep their anchors during Buy and Sell transitions. The Velvet Room backdrop fills the
    display and the fusion lists stay centred as cards change. The [Command menu audit](command_widescreen.md)
    covers all seven choices, the System pages, dialogs and the pad sequence used to replay them.
    The [4/23 Tartarus replay](#thebel-2f-in-widescreen) covers the entrance, battles, Shuffle Time,
    healing in Skill and Item, and Persona level-up.
    Some menus and battles still need checks, and ultrawide remains open. Higher frame rates and timing audits are described in
    [frame_rate.md](frame_rate.md), including the [shop background transitions](frame_rate.md#shop-backgrounds)
    and [New Game through April 25 at 144 fps](frame_rate.md#new-game-through-april-25-at-144-fps).
    [R-FILTERS](render_rules.md) covers anisotropic filtering, MSAA and FXAA.
    The Proton decision remains open.

## The disc and the executable

Counts are the current census's (`census.json`); the rest is from step 1 (2026-12-06).

- **Integrity:** the image's SHA-256 is the supported one. Its size, MD5 (`4b16317a11f3089090748b7eca2acbaf`) and
  SHA-1 (`0c596450c0fd021bde3120748ba448a25ffe5fa7`) match Redump's verified dump of SLUS-21621 (disc 4125, CRC-32
  `9e15fb39`, DVD-5, 2,243,312 sectors). All 12,047 files (28 in the root, 12,019 in the CVM archives) have their
  SHA-256 in `disc_index.tsv`. The root directory has eight entries, including LIB31.
- **CVM archives:** CRI ROFS images built 2006-11-01 by ROFSBLD 1.52: a CVMH chunk, a ZONE chunk and, at 0x1800, an
  unencrypted ISO 9660 volume (system "CRI ROFS", volume "SAMPLE_GAME_TITLE"). The main initialisation 0x198010 mounts
  them as `CDV:data.cvm`, `CDV:bgm.cvm` and `CDV:btl.cvm`.
- **ROFS cached directories (observed).** After the three mount calls at
  0x0053b2c0, 0x00198010 calls 0x00566b08 three times. The second arguments
  point to the DATA directory at 0x005e5150 (378,768 bytes), BGM at
  0x006418e0 (10,832 bytes) and BTL at 0x00644330 (213,392 bytes). The
  directory counts are 123, 1 and 25. Each directory occupies 32 + 48 × count
  bytes. The first two words both give count, including the dot entries.
  Relative to directory + 24 + 48 × index, the byte length is at +0, the
  volume LBA at +8 and flags at +12 (bit 1 marks a directory). These give
  the same 7,441, 223 and 4,355 files as the disc. `P3FES_TRACE_CD` confirms
  that boot reads each CVM's header and volume descriptor but skips the
  directory sectors. Moving file data therefore needs both the virtual ISO
  records for native readers and the ROFS records in the new guest image.
  The two copies are assembled before play. A ROFS record is matched by its
  original LBA and length together, because the empty `BUSTUP/I_B_07CA.BIN` and
  `I_B_08C8.BIN` share an LBA with the file after them. Loading tries the
  relocation on a copy of the executable first, so a mismatch turns the mods off
  instead of stopping the game.
- **Mod formats (observed).** The [FES catalog](https://gamebanana.com/games/8502)
  includes whole CVM paths, loose members in folders named after their parent
  archives, and [Aemulus](https://github.com/TekkaGB/AemulusModManager)
  packages combining files, patch lists and texture overrides. P3FastStart
  targets a BF in COMUPACK.PAK. Useful Descriptions targets BMDs in DATMSG.PAK.
  The archive header is a 252-byte name field and a little-endian length,
  with the next record on a 64-byte boundary. PAK, PAC, BIN and FPC files share
  it. Of the 401 FPCs, 388 have a PAC of the same name, so a loose member goes to
  the one that holds it. SPR0 holds a count at +20 and
  a table pointer at +24. Each eight-byte entry points to a TMX0 at +4.
  Names are Shift-JIS. Aemulus calls the second texture of a name `name(2)`, and
  gives a FLOW source the original BF as its base, inside an archive or not.
  Elemental Icons for Skills uses a TBP to edit section 1 of MSG.TBL.
  FES table sections have a four-byte little-endian length followed by data
  and padding to a 16-byte boundary. The texture lookup uses the
  [PCSX2 hash layout](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/GS/Renderers/HW/GSTextureCache.cpp)
  on the renderer's linear pixels and the logical palette. The filename's
  former TCC bit does not select different pixels, and neither do the TEXA bits of
  a PSMCT24 name (the game's TEXA is constant: G-GS-DEFAULTS).
- **PNACH files (observed).** The rules follow
  [PCSX2's patch code](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/Patch.cpp).
  A D or E condition is tested once and covers the next `extended` lines only. A
  `[label]` starts a new group. PCSX2 leaves labelled groups off until the player
  picks them. New Moon applies them all and says so in the Mods tab. The version
  is read from `94A82AAA...` and from `SLUS-21621_94A82AAA...` names.
- **Code patches (observed).** The scrollable message patch in
  [P3P Textboxes](https://gamebanana.com/mods/533764) jumps from 0x003b1494
  to 0x009d2d30 and from 0x003b16a0 to 0x009d2e00. Both detours belong to
  the same invocation of 0x003b1360. Treating each distant jump as a new
  function would compare the return at 0x003b1708 with a nested call's link
  register. For patched translations the original analysis identifies the
  existing function starts. Non-linking edges to new jump-only blocks keep
  those blocks in the caller, with its original return check.
  [Manual Skill Inheritance](https://gamebanana.com/mods/531295) extends a
  switch at 0x003ddd3c with a new target at 0x009d2400. Empty slots still
  stop at the switch's checked default if ever selected.
  Patches are cut into aligned words before translation. Words that the translated
  control flow reaches become native code. The rest are data, wherever they are,
  and are written to guest RAM, which starts from the original executable.
- **Executable:** MIPS R5900, EABI64, CodeWarrior MIPS C 2.4.1.01. One LOAD segment maps 0x00100000-0x009ACC80
  (9,096,320 bytes; a second LOAD entry is empty); entry 0x00100008, gp 0x007D2CF0. No symbols, relocations or unwind
  tables; code and data share one section.
- **Code:** reached code spans 0x00100008-0x005A1CEC: 1,162,449 instructions in 13,014 functions, 6,785 reached from
  the entry point through calls, tail jumps and code pointers (seeds: 9,084 call targets, 293 tail-jump targets, 1,476
  addresses built in code, 2,160 data words). 5,048 `jalr` sites; 2,934 data words hold function starts (RenderWare's
  device and plugin tables, CRI's callbacks, the game's own tables). No reached word fails to decode and no branch
  leaves the image. 552 jump tables (6,686 entries, each sized by its switch's bound check) and 16 tail calls through
  a pointer; none unresolved.
- **Instructions:** 225 mnemonics; 3,634 VU0 macro, 1,695 MMI, 72,588 FPU, 262 COP0. There is no `vcallms` or
  `vcallmsr`: VU0 runs only in macro mode, so there are no VU0 microprograms to translate. 68 reached `syscall` sites
  use 59 kernel calls (`syscall_sites.tsv`).
- **Hardware accesses:** 871 loads and stores in 103 functions: DMAC 653 (mostly the scratchpad channels D8 and D9 and
  the IPU channels D3 and D4), IPU 119 (CRI's MPEG decoder), GS 31 (CSR and the display registers), timers 28, VIF1 19,
  GIF 9, INTC 6, VIF0 4, MISC 2. With the 382 addresses the code builds, the census lists 1,253 sites in 135 functions.
- **VU1 microcode:** 118 uploads between 0x005A1D80 and 0x0077DA00, each a DMA packet chain whose VIF stream carries
  MPG commands: 123,879 instructions, all distinct, none undecodable, 200 E bits and 505 XGKICKs. Far more than
  RenderWare's stock pipelines: most is the game's own (`vu1_programs.md`).
- **Libraries:** Sony SDK 3.1.0 stamps for libgraph, libdma, libipu, libkernl, libcdvd, libpad, libsdr, libmc2,
  libdbc and spu2mem. CRI builds of 2005-02-28 to 2005-03-02 (ADXT 9.44, ADXF 7.30, PS2RNA 1.32, CVFS 2.39, ROFS 1.77,
  MWSFD 3.50, SFD/MPV/M2V 1.958 and more). RenderWare Graphics 3.7.0.2 (asset chunks of builds 0x37 and 0x2D; the
  PS2All, PS2AllMat and Im3D pipeline names). Atlus's engine calls itself "kwln" (`kwlnRoot.c`). 210 functions are
  named: libkernl 65 (mostly kernel-call stubs by number), the rest by the messages they print (CRI ADX 47, Sofdec 34,
  CVFS 7, libgraph 3, libdbc 3, RenderWare 1, the game or unattributed 50).
- **IOP modules:** the game reboots the IOP with `cdrom0:\LIB31\IOPRP310.IMG` (SDK 3.1: SYSMEM 2.3, LOADCORE 2.6,
  CDVDMAN 2.38, SIFCMD 2.8 and others), then loads 14 modules in this order (0x197030): SIO2MAN, SIO2D, PADMAN, DBCMAN,
  MC2_S1, LIBSD, CRI_ADXI (with `sdinit=0 spucore=1`), SDRDRV, MODHSYN, MODMSIN, MODSESQ, SKSOUND, SKHSYNTH and SKSESQ.
  MODMIDI, SKMIDI, SKMSIN and MSIFRPC are on the disc but never named: sound effects go through the sound kit's SE
  sequencer and hardware synthesizer, and no MIDI player runs. Nothing is loaded or run ("IOP services").
- **ADX is decoded on the EE.** The executable holds CRI's decoder (`ADXB_DecodeHeader`, `adxsjd_decode_prep`) and
  its PS2RNA output layer; CRI_ADXI.IRX holds only IOPRNA, the PSM mixer, DTX transfer and `sceSdBlockTrans`.
- **Display mode:** RenderWare's PS2 driver sets it (0x004E1060) from the video mode the game selects: flags at
  0x00965754, width and height at 0x00965748 and 0x0096574C, depth at 0x00965750 (16 selects PSMCT16S).
  `sceGsResetGraph` (0x004F8EB0) is called there with (interlace, frame/field) (1, frame), (0, frame) and (1, field).
  The boot selects 640 x 448 at 32 bits (flags 0x203; "The first present") and shows a new frame every second
  vertical blank (K-FRAME-RATE).
- **Development leftovers:** `\FTP_IRX\` and `\IRX_NEW\` appear only in a data table (0x005CE734, 0x005CE740) that no
  code addresses; the BASLUS-99998 and -99999 save names are not referenced; `host:` is referenced by 0x004C0870, part
  of CRI's host file device.
- **Saves:** 0x00191260 builds the BASLUS-21621Save%d, BASLUS-21621SaveG%d and BASLUS-21569Save%d (Persona 3
  carry-over) paths.
- **Assets:** 12,019 files, 4.55 GB. RenderWare: 2,090 clumps, 50 worlds, 7,435 geometries, 10,231 native textures in
  1,240 texture dictionaries; MatFX: 321 environment map materials (92 files), 60 dual (21), 357 UV transform (195), 463
  dual with UV transform (140), no bump map. TMX: 645 files (580 PSMT8, 65 PSMT4, all with PSMCT32 palettes), 8,477
  textures counting those inside other files. ADX: 12,797 streams, 11.4 hours: 223 BGM streams (24 and 48 kHz stereo),
  378 other ADX files, 12,196 voice entries in 366 AFS archives (mostly 24 kHz mono). Movies: 42 Sofdec files, 39
  MPEG-1 and 3 MPEG-2 (P3CTOP, P3FCT003, STAFF_ROLL_F), 640x368 or 640x448 at 29.97 fps with one 48 kHz stereo ADX
  stream each; SOUND/P3CT003.SFD is 512x448 at 30 fps and silent (the movie is SFD/P3CT003.SFD: M-PATH).

## The recompiler and CPU semantics

- **Generated code:** `recompile --stage all` translates every function and every extra entry point (an address
  inside a function that branches from other functions land on); run again, it rewrites none of its 141 files.
  The forms that stop by design include `break` (166 sites), `eret` (1) and COP0 writes outside
  K-COP0-STATUS and K-TLB. MFSA and MTSA are implemented but unreached. `syscall` runs the native kernel and `bc0f`/`bc0t`
  answer "idle" (G-FLOW).
- **Control flow:** jump tables become `switch` statements; `jalr` and tail calls through pointers go through the
  sorted function table. An unknown target stops with `unknown_indirect_target`. Its report includes `target_bytes`
  when all four bytes at the destination are readable. Returns check that `$ra` holds the
  caller's 32-bit return address (`P3FES_CHECK_RETURNS`). Loop back edges are safe points and count down
  `Context::budget` (the clock advances when it runs out). A function that falls through into the next calls it as a
  tail call. Loads and stores the analysis proves are at hardware addresses become runtime calls (timers, the registers
  the graphics services answer) or stop with `hardware_access`.
- **Registers in locals** (default; `--promote off` keeps them in the context): written back before calls, kernel
  calls, tail calls, returns and a safe point's slow path; after a call only what the callee (with everything it calls)
  can change and later code uses is reloaded (a call through a register or a kernel call changes everything). Measured
  at step 2 (`cpu --bench`): leaf functions at a median 0.74 of the unpromoted time, all functions under 1 ms at 0.69
  in total; a few long loops that call functions are up to 1.5 times slower. The safe-point budget costs leaf functions
  1.07 to 1.10 ns (median), functions that loop a median ratio of 1.05 (90th percentile 1.31).
- **Flags nobody reads:** no reached instruction reads FCR31's cause or sticky bits (no `cfc1 $31`; start-up has one
  `ctc1 $31`) or VU0's MAC, status or clip flags (`src/recompiler/flags.*` finds every reader), so the default build
  never computes them. FCR31's condition bit (`bc1t`, `bc1f`) and ACC overflow, which changes later values, are always
  computed. `--flags exact` computes everything (`fp_semantics.md`).
- **What the runtime keeps true:** whatever runs at a safe point or inside a kernel call (a handler, another guest
  thread) leaves the thread's context as it found it (`src/cpu/runtime.h`; each guest thread has its own context). A
  native that replaces a guest function changes every register or declares what it changes (the `writes` column of
  `platform-bindings.tsv`); a call site reloads only what the original's translated code could write. A stop inside a
  helper reports saved registers. Promoted locals can be newer. A Windows fault may identify only a
  function. Unknown instruction addresses and access widths are null. A return address gives only a
  possible caller. A discarded load still faults.
- **Function discovery** (`src/recompiler/ee_analysis.cpp`): reachability from the entry point, call and jump targets,
  addresses built in code and words in data, each candidate judged by `plausible_function_start`. Missed code surfaces
  as `unknown_indirect_target` when first called; each such stop added a rule:
  - an address built in code also qualifies after an unconditional branch and its delay slot (the stdio write
    0x00523cc0, with 0x0051f9e0, 0x00523da8 and the C library's TTY and DECI2 code 0x00503728, 0x005048b8), or when the
    zero word before it is the delay-slot `nop` of an unreached function's `jr ra` (the timer 0 handler 0x00196fe0,
    built before `AddIntcHandler(9, ...)` at 0x001970f0). Neither applies to words in data (they took 258 case labels,
    and float tables, for functions);
  - the flow of a whole function also gives the addresses completed in a later block (0x00523550, 0x0056f618) or
    through a copied register (0x0056f888). A function can follow a tail jump as it can a `jr ra` (0x00537808, inside
    what a data word had made a function of the padding before it);
  - words in data qualify in a run of four or more candidate pointers (up to three zero words between) when every one
    is a known function or a plausible start (0x0055e320, 0x0058c308: CRI's object method tables, the engine's
    callback tables). Case labels stay out through the all-entries check, by dropping a label another function's flow
    reaches, by exploring the lowest pending address first, and because a jump table's resolution no longer stops at
    the root of the exploration that reached it;
  - three code pointers in a row (the engine's {enter, update, leave} state tables with names, 0x005e4d00: 124
    functions); the script-command tables of stride-8 {function, argument count} records at 0x007b92b0 and 0x007b9660
    (0x001c2160 and 300 more); an address built in code right after `jr ra` and zero padding or a non-returning syscall
    stub (0x00100230);
  - record tables of two to eight words: {function, function, size, size} at 0x0069c520 and the pipelines' {0x131,
    kind, function, 0 ...} records (0x004a2560); they resolved the stops at 0x0032b990 (from 0x00332350) and at the
    PS2All setup callback 0x004a4060 (from 0x0049f69c). A record's other words may be an address in the image outside
    the code range (a name), and every record table is judged before pointers are taken from it: the engine's state
    table at 0x006939f0 (40 records of 20 bytes {enter, leave, flag, flag, name string}, indexed by the state number at
    0x002a38f0; a second table at 0x00699280, blocks of 40 unnamed records, used through 0x002f8840) hid 27 enter and
    leave functions (0x002b3690 and others), the owner's stop at 0x002a3a54;
  - the search for a first return reaches 32,768 instructions (it was 4,096: 0x001c8620); the switch rules of the
    recompiler audit (0x00532340, 0x0021589c).

  Functions found this way start with `addiu sp` in about 80% of the cases checked and are short leaf callbacks in the
  rest. A rule that filled every gap in the code was tried and dropped (24,927 functions, 90% of them dead blocks).
- **Checks** (optimized release and `--promote off --flags exact`, recompiler audit 2026-12-08, 0 mismatches):
  `cpu --unicorn` 35,619 cases across 356 instruction forms and 3,618 across 58 branch and delay-slot groups;
  `cpu --unicorn-functions` all 2,317 eligible leaf functions over 9,215 cases (53 inputs skipped because the original
  loops); `cpu --model` (float and VU0) 64,726,614; `cpu --mmi` 18,000; the R5900 reference (quadword, COP1/COP2
  memory, SA, EI/DI, MFC0, no-op forms) 5,200. Every reached instruction form is checked by one of these. The
  whole-function comparisons confirmed two R5900 choices against MIPS64: LWR's upper bits (F-INT-LWR) and 32-bit
  address wrap (F-INT-EA). Step 2's checks found one generator error (an unbraced conditional call for `bltzal`).
- **CPU audit (2026-12-11).** The executable header and code at 0x00100008 (528 bytes), 0x00194100 (228 bytes)
  and 0x004d6b10 (80 bytes) matched the read-only disc image. The second range includes SD and SQ stores.
  The third reads and writes FBRST twice each. Partial frames now defer FBRST writes because that register is
  shared across contexts. The CPU now reports the instruction address and byte range once per wide or partial
  store to the write hook. The timing audit examines writes up to four bytes wide. Budgets of 1, 2, 31, 32,
  8191, 8192 and 8193 reached the scheduler on the last budgeted back edge. The previous check ran one edge late.
  All 4,023 selected results matched the [ps2autotests console captures](https://github.com/unknownbrackets/ps2autotests/tree/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu)
  across integer and memory operations (778), floating point (901) and multimedia instructions (2,344).
  The captures cover selected outputs. The hardware uncertainties in [fp_semantics.md](fp_semantics.md) remain.

  | Files under `src/cpu` | What the audit checked |
  | --- | --- |
  | `arena.cpp`, `arena.h`, `layout.h`, `selftest.cpp`, `selftest.h` | RAM mirrors, inaccessible pages, segment bounds and first and last bytes. The image test now checks the load address before reading its mirror. |
  | `context.h`, `guest.h`, `runtime.cpp`, `runtime.h` | Register widths and reset state, integer and multimedia results, every left and right store offset, interrupt deadlines and both register storage modes in the emitter. |
  | `fault.cpp`, `fault.h`, `stop.cpp`, `stop.h` | Fault handling and reports for readable targets, page crossings, address wrap and hardware pages. |
  | `ps2float.cpp`, `ps2float.h`, `fpfast.h` | Scalar arithmetic, rounding and exception flags against the [EE instruction manual](https://docs.alexrp.com/mips/ee_insns.pdf), console results and model comparisons. |
  | `vu0.cpp`, `vu0.h`, `vu0_fast.h` | Lane masks, accumulator flags, control transfers and partial-frame isolation against the [VU manual](https://docs.alexrp.com/mips/ee_vu.pdf) and focused checks. |
  | `unicorn_api.h` | Constants against the pinned Unicorn headers and execution of the shared MIPS III subset. Six inputs hit the documented F-INT-EA difference. |

  With the rebuilt guest and refreshed profile, the release CPU checks repeated the counts above with zero
  unexpected mismatches. All 15 sampled images and five audio windows matched the previous benchmark.
  The Answer reached 12,000 presents. In Tartarus, switching to 120 fps at tick 4,300 added 90 frames
  through tick 4,330. The clock, mixed audio and original-tick draws matched, with no differences across
  the 72 audited tasks (`--frame-audit 4301 --check-timing`).

## The boot, kernel and timers

- **The kernel** (`src/system/kernel.cpp`, `kernel_calls.cpp`, `fiber.cpp`; `kernel_semantics.md`): guest threads on
  host stacks of their own with an in-tree context switch, strict-priority scheduling, semaphores, sleep and wakeup,
  INTC and DMAC handlers at safe points, a deterministic virtual clock with the NTSC display's VBLANK start and end
  (59.94 Hz), a host-clock watchdog in the tool that dumps every thread, and the Deadlock stop (K-DEADLOCK).
  `recompile --safe-points blocks` checks at every basic block; such a build passes the same checks and reaches the
  same places. The system audit (2026-12-07) made it account for guest time at context switches, remove cancelled
  events, keep floating-point control across fibers ([Windows x64 calling
  convention](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)) and report faults from the handler
  that raised them.
- **Bindings** in `platform-bindings.tsv` are read by `recompile` and `boot --plan`. The 217 rows cover 59 kernel
  calls and 158 guest functions (native 155, observe 39, empty 5, iop 11, unbound 7). A bound function becomes
  a thunk. An `observe` row keeps the function translated and runs a native first to record the call without changing registers.
  `boot --plan` finds no kernel call, IOP call, hardware access or RPC server left on the boot path.
- **The boot sequence:** the entry function clears `.bss`, calls SetupThread (0x001001C8; stack 0x01F60000, size
  0xA0000, so sp 0x02000000) and SetupHeap (the end of `.bss`, size -1), then libkernl's start-up 0x0050d658:
  - four **kernel patch installers** (0x0050cc78, 0x0050d548, 0x0050d780, 0x0050db38) copy SDK code into kernel memory
    (0x80074000, 0x80075000, 0x80076000, 0x00082000) with `Copy`, replace entries with `SetSyscall` and scan with
    `FindAddress`, repairing defects of the console's kernel. The native kernel has none and no kernel memory, so all
    four are bound empty; `Copy`, `GetEntryAddress`, `SetSyscall` and `FindAddress` are not implemented;
  - two semaphores, then libkernl's **alarm service** on EE timer 2, bound onto the virtual clock at its five public
    functions (InitTimer 0x0050dcb0, StartTimerSystemTime 0x0050def0, the microseconds to bus clocks conversion
    0x0050eee0, SetAlarm 0x0050f090 for threads and 0x0050f1c0 for interrupt context; the initializer 0x0050efe0 and
    the handler 0x0050e250 are K-ALARM-ID's and K-ALARM-HANDLER's). Alarm times are bus clocks (the SIF retry alarms ask
    for 0x800, 13.9 microseconds). Nothing translated touches the alarm pool or timers 2 and 3, and the kernel's own
    alarm calls are never made;
  - a **helper thread** (priority 0, a 1 KB stack at 0x00965D00, function 0x00503E60) that waits on a semaphore and
    does WakeupThread, RotateThreadReadyQueue or SuspendThread for others: SCE's workaround for the console kernel's
    iWakeupThread defect (ps2sdk's kernel.h mentions it). Then `ChangeThreadPriority(self, 1)`: the main thread runs at
    priority 1 from here on;
  - FlushCache(0), EI, then `main` prints the banner `jpx235`. stdout goes to a DECI2 TTY (protocol 0x210,
    `Deci2Call`); with no debugger the open returns -1 and the game goes on (the last-resort serial write 0x00504bc0
    is bound native). `main` runs its loop 0x001984C0, whose first call is the IOP boot.
- **The IOP boot** (0x00197030, called from 0x00197044): `sceSifInitRpc` (0x005068A8), `sceSifInitIopHeap`,
  `sceCdInit(0)`, `sceCdMmode(2)`, `sceSifRebootIop("cdrom0:\LIB31\IOPRP310.IMG;1")` retried until nonzero,
  `sceSifSyncIop` spun until nonzero, the same four calls again, the timer 0 set-up, fifteen `sceSifLoadModule` calls
  each retried while negative (SKHSYNTH twice), the pad initialisation (0x00103000) and the memory-card library's
  (0x0018f100: `sceDbcInit`, `sceMc2Init`, `sceMc2CreateSocket`). Then the main initialisation 0x00198010
  (`PS2RNA_SetupVoice(5, 5)`, ADXT and CVFS, the three CVM mounts with `sceCdLayerSearchFile`, the sound
  initialisation 0x0010cac0 with its bank loads) and the boot tasks (the memory-card check, the pad state machine, the
  DVD check's directory listing).
- **The graphics initialisation:** 0x004d6b10 resets VU0, VIF0, VIF1 and the GIF (stores to 0x10003810, 0x10003c10 at
  0x004d6b28, and 0x10003000). The binding resets both units' visible control state (K-VU-CONTROL).
  The runtime accepts the CU2 change at 0x004e01d0 and the SDK's Wired writes (K-COP0-STATUS, K-TLB). The display set-up and first present follow
  ("Graphics"). Before it the game's waiting loops make 23,704 `ChangeThreadPriority` and 43,939 `ReferThreadStatus`
  calls.
- **Timer 0 is the game's time base: an exception to DESIGN.txt section 2, approved by the project owner on
  2026-12-06** (K-TIMER-OVF). The IOP boot stores MODE 0x281 into timer 0 at 0x0019711c (bus clock / 16, count enable,
  **overflow interrupt enable**) and enables INTC cause 9 with the handler 0x00196fe0, which adds 0x10000 to a 64-bit
  counter at gp-0x4c58 at each overflow: 140.6 interrupts a second. The main loop 0x001984c0 reads COUNT inline twice
  per iteration (to seed the random number generator), as does 0x004241d0; 0x001983a0 also sets T0_COUNT and T0_MODE
  and 0x00199140 stores T0_COUNT. The rule that a mode enabling an overflow interrupt stops the run would end it at the
  timer set-up, so timer 0's overflow interrupt is raised from the guest clock at each wrap; any other timer, and a
  compare interrupt, still stop; `run --stop-on-timer-overflow` restores the stop. DESIGN.txt section 2 was reworded to
  say so. Every word access to T0-T3 COUNT, MODE, COMP and HOLD is a runtime call (`src/system/timers.cpp`:
  K-TIMER-COUNT, K-TIMER-MODE, K-TIMER-STOPS).
- **The frame rate is the console's 29.97** because a handler returning a negative value ends the interrupt chain
  (K-INTC-CHAIN, K-FRAME-RATE; the owner's first report, "Visual parity").
- **K-HEAP:** `EndOfHeap` answers the program's heap end, not the calling thread's (`Kernel::heap_end_global`). The
  per-thread answer made the loader's worker thread (entry 0x0010c7d0) fail in `sbrk`: the first clump of the field
  F007_002 got a null geometry (RpGeometryCreate 0x00493710), the game printed `malloc ERROR` and faulted at
  0x0048ee80.
- **Determinism:** an I/O thread reads the disc (positional, read-only); a read completes a fixed 1 ms of virtual time
  after the request, when the EE thread collects the sectors (waiting if need be), and only then do they appear in
  guest memory. Two `run --headless` reports are identical apart from host timings.
- **UNVERIFIED** (`kernel_semantics.md`): K-SLEEP-RESULT, K-TIMER-COUNT (the HBLANK period), K-TIMER-MODE (the compare
  flag), K-TIMER-STOPS, K-TIMER-OVF, K-ALARM-ID, K-DEADLOCK, K-COP0-STATUS, K-VU-CONTROL, K-HEAP, K-INTC-CHAIN (whether
  a positive value also stops). `iSignalSema`'s result -2, `SuspendThread`'s missing reschedule and the handler
  convention come from ps2tek and recalled code. Tracing switches: K-TRACE.

## IOP services

Bound at the library functions the game calls (`iop_services.md`; rows in `platform-bindings.tsv`):

- **What is bound:** libkernl's SIF layer (11 functions, the IOP heap included) and fileio (8: `sceOpen` to
  `sceDread`); libcdvd 9; libpad 9; libdbc 1; libmc2 10; libsdr 3; the Standard Kit's wrappers 8; CRI's PS2RNA 8.
  `sceWrite`, `sceSync` and `sceLseek64` are `unbound` (development devices); `sceSifSendCmd`, `sceSifBindRpc` and
  `sceSifCallRpc` stay `iop`.
- **The libraries:** libcdvd is small: nine functions, no streaming (`sceCdSt*`), no clock, no callbacks (S-CDVD-API);
  the game reads with one `sceCdRead` under CRI's SRD. libmc2 is not an RPC client but a whole card file system on the
  EE over raw page I/O through libdbc, so it is bound at the ten functions the game calls. libdbc has nothing to do with
  pads (its only client is libmc2's IOP module). The sound kit has no RPC server: every kit command is a 0x40-byte
  packet through `sceSdRemote`'s user command 0x90f0, behind eight wrappers; the game polls nothing from the sound
  hardware. PS2RNA's IOP side (DTR, DTX, SJX) is one consumption counter on the virtual clock, from which ADXT's start
  decision, playback position and end of play are computed.
- **System audit (2026-12-07):** directory reads keep their on-disc order and sizes; disc cancellation retires
  outstanding completions; SIF copies accept the accelerated RAM mirror; repeated controller initialisation clears the
  port table as the executable does at 0x005112d0; SKHSYNTH deletes the bank header and sample body independently (its
  command handler at module offsets 0x0c5c to 0x0d94); PS2RNA releases outstanding ring transfers when a stream closes.
- **Checked** by `run --selftest services` through the generated thunks (module loads, heap and SIF DMA, fileio, cdvd
  with 512 sectors of DATA.CVM against an independent read of the image, pads, the scratch card, the sound kit, ADX
  output, timers).
- **UNVERIFIED** (`iop_services.md`): S-SIF-MODULES (the second SKHSYNTH load), S-IOP-MEMORY, S-FIO-ROMVER
  (`rom0:ROMVER` in the display set-up 0x004f90b8), S-FIO-DIR, S-CDVD-TIME, S-CDVD-BREAK, S-CDVD-SEARCH, S-PAD-TIME,
  S-PAD-DATA, S-MC2-ACCOUNTING (8,001 usable clusters including the root), S-SOUND-PARAMS, S-KIT-OBJECTS, S-RNA-EXEC.

## Graphics: bindings and the renderer

- **The first present** (2026-12-07): after the IOP boot, SetGsCrt (interlace 1, NTSC mode 2, frame), the driver's
  display set-up 0x004e1060 (the register packet at 0x00965770, the VIF1 chain at 0x007b5080, the DMA queue, the double
  buffer), 350 `RasterCreate` calls (344 textures, 6 camera and depth rasters), 86 locks and unlocks (44 uploads), 686
  render state sets, 30 camera updates, 14 clears, 3 `RasterShowRaster` and two flips through the vertical blank
  handler. `run --headless --frames 1` ends there after 919,648,402 EE cycles (3.118 s of virtual time, vertical blank
  187; 0.44 s of host time): 409 commands, no draw. The display mode (PMODE 0x8067, interlaced field mode, frame
  buffers at pages 0 and 140, circuit 2 one line down) is under G-DISPLAY-MODE. The scratchpad channels had moved
  276,240 bytes from and 235,648 to the scratchpad in 94 and 85 transfers.
- **Registers the services answer** (`graphics_bindings.md` G-FLOW, G-INTC, G-DMAC, G-SPR, G-CSR, G-GS-REGISTERS): an
  access the generator proves (by a forward flow, `Analysis::flow_hardware_refs`) is at a constant address of INTC's
  `I_STAT` and `I_MASK`, the DMAC's global registers, scratchpad channels 8 and 9 (copies wrap at every 16 KiB
  boundary), the VIF error masks or a GS privileged register becomes a runtime call, so `sceGsResetGraph`,
  `sceGsPutDispEnv`, `sceGsSyncV`, `sceDmaPutEnv` and `sceDmaPause` stay translated. Of the census's 1,253 sites, 280
  in 50 functions stay stops: the IPU and its channels (never reached: Sofdec is bound at its API), the GS paths of
  bound functions, the two SIO sites of the bound serial write.
- **What is bound:** the RenderWare driver's DMA queue (runner 0x004d4350, vertical blank handler 0x004d47f0, the
  reset 0x004d6b10), the game's scratchpad copy wrappers (0x00580f10, 0x00580fe8, 0x00581070), libdma (`sceDmaReset`,
  `sceDmaSend`, `sceDmaSendN`, `sceDmaRecvN`, `sceDmaSync`), libgraph (`sceGsPutDrawEnv`, `sceGsSyncPath` native,
  `sceGsResetPath` resets VU1 control state, `sceGsSetStoreImage` observed and `sceGsExecStoreImage` native for read locks), the IPU reset 0x00500a20 empty.
- **The RenderWare driver** (`renderware.tsv`): the device is at 0x0077f0f0 (gamma 1.0, `fpSystem` 0x004e2b70,
  `fpRenderStateSet` 0x004d6b90, `fpRenderStateGet` 0x004d78b0, Im2D and Im3D slots filled at run time); its 28
  standard functions are the table at 0x0077f010 in RenderWare 3's id order. The queue and packet buffer (0x004d4000 to
  0x004d6b60; queue functions 0x004d4350-0x004d6250) are the driver's, not Atlus's. The raster's width, height and depth
  are at +0xc, +0x10 and +0x14; create and destroy take the raster in a1 (0x004db370, 0x004dd2f4). Observed: the raster
  create, destroy, lock, unlock and palette lock and unlock functions, the render state setter and the three camera
  functions (G-RW-RASTER, G-RW-LOCK, G-RW-STATE, G-RW-PALETTE, G-RW-CAMERA). A write unlock copies the pixels into the
  draw list; a palette unlock records a CreatePalette and an Upload. RasterRender, RasterRenderScaled and
  RasterRenderFast (0x004e53e0, 0x004e6d60, 0x004e8610: raster and position pointer, plus the current camera raster's
  offset at gp-0x4200) stay translated.
- **The camera functions** (G-RW-CAMERA): about ten begin and end update pairs and four clears a frame (before the
  first movie 319 colour clears: 251 to 0x80000000, 68 to 0). `CameraClear` clears the camera's frame and depth
  targets, keeping all 32 depth bits; `CameraBeginUpdate` records the targets.
- **Who builds the packets** (G-PACKET-OPEN, G-HELPERS, G-QUEUE, with the counts): the driver's packet close
  (0x004d4df0) and three packet opens (0x004d59d0, 0x004d54e0, 0x004d5fe0) are observed and their callers ranked. Before
  the first movie every builder was the driver's own or one of two helpers, 0x004ec100 and 0x004f1020, which the camera
  functions and the engine's Im2D and drawing functions run, told apart by their caller (`rw_helper_enter`); the 320
  opaque transfers of those 314 frames were all the queue runner's, the buffer closing once a frame in 0x004d53f0.
  Packets are never read (DESIGN.txt section 4), so "nothing else is in them" rests on call counts and pictures:
  UNVERIFIED strictly. The display set-up's two packets were read once by hand: a start-up clear of the first 1,024 x
  1,024 pixels and the driver's default GS state, which `GsState`'s defaults follow (G-GS-DEFAULTS); the double
  buffer's second draw environment is decoded into `state2` (G-DRAWENV-2).
- **The renderer** (`src/render/`, `render_rules.md` R-FORMATS): Direct3D 11 on a render thread. Frame and depth
  buffers are `R32_UINT` textures holding the GS's own words, and the whole GS pixel pipeline is one pixel shader on
  rasterizer-ordered views, in the GS's integer arithmetic; indexed textures are `R8_UINT` with a palette texture.
  FXC compiles the HLSL at build time; every shader and state is created and warmed in `Renderer::create`. This
  changed DESIGN.txt section 4's "render targets are 16-bit float": the exact path came first, and a fixed-function
  mapping is added only where proven bit-exact against it. The device needs rasterizer-ordered views (the RTX 5060 Ti
  and WARP have them); the copy-of-the-target fallback is not built.
- **`run` options:** `--screenshots <n,n,...|last>` and `--screenshot-every <n>` (`frame_NNNNNN.png` at 4:3, 640 x 480
  for 640 x 448, and `_native` at 1x; identical across runs on one device), `--input <file>` (port 1 follows
  `src/system/input_script.h`: `<frame> press cross start for 3 frames`, `hold up`, `release all`, `stick lx 255`;
  frame N is the frame the Nth present shows), `--stop-on-opaque` (stop `opaque_transfer` names the caller of the next
  GS packet transfer nothing accounts for), `--no-render`, `--warp`, `--d3d-debug`. The report's graphics section has
  the `renderer` block, packet builders and opaque senders, `engine_device_words`, `unmapped_render_states`,
  `unknown_texture_rasters` and `adopted_rasters`. `run --selftest render` writes a test card
  (`data/local/screenshots/render_testcard.png`).
- **The 2D drawing:** Im2D's four functions (RenderPrimitive, Line, Triangle, Indexed; their slots in the engine
  instance at 0x00960098 are what the driver's open fills), the raster upload 0x004efa00 (G-RW-RESIDENT), SHADEMODE and
  VERTEXALPHAENABLE (G-RW-VERTEXALPHA), rasters at the next powers of two (G-RW-POW2), and the indexed raster flags
  PAL8 0x2000 and PAL4 0x4000 (step 4 had them swapped and every indexed texture was noise). Every 2D screen of both
  openings is Im2D plus the bound upload; `--stop-on-opaque` never named an Atlus 2D builder. Im2D colour is scaled 128
  / 255 (G-IM2D-COLOUR) except for untextured quads, which take full vertex colour (the Dark Hour note). Blend and
  alpha test follow the driver's register images (G-RW-BLEND), which supersede G-BLEND-UNMAPPED and the blend half of
  G-RW-VERTEXALPHA.
- **Tartarus minimap:** The floor tiles advance by 18 pixels. The game draws a 19-pixel quad
  for each, rotating the same artwork for different corridor directions. The Im2D vertices carry
  Q = 1/100. Discarding Q made flipped tiles sample transparent padding and shifted the walls by
  one pixel. G-IM2D and R-SAMPLING keep the driver's texture coordinates and their GS precision.
  Higher frame rates also move the tiles by fractional pixels. The [renderer](render_rules.md)
  now moves the texture samples with each tile. See the [Thebel 2F check](frame_rate.md#coverage-and-limits).
- **Palettes** (G-RW-PALETTE, G-RW-PAL-CSM1): the driver copies the entries verbatim (0x004f0c70); the game's palettes
  already hold the GS's 0 to 0x80 alpha, and values above it survive. Halving the alpha (step 5's first rule) dimmed
  every blended indexed texture. The map and character textures' 256-entry palettes are CSM1-ordered like their pixels;
  linear uploads speckled them.
- **Portraits** (G-RW-ADOPT): the Atlus sprite code fills RwRasters itself (only the first of its array comes from
  RwRasterCreate), so the 512 x 512 portraits had no texture handle and drew as grey quads; the bindings take such a
  raster from its own header (20 by 4/7). Yukari's portrait matches the reference (13:03).
- **Texture state** (`graphics_bindings.md`): a raster's RGB texture mode is honoured (reading the display buffer's
  alpha erased the encounter transition), and a material's authored mip levels and trilinear filter with its LOD bias
  are used (the classroom reflection note).
- **UNVERIFIED** (`render_rules.md`, `graphics_bindings.md`): R-COVERAGE, R-COLOUR-ROUND, R-TFX, R-TEXA, R-SAMPLING,
  R-FOG, R-ATEST, R-DATE, R-BLEND, R-ZTEST, R-FB16, R-PRESENT, R-POINT-LINE; G-INTC, G-DMAC, G-SPR, G-CSR (revision
  0x1B), G-PRESENT, G-TRANSFER-TIME, G-QUEUE's command names, G-RW-RASTER, G-RW-STATE, G-RW-CAMERA, G-RW-LOCK,
  G-PACKET-OPEN, G-GS-DEFAULTS, G-IM2D-COLOUR, G-RW-POW2, G-RW-RESIDENT, G-RW-VERTEXALPHA.

### Thebel 2F in widescreen

On 2026-12-30 a headless run loaded slot 3 (4/23), spoke to Mitsuru in the lounge,
entered Tartarus and cleared the five original Shadow groups on the first combat floor.
1F is the entrance. The party returned to the field after each result.

| Battle | Start | Result | Field | Groups on return |
| --- | --- | --- | --- | --- |
| 1 | 7416 | 8244 | 8887 | 4 |
| 2 | 9156 | 9754 | 10239 | 3 |
| 3 | 10618 | 11553 | 11985 | 2 |
| 4 | 12142 | 12407 | 12583 | 1 survivor and 1 replacement |
| 5 | 12936 | 13824 | 13994 | 2 replacements |

The five initial enemy tasks (0x0044aaf0) started at tick 6388. Tracking their positions
distinguished returning groups from new ones. The scheduler at 0x001d32a0 checks the count
at gp − 0x4a64 against the floor minimum from 0x001d76e0. For 2F that minimum is two.
The scheduler called for replacements at 12581 and 13992 before control returned.

The date jumped at 5098 during the transition and the HELP arrow shifted at 5354.
The Dark Hour fade also left two uncovered strips at the entrance. At tick 5099
the left seam at x = 107 ran the full height of the picture. Scaling the fade
from its centre covers both edges from the first frame. All 114 sampled 4:3
frames matched the previous build byte for byte.

At 11011 a passing HP bar pulled the party 107 columns left. At 11014 the bar and
damage digits moved to the right with the party. After the fix, the party stays
right and the bar and digits share the projected X (458.4 at 11011, 477.8 at 11014).
At 8590 the left Shuffle Time card and its selection ring now agree within one column.
See [G-WIDE](graphics_bindings.md) and [R-WIDE](render_rules.md).

Both native and displayed images matched the pre-change 4:3 run byte for byte at
77 sampled ticks. At 2× widescreen, `--fps 60 --fps-from 7360 --frame-audit 7360
--check-timing` produced 6,600 extra frames through tick 14009 with no timing differences.

A continuation opened Skill after battle 5. At 1× the three HP bars showed
42, 17 and 33 filled columns out of 76 at tick 14160. After Dia at 14260
the first bar filled and its SP bar fell from 76 to 70. Previously all gauges
looked full. The widths now agree with 4:3, including Revival Bead and Medicine
in Item after battle 8. Battle 9 raised Orpheus to level 3. Across 160 frames
of stat gains the labels, digits and bars kept their original spacing. The
bars and labels previously sat 107 columns too far right of the digits.
All 29 sampled 4:3 frames matched the earlier build byte for byte. At 2×
and 60 FPS from tick 14013, timing matched through tick 22020 with 7,964
extra frames.

To replay, use `run --headless --card-seed data/local/cards/user-20261209 --input <pad-file>
--ticks 14009 --seconds 600 --widescreen`. Start with `data/local/input/tartarus_entrance.txt`
through 2650, inserting a second Down at 1440 for two ticks. Append the following inputs
in time order. Each stick entry gives the tick and X,Y.
Press buttons for two ticks. Ranges include both ends and give the interval after the slash.

| Scene | Left stick | Cross | Other buttons |
| --- | --- | --- | --- |
| Lounge | 4300 171,249 · 4333 38,218 · 4360 38,38 · 4370 128,128 · 4373 218,218 · 4400 38,218 · 4428 38,38 · 4438 128,128 · 4441 38,38 · 4452 218,38 · 4458 128,128 | 4465, 4527, 4585, 4656, 4725 | Down 4572 |
| Entrance | 5520 198,3 · 5640 128,128 | 5300–5390/30, 5647, 5716, 5762, 6052–6982/30 | — |
| 1 | 7110 128,0 · 7143 37,37 · 7206 255,128 · 7261 37,218 · 7372 12,75 · 7398 128,128 | 7396, 8071, 8505, 8543, 8639, 8760–8976/24 | Triangle 7646 |
| 2 | 9015 218,37 · 9060 128,0 · 9107 218,37 · 9124 200,22 · 9137 128,128 · 10160 128,128 | 9136, 9633–10065/54, 10160–10304/24 | Triangle 9311 |
| 3 | 10385 37,218 · 10545 26,206 · 10598 88,249 · 10604 128,128 | 10602, 11050–11600/55, 11618–12002/24 | Triangle 10799 |
| 4 | 12023 12,188 · 12103 37,218 · 12124 128,128 | 12122, 12528–12768/60 | Triangle 12302 |
| 5 | 12818 144,255 · 12917 128,255 · 12922 128,128 | 12920, 13218–13826/32, 13867–13963/24 | Triangle 13081 |

## Text and events

- **Dialogue text** (R-REINTERPRET-T4, R-REINTERPRET-T8): the font code 0x003b3f90 locks each 32 x 32 glyph raster
  (PAL4, depth 4, flags 0x4504) raw (mode 9, rwRASTERLOCKRAW) and writes the 4-bit pixels through a 128-halfword table
  at 0x006a28f0 that is the GS's PSMT4 layout seen through the half-size PSMCT16 upload the driver makes of every 4-bit
  raster (0x004efa00; the level-zero paths 0x004efd70 and 0x004f01d8 halve width and height). `render/gs_layout.h`
  converts raw rasters at the unlock and the residency upload; a plain write lock gives linear pixels, which is why
  every other texture was right. The table matches the layout for all 1,024 texels (its 64 words checked against the
  disc); the PSMT8 layout is recalled and UNVERIFIED, and no raw 8-bit lock has happened yet. `P3FES_DUMP_UPLOADS`
  writes raw uploads.
- **"Press Any Button" is not stuck.** With the opening skipped at frame 400, cross, circle, start and square leave it
  at the same frame whatever the press length; a press before about frame 620 lands in the logos and restarts them. The
  pad reader 0x00103110 reads the 4-byte digital frame (8 bytes in modes 0x73 and 0x79), buttons from bytes 2 and 3,
  active low. The name entry ignores start until a first-name letter exists (its "End" is enabled then).
- **Skip opening** (optional, `run --headless --skip-opening`). The game root waits for BootupCheckMemcard
  (0x00188690) at 0x00266220 before creating the opening task through 0x002663c0. At 0x00265d84 the
  translator can request OP_TITLE (0x00266a20) in place of OP_LOGO (0x00266cb0) and enter state 6 at
  0x00265d8c. This is the same request and wait state as 0x00265254–0x00265260 after the opening movie.
  The game still waits for the artwork, starts the title animation and music, and handles input. The option
  is consumed once per run. The idle replay calls 0x00266cb0 separately at 0x0026603c.
  In a headless check both paths ran the card task for 63 ticks and completed two GetInfo commands.
  With the skip enabled the first title textures appeared at present 72. A full scratch card kept the
  warning up until the player chose to continue, then the title loaded. The idle replay still ran after
  1,349 title updates. Both campaigns entered their story movies, and `--fps 60 --check-timing` passed
  through The Journey menu.
- **Title menu timeout.** The title task at 0x00265030 compares its idle counter at offset 0x4524 with 450
  at 0x00265318 (Press Any Button), 0x00265838 (campaign selection) and 0x002653e0 (The Journey and
  The Answer menus). The translator changes those comparisons to 1,349 original updates, the first whole
  tick at or after 45 seconds at 30,000/1,001 Hz. The game's input resets and transition into the opening
  sequence are unchanged. In headless runs, `--frame-audit` showed 1,348 consecutive repeats after the first
  increment at each site. Moving the selection started a fresh countdown. On all four paths the opening
  movie replay moved 899 ticks later, with the first playback unchanged. The Journey also passed
  `--fps 60 --check-timing` through the transition.
- **The scripts** (local, `data/local/input/`; menus take one press per `press ... for 1 frames`):
  - `new_game.txt` reaches NEW GAME by present 1,700.
  - `journey_text.txt`: The Journey's NEW GAME, the new-features text, Load Data (circle), "Continue the game without
    transferring any data?", the butterfly and city movies, the contract's name entry (eight letters in the last name
    move on to the first name; start is End), "Proceed?", a movie, the dormitory with the calendar (date, "Late
    Night", moon) and Yukari's dialogue and choices.
  - `answer_text.txt`: the campaign select's second entry opens a title menu whose NEW GAME is dimmed (the real game
    wants a cleared Journey save) but still starts; down at the select, down and cross at the menu, then cross every 90
    frames plays the intro movies, Junpei's and Aigis's dialogue and the calendar (3/31 W, Evening).
  - `journey_to_lobby.txt` (`--seconds 400`): the 4/7 dormitory room at present 28,800, the walk-to-school movie from
    about 29,500, the school's main lobby (Gekkoukan's, not the dormitory's) at 36,500.
  - `tartarus_walk.txt` with `run --card-seed`: LOAD GAME, file 2 of the owner's saves, Tartarus's 1F Entrance.

  Screenshots of the openings are in `data/local/screenshots/step5_text/` and `step5_3d/`.

## RenderWare 3D

Rules in `vu1_programs.md` (V-…), `graphics_bindings.md` and `render_rules.md` R-MESH; code in
`src/system/rw_pipelines.cpp`, `src/render/shaders/vu1_ps2all.hlsl` and its model `src/render/vu1_model.h`.

- **How it reaches the screen** (G-PS2ALL-BRIDGE, V-PS2ALL-TRANSFORM, R-MESH): every pipeline that draws ends in the
  stock bridge 0x004a0e00 (`renderware.tsv`: node definitions, callback sets by their order, UNVERIFIED names, the pipe
  data's layout). `ps2all_record` records each mesh as a `DrawMesh` from the RpGeometry's standard arrays, decoded once
  and cached by a hash of their sources (806 decodes for 937,515 draws in the first run); the vertex shader transforms
  it with the atomic's frame, the camera's view matrix and projection and the GS depth `zScale / z + zShift`; D3D11
  clips at the camera's near and far planes. No VIF code or packet is read. The list's mesh count is 32 bits
  (`Command::d`).
- **Projection.** RenderWare's view matrix already maps the view window to 0 to 1 and flips y. Applying the window
  again had magnified the 3D about 2.4 x 3.2 times (116 of 209 meshes off the right edge, 6 of 77 after). The
  [projection loops](vu1_programs.md#depth-at-integer-boundaries) round each operation that contributes to depth.
  The shadow camera has no divide and incorporates the depth shift in the translation on its direct path.
- **Lighting** (V-PS2ALL-LIGHTING): RenderWare's lights in the current world, reached through the world at 0x00960074
  (an earlier memory scan for RpLight objects found none and was wrong). Ambient and directional lights add to the prelit colour of lit
  geometry (575,736 of 591,514 meshes in the Journey run). The material colour is scaled by 128 / 255 / 255 for a
  textured draw and 1 / 255 for an untextured one (untextured walls had been at half brightness), and each vertex's
  light is capped at 255 before it (the school entrance note). The binding collects point and spot lights
  from the intersecting sectors, counting a shared light once per mesh. The shaders apply distance falloff
  and the hard or soft cone in model space after skinning.
- **Textures and fog.** `rpGEOMETRYTEXTURED2` without `rpGEOMETRYTEXTURED` is textured (V-PS2ALL-UV).
  The camera update at 0x004eec20 supplies the fog constants. The [fog loops](vu1_programs.md#v-ps2all-fog)
  apply the scale and limit the range at different steps depending on projection and clipping.
- **MatFX** (V-PS2ALL-MATFX): the six bridges of the table at 0x006b4ee4 (0x00472970, 0x00472270, 0x0046e170,
  0x0046c5b0, 0x0046cd90, 0x0046d6f0), first bound as an experiment, are MatFX's PS2 bridges by effect type (0 none, 1
  bump, 2 environment, 3 bump and environment, 4 dual, 5 UV transform, 6 dual with UV transform); each effect slot
  caches its pass's ALPHA, FOGCOL and TEST. The dual pass draws the second texture with the second coordinate set in the
  GS's second context: the dormitory room's light maps (`f007_002_k1` to `k3`) and shadow maps, the lobby's floor
  emblem, the light on the entrance's floor and lockers (82,649 dual passes in the Journey run). The bump bridges
  0x0046c5b0 and 0x0046d6f0 are RenderWare's code linked whole; the disc has no bump-map material.
- **Environment maps** (V-PS2ALL-ENVMAP): effect 2's additive second pass, its coordinates from the normal through
  the environment matrix as the program group at 0x006d16d0 computes them (constants at 0x006b5150). The dormitory's
  env materials are drawn off screen on the Journey's path (presents 25,956 to 26,274 and 28,346 to 29,510); in The
  Answer the dormitory window gets a faint sheen from present 5,156 to 13,263 (no reference catalogued).
- **Blend and culling:** the bridges' own blend (V-PS2ALL-BLEND: ABE when the material alpha is not 255 or the texture
  has alpha, ALPHA_1 from the render state, CLAMP and TEX1 from the RwTexture); the game's cull mode is honoured.
- **Skinning** (V-PS2ALL-SKIN, vertices with no weight unverified) uses `skin_vertex` and the matrix cache
  RenderWare's skin set-up 0x0046b510 (observed) fills, uploaded once per set-up. The five skin stubs (0x00472130 to
  0x00472230) upload a bone palette with 0x0046b8e0 and call the stock bridge. 672,490 meshes are skinned in the
  Journey run. The shader blends the bone matrices before applying them to each vertex.
- **The protagonist's field shadow** (`vu1_programs.md` "the field shadow"; G-RW-IM3D, G-RW-CAMTEX, G-RW-DATE): each
  frame a parallel 128 x 128 shadow camera renders the protagonist into a camera texture raster; three Im2D quads mask
  it (the legs get an alpha gradient through the destination alpha test); one Im3D draw, projected by the game, lays it
  on the floor. Im3D's bridge 0x004a2790 is recorded by `im3d_record`; the raster is read through the camera's target
  at its own size; TEST_1's DATE and DATM (set with the register setter 0x004d7f60) are kept. The shadow lies at the
  protagonist's feet and fades upward, as in the owner's reference; the other students have none there either.
- **Battle:** the static stage is leaf `RpWorldSector`s through the PS2All bridge (setup 0x004a4060), Mitsuru's radio
  display three `Rt2dPathFill` fills, the All-Out Attack's smoke and words particle tanks (`vu1_programs.md`, "Battle
  world sectors and 2D path fills" and "Battle particle tanks").
- **Diagnostics** (off unless set): `P3FES_PIPE_DUMP`, `P3FES_PIPE_DEEP` (pipe data), `P3FES_PS2ALL_DEBUG` (meshes in
  red), `P3FES_DUMP_DRAWS_AT=<present>`, `P3FES_EXT_DEBUG` (MatFX data), `P3FES_TEX_DEBUG`, `P3FES_IM3D_DEBUG`,
  `P3FES_NO_ENVMAP`, `P3FES_NO_IM3D`. The report counts `ps2all_bridge_index`, `ps2all_dual_passes`,
  `ps2all_bump_passes`, `ps2all_uv_transformed`, `ps2all_blended`, `ps2all_opaque`, `ps2all_bone_sets`, `ps2all_point_lights`,
  `ps2all_spot_lights`, `ps2all_soft_spot_lights`,
  `skinned_draws` and `bone_uploads`.

## Audio and movies

- **The mixer** runs at 48 kHz. It combines the streams, voices and two Hall returns in whole numbers,
  then converts the result to floats for the audio device. Recording and live playback use the same levels
  before user volume. The [audio audit](audio_accuracy_audit.md#verification-on-the-rebuilt-release) records
  the old and new levels in both stories and Tartarus, including a loud passage in The Answer.
  The [first pitch and volume update](audio_accuracy_audit.md#the-first-pitch-and-volume-update) now runs when the
  note starts, including any slide due at the same time. The [echo calculation](audio_accuracy_audit.md#echo-arithmetic-on-two-consoles)
  matches all 3,423 recorded values in eight short SCPH-30001 tests. A full Hall decay still needs a console recording.
  The check of [all movie audio timestamps](audio_accuracy_audit.md#every-movie-audio-timestamp)
  found no gaps across the 41 soundtracks.
  `Mixer::pull` runs without allocating, blocking or logging. The movie players use slots 16–19.
  The [mixer rules](audio_rules.md#the-mixer) cover the clock, command order, bank transfers and stream gaps.
- **ADX through PS2RNA** uses the translated decoder's samples as they reach the output ring. The play switch
  starts playback at the stream's rate. The driver converts 24 kHz to 48 kHz and applies the handle's
  volume and each channel's pan. The game reads the consumption counter. See [A-RNA-PCM](audio_rules.md#adx-through-ps2rna).
- **The sound kit** turns effect sequences into voice commands at the periodic kit update. Its two groups of
  24 voices decode PS-ADPCM, interpolate with four Gaussian weights and apply the envelope, pitch and volume.
  The kit respects the requested core and separates direct sound from echoes. Retiring the headers ends the
  sequence while sounding voices can play on. A recording's end and loop flags control playback within the
  uploaded bank. See [the voice rules](audio_rules.md#voices-ps-adpcm-and-envelopes).
- **The kit's files** use SCEI chunks. Each 50-byte Setb tone stores its envelope at +14 and +16.
  `90 hi lo velocity` triggers tone `hi * 128 + lo`. `A0` releases it. Effect times are in milliseconds.
  `run --selftest audio` plays the 372 loose and 927 packed effect sequences. COMSE 0/10 plays its pair of
  triggers 23 times. The separate MIDI bank has 29 splits and 17 sequences with 59 notes. See
  [the bank and sequence formats](audio_rules.md#the-bank-and-sequence-files).
- **Movies** (`movies.md`): Sofdec's player is bound at the ten mwPly functions the game calls (`mwply_*`,
  `src/system/movie.cpp`). FFmpeg 8.1.3 demuxes the disc stream and reconstructs MPEG pictures with
  [PS2 rounding](movies.md). The worker decodes stereo ADX with CRI's predictor. Its pictures reach the
  game's work area as RGBA8. The game's upload (0x00191d70) and Im2D strip display them.
  The mixer starts at the first picture's scheduled time and prepares repeats in advance (M-AUDIO). The first movie is
  `VOL:P3CTOP2.SFD` (2,670 frames, 4,276,272 audio sample frames, 640 x 448, 29.97 fps), the title's
  `VOL:P3CTOP.SFD`. The start wrapper 0x001023f0 is observed for the full path (M-PATH); binding it empty in an
  experiment did not avoid the IPU, which the decoder initialises when the player is created, so a movie can be skipped
  only by binding the player. `p3fes-tool movie --file <path> --frames a,b` writes frames straight from FFmpeg.
- **Movie audit (2026-12-07):** all 42 files decode (107,893 pictures, 171,599,441 audio sample frames); each matches
  its indexed size and MPEG version; the 41 audio tracks match their ADX header lengths exactly (packet boundaries
  explained the former multi-track counts; `census --movies`). Playback follows the selected archive and advances on
  status-only polling.
- **UNVERIFIED** The [remaining audio questions](audio_accuracy_audit.md#what-still-needs-a-recording)
  include overload, the absolute timer phase and late echoes. Movie uncertainties
  include M-CLOCK (100 ms preparation and late frames), motion prediction, final display,
  M-STATUS beyond what the game reads and M-FIT.

## CPU and movie accuracy follow-up

The [31 December 2026 measurements](cpu_media_accuracy_audit.md#results-after-the-fixes) cover all 42
disc movies. Every decoded channel value matched the translated stereo routine. The picture path
matched 768 PS2 color test pixels and 4,608 pixels from five compressed test slices. The SDK cleanup
reached KExit with the supplied status after all 48 mapping calls. VU control reads, resets and forced
breaks now follow the [measured cases](kernel_semantics.md#vu-control-registers). The game's own
[fade settings](cpu_media_accuracy_audit.md#playback-and-decoder-status) explain the ten remaining
title pictures. The time from a start request to visible playback still needs a console measurement.

## Play: window, input, settings and cards

- **What is built** (`src/play.cpp`, `src/ui/`, `src/system/pacer.*`, `memcard.*`, `console_clock.*`,
  `audio_source.*`, `live_pad.h`): `p3fes.exe` shares `p3fes_core` and the generated guest library with `p3fes-tool`
  (which links no SDL3). The main thread owns the SDL3 window and events; the EE thread runs the guest
  (`system::run_program`, no watchdog); the render thread draws the lists and, as the renderer's `FrameSink` (calls
  before and after each list, idle every 8 ms or at once while the settings are open, closed; the presenter is
  `ui/presenter.cpp`), composes the window: the presentation pass into a 4:3 texture, a pillarbox pass into a DXGI flip-model swap chain (3 buffers, tearing when
  VSync is off), Dear ImGui, Present. After a stop the presenter keeps the last image, so the stop shows over it.
- **Pacing** (K-PACE, K-PAUSE, K-FRAME-RATE): `p3fes --smoke-test 30` holds 59.94 blanks a host second with no hitch.
  The game runs on under the overlay (2026-12-10): `--smoke-test 20 --smoke-overlay 3` holds 59.94 blanks a second with
  the settings open (`blanks_per_host_second_while_open`) and composes the same presents (412 against 413) and sound as
  a run without it. With the settings open the presenter composes once a refresh (2026-12-18): `--smoke-test 15
  --smoke-overlay 0` on the 144 Hz reference display gives 142 compositions a host second while open
  (`compositions_per_host_second_while_open`), 261 game presents against 262 without the overlay, and 59.94 blanks a
  second with no hitch (154 a second with VSync off, held to the refresh by a timer). The swap chain's wait for a slot
  is bounded by a high-resolution timer: a plain wait follows the 15.6 ms system tick and ended early, skipping frames.
  Restart boots a new run in the same process on the window's device (K-RESTART; `--smoke-restart <seconds>`).
  Such a test ends with the settings still open, as a player who presses Quit does, and reports how long the game took to
  stop (`stop_ms`). The render thread lets any other thread that needs the renderer go first (`yield_context`), since the
  settings leave it no pause of its own.
- **VSync never holds the game** (2026-12-09): the presenter polls the swap chain's frame latency waitable object
  before each composition; a frame the display is not ready for is skipped (`frames_skipped` in the smoke report) and
  the newest image composed at the next list or idle tick. Before, a slower display would have held the render thread
  in Present and, through the submit queue, the game. `P3FES_SYNC_INTERVAL=2..4` presents every second to fourth
  refresh (on the 144 Hz reference display, 4 gives 36 Hz: 59.94 blanks a second, 415 frames composed in 20 s, 1
  skipped).
- **Input** (`ui/input_map.*`, pure, `run --selftest input`; `ui/input_device.*`, SDL): keyboard and the first gamepad
  become port 1's frame in one atomic word that `scePadRead` answers from (S-PAD-LIVE), the round stick gate stretched
  onto a DualShock 2's square one because the game runs only at a stick length of 125 of 128 (S-PAD-STICK). Rumble
  reaches SDL's two motors (S-PAD-RUMBLE-LIVE, UNVERIFIED). Both devices are remappable with PlayStation labels or
  positions, a trigger to any of the 16 buttons; Esc and the program's own keys (F1, F3, F9, F10, F11) are refused. What
  is held when the settings close is not the game's until it is let go (`input::withhold_held`). ImGui hears key and
  button releases, the focus and gamepad changes while the settings are closed too.
- **Settings** (`ui/settings.*`, `data/user/settings.json`, `run --selftest play`): display (mode, monitor,
  VSync, window size), system (time zone, date format, 12 or 24 hours), enhancements (the Original switch, the
  frame rate, internal resolution, filters and widescreen), audio
  (volume, device), controls (labels, rumble, dead zone, 24 bindings). A missing file is the defaults; values are
  clamped; unknown keys are ignored; saving writes a temporary file and renames it; a change is applied by the main loop
  and saved a second later. A file that cannot be read gives the defaults and is kept as `settings.json.bad` at the
  first save. The renderer takes scale and filters at the next draw list (R-SCALE, R-FILTERS).
  The game takes widescreen at its next present (G-WIDE).
- **System configuration** (K-CONFIG, K-OSD-LAYOUT): the executable asks the console for neither the clock nor the date
  notation (no `sceCdReadClock`, S-CDVD-API; no syscall 110 or 111). The time zone reaches `GetOsdConfigParam`
  (language English and 4:3 fixed) and card entries carry host local time in play, 2007-01-01 headless. The date format,
  12-hour clock and daylight saving have no consumer in the executable.
- **Memory cards** (`memory_cards.md`, `run --selftest cards`): in play both slots are formatted cards in
  `data/user/memcards/slot1` and `slot2` (S-MC2-PERSISTENT); the overlay lists saves with their icon.sys titles
  (Shift-JIS through code page 932), imports and exports .psu files and raw card images, and deletes saves. The .psu
  layout is recalled from the public tools' descriptions (nothing is downloaded) and UNVERIFIED; the round trip and
  refusals are checked. Since the system audit an import credits the space it replaces and keeps the old save on
  failure, and times survive export and import.
- **Audio device** (`ui/audio_device.*`, `system/audio_source.*`): an SDL3 stream (48 kHz, stereo, float) pulled from
  `system::pull_audio`; the mixer connects with `system::set_audio_source(fn, user)` and disconnects with a null
  function (the call returns when no pull of the old source still runs). `run --selftest play` replaces one source by
  another 2,000 times under a pulling thread: no buffer mixes two sources and no pull outlives its source. A device
  named in the settings that is not connected leaves the default playing. SDL moves a default stream to the new default
  itself, but keeps a named device's stream running in silence once it is unplugged, so the main loop looks at the
  device again on SDL's added and removed events and at each change of the settings (`AudioOutput::outdated`).
- **Graphics device loss** (a driver update or reset; `Presenter::device_works`): the presenter asks
  `GetDeviceRemovedReason` before each composition and after a failed present. The main loop then ends the run and asks
  in a system message box, since the window can show nothing, whether to restart; `Presenter::lend_device` drops the old
  device with all that was made on it and the next renderer makes a new one. Checked with the real renderer and
  presenter on a hidden window and a faked reason (Direct3D 11 has no call that removes a device), never with a real
  loss. Other renderer errors appear as a message (`FrameSink::failed`).
- **RetroAchievements** (`ui/achievements.*`, rcheevos 12.5): the blanks drive `rc_client_do_frame`; while no game runs
  the main loop calls `rc_client_idle` once a second so that waiting unlocks still sync, but never for a game whose
  activation is queued: it would read memory outside a frame and disable every achievement. `rc_client_destroy` and
  `rc_client_logout` crash while a "game completed" event is pending (`rc_client_raise_mastery_event` reads the game
  that `rc_client_unload_game` has just cleared), so the client is reset first. Checked offline against canned answers.
  The User-Agent carries the release (`ui/version.h`).
- **Installer** (`ui/installer.*`, `p3fes --install`): copies the image while hashing it (the original is never
  written), explains a file that is not a disc image, a different game or region (from the boot file: SLES European,
  SLPM and SLPS Japanese, SLUS another American game), a wrong size, a hash that differs and a full disk, then runs
  `selftest`, `extract`, `census` and `recompile --stage all` as child processes. Tested against a 6 MiB dummy file
  (`--copy-only` copied it; the checked run refused it with "not a usable PS2 disc image"); the wrong-region and
  wrong-game messages are not exercised (no such image is at hand).
- **Overlay title bar** (2026-12-10): the settings window draws its own title over ImGui's empty one: the project icon,
  "New Moon" in the headings' font and "Settings". The icon is the executable's own (`ui/app_icon.*` reads p3fes.rc's
  RT_GROUP_ICON; the images are 32-bit BMPs), taken from the smallest image at least as large as 1.4 em, area-averaged
  to that size in pixels and drawn texel for pixel (24 px, the ICO's own 24 px image, at 100 % scale).
- **Captures** (`ui/capture.*`): F9 copies the next list (`draw_list.json`, `vertices.bin`, `frame.png`, written by a
  thread of its own); F10 writes a performance capture. Until a key is pressed they cost two relaxed atomic loads a
  frame.
- **Own choices for the owner to review:** F11, Alt+Enter and the controller shortcut (the Guide button, or Back +
  Start + L1 + R1); F1, F9 and F10 are DESIGN.txt's.

## Visual parity

- **References** (`references.json`): the first catalogued video is a capture of the game on a real PlayStation 2 (EWA
  Gamesroom, "recorded on original hardware via ELGATO game capture HD", 720p, the 4:3 picture stretched to 16:9),
  with frames in `screenshots/references/`. The capture is about 1.27 times brighter than the game (measured on the 2D
  banner); allowing for it, the lit school hallway is within about 20%. The owner's frames are in
  `data/local/references/user-2026-12-07/`.
- **The owner's six reports (2026-12-07)**, each fixed at a software interface (nothing new reads a packet, a VIF code
  or a microprogram):
  1. **The game ran twice as fast** (30 frames a second is the console's). The EE kernel ends an interrupt handler
     chain when a handler returns a negative value: the game's VBLANK gate 0x0019d320, queued first at boot, returns -1
     on even fields, so RenderWare's flip handler 0x004d47f0 and 0x00197fe0 run at every second VBLANK (K-INTC-CHAIN,
     K-FRAME-RATE; the report counts `handler_chains_stopped`). The native kernel had ignored the value (37,000
     presents in 37,231 blanks); now 300 presents take 600 blanks on the title and 600 take 1,202 in the room. The
     pacer was right all along. Scripts keyed to presents still work; movies and loads take half as many presents.
  2. **The stop at 0x002a3a54**: functions hidden behind the engine's named state table ("Function discovery"); the
     owner's path to it was not replayed headless.
  3. **The movie before school did not play.** DATA.CVM has two P3CT003.SFD: `SFD/` (640 x 368, the movie) and
     `SOUND/` (512 x 448, silent), and the player opened the second by name. The full path now comes from the start
     wrapper (M-PATH), and a misfit is judged by bytes and said once per movie (M-FIT). All 1,180 frames play.
  4. **The title screen** drew every 2D draw as source alpha over. The driver's setter keeps images of PRIM, ALPHA_1
     and TEST_1 (G-RW-BLEND): its 6 x 6 blend table at 0x0077ef80, blending also for textures with alpha, the alpha
     test from ALPHATESTFUNCTION. The logo shows; the black ellipse and the box behind "PRESS ANY BUTTON" are gone.
     `P3FES_IM2D_AT=<present>` prints that present's Im2D draws with the register images.
  5. **The room had no textures and no fog**: V-PS2ALL-UV and V-PS2ALL-FOG. It matches the owner's reference.
  6. **Characters stood in the T-pose**: V-PS2ALL-SKIN, first on the CPU, now in the vertex shader.

  The follow-ups found the second coordinate set to be MatFX's dual pass and gave the meshes their own blend
  ("RenderWare 3D").
- **Scene notes** (the captures are the owner's F9 captures):
  - **Dormitory sun shafts, 4/7** (`frame_20261207_204256`, command 123): the 52 triangles of the window shafts
    (`f007_001glow01`, cull mode 2) drew back faces adding light over the front faces (hard white bands); the mesh
    rasterizer honours the cull mode. On the pillar from (520, 115) to (525, 115) of the 640 x 480 picture, red rose 64
    levels in the capture, 3 in the corrected replay (present 28,506) and 4 in the reference (`render_rules.md`).
  - **School entrance lighting, 4/7** (`frame_20261207_210623`, command 96, the tiled floor): the program caps each
    vertex's accumulated light at 255 before the material colour; the shader capped only its output, so the stronger
    blue light carried to the floor and lockers. A 5 x 5 floor patch at (330, 309) (present 30,974 of
    `journey_to_lobby.txt`) averaged RGB (134, 151, 176) in the capture, (119, 119, 117) corrected and (118, 119, 118)
    in the reference (V-PS2ALL-LIGHTING).
  - **Dark Hour shadows, 4/8** (`frame_20261207_221610`): draw 286 paints the effect's red mask, for which the game
    disables RGB writes, and draw 288 uses its alpha to darken a sample of the screen; the untextured quads from draw
    204 take full vertex colour. A 7 x 7 bookshelf patch at (10, 26) at Shuji's "He's still sleeping" averaged (31, 22,
    26) in the capture, (0, 10, 16) corrected and (1, 8, 14) in the reference; the floor at (290, 325) stayed (97, 103,
    66) (`graphics_bindings.md`).
  - **Tartarus battle tutorial** (`frame_20261208_131632`, encounter 0x1d2, Mitsuru's "Takeba has informed me"): the
    game submits 32 floor and wall meshes across four world sectors, which the renderer had read as atomics and
    skipped, and Mitsuru's radio display is a path fill that had no native draw; the encounter now shows the
    checkerboard, the floor emblem, the walls and her portrait with its green scan lines. On the 4/20 2F route the
    encounter transition blends enlarged copies of the field image over it; honouring the raster's RGB texture mode
    keeps the strike, floor and HUD visible. The All-Out Attack (`frame_20261209_154245`) showed only its ring: the
    particle tank bridge now draws the clouds, stars and animated THUMP and WHAM textures.
  - **Classroom 2-F window reflections** (`frame_20261209_161356`): draw 145 adds `f006_003env01` over the panes of
    draw 143. The renderer sampled its 64 x 64 image; the material asks for trilinear filtering of four authored mip
    levels with a bias of -4, which selects 8 x 8 at the replayed distance. On the 4/23 after-school camera turn
    (presents 9656 to 9674) a tracked 5 x 5 patch's largest red change between samples two presents apart fell from 28
    to 10.
  - **The school lobby's floor is plain tiles**, not reflective marble (a reading of a blurred 720p frame); the owner's
    sharper frame showed the protagonist's shadow on the carpet instead, now drawn.
  - **The first-floor hallway** (`lobby_walk_in21.txt`): the clear colour in the right third of the view, where the
    game submits nothing, is correct (Remaining work, item 4).

## Correctness audits

### All of `src/` · 2026-12-22

Read every source file in full, in twelve areas, against the supported ISO's code and data, its IOP sound modules
(disassembled as data) and public documentation. The rules named below hold each result with its source.

| Area | Changed |
| --- | --- |
| Sound | Effects played at half level: 0x3FFF is a voice's full scale (A-VOLUME). Play's mixer follows the EE's clock and recovers from a device gap (A-LIVE). Added the tones' pitch and amplitude modulation, used by 28 of the 465 effect banks (A-LFO), CRI's own 24 kHz conversion (A-RESAMPLE), 32 handles for each player and the kit's voice stealing, release and return codes. |
| 3D and the pixel pipeline | MatFX's dual pass also runs on geometry with one coordinate set. Unevenly scaled atomics are lit through the inverse LTM (V-PS2ALL-LIGHT-SCALE). The textured colour unit is 128.1. Fog, colour and alpha keep the integer part (R-COLOUR-ROUND). |
| 2D | Texture addressing comes from the driver's CLAMP image, which ignores "border" (G-RW-CLAMP). Cameras on 16-bit rasters dither (G-RW-DITHER). |
| Memory cards | An exported image leaves backup block 2 erased, as the console's recovery expects (M-RAW-BACKUP). Saves are flushed before they replace the old ones, and an interrupted replacement is recovered at the next start (M-WRITE, M-RECOVER). Entry times are Japan time. Imports ask before replacing a save. |
| Kernel and timing | A field has 262.5 lines (K-FIELD). `SetVSyncFlag` serves one blank (K-VSYNC). Play seeds the random numbers differently at each start (K-TIMER-SEED). Wrapping title and menu clocks no longer jerk at higher frame rates. |
| Mods | Files of any size can replace those that share an LBA with an empty file. Code patches keep the data beside their code, test a condition once and may detour into 0x003b1360 and 0x0011d6d0. FPC archives and `SERIAL_CRC` names are read. |
| Play window | A lost graphics device, a full video memory and an unplugged sound device are recovered or reported. Closing the settings no longer passes the press to the game. Triggers can be bound. |
| Recompiler and CPU | Five functions reached only through addresses the analysis missed are translated. No instruction result changed. |
| Checks | The VU1 reference machine obeys the branch and field stall rules (V-VU1-BRANCH, V-VU1-STALL). `--vu-check`, renderer errors, missing fingerprints and unknown options fail a run. |

**Results.** All nine runtime suites and the general checks passed. The CPU checks found no mismatch, and
`cpu --signatures` gave the same result as before for each of the 13,008 functions that existed. The three
[VU1 samples](vu1_programs.md#checks-the-reference-machine) passed. The movie benchmark kept its images and audio.
The title, station, lobby and Tartarus images changed by at most 6 of 255 levels, apart from the protagonist's idle pose in
the lobby, which follows the random seed. Their audio changed through the level and the 24 kHz conversion. In The Answer's first fight
(`answer_text.txt`, present 25,400) the red haze gains its second layer, up to 30 levels.

**Not settled.** No exported card image has been read by PCSX2 or a console. The sound levels, the 2D edges and the
dissolve's dither have not been compared with footage. A real loss of the graphics device was only simulated.

### Renderer audit · 2026-12-11

Reviewed all nine files under `src/render`. Read the supported ISO at the indexed executable offsets.
The 1,024 font positions derived from the table at `0x006a28f0` agreed with the published GS layouts.
The two transfer sites at `0x004efd70` and `0x004f01d8` halve both dimensions. The culling setter and
both bridge reads, the two fog calculations and the environment-map constants agreed with the
[renderer rules](render_rules.md). For all 118 VU1 entries, checked the upload headers, 543 chunk
descriptors, their first and last instructions and their load ranges against the extraction and index.
This checks the inputs to the renderer. It does not verify every microprogram's behaviour.

| Files reviewed | Findings and changes |
| --- | --- |
| `renderer.cpp`, `renderer.h` | Fixed scale selection as targets grow, pixel loss when switching aspect ratios, independent colour and depth clears, invalid captures, and a deadlock on readback from frame callbacks. Startup now exercises every shader. CPU totals include measured lists and GPU timings wait for both timestamps. |
| `gs.h`, `shaders/gs.hlsl` | Checked the pixel pipeline against the GS manual and the existing C++ model. Corrected empty mip limits, signed texture coordinates on enlarged displays, region repeats across unequal columns and mixed upsampling and downsampling. The renderer now preserves untouched bits on partial uploads and expands packed 16-bit depth textures on sampling. |
| `gs_layout.h` | Checked all four page layouts against independent [block and column tables](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/GS/GSTables.cpp#L18-L203) and checked the font's 4-bit layout against the ISO. |
| `wide_layout.h` | Checked grouping and anchors. The renderer now places a run using the actual display width and tracks screen copies through mode changes, clears and handle reuse. |
| `vu1_model.h`, `shaders/vu1_ps2all.hlsl` | Compared transforms, depth, lighting, fog, skinning, fills and environment mapping. Cached draws now fall back to the primary texture coordinates when needed. Copies of a mesh get distinct GPU identities in the shared `src/system/draw_list.h`. |
| `png.cpp` | Checked invalid dimensions and null pixels. A synthetic RGBA image round-tripped through the PNG encoder and an independent decoder. |

Both release executables built. The tool passed 273 general checks and 492 runtime checks.
All 134 render checks passed on the RTX 5060 Ti and WARP. Temporary checks on each device
covered all 256 ordered pairs of scale and aspect-ratio settings. All 557 measured lists per
device completed with no skipped draws or D3D11 debug warnings or errors. At 2× resolution
the Tartarus run switched widescreen three times and drew 760 extra frames at 144 fps through
tick 4,500. No draws were skipped and all 72 audited tasks passed the timing comparison.

The title, station, movie, lobby and Tartarus benchmarks at the original settings matched
all 15 image hashes and five audio hashes in the PGO training baseline. The Answer reached
36,500 presents with 6,772,279 draws, no skipped draws and no renderer error.

The [Tartarus VU1 sample](vu1_programs.md#checks-the-reference-machine) again paired
1,384,993 of 1,398,994 vertices. The 14,001 unmatched positions were previously traced to
offscreen geometry. Interpolation precision, ambiguous vertex matches and full console
parity remain unverified.

### System audit · 2026-12-11

Reviewed all 38 files under `src/system`. The executable header, 32 bytes at each of the 148 function
addresses in `platform-bindings.tsv` and 20 bytes around each of the 68 indexed system calls matched the
read-only ISO. All 68 call numbers matched their preceding instructions. The native tables cover all 132
required function names and 55 bound kernel calls. The four kernel patch helpers marked unbound remain
unreachable through their replaced installers.

| Files reviewed | Checks and corrections |
| --- | --- |
| `kernel.cpp`, `kernel.h`, `kernel_calls.cpp`, `timers.cpp`, `fiber.cpp`, `fiber.h` | Checked priority queues, alarms, timer events and context switches. Interrupts now finish the handler chain before selecting a thread. An idle selection uses up the scheduling request. Invalid handler calls stop before changing a thread or its wait queue. See [kernel rules](kernel_semantics.md). |
| `program.cpp`, `program.h`, `watchdog.h`, `guest_memory.h`, `natives.cpp`, `natives.h` | Traced startup, fault reports, timeouts, memory aliases and native arguments. The kernel now validates both vertical blank output addresses before an idle callback can write to them. |
| `services.h`, `cdvd.cpp`, `iop_sif.cpp`, `console_clock.cpp`, `console_clock.h`, `pacer.cpp`, `pacer.h` | Checked clock conversion, pacing, service lifetimes and reads at the last sector. Reads count and copy only available sectors. Aborts, reboots and failed seeks now leave consistent drive and file state. See [disc and file rules](iop_services.md). |
| `input_script.cpp`, `input_script.h`, `live_pad.h`, `pad.cpp` | Releases cancel overlapping timed presses in script order. The live pad reflects the settled mode before the next read and returns to digital mode on reset. |
| `mc2.cpp`, `memcard.cpp`, `memcard.h`, `memcard_image.cpp` | The game's formatter and free-space walk give 8,000 free clusters on an empty card. Preserved the raw geometry, checked shared chains and duplicate names, bounded reads and protected existing folders from scratch cleanup. See [memory cards](memory_cards.md). |
| `audio_source.cpp`, `audio_source.h`, `cri.cpp`, `sound.cpp`, `movie.cpp` | Checked audio handoff, delayed stereo data, sequence ownership and decoder restart. Past playback uses previously queued samples. A bad handle cannot stop another track and failed movie opens stop their audio. See [audio rules](audio_rules.md). |
| `draw_list.h`, `graphics.cpp`, `graphics.h`, `rw_pipelines.cpp`, `frame_rate.cpp`, `frame_rate.h` | Checked scratchpad transfers, render targets, vertex indices and [driver test registers](graphics_bindings.md). Draws now use the game's depth comparison and write mask. [Extra frames](frame_rate.md) preserve earlier clears and restore the camera settings. |

The release tool passed 273 general checks and 492 checks across the nine runtime suites. Another 52
temporary checks exercised interrupt ordering, idle callbacks, the end of the ISO, controller changes,
malformed cards, delayed audio, sequence handles and graphics state. The [Tartarus vertex comparison](vu1_programs.md)
found all 14,001 unmatched positions outside the screen. Every large fog difference had another plausible
match. These checks cannot verify full campaigns or hardware timing. The exact partial-read behaviour and
the error codes for stale sound handles remain unverified on a console.

Both release binaries built. The title, station, movie, lobby and Tartarus benchmarks matched all
15 image and five audio fingerprints from before the audit and from PGO training. The Answer reached
36,500 presents with 6,772,279 draws, 7,772 movie pictures, no skipped draws, no disc errors and no
audio underruns. In Tartarus, switching to 120 fps at tick 4,300 added 90 frames through tick 4,330.
At 144 fps through tick 4,500 the renderer drew 760 extra frames with no skipped draws. Both runs
switched widescreen at ticks 4,304, 4,312 and 4,321. The clock, audio and original-tick draws matched
the reference runs with no timing differences across 72 audited tasks.

### Earlier audits

- **CPU (2026-12-07, all 19 files in `src/cpu`):** five 128-byte reads of the indexed executable matched the extracted
  bytes. Fixed: memory-range, loader, partial-store, alignment and return checks and packed halfword multiplies'
  HI/LO; float exponent-255 results, adder alignment and underflow, multiplier rounding, division, square root,
  accumulator overflow and flags (`fp_semantics.md`); stop and fault reporting. Direct comparisons matched 901 float
  results from public EE hardware fixtures, 36 published float result and flag combinations on an SCPH-75001 and 2,445
  packed-integer cases across 90 forms ([EE and multimedia
  captures](https://github.com/unknownbrackets/ps2autotests/tree/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu),
  [SCPH-75001 capture](https://github.com/PCSX2/pcsx2/pull/15228)). Unverified: exhaustive low-bit float agreement,
  writes to undocumented FPU control aliases, mixed-unit VU reset sequencing.
- **Audio and movies (2026-12-07):** findings under "Audio and movies"; two Journey runs gave identical 5,000-present
  WAV captures.
- **System (2026-12-07, all 35 files in `src/system`):** findings in each section; the renderer also releases the
  matching texture and palette at a raster destroy, honours zero-valued blend and test registers and sees edits inside
  mesh and texture source arrays.
- **Renderer (2026-12-07, `src/render` and both shaders):** GPU readback checks cover fractional sprite edges, flat
  lighting, fixed-point filtering, palette views of a target, 16-bit depth sampled as colour, alpha tests and dither
  ordering; the RTX 5060 Ti and WARP pass all 96, including a draw deeper than the 16-bit maximum. 290 indexed mesh
  draws of the Journey opening had no resident palette: the bridge now makes the material raster resident before its
  first draw, through the driver's residency path. Readbacks, idle callbacks and submission serialize on the immediate
  context; uploads have their own bounds; the texture cache checks contents on a hash match.
- **Recompiler (2026-12-08, all 27 files in `src/recompiler`):** a disassembly comment could swallow the transfer to
  the next function; the emitter keeps it, its write-back, a return whose delay slot changes its destination and an
  indirect call's other link register ([EE instruction set](https://docs.alexrp.com/mips/ee_insns.pdf)). The switch at
  0x00532340 changes its index in a branch-likely delay slot that runs only on the default path, and at 0x0021589c a
  nested switch reuses the outer one's scaled index: the analyzer follows those values, checks the guard and each
  destination and tells a case label from an independently referenced function; an unproven bound or invalid entry
  fails translation. The loader validates the header and ranges; binding rows reject malformed addresses and register
  lists; the hardware table tells the implemented DMA channels and timer HOLD registers apart; the VU census follows
  NEXT tags ([ELF program headers](https://gabi.xinuos.com/elf/07-pheader.html), [PS2SDK EE
  registers](https://github.com/ps2dev/ps2sdk/blob/master/common/include/ee_regs.h), [DMA chain
  rules](https://psi-rockin.github.io/ps2tek/#dmacchainmode)). Vector integer register fields select one of 16
  registers, vector float operands and the signed immediate keep five bits; all 148 named kernel calls match the SDK
  ([VU manual](https://studylib.net/doc/25815876/vuusersmanual.158394566), [PS2SDK syscall
  numbers](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/syscallnr.h)). All 552 switch guards and
  6,686 entries were checked against the disc; the VU census decoded all 118 uploads.
- **Results from 2026-12-08** included 273 general checks and 445 runtime checks (nine suites: fault, threads, services, graphics,
  render, audio, cards, input, play). All passed. The CPU checks are under "The recompiler and CPU semantics". Regeneration
  reproduces all 141 files byte for byte; `extract` and `census` leave `knowledge/` unchanged. Both builds gave
  identical hashes for the title, station and movie scenarios' nine images and three audio captures. Across the audits
  both campaign scripts ran 36,500 presents: The Journey 10,722 movie pictures, 4,635 Im3D draws, 4,958,858 draws; The
  Answer 7,772 movie pictures, 6,768,864 draws; no skipped draw, renderer error or oversized movie picture. These cover
  the openings: full campaigns and comparisons on a physical PS2 remain unverified.

## Performance and the benchmark (2026-12-08)

The tools for DESIGN.txt section 7 and what they measured on the reference machine: Ryzen 5 5600X (TSC 3.69 GHz),
GeForce RTX 5060 Ti, Windows 11, a release build.

- **Anisotropic filtering and anti-aliasing** (R-FILTERS). In the Tartarus walk, presents 4230–4529, the
  median GPU time at 1x was 1.61 ms in Original both before and after the change. All three image hashes
  and the audio hash matched. With `--anisotropy 16 --msaa 4 --fxaa`, the median was 3.82 ms, p99 4.70 ms.
  A second run through `bench --scenario tartarus --no-profile` with the same options matched those
  enhanced hashes and reached 244 presents/s, below the 360 target. At 2x widescreen with 8x MSAA,
  16x anisotropy and FXAA the median was 10.69 ms, p99 12.00 ms. No draws were skipped.

- **The capture** (`src/diagnostics/perf_*`; schema `p3fes-perf` version 1): `run --headless --perf-capture
  <first>[:<count>]` records one sample per present from the present before `first`: wall time, the EE thread's time by
  zone, render-thread CPU, GPU time, draws, state changes, uploads, vertices. F10 writes the same file through the same
  code (`perf::capture_json`) without zones or a profile; its wall is the pacer's. `p3fes --smoke-test 16
  --smoke-captures --smoke-captures-at 8` takes F10 once the game presents (from about second 6).
- **Zones** are exclusive, switched by `perf::ZoneScope` with one time stamp read: guest (translated code and the
  helpers it calls), kernel, graphics (the bindings that build lists), mesh (the PS2All bridges), audio, movie, disc,
  other, and two waits (render queue, disc reader). Each native's thunk is in the zone `zone_for_native` names;
  handlers count as guest. Off outside a window: `station` took 4.827 ms with zones and 4.836 without (`--no-zones`).
- **The profiler** (`--profile`, `--profile-hz`, default 1,000) suspends the EE and render threads and walks up to
  seven return addresses; addresses become guest functions, native functions (dbghelp and the PDBs: `/Z7` line tables,
  `/DEBUG /OPT:REF /OPT:NOICF`, which change no code) or modules (`_NLG_Return2` in VCRUNTIME140.dll is
  `memcpy`/`memset`). The report lists self samples, `guest_inclusive` (native time charged to the calling translated
  function) and callers; `run --profile-lines <name>` gives lines inside matching natives (`run_fmac`) or one
  translated function (`f_0046b510`). **A profiled run is slower** (about 20 microseconds a sample plus lost cache:
  +17% wall at 1 kHz, +12% at 250 Hz, +1% at 50 Hz on `station`): take timings unprofiled.
- **The fingerprint** must stay identical when only speed changes: SHA-256 of the displayed image (RGBA8, 4:3) at three
  presents of the window (`first + count/4`, `first + count/2`, the last; left out of the statistics, since a readback
  stalls) and of the mixer's 16-bit output over the window (`Mixer::set_hash_window`). `bench` exits 1 when runs of a
  scenario disagree, and `bench --baseline <file>` / `perf --baseline <file>` when a fingerprint differs from the
  baseline's. An image, an audio hash or a whole fingerprint that one side lacks is a difference, and so is a scenario
  the baseline does not have. Two captures without any (F10's) compare their times only. A run in which a draw list
  failed exits 1. Hashes belong to one GPU and driver. Intended changes so far: the stream fixes of 2026-12-09 (audio of
  `title`, `station`, `lobby`), the VU1 check's rules (images; `vu1_programs.md`) and the audit of 2026-12-22 (all but `movie`;
  "Correctness audits").
- **bench** (`bench [--scenario <name>] [--quick] [--repeat <n>] [--warp] [--no-profile] [--baseline <file>] [--out
  <file>] [--scale <n>] [--widescreen]`; a run refuses a baseline of another scale or aspect, and captures record
  `resolution_scale` and `widescreen`) runs each scenario as child processes of `run --headless --perf-capture` (three timed, one profiled), so
  each run starts from the same state. Reports: `data/local/reports/bench.json` (a copy in `data/local/bench/`) and
  `perf_bench_<scenario>_<n>.json`. The scenarios (`bench_scenarios.tsv`, local-only scripts), with draws a present
  and the host time to reach the window:
  - `title` (quick): presents 1100-1399, the main menu over its animated background; 111 draws; 2.1 s.
  - `station` (quick): 24100-24499, the dormitory entrance hall at night, the first real-time 3D after NEW GAME (the
    game does not open at Iwatodai station on this path: the arrival is a movie); 275 draws; 25.6 s.
  - `movie` (quick): 7000-7299, the opening cutscene P3CT001_01.SFD; 18 draws; 6.8 s.
  - `lobby`: 36500-37099, the school's main lobby; 305 draws; 94.4 s.
  - `tartarus` (quick, added 2026-12-09): 4230-4529, Tartarus's 1F Entrance at the Dark Hour on 4/20 from the owner's
    save (`card` column, `tartarus_walk.txt`), the party, then a walk while the camera turns; 311 draws, GPU 1.55 ms
    (the heaviest GPU load); 7 s.
  - Gaps: no battle or Tartarus floor (the stairs to the gate defeated a scripted walk: the camera turns as the player
    moves), no first-versus-repeated-run comparison, no movie-start or load-time scenario; F10 has no zones or profile.
- **Reading the numbers:** the target is 2.778 ms a present. A change is real when larger than the spread of the wall
  median over three runs: about 1% for `title` and `station`, 4% for `lobby`, 10% for `movie` (its render thread
  uploads each picture). The 99th percentile varies 3-7% between runs. GPU time is the span from a list's first command
  to its last, so it counts the gaps when the GPU waits for the CPU. The mixer runs on the EE thread headless and on the
  audio thread in play, so headless EE numbers over-count it. Peak private memory was 548 MB to 1,034 MB at the
  baseline; VRAM use is up to about 310 MB since round 1.
- **Results** (wall per present in ms, median / 99th percentile, unprofiled, three repeats; image fingerprints
  identical to the baseline's through round 3):

  | scenario | baseline 2026-12-08 | round 1 | round 2 | round 3 |
  | --- | --- | --- | --- | --- |
  | title | 1.234 / 1.272 | unchanged | 1.180 | 1.185 |
  | station | 4.845 / 5.551 | 2.121 / 2.254 | 1.589 / 1.848 | 1.524 |
  | movie | 1.416 / 8.113 | unchanged | 1.555 | 1.183 / 2.366 |
  | lobby | 8.845 / 10.244 | 4.110 / 4.575 | 2.766 (99th not a result) | 2.697 / 3.056 |
  | tartarus | | | | 2.26 / 2.66 |

  In round 3 all medians were under 2.778 ms. The lobby still exceeded that budget at the 99th percentile.
- **At the baseline** the EE thread limited every 3D scene (render thread 80% idle, GPU 16-25% busy), with only 11-13%
  of its samples in translated functions: mesh recording (`ps2all_record` 15-25%, copying vertices, `memcpy` 12-24%),
  VU0 macro float arithmetic (`vu0::run_fmac` 15-20%, `ps2f::mul`, `div`, `sqrt` 6-8%, from the skin set-up 0x0046b510
  and the matrix code 0x004c2f30) and `record_raster_residency` (9-16%: a byte-at-a-time FNV hash of each raster at
  every residency call from 0x004f02e0). Zones: `station` guest 35, mesh 42, graphics 17, audio 4 (percent of EE
  time); `lobby` guest 42, mesh 44, graphics 10.5, audio 3.5.
- **Round 1 (2026-12-08): the mesh path and the residency hash.** Meshes are drawn by reference from GPU vertex
  buffers (G-RW-MESHCACHE), the residency hash is wide (G-RW-RESIDENT), list buffers are reused: `station` -56%,
  `lobby` -54% (the wide hash alone gave 3.113 and 7.113 ms, by-reference meshes 2.156 and 4.158). Render-thread CPU
  fell from 1.118 to 0.406 ms (station) and 1.915 to 0.440 (lobby). Cost: 64 bytes a vertex of GPU memory (lobby VRAM
  165 to 310 MB; mesh buffers bounded at 256 MB). Then the EE thread spent 48% (station) and 58% (lobby) in the VU0
  float helpers.
- **Round 2 (2026-12-08): the VU0 and FPU float helpers.** The time was in the multiply and add stages (22% of EE
  samples), the entry of a function taking vectors by pointer (6%: Windows x64 passes a `__m128i` by reference and
  saves xmm6-15) and `ps2f::mul` for Booth candidates (10%). Generated code now calls header-inline templates
  (`vu0::fmac_inline<Op, Dest, WritesAcc>`, `src/cpu/vu0_fast.h`): operation, mask and accumulator write fold at
  compile time, a VF0 destination emits nothing, and the flag-computing forms stay out of line (the plan proves the
  flags dead in all reached code). The multiply reads the exact double product; the add adds the aligned significands
  as integers (both equal the model lane by lane: `cpu --model`). Lanes where the Booth carry can matter go to
  `vu0::detail::mul_exact`, and a multiplicand whose low 16 bits are zero (1.0, 0.5, 129.5) reads it from
  `ps2f::kBoothShort` (F-MUL). `ps2f::div` and `sqrt` are unchanged: the trial digit reads the carry-save remainder,
  which no value-only formula reproduces. `station` -25% / -18%, `lobby` -33% at the median (its 99th percentile
  spanned 3.1 to 4.2 ms over three runs), `title` -3%, `movie` +10% (the render thread; fixed in round 3). Cost: +366
  bytes and +2.7 ms of compile time per call site (2,274 sites; `p3fes.exe` 34.0 to 35.1 MB); a full rebuild takes
  115 s on three jobs.
- **Round 3 (2026-12-09, build 7b96056 with the stream fixes): ThinLTO, PGO and streaming textures.**
  - ThinLTO alone (`-flto=thin`, three backend jobs, a cache in `build/release/lto-cache`) is inside the noise (`title`
    -1%, `station` -0.3%, `movie` -4%): the hot helpers were already header-inline. A full link of both executables
    takes about 120 s; a relink after a small change seconds.
  - PGO on top (`Build.cmd pgo`, trained on the four scenarios of the day, one run each, 4.3 MB of profile): `title`
    noise, `station` -4%, `movie` -5%, `lobby` -2.5% / -6%; the executables shrink about 7% (cold code optimized for
    size). With a profile or LTO clang turns some `unsigned __int128` divisions (the pacer, `timer_usec_to_bus`) into
    calls to `__udivti3`, which only `clang_rt.builtins` provides: the build links it.
  - `movie`'s 99th percentile (8 to 9 ms) was the render thread: each picture was a new immutable texture, found by
    hash and full comparison after copying the previous texels for each partial upload (41% of its samples in that
    copy, 21% in `sync_texture`, 8% freeing); 10 ms spikes every 65 presents filled the submit queue and held the EE
    thread. A texture whose content changes three times after reaching the GPU now streams into one DEFAULT texture of
    its own, updated in place (`sync_streaming`). `movie` 1.474 / 9.129 to 1.183 / 2.366 ms, render thread 1.468 to
    0.223 ms, same fingerprints.
- **Round 3 limits:** `lobby` and `tartarus` are the EE thread (lobby guest 61%: the skin set-up 0x0046b510
  13%, the scalar FPU code 0x004f7560 and 0x004f7470 12%, the matrix code 0x004c2f30 7.5%; `ps2f::div` 3%, the Booth
  array 2%, the mixer 9% headless; tartarus guest 76%). `movie` waits on the FFmpeg worker (61% of the EE thread, about
  0.7 ms a picture at 640 x 448).

### 360 Hz benchmarks (2026-12-26)

On the Ryzen 5 5600X and RTX 5060 Ti, the slowest of 5,700 recorded frames took **2.213 ms**
against the 2.778 ms budget. All five scenarios ran three times from separate processes at 1×, 4:3,
with enhancements and profiling off. The benchmark excludes three image readbacks per run from its
summary. Checking the individual frame times included those 45 frames. All 45 image hashes and
15 audio hashes matched the starting build, including the audio sample ranges.

The baseline was one release run of `f84ae0a`. The comparison used `bench --repeat 3 --no-profile
--baseline <baseline.json>` with the same local guest translation and PGO profile. Local reports
are `bench_20261226_131638.json` and `bench_20261226_135111.json` in `data/local/bench/`.
The table gives the range of throughput across runs, the median of the three wall medians, the
highest 99th percentile and the slowest single frame. Times are in milliseconds.

| Scene | Baseline Hz | Final Hz | Median | Highest p99 | Slowest frame | Median EE | Median GPU |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Title | 775 | 1,244–1,288 | 0.775 | 1.124 | 1.285 | 0.772 | 0.617 |
| Dormitory (`station`) | 565 | 930–958 | 1.035 | 1.396 | 1.588 | 1.032 | 1.069 |
| Movie | 728 | 2,298–2,350 | 0.391 | 0.953 | 1.153 | 0.388 | 0.247 |
| Lobby | 349 | 524–525 | 1.895 | 2.101 | 2.213 | 1.891 | 1.173 |
| Tartarus entrance | 316 | 627–628 | 1.584 | 1.837 | 1.992 | 1.579 | 1.392 |

- The lobby and Tartarus started at 2.615 and 2.482 ms of median GPU time. The largest GPU saving
  came from grouping the vertex work before ordered pixel writes. Meshes reuse vertices and the
  renderer streams their transformed attributes to the original draws (G-RW-MESHCACHE). The extra
  stream-output draws count in the 448 lobby draws per frame. Adjacent 2D draws can share a submission
  when state, texture feedback and placement permit. The pixel shader skips unused destination reads.
- Synchronous image reads could block the render queue and stall a later frame. The renderer copies
  the selected frame, reads it as soon as the GPU finishes and drains any pending hashes at idle.
  Headless rendering keeps at most four submitted frames in flight via GPU completion events.
- In a separate lobby profile, skin setup at 0x0046b510 and matrix multiplication at 0x004c2f30
  accounted for 26.5% of EE samples. Scalar add and multiply now work on integer significands.
  The vector paths saturate the exponent in its high halfword. Repeated divisions reuse the exact
  result and exception flags for the same two input bit patterns. Hot guest functions and the
  shared runtime get full release optimization. Timer deadlines stay sorted, and indirect calls
  cache only entries found in the verified table.
- The movie converter processes eight pixels together, truncating each signed colour term toward zero. The half-rate reverb filter uses contiguous sample windows and packed integer
  products. An empty delay line needs only the correct phase until its first nonzero input.

The tool self-test, `run --selftest all`, `cpu --model`, `cpu --unicorn` and `cpu --unicorn-functions`
passed. These windows cover the five scenarios in `bench_scenarios.tsv`. Battles, other floors and
enhancement settings need separate measurements.

## Build time

Measured locally against 644c929 with Clang 23.1.6, three workers and one link at a time.

| Work | Before | After | Time saved |
| --- | ---: | ---: | ---: |
| Clean Windows release, including both executables | 372.6 s | 164.8 s | 55.8% |
| Uncached code mod, including translation and boot through five frames | 111.7 s | 75.5 s | 32.4% |

Both release builds used the same generated sources, CPU checks and PGO profile. Each started in an empty
build directory with an empty ThinLTO cache. The timer covered toolchain setup, CMake configuration and the
full Ninja build. Compiling the guest once at `/O2` with PGO lets both executables reuse the native code.
The host still uses ThinLTO. Combined link time fell from 222.1 s to 32.7 s.

The mod measurement used `run --headless --mods <folder> --frames 5` with a patch that leaves gameplay
unchanged. Setup uses the same DLL compiler, which now precompiles the CPU headers and function declarations
and uses Clang `-O1`. This timing excludes copying and verifying the disc. The translator reproduced all 141
generated files byte for byte. Both builds and their DLLs matched all image and audio fingerprints in the
`title` and `tartarus` windows.

In three `tartarus` runs per DLL, the median of the frame-time medians was 2.291 ms before and 2.296 ms
after. The median of the 99th percentiles increased from 2.719 ms to 2.956 ms. These are measurements of
the 300-frame benchmark window, with frame pacing off.

### Fast Windows release builds

The default Windows release uses CMake unity groups to share header parsing and optimizes across
each group. ThinLTO covers the CPU helpers. The player front end uses Clang `-O1`. The shared core
and frequently used guest functions use `/O2` as of 2026-12-26. The diagnostic checks compile separately
at `-O0`. The tool's command handlers and benchmark runner retain optimization.

The translator puts a selection guard around each complete guest function. With the profile header,
two complementary builds of the same address-ordered sources contribute to a single native library.
The second group uses `-O0` without LLVM's mandatory inlining pass, so rarely used functions call the
CPU helpers directly. A check of the library's symbol index found 990 optimized and 12,082 other guest
functions, one definition per entry. Setup, code mods and profile collection use the whole translation
in one pass. A checkout with older generated sources gets the split after the next
`p3fes-tool recompile --stage all` and rebuild.

A function qualifies if any entry or block counter reaches 10,000 in one training run. Counting loops
includes expensive functions with few calls. `Build.cmd pgo` trains on all five benchmark scenes.
The release optimizer combines the local list with [the reference counts](guest_hot.tsv). The
reference includes those five scenarios, 213 additional functions measured on the
[Thebel route through an All-Out Attack](frame_rate.md#thebel-battles-and-all-out-attack)
and 55 more from [school through the city map](frame_rate.md#april-25-and-26-at-144-fps).
The five scenarios miss the battle effects and some expensive menu setup loops.
The combined reference selects 1,258 functions. The clean timings below predate those additions.

To reproduce the list, use `llvm-profdata show --counts --function=@guest@@ --value-cutoff=10000`
on the training profile and take the maximum of each function's entry and block counts. Run the
instrumented tool separately with the Thebel inputs through frame 10700 at the original rate,
merge that run's raw profile separately, then add qualifying addresses absent from the first list.
Repeat with the April 24 card and `journey144-0426.md` through tick 14812 at the original rate
with `--no-render`. Keep the existing counts when an address qualifies on multiple routes.

The clean timings below include Visual Studio environment setup, CMake configuration, shader compilation,
the generated CPU checks, all game functions and both executables. Each run started in a new empty build
directory with an empty ThinLTO cache, using Clang 23.1.6 and three Ninja jobs. As above, disc extraction,
translation and profile training are separate. Regeneration took 4.74 s and left all 141 files unchanged.

| Windows release | Clean build |
| --- | ---: |
| 0.2.0 with local profile | 164.8 s |
| Fast release with local profile, two runs | 55.93 s and 55.80 s |
| Fast release without local profile | 58.52 s |

The game executable grew from 34.0 to 64.6 MiB. Code outside the training scenarios can run slower,
and the unoptimized guest functions have no source line tables. Configure with `-DP3FES_FAST_RELEASE=OFF`
to apply full optimization across the guest and ThinLTO across the host.

All five headless scenarios matched the previous release's three image fingerprints and audio fingerprint
per scene. The table gives the median and 99th percentile per frame in milliseconds from one run of each
build, with frame pacing off. Run-to-run variation matters, especially for the 99th percentile.

| Scene | Previous median | Fast median | Previous p99 | Fast p99 |
| --- | ---: | ---: | ---: | ---: |
| `title` | 1.202 | 1.252 | 1.821 | 1.472 |
| `movie` | 1.181 | 1.109 | 2.379 | 2.506 |
| `station` | 1.589 | 1.572 | 2.412 | 1.806 |
| `lobby` | 2.601 | 2.757 | 2.974 | 3.128 |
| `tartarus` | 2.233 | 2.303 | 2.884 | 2.621 |

The tool self-test, `run --selftest all` and CPU checks (`--model`, `--unicorn`, `--unicorn-functions`)
passed. Reconfiguring with unchanged inputs left Ninja with no work to do. Without a local profile,
the title and Tartarus runs also matched the previous image and audio fingerprints.

## Game boot time

`p3fes --smoke-test 8 --user <scratch folder>` reports `first_frame_ms` from Windows process creation
to the first successful swap-chain present containing a game picture (−1 if none). This includes window,
device and game initialization. Overlay-only compositions do not count. Smoke runs use a muted window
and skip mod loading and online achievement sign-in.

Three separate launches of the Windows release per version, using the same timer and settings, gave the
following results. The baseline was 42a1725 with only the timing instrumentation added.

| Launch | First game picture in ms | Median in ms | First paced blank |
| --- | --- | ---: | ---: |
| Before | 6436, 6399, 6415 | 6415 | 1 |
| With [K-PACE](kernel_semantics.md) applied after the first picture | 1247, 1191, 1168 | 1191 | 367 |

Median boot time fell by 81.4%. All six runs measured 59.94 paced blanks per second and mixed live
audio. A separate restart two seconds into play took 907 ms to present the first new picture.
