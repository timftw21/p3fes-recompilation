# IOP services in src/system/

The native services stand in for the IOP (DESIGN.txt section 3). No IOP module is loaded or run, and no SIF packet,
DMA chain or SPU2 register is built or parsed: each service is bound at the library function the game calls
(`platform-bindings.tsv` gives every row's evidence) and keeps the state that function's meaning needs. Sources and
UNVERIFIED marks work as in `kernel_semantics.md`. Hand-written; the generators never touch it.

## What was read

- **observed**: the game's code in the disassembly (`p3fes-tool inspect`) for every library: call sites, arguments,
  what the game tests in the results.
- **ps2sdk**: ps2tek and PS2SDK headers and sources (iopcontrol, iopheap, loadfile, sifrpc, libcdvd, libpad, libsdr,
  iox): the vocabulary and, where the game's library matches, packet and structure layouts. libmc2, libdbc, the sound
  kit and CRI's PS2RNA have no PS2SDK counterpart.
- **iop code**: the IOP modules on the disc (SKSOUND, SKHSYNTH, SKSESQ, MODSESQ, SDRDRV, CDVDFSV, CRI_ADXI), read as
  data (command numbers, error codes, defaults), never loaded or run.
- Anything else is **own choice**. UNVERIFIED rules are the first to check when a difference appears.

## The IOP address space and the SIF layer

- **S-SIF-INIT** `sceSifInitRpc` and `sceSifInitCmd` set the two once-flags (0x0077f4b0 and 0x0077f4a8) and fill the
  structures translated code still reads: `cmd_data` at 0x00966a58, its handler table at 0x00966a80 (handlers 0 and 1
  as the SDK installs them) and the register bank at 0x00966c00, so `sceSifAddCmdHandler` works. Nothing waits for an
  IOP, registers a DMA handler or reads a hardware register. Source: observed (0x00506148, 0x005068a8). Documented by
  the code.
- **S-SIF-REBOOT** `sceSifRebootIop` accepts only `cdrom0:\LIB31\IOPRP310.IMG;1` (built with sprintf from 0x00678510
  and 0x00678528), and only when the file is on the disc; any other image stops with IopReached. It clears the IOP's
  memory and heap, forgets the loaded modules and the cdvd state, clears both SIF flags (the translated function does
  that through `sceSifExitRpc`) and returns 1. `sceSifSyncIop` returns 1 and stores 0 at 0x0077f490 (the DECI2 TTY
  flag, 0x005035e0). Source: observed. Documented by the code.
- **S-SIF-MODULES** `sceSifLoadModule` accepts the fourteen paths of the boot function 0x00197030
  (`cdrom0:\LIB31\<NAME>.IRX;1`, upper case) when the file is on the disc and every service of the module the game uses
  is bound (the table in `src/system/iop_sif.cpp`: PADMAN needs libpad, DBCMAN libdbc, MC2_S1 libmc2, LIBSD and SDRDRV
  libsdr, CRI_ADXI PS2RNA, the six sound kit modules the kit wrappers; SIO2MAN and SIO2D have no EE client). It records
  the id, path, arguments and size and returns a positive id. SKHSYNTH is loaded twice and both loads must succeed, or
  the boot loop spins (the game retries a negative result for ever). Any other module (MODMIDI, SKMIDI, SKMSIN,
  MSIFRPC, FTP_IRX, IRX_NEW) stops the run. Source: observed (the fifteen call sites). UNVERIFIED: what the real IOP
  returned for the second SKHSYNTH load.
- **S-SIF-ARGS** Module arguments are recorded as the bytes the game passes (`sdinit=0 spucore=1` for CRI_ADXI,
  `maxtrack=16 maxentry=16` for SKSESQ), not interpreted: the services behind them use the defaults the game relies on.
  Source: observed.
- **S-IOP-MEMORY** IOP memory is a 16 MiB space of handles that only native services resolve, never read as EE
  memory. The console's IOP has 2 MiB; the larger model keeps the natives from running out where the real heap would
  not. Allocations are 64-byte aligned, first fit from 0x00100000, so addresses repeat between runs. Sources: the game
  never dereferences a returned address on the EE (observed: it goes to DMA destinations, RPC payloads and libsd
  calls); the size and alignment are own choice. UNVERIFIED.
- **S-IOP-HEAP** `sceSifAllocIopHeap` (heap function 1) and the allocator with a mode and an address (function 4,
  every caller passes 0 and 0) return a handle, 0 when the space is exhausted; `sceSifFreeIopHeap` returns 0, or -1 for
  an address that is not an allocation. Source: ps2sdk (iopheap.c); observed for the callers and sizes (0x41040, 0x8d0,
  0x4040 for PS2RNA and DTX; the sound-bank loader's file-sized, 0x1000 and 0x10000 buffers).
- **S-SIF-DMA** The user `sceSifSetDma` (0x00506088) copies each descriptor's bytes from EE memory (source masked to 29
  bits) to the IOP address at once and returns a fresh nonzero id; `sceSifDmaStat` (syscall 118) then answers -1
  (finished). A destination outside the space stops the run. Callers: the game's sound-bank sender 0x0010cce0, libpad's
  command sender and CRI's DTR (the last two bound above this call). Source: observed.
- **S-RPC-STOPS** `sceSifBindRpc`, `sceSifCallRpc` and `sceSifSendCmd` stay `iop` rows: whatever reaches one stops
  with IopReached naming the server id and function. With the libraries below bound, nothing on the boot path does.

## fileio

- **S-FIO-DEVICES** Only `rom0:ROMVER` and `cdrom0:` (read-only) are served. Every other device (host:, hst:, pfs0:,
  hdd:) is a development leftover and stops the run naming the path; `sceWrite`, `sceSync` and `sceLseek64` are
  `unbound` rows. Source: observed (the callers at 0x004c0954, 0x001029ec and 0x00558cb8 belong to CRI's and CVFS's host
  and hard-disk devices).
- **S-FIO-DESCRIPTORS** Descriptors are the table slot, 0 to 31, lowest free first; a closed or invalid one answers -9,
  no free slot -19, a missing file -2. Source: observed (the fileio client's table at 0x00969a00).
  A [signed 32-bit seek](https://github.com/ps2dev/ps2sdk/blob/master/ee/kernel/include/fileio.h)
  outside 0 through INT32_MAX returns -22 and leaves the position unchanged. The error value is unverified.
- **S-FIO-ROMVER** `rom0:ROMVER` reads `0200AC20050620`, a newline and a NUL (16 bytes); at the end of the file
  `sceRead` returns 0 and writes nothing. The display set-up (0x004f90b8) reads it a byte at a time up to a zero byte and
  tests `atoi(tail) > 20010608`. Source: observed. UNVERIFIED: the real file's bytes (the date is chosen to pass the
  test; the region letter is A for NTSC-U).
- **S-FIO-DIR** `sceDopen("cdrom0:\")` lists both dot entries, the LIB31 directory and five files in disc order with the
  ISO 9660 version suffix (`SLUS_216.21;1`); `sceDread` fills the 0x144-byte `iox_dirent` (mode 0x1000 or 0x2000 at +0,
  size at +8, name at +0x40) and returns 0 at the end. The DVD check task 0x001934f0 scans for `SLPM_664.45;1` and
  `SLPM_666.89;1`, which the disc does not have. Source: the verified ISO root directory; PS2SDK `iox_dirent`.
  UNVERIFIED: other device-specific mode bits.

## cdvd

- **S-CDVD-API** libcdvd's code is 0x0050f630-0x00511134 and the game uses nine functions: `sceCdInit`, `sceCdMmode`,
  `sceCdDiskReady`, `sceCdSync`, `sceCdRead`, `sceCdGetError`, `sceCdBreak`, `sceCdGetDiskType` and
  `sceCdLayerSearchFile`. There is no `sceCdSt*` (streaming), no `sceCdReadClock` and no callback, so DESIGN.txt section
  3's streaming and clock rows have no consumer here (the clock would read UTC+9 for the title's own offset). Source:
  observed (every `sceSifCallRpc` site in the range).
- **S-CDVD-STATE** `sceCdInit` returns 1 (mode 5 shuts down) and forgets a read in flight; `sceCdMmode` records the
  media (the game passes 2, DVD) and returns 1; `sceCdDiskReady` returns 2 (SCECdComplete) at once; `sceCdGetDiskType`
  returns 0x14 (PS2 DVD). `sceCdGetError` reports 0 for success, 1 for an aborted read, 0x20 for an invalid
  starting sector, 0x32 on reaching the end of the disc and 0x30 on host read failure. The game accepts 0, -1
  and 0x20. [PS2SDK error codes](https://github.com/ps2dev/ps2sdk/blob/master/common/include/libcdvd-common.h).
  On a read crossing the end, only complete sectors on the disc are copied and counted. Partial transfer
  behaviour is unverified on hardware.
- **S-CDVD-READ** `sceCdRead(lsn, sectors, buffer, mode)` is asynchronous: it returns 1 when accepted, 0 while another
  read is in flight (the library never queues a second) or for a null buffer. The mode must be the 2,048-byte pattern
  (the game's is {0, 0, 0}); another pattern stops. The sectors are the image's bytes at `lsn * 2048` (absolute LSN,
  the ISO's own). `sceCdSync(1)` answers 1 while the read is in flight; `sceCdSync(0)` blocks the thread (an event wait,
  not a host spin) until it completes. Source: observed (CRI's SRD 0x00558138 and dvCi 0x0055a1f0).
- **S-CDVD-TIME** A read completes a fixed 1 ms of virtual time after the request
  (`ServiceOptions::disc_latency_cycles`; `run --disc-timing` will model the drive). An I/O thread reads the sectors
  (positional, read-only); at the completion time the EE thread waits for it if needed, copies the sectors into guest
  memory and clears the busy flag. Nothing reaches guest memory earlier and no host thread touches guest state, so two
  runs give the same virtual time whatever the host does. Source: DESIGN.txt section 3; the latency is **own choice**.
  UNVERIFIED.
- **S-CDVD-BREAK** `sceCdBreak` abandons the read in flight (its buffer is left as it was), clears the busy flag at
  once and returns 1; with nothing in flight it returns 1. Source: observed (0x00558190 calls sceCdSync(0) next, so the
  flag must clear). UNVERIFIED for a break while idle.
- **S-CDVD-SEARCH** `sceCdLayerSearchFile(fp, path, layer)` looks the path up in the disc's ISO 9660 root (upper case,
  backslashes, the `;1` suffix: the game searches `\DATA.CVM;1`, `\BGM.CVM;1` and `\BTL.CVM;1`) and writes the
  0x24-byte result {lsn, size, name[16], date[8], 0}. It returns 1 found, 0 not found (the result zeroed), and refuses
  (0) while a read is in flight or for a layer other than 0. Source: observed (the library copies 0x24 bytes, not
  PS2SDK's 0x20). UNVERIFIED: the date layout and the extra word, which nothing reads.

## pad and dbc

- **S-PAD-API** The game uses nine libpad functions from its wrapper at 0x00103000 and 0x00103110: `scePadInit`,
  `scePadPortOpen` (twice), `scePadGetState`, `scePadGetReqState`, `scePadRead`, `scePadSetMainMode`, `scePadInfoAct`,
  `scePadSetActAlign` and `scePadSetActDirect` (Sony 3.1 sends it by SIF DMA). Only libpad reads the pad data areas.
  Port 1 slot 0 is a connected DualShock 2; port 2 is empty. Source: observed; ps2sdk (libpad names and values).
- **S-PAD-TIME** After `scePadPortOpen` the state is EXECCMD (5) for the first vertical blank, FINDPAD (1) for nine
  more, then STABLE (6); the request state is BUSY (2) until then. `scePadSetMainMode` is accepted when STABLE with
  nothing pending, reads as EXECCMD with request state BUSY for four blanks, then the pad's id is 0x73 (analog);
  `scePadSetActAlign` is busy for two. FINDCTP1 (2) is never reported: the game's state machine would take it for
  STABLE and skip the mode change. An open port with no pad is EXECCMD for the first blank, then DISCONN (0); a closed
  one reads 99. Sources: ps2sdk (the state values); the counts are **own choices** that make the game's machine
  (0x00103110: state 0 acts only on 2 or 6) take its path. UNVERIFIED.
- **S-PAD-DATA** `scePadRead` writes {0, id, buttons low, buttons high} (digital, length 4) or, in analog mode, those
  and the sticks {right X, right Y, left X, left Y} (length 8). Buttons are active low (none pressed is 0xff, 0xff) and
  centred sticks are 0x80, so an idle analog pad reads {0, 0x73, 0xff, 0xff, 0x80, 0x80, 0x80, 0x80}. Headless, port 1
  slot 0 is idle unless `run --input` scripts its buttons and sticks, keyed to presents (`src/system/input_script.h`).
  Releases cancel both held and timed presses. Commands on the same frame run in file order.
  Returns the length, 0 when the pad is not stable. Source: ps2sdk (the frame layout); the lengths are UNVERIFIED.
- **S-PAD-RUMBLE** `scePadSetActDirect` is accepted when STABLE with nothing pending; of the six bytes (the game's
  stack) only those the alignment maps (`{0, 1, ff, ff, ff, ff}`: bytes 0 and 1) are kept. Headless runs record the
  request; play sends it to the gamepad (S-PAD-RUMBLE-LIVE). Source: observed.
- **S-DBC** The game calls one libdbc function, `sceDbcInit` (0x0051c3b8, from 0x0018f108), which sets 0x00782b00 and
  returns 1. libdbc's other functions carry libmc2's page I/O and are reached only inside libmc2, which is bound above
  them. Source: observed.

## libmc2 and the memory cards

- **S-MC2-API** libmc2 (code 0x005130e8-0x0051c35c) is a whole memory-card file system on the EE (superblock, FAT,
  directory entries, a worker thread and three semaphores) over raw page I/O through libdbc. It is bound at the ten
  public functions the game calls: Init, CreateSocket, CheckAsync, GetInfo, Format, Stat, Read, Write, CreateFile and
  MakeDir. The names are inferred from behaviour; PS2SDK has no libmc2. Source: observed.
- **S-MC2-ASYNC** A call takes the one command slot and returns 0; a second call before the first is collected returns
  0x81010010. `sceMc2CheckAsync` returns -1 with nothing outstanding, 0 while the command runs and 1 when it has
  finished. A command takes at least one vertical blank; its effects (the writes to the caller's buffers included) and
  its result land at the poll that completes it, as the worker's would. Source: observed (0x00514858, 0x00514900).
- **S-MC2-STATE** The first `GetInfo` after `CreateSocket` fills {2, formatted, free clusters} and answers 0x81019003
  (media changed); later ones answer 0. A slot with no card answers 0x81010013 and writes nothing; an unformatted card
  {2, 0, 0} and 0x8101002f. Any other command before a `GetInfo` has revalidated answers 0x81010013. Source: observed
  (0x00515d80).
- **S-MC2-ACCOUNTING** Free space is counted in 1,024-byte clusters: every directory (the root included) uses
  ceil(entries / 2), counting `.` and `..`, and every file ceil(size / 1024). A new entry costs one cluster
  when the parent must grow. A new folder also needs its own cluster. The game needs 78 free clusters.
  The disc's libmc2 computes `floor(clusters_per_card / 1000) * 1000 + 1` for a good card at
  0x00515f44–0x00515f88 and 0x00516608–0x00516668. The free-space walk reads that limit at +0x170
  (0x00515a98, 0x00515ad0). For 8,192 physical clusters that gives 8,001 usable, including the root.
  A freshly formatted card reports 8,000 free. See also the [PS2SDK formatter](https://github.com/ps2dev/ps2sdk/blob/master/iop/memorycard/mcman/src/ps2mc_fio.c#L161-L195).
- **S-MC2-CARD** Headless, slot 1 is an empty formatted card (or a copy of `run --card-seed`'s saves) in a fresh
  folder under `data/local/scratch_card/` (one per process), removed at the end of the run; slot 2 holds no card.
  The run creates this folder exclusively and refuses a destination inside the seed.
  `/DIR/FILE` maps to `<folder>/DIR/FILE`; `Write` stages a temporary file, flushes it to the disk and renames it, so a
  write is atomic (`memory_cards.md` M-WRITE). Entries
  carry the fixed time 2007-01-01 00:00:00 (the game never reads it) so that runs are identical. Play's cards are
  S-MC2-PERSISTENT. Source: DESIGN.txt section 3; own choice.

## The sound kit

- **S-SOUND-API** The game's whole sound path is `sceSdRemote` (server 0x80000701) with three function numbers:
  SetParam (0x8010), the callback init (0xe620) and the kit channel (0x90f0). The Standard Kit modules have no server
  of their own: SKSOUND registers the user command with SDRDRV, and the EE sends 0x40-byte packets whose byte 3 names
  the module (0 SKSOUND, 1 SKHSYNTH, 4 SKSESQ). The natives stand at `sceSdRemoteInit`, `sceSdRemote`,
  `sceSdRemoteCallbackInit` and the eight kit wrappers (0x0051db00-0x0051e028). Any other `sceSdRemote` command, and any
  SKSOUND `set` operation the game does not use, stops the run. Source: observed; iop code (SKSOUND's dispatcher).
- **S-SOUND-PARAMS** The core state is what the game sets: master volume (MVOL), the mixer (MMIX 0x0fc0 and 0x0fcc),
  effect mode 0x105 (hall plus clear), effect volume 60 of 127 as 15,480, effect enable, SPDIF mode 0 and core 1's
  master volume 127 as 0x3fff (re-sent every frame). The 7-bit to 15-bit conversions are `x * 129` and
  `x * 32767 / 127`. See SKSOUND 0x0A64 and [A-MIX](audio_rules.md#the-mixer) for the routing.
- **S-SOUND-TRANSFER** `sk_voice_trans` copies bytes from the IOP address space to a 2 MiB sound memory and returns the
  size; the six bank slots get the fixed regions the spu2mem allocator (translated, pure) computes: 0x5010, 0x9b010,
  0x14a010, 0x163010, 0x17c010, 0x195010. In live play the EE stages the bytes and the mixer applies each transfer
  at the recorded game time. See [A-KIT-MEMORY](audio_rules.md#the-kits-calls).
- **S-KIT-OBJECTS** SKHSYNTH banks (eight, created from a HD, a BD or both) and entries (eight tracks), SKSESQ sequence
  data (sixteen) and players, with the kit's ids (the lowest free index for -1) and error codes: -101 no free slot,
  -102 bad parameter, -201 object not loaded, -202 in use, -299 failed status query (SKSESQ 0x10DC–0x10E8),
  -302 and -304 from a stop (A-KIT-STOP), -310 unknown command,
  -402 a player on data without sound-effect sequences. Creating a bank from a BD alone answers 0, not its id. Each
  player has 32 sequence handles (A-KIT-START). Source: iop code (SKHSYNTH 0x0820, SKSESQ 0x0770 and 0x0cfc).
- **S-KIT-PLAYS** (step 5) A started sequence plays: `src/audio/sound_kit.cpp` parses and sequences the banks, tones
  and sequences and the mixer's voices render them, so the status query answers from the sequencer and a voice ends
  when its sample or release does. Formats and rules: `audio_rules.md` (F- and A-KIT rules).

## CRI's PS2RNA

- **S-RNA-MODEL** ADX decoding stays translated and writes 16-bit PCM into one SJRBF ring per channel (8,192 samples).
  The natives replace PS2RNA's public functions and, with them, DTR, DTX and SJX: `PS2RNA_Init`, `Finish`, `Create`,
  `Destroy`, `SetXferReq`, `GetNumData`, `GetNumRoom` and `ExecServer`. The setters stay translated and write the guest
  handle table (0x007ab850, 16 entries of 0x64 bytes), which the natives read. Source: observed.
- **S-RNA-EXEC** `PS2RNA_ExecServer`, once a frame, runs (a) each handle's start step (a requested transfer starts when
  the rings are empty), (b) one chunk per running channel from the source ring to the output ring (the smaller of the
  source's contiguous data and the ring's contiguous free space, in units of 64 bytes; the source's space is freed the
  next tick) and (c) consumption and commands: while playing, each channel consumes `sfreq` samples a second of virtual
  time, then flush, sample rate, volume, pan and the play switch are applied. `GetNumData` and `GetNumRoom` change only
  here, so the playback position ADXT computes advances at exactly the sample rate. Source: observed (0x00560f78,
  0x00558dd0, 0x0054c100, 0x0054c370). UNVERIFIED: the IOP's start latency.
- **S-RNA-MIX** (step 5; replaces S-RNA-MUTE) The samples a channel transfers are pushed to the mixer as they reach the
  IOP ring, and the mixer plays them from the play switch on (`audio_rules.md` A-RNA-PCM); the rings and the
  consumption counter are as above. The elapsed interval uses the previous channel count and queued samples.
  Stereo advances in pairs. An underrun produces silence and a shortfall count. The next transfer stays queued
  for future playback. A completed transfer frees its source even if the channel has since been disabled.

## Determinism

- **S-DETERMINISM** A host thread reaches guest state only through a completion the EE thread collects at a virtual time
  (the disc reader, S-CDVD-TIME); the services use the virtual clock and the vertical blank count, never the host clock.
  The run report's `services` section carries no host value, so two runs give identical reports apart from
  `host_seconds`.

## Play: input, rumble and the real cards (step 5)

- **S-PAD-LIVE** In play (`ServiceOptions::live_pad`) `scePadRead` of port 1 slot 0 answers from the frame the SDL
  thread last stored in `LivePad` (`src/system/live_pad.h`): the button word (active low, as S-PAD-DATA) and, in analog
  mode, the four axes right X, right Y, left X, left Y (frame bytes 4-7), 0x80 at the centre. Without a live pad the
  script of S-PAD-DATA is used. `src/ui/input_map.cpp` maps the keyboard and a gamepad (bindings, remapping, the stick
  rule below, keys moving a stick all the way, triggers past half travel as L2 and R2). Pressure values are computed
  (0xFF for a pressed button) and carried in `input::PadFrame`, but the game calls none of libpad's pressure functions,
  so none reaches it. Source: observed (the nine functions); ps2sdk (the layout).
  **The stick rule** (`stick()`): the host deflection (x, y, each -1..1, y positive downwards) gets a radial dead zone
  (0.2 of full travel by default, the overlay's setting), then a magnitude m = min(1, (length - dead) / (0.95 - dead)):
  the outer 5% of travel reads as full, as a DualShock 2's axes saturate before the stick meets its gate (the 5% is
  **own choice**, approved by the owner). The output (x, y) * m / max(|x|, |y|) stretches the round gate onto a
  DualShock 2's square one (the larger axis equals m, the direction is kept); bytes are 128 + 128 * v clamped to 0-255.
  So a cardinal push is unchanged (0x00 or 0xFF at full travel, the other axis 0x80), a full diagonal of a pad or of
  two keys is 0x00 or 0xFF on both axes, and in every direction the output only grows with the deflection. Opposite
  keys cancel on their own axis. Keeping the circle made a full diagonal read about 0x25 / 0xDB (less on a pad whose
  gate stops short of it), so the protagonist walked on every diagonal (S-PAD-STICK). The real gate's shape is **own
  choice** (no hardware to measure; PCSX2's axis scale of 1.30-1.40 is the same remedy, recalled). UNVERIFIED.
- **S-PAD-STICK** How the game reads the left stick. Source: observed (the disassembly and the generated code; the
  constants read from the image); the stick rule of S-PAD-LIVE answers it.
  - **The path.** The wrapper 0x00103110 stores libpad's bytes 6 and 7 (left X, Y) at +0x1e and +0x1f, and bytes 4 and
    5 (right X, Y) at +0x20 and +0x21, of its 0x36-byte pad record (port 1 at 0x007e09b0, port 2 at 0x007e09e6).
    0x00193ec0 copies both records (0x6c bytes, 0x00194024-0x00194040) to the input area 0x007e0940 or, when bit 0x10
    of the word at +0x1c of its argument is set (0x00193f98), clears the area and puts the sticks at 0x80
    (0x00193fb4-0x00194010). Everything below reads that area: left X 0x007e095e, left Y 0x007e095f, right X and Y
    0x007e0960 and 0x007e0961, the button word (active high) 0x007e094c.
  - **Walking and running.** The field mover 0x001e05b0 (a handler registered by 0x001e1230; state 1, which picks
    walking or running) turns the bytes into floats, byte - 128 (0x001e0700-0x001e0850); a D-pad bit of 0x007e094c
    replaces an axis by 128 either way (up 0x1000, down 0x4000, left 0x8000, right 0x2000). It does nothing while both
    axes are within 48 of the centre (compares at 0x001e0b54-0x001e0b8c: bytes 0x50-0xB0 are idle), sets an axis within
    48 to 0 (0x001e0c90-0x001e0cfc), takes the length of (x, 0, y) with 0x004c6ac0 (0x001e0e3c, the square root of the
    sum of squares), clamps it to 128.0 (0x001e0e50) and compares it with 125.0 (0x42fa0000 at 0x001e0e60, `c.lt.s` at
    0x001e0e6c). **Under 125 the speed is 13.0** (0x41500000) and the walk animation is chosen (0x001de630, from the
    test at 0x001e0ef0: a speed of 13.0 or less); **from 125 on the speed is 128 * V * sin(pi/2 * length / 128)** and
    the run animation is chosen (0x001ded40). pi/2 is the float at 0x007cae00 (gp - 0x7ef0, with gp = 0x007d2cf0 from
    0x001001c0); V is the float at 0x007ce234 (gp - 0x4abc), zero in the image, so set by the game (not followed); sin
    is 0x0052e878. The stick's angle, which only turns the protagonist, is 0x001b02c0 (dead zone 48 per axis, called
    from 0x001e0d74 with port 0, left stick).
  - **So the length counts, not an axis.** A cardinal push runs from a byte of 0xFD or more (0x03 or less), two equal
    axes from 0xD9 or more (0x27 or less); a stick reaching 0.7 per axis on a round gate stays under 125 below about
    0.98 of the gate. A real DualShock 2's square-ish gate gives bytes far past that, so the game never meets the case.
    With the host dead zone of 0.2 and the game's 48 of 128 (0.375), a cardinal push walks from 0.49 of the travel and
    runs from 0.93.
  - **Other readers** of the four bytes are cameras and debug screens (0x001dfa70, 0x001e3f10, 0x001e4bc0, 0x001e58d0,
    0x001e60b0, 0x0041aff0, 0x003625e0, 0x003628f0, 0x00382840). Those read cut each axis alone (0x001e3f10,
    0x0041aff0: 48 either way; 0x003625e0, 0x003628f0, 0x00382840: below 0x3c or from 0xbc); the rest are not read. The
    menus' direction bits come from the wrapper's own cut at 0x00103650 (per axis, a byte over 0xC0 is right or down,
    under 0x40 left or up: 0x001036a8-0x00103720), which a mapped diagonal also passes.
  - **UNVERIFIED**: that 0x001de630 and 0x001ded40 (two parallel tables of animation numbers by character, called with
    1 for the protagonist) are the walking and running ones (named by the speed split and the owner's report that a
    diagonal walked); the meaning of V and of the run speed's curve; and that the DualShock 4 diagonals that walked were
    short of the circle (the owner has not measured the pad's range).
- **S-PAD-RUMBLE-LIVE** `scePadSetActDirect` also publishes the motors: the byte whose alignment is 0 is the small
  motor (bit 0: on or off), the one whose alignment is 1 the large motor (0-255). The game gives both one intensity
  (0x00103bb4-0x00103bc8): 0xFF runs both, 0x96 (0x00150bb0, 0x0015bf38, 0x002d7cc8) the large one alone. The SDL
  thread scales them by the player's strength and sends them to the gamepad (`SDL_RumbleGamepad`, large to the
  low-frequency motor); they stop when the settings open or the run ends. Source: ps2sdk (the alignment values,
  recalled); [psx-spx](https://psx-spx.consoledev.net/controllersandmemorycards/) (command 4Dh maps the small motor to
  bit 0 of its byte); the mapping to SDL's motors is **own choice**. UNVERIFIED.
- **S-MC2-PERSISTENT** In play (`ServiceOptions::persistent_cards`) both slots are formatted cards in
  `data/user/memcards/slot1` and `slot2`, kept between runs; opening them first recovers a replacement that was cut
  short (`memory_cards.md` M-RECOVER). The accounting is `memcard::free_clusters` (the rules of S-MC2-ACCOUNTING).
  When the overlay imports or deletes a save, the next command sees "media changed" once
  (`memory_cards.md` M-CHANGED). The game runs while the overlay is open (K-PAUSE), so a job and a command never touch
  a card at once: the overlay's jobs and save list hold `LivePad::cards`, and a `sceMc2CheckAsync` poll that finds it
  held answers "still running" and carries the command out at a later poll (the EE thread never waits for it while the
  game runs).
  Headless runs keep S-MC2-CARD exactly.
