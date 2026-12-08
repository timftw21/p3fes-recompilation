# IOP services in src/system/

The native services stand in for what the game asks the IOP to do (DESIGN.txt
section 3). No IOP module is loaded or run, no SIF packet, DMA chain or SPU2
register is built or parsed: each service is bound at the library function the
game calls (`platform-bindings.tsv` lists every row and its evidence) and keeps
the state that function's meaning needs. This file records each service's
rules, their sources, and which are UNVERIFIED, as `kernel_semantics.md` does
for the kernel. Hand-written; the generators never touch it.

## What was read

- **The game's code**, in the disassembly (`p3fes-tool inspect`), for every
  library: the call sites, the arguments the game passes, what it tests in the
  results. Marked **observed**.
- **ps2tek** and **PS2SDK** (headers and sources: iopcontrol, iopheap,
  loadfile, sifrpc, libcdvd, libpad, libsdr, iox): the vocabulary and, where
  the game's library matches, the packet and structure layouts. Marked
  **ps2sdk**. libmc2, libdbc, the sound kit and CRI's PS2RNA have no PS2SDK
  counterpart.
- **The IOP modules on the disc** (SKSOUND, SKHSYNTH, SKSESQ, MODSESQ, SDRDRV,
  CDVDFSV and CRI_ADXI), read as data to learn what each service answers
  (command numbers, error codes, defaults). Nothing was loaded or run. Marked
  **iop code**.
- Anything else is **own choice**. Rules marked UNVERIFIED must be checked
  first when a difference appears.

## The IOP address space and the SIF layer

- **S-SIF-INIT** `sceSifInitRpc` and `sceSifInitCmd` set the two once-flags
  (0x0077f4b0 and 0x0077f4a8) and fill the structures translated code still
  reads: `cmd_data` at 0x00966a58, its handler table at 0x00966a80 (handlers 0
  and 1 as the SDK installs them) and the register bank at 0x00966c00, so
  `sceSifAddCmdHandler` works. Nothing waits for an IOP, no DMA handler is
  registered and no hardware register is read. Source: observed (0x00506148,
  0x005068a8). Documented by the code.
- **S-SIF-REBOOT** `sceSifRebootIop` accepts only
  `cdrom0:\LIB31\IOPRP310.IMG;1` (the string the game builds with sprintf from
  0x00678510 and 0x00678528) and only when the file is on the disc; any other
  image stops the run with IopReached. The IOP's memory and heap are cleared,
  the loaded modules and the cdvd state are forgotten, both SIF flags are
  cleared (the translated function does that through `sceSifExitRpc`) and the
  result is 1. `sceSifSyncIop` returns 1 and stores 0 at 0x0077f490 (the DECI2
  TTY flag, 0x005035e0). Source: observed. Documented by the code.
- **S-SIF-MODULES** `sceSifLoadModule` accepts the fourteen paths of the boot
  function 0x00197030 (`cdrom0:\LIB31\<NAME>.IRX;1`, upper case) when the file
  is on the disc and every service of the module the game uses is bound (the
  table in `src/system/iop_sif.cpp`: PADMAN needs libpad, DBCMAN libdbc, MC2_S1
  libmc2, LIBSD and SDRDRV libsdr, CRI_ADXI PS2RNA, the six sound kit modules
  the kit wrappers; SIO2MAN and SIO2D have no EE client). It records the id,
  path, arguments and size, and returns a positive id; SKHSYNTH is loaded twice
  and both must succeed or the boot loop spins (the game retries a negative
  result for ever). Any other module (MODMIDI, SKMIDI, SKMSIN, MSIFRPC,
  FTP_IRX, IRX_NEW) stops the run. Source: observed (the fifteen call sites).
  UNVERIFIED: what the real IOP returned for the second SKHSYNTH load.
- **S-SIF-ARGS** The module arguments are recorded as the bytes the game
  passes: `sdinit=0 spucore=1` for CRI_ADXI and `maxtrack=16 maxentry=16` for
  SKSESQ. They are not interpreted: the services behind those modules use the
  defaults the game relies on. Source: observed.
- **S-IOP-MEMORY** IOP memory is a 16 MiB space of handles that only native
  services resolve; nothing reads an address as EE memory. The console's IOP
  has 2 MiB; the model is larger so that the natives never run out where the
  real heap would not. Allocations are 64-byte aligned, first fit from
  0x00100000, so addresses repeat from run to run. Sources: the game never
  dereferences a returned address on the EE (observed: it is passed to DMA
  destinations, RPC payloads and libsd calls); the size and the alignment are
  own choice. UNVERIFIED.
- **S-IOP-HEAP** `sceSifAllocIopHeap` (heap function 1) and the allocator with
  a mode and an address (function 4, every caller passes 0 and 0) return a
  handle, 0 when the space is exhausted; `sceSifFreeIopHeap` returns 0, or -1
  for an address that is not an allocation. Source: ps2sdk (iopheap.c);
  observed for the callers and sizes (0x41040, 0x8d0, 0x4040 for PS2RNA and
  DTX; the sound-bank loader's file-sized and 0x1000 and 0x10000 buffers).
- **S-SIF-DMA** The user `sceSifSetDma` (0x00506088) copies each descriptor's
  bytes from EE memory (source masked to 29 bits) to the IOP address at once
  and returns a fresh nonzero id; `sceSifDmaStat` (syscall 118) then answers -1
  (finished). A destination outside the space stops the run. Callers: the
  game's sound-bank sender 0x0010cce0, libpad's command sender and CRI's DTR
  (the last two are bound above this call). Source: observed.
- **S-RPC-STOPS** `sceSifBindRpc`, `sceSifCallRpc` and `sceSifSendCmd` stay
  `iop` rows: whatever still reaches one stops with IopReached naming the
  server id and function. After the libraries below are bound nothing on the
  boot path does.

## fileio

- **S-FIO-DEVICES** The only paths served are `rom0:ROMVER` and `cdrom0:`
  (read-only). Every other device (host:, hst:, pfs0:, hdd:) is a development
  leftover and stops the run naming the path; `sceWrite`, `sceSync` and
  `sceLseek64` are `unbound` rows. Source: observed (the callers at 0x004c0954,
  0x001029ec and 0x00558cb8 belong to CRI's and CVFS's host and hard-disk
  devices).
- **S-FIO-DESCRIPTORS** Descriptors are the table slot, 0 to 31, lowest free
  first; a closed or invalid one answers -9, no free slot -19, a missing file
  -2. Source: observed (the fileio client's table at 0x00969a00).
- **S-FIO-ROMVER** `rom0:ROMVER` reads `0200AC20050620`, a newline and a NUL
  (16 bytes); at the end of the file `sceRead` returns 0 and writes nothing.
  The display set-up (0x004f90b8) reads it one byte at a time until a zero byte
  and tests `atoi(tail) > 20010608`. Source: observed. UNVERIFIED: the real
  file's bytes (the date is chosen after the test; the region letter is A for
  NTSC-U).
- **S-FIO-DIR** `sceDopen("cdrom0:\")` lists both dot entries, the LIB31 directory and five files in disc order
  with the ISO 9660 version suffix (`SLUS_216.21;1`), `sceDread` fills the
  0x144 byte `iox_dirent` (mode 0x1000 or 0x2000 at +0, size at +8, name at
  +0x40) and returns 0 at the end. The DVD check task 0x001934f0 scans for
  `SLPM_664.45;1` and `SLPM_666.89;1`, which the disc does not have. Source:
  verified ISO root directory and PS2SDK `iox_dirent`. Additional device-specific mode bits remain unverified.

## cdvd

- **S-CDVD-API** libcdvd's code is 0x0050f630-0x00511134 and the game uses nine
  functions: `sceCdInit`, `sceCdMmode`, `sceCdDiskReady`, `sceCdSync`,
  `sceCdRead`, `sceCdGetError`, `sceCdBreak`, `sceCdGetDiskType` and
  `sceCdLayerSearchFile`. There is no `sceCdSt*` (streaming), no
  `sceCdReadClock`, no callback: DESIGN.txt section 3's streaming and clock
  rows have no consumer in this executable (the clock would read UTC+9 for the
  title's own offset; nothing calls it). Source: observed (every
  `sceSifCallRpc` site of the range was enumerated).
- **S-CDVD-STATE** `sceCdInit` returns 1 (mode 5 shuts down) and forgets a read
  in flight; `sceCdMmode` records the media (the game passes 2, DVD) and
  returns 1; `sceCdDiskReady` returns 2 (SCECdComplete) at once;
  `sceCdGetDiskType` returns 0x14 (PS2 DVD); `sceCdGetError` returns the last
  read's error, 0 unless a read failed (0x30). The game treats 0, -1 and 0x20
  as fine. Source: observed; ps2sdk (the constants).
- **S-CDVD-READ** `sceCdRead(lsn, sectors, buffer, mode)` is asynchronous: it
  returns 1 when accepted, 0 while another read is in flight (the library never
  queues a second) or when the buffer is null. The mode must be the 2,048-byte
  pattern (the game's is {0, 0, 0}); another pattern stops. The sectors are the
  disc image's bytes at `lsn * 2048` (absolute LSN, the ISO's own).
  `sceCdSync(1)` answers 1 while the read is in flight, `sceCdSync(0)` blocks
  the thread (an event wait, not a host spin) until it completes. Source:
  observed (CRI's SRD 0x00558138 and dvCi 0x0055a1f0).
- **S-CDVD-TIME** A read completes a fixed 1 ms of virtual time after the
  request (`ServiceOptions::disc_latency_cycles`; `run --disc-timing` will
  model the drive). An I/O thread reads the sectors (positional, read-only); at
  the completion time the EE thread waits for it if it is not done, copies the
  sectors into guest memory and clears the busy flag. Nothing appears in guest
  memory before then, and no host thread touches guest state, so two runs give
  the same virtual time whatever the host does. Source: DESIGN.txt section 3
  and the brief; the latency is **own choice**. UNVERIFIED.
- **S-CDVD-BREAK** `sceCdBreak` abandons the read in flight (its buffer is left
  as it was), clears the busy flag at once and returns 1; with nothing in
  flight it returns 1. Source: observed (0x00558190 calls sceCdSync(0) next, so
  the flag must clear). UNVERIFIED for a break while idle.
- **S-CDVD-SEARCH** `sceCdLayerSearchFile(fp, path, layer)` looks the path up
  in the disc's ISO 9660 root (upper case, backslashes, the `;1` suffix: the
  searches are `\DATA.CVM;1`, `\BGM.CVM;1` and `\BTL.CVM;1`) and writes the
  0x24-byte result {lsn, size, name[16], date[8], 0}. It returns 1 found, 0 not
  found (the result zeroed), and refuses (0) while a read is in flight or for a
  layer other than 0. Source: observed (the library copies 0x24 bytes, not
  PS2SDK's 0x20). UNVERIFIED: the date layout and the extra word, which nothing
  reads.

## pad and dbc

- **S-PAD-API** The game uses nine libpad functions from its wrapper at
  0x00103000 and 0x00103110: `scePadInit`, `scePadPortOpen` (twice),
  `scePadGetState`, `scePadGetReqState`, `scePadRead`, `scePadSetMainMode`,
  `scePadInfoAct`, `scePadSetActAlign` and `scePadSetActDirect` (Sony 3.1 sends
  it by SIF DMA). The pad data areas are read only by libpad. Port 1 slot 0 is
  a connected DualShock 2 with no input in headless runs; port 2 is empty.
  Source: observed; ps2sdk (libpad names and values).
- **S-PAD-TIME** After `scePadPortOpen` the state is EXECCMD (5) for the first
  vertical blank, FINDPAD (1) for nine more, then STABLE (6); the request state
  is BUSY (2) until then. `scePadSetMainMode` is accepted when STABLE with
  nothing pending, reads as EXECCMD with request state BUSY for four blanks,
  then the pad's id is 0x73 (analog); `scePadSetActAlign` is busy for two. The
  state FINDCTP1 (2) is never reported: the game's state machine would take it
  for STABLE and skip the mode change. An open port that holds no pad is
  EXECCMD for the first blank, then DISCONN (0); a closed one reads 99.
  Sources: ps2sdk (the state values); the counts are **own choices** that make
  the game's machine (0x00103110: state 0 acts only on 2 or 6) take its path.
  UNVERIFIED.
- **S-PAD-DATA** `scePadRead` writes {0, id, 0xff, 0xff} (digital, length 4)
  or, in analog mode, {0, 0x73, 0xff, 0xff, 0x80, 0x80, 0x80, 0x80} (length 8):
  buttons are active low, so none pressed is all ones, and the sticks are
  centred. Returns the length, 0 when the pad is not stable. Source: ps2sdk
  (the frame layout); the lengths are UNVERIFIED.
- **S-PAD-RUMBLE** `scePadSetActDirect` is accepted when STABLE with nothing
  pending; the six bytes are the game's stack, of which only those the
  alignment maps (`{0, 1, ff, ff, ff, ff}`: bytes 0 and 1) are kept. The rumble
  request is recorded; there is no output yet. Source: observed.
- **S-DBC** The game calls one libdbc function, `sceDbcInit` (0x0051c3b8, from
  0x0018f108), which sets 0x00782b00 and returns 1. libdbc's other functions
  carry libmc2's page I/O and are reached only inside libmc2, which is bound
  above them. Source: observed.

## libmc2 and the memory cards

- **S-MC2-API** libmc2 (code 0x005130e8-0x0051c35c) is a whole memory-card file
  system on the EE (superblock, FAT, directory entries, a worker thread and
  three semaphores) over raw page I/O through libdbc. It is bound at the ten
  public functions the game calls: Init, CreateSocket, CheckAsync, GetInfo,
  Format, Stat, Read, Write, CreateFile and MakeDir. Names are inferred from
  behaviour; PS2SDK has no libmc2. Source: observed.
- **S-MC2-ASYNC** A call takes the one command slot and returns 0; a second
  call before the first is collected returns 0x81010010. `sceMc2CheckAsync`
  returns -1 with nothing outstanding, 0 while the command runs and 1 when it
  has finished, with the effects in guest memory and the result stored: a
  command takes at least one vertical blank, and its effects (including the
  writes to the caller's buffers) happen at the poll that completes it, as the
  worker's would. Source: observed (0x00514858, 0x00514900).
- **S-MC2-STATE** The first `GetInfo` after `CreateSocket` answers 0x81019003
  (media changed) after filling {2, formatted, free clusters}; later ones
  answer 0. A slot with no card answers 0x81010013 and writes nothing; an
  unformatted card {2, 0, 0} and 0x8101002f. Any other command before a
  `GetInfo` has revalidated answers 0x81010013. Source: observed (0x00515d80).
- **S-MC2-ACCOUNTING** The free space is counted in 1,024-byte clusters: every
  directory (the root included) uses ceil(entries / 2) with `.` and `..`
  counted, every file ceil(size / 1024); `CreateFile` needs one free cluster,
  `MakeDir` two, `Write` the clusters it adds; files never shrink; directories
  nest one level below the root. An empty formatted card has 8,135 allocatable
  clusters, of which the root uses one (8,134 free). The game needs 78. Source:
  observed for the rules; the 8,135 is PS2SDK's mcman geometry (41 reserved
  clusters) and **UNVERIFIED** for libmc2.
- **S-MC2-CARD** Slot 1 is an empty formatted card in a fresh folder under
  `data/local/scratch_card/` (one per process), removed at the end of the run;
  slot 2 holds no card. `/DIR/FILE` maps to `<folder>/DIR/FILE`; `Write` stages
  a temporary file and renames it, so a write is atomic. Entries carry the
  fixed time 2007-01-01 00:00:00 (the game never reads it) so that runs are
  identical. The settings overlay's real cards (`data/user/memcard/`, `.psu`
  and raw images) come with step 5. Source: DESIGN.txt section 3; own choice.

## The sound kit

- **S-SOUND-API** The game's whole sound path is `sceSdRemote` (server
  0x80000701) with three function numbers: SetParam (0x8010), the callback init
  (0xe620) and the kit channel (0x90f0). The Standard Kit modules have no
  server of their own: SKSOUND registers the user command with SDRDRV and the
  EE sends 0x40-byte packets whose byte 3 names the module (0 SKSOUND, 1
  SKHSYNTH, 4 SKSESQ). The natives stand at `sceSdRemoteInit`, `sceSdRemote`,
  `sceSdRemoteCallbackInit` and the eight kit wrappers (0x0051db00-0x0051e028).
  Any other `sceSdRemote` command, and any SKSOUND `set` operation the game
  does not use, stops the run. Source: observed; iop code (SKSOUND's
  dispatcher).
- **S-SOUND-PARAMS** The core state is what the game sets: master volume
  (MVOL), the mixer (MMIX 0x0fc0 and 0x0fcc), the effect mode 0x105 (hall plus
  clear), effect volume 60 of 127 as 15,480, effect enable, SPDIF mode 0 and
  core 1's master volume 127 as 0x3fff (re-sent every frame). The 7-bit to
  15-bit conversions are `x * 129` and `x * 32767 / 127`. Source: iop code
  (SKSOUND 0x0a64). UNVERIFIED: the MMIX bit names.
- **S-SOUND-TRANSFER** `sk_voice_trans` copies bytes from the IOP address space
  to a 2 MiB sound memory and returns the size; the six bank slots get the
  fixed regions the spu2mem allocator (translated, pure) computes: 0x5010,
  0x9b010, 0x14a010, 0x163010, 0x17c010, 0x195010. Source: observed.
- **S-KIT-OBJECTS** SKHSYNTH banks (eight, created from a HD, a BD or both) and
  entries (eight tracks), SKSESQ sequence data (sixteen) and players, with the
  kit's ids (the lowest free index for -1) and error codes: -101 no free slot,
  -102 bad parameter, -201 object not loaded, -202 in use, -310 unknown
  command. Starting a sequence returns a handle from a counter that wraps at
  32; stopping needs it to be active. Source: iop code (SKHSYNTH 0x0820, SKSESQ
  0x0770 and 0x0cfc). UNVERIFIED: the checks the code reading did not decode.
- **S-KIT-PLAYS** (step 5) A started sequence is played: the banks, tones and
  sequences are parsed and sequenced by `src/audio/sound_kit.cpp` and the
  mixer's voices render them, so the status query answers from the sequencer
  and a voice ends when its sample or release does. The formats and the rules
  are in `audio_rules.md` (F- and A-KIT rules); this replaces the step 3 rule
  that nothing made sound.
## CRI's PS2RNA

- **S-RNA-MODEL** ADX decoding stays translated and writes 16-bit PCM into one
  SJRBF ring per channel (8,192 samples). The natives replace PS2RNA's public
  functions and, with them, DTR, DTX and SJX: `PS2RNA_Init`, `Finish`,
  `Create`, `Destroy`, `SetXferReq`, `GetNumData`, `GetNumRoom` and
  `ExecServer`. The setters stay translated and write the guest handle table
  (0x007ab850, 16 entries of 0x64 bytes), which the natives read. Source:
  observed.
- **S-RNA-EXEC** `PS2RNA_ExecServer`, once a frame, runs (a) each handle's
  start step (a requested transfer starts when the rings are empty), (b) one
  chunk per running channel from the source ring to the output ring (the
  smaller of the source's contiguous data and the ring's contiguous free space,
  in units of 64 bytes; the source's space is freed the next tick) and (c) the
  consumption and the commands: while playing, each channel consumes `sfreq`
  samples a second of virtual time, then flush, sample rate, volume, pan and
  the play switch are applied. `GetNumData` and `GetNumRoom` change only here,
  so the playback position ADXT computes advances at the sample rate exactly.
  Source: observed (0x00560f78, 0x00558dd0, 0x0054c100, 0x0054c370).
  UNVERIFIED: the IOP's start latency and the pan law.
- **S-RNA-MIX** (step 5) The samples a channel consumes are pushed to the
  mixer as they are consumed (A-RNA-PCM in `audio_rules.md`); the rings and
  the consumption counter are as before. A stream that underruns is silent
  and the shortfall is counted; the EE's counters are not corrected, as on
  the IOP. This replaces S-RNA-MUTE.
## Determinism

- **S-DETERMINISM** A host thread reaches guest state only through a completion
  the EE thread collects at a virtual time (the disc reader, S-CDVD-TIME); the
  services use the virtual clock and the vertical blank count, never the host
  clock. The run report carries no host value in its `services` section, so two
  runs give identical reports apart from `host_seconds`.


## Play: input, rumble and the real cards (step 5)

- **S-PAD-LIVE** In play (`ServiceOptions::live_pad`) `scePadRead` of port 1
  slot 0 answers from the frame the SDL thread last stored in `LivePad`
  (`src/system/live_pad.h`): the button word (active low in the frame, as
  S-PAD-DATA), and in analog mode the four axes, right X, right Y, left X,
  left Y with 0x80 at the centre (the order of the frame's bytes 4-7). The
  keyboard and a gamepad are mapped by `src/ui/input_map.cpp` (bindings,
  remapping, a radial dead zone, keys moving a stick all the way, triggers past
  half travel as L2 and R2). Pressure values are computed (0xFF for a pressed
  button) and carried in `input::PadFrame`, but the game never enters pressure
  mode (it calls none of libpad's pressure functions), so no byte of them
  reaches it. Source: observed (the nine functions); ps2sdk (the layout).
  The scripted input of S-PAD-DATA is used when there is no live pad.
- **S-PAD-RUMBLE-LIVE** `scePadSetActDirect` also publishes the motors:
  the byte whose alignment is 0 is the small motor (on or off) and the one
  whose alignment is 1 the large motor (0-255). The SDL thread scales them by
  the player's strength and sends them to the gamepad (`SDL_RumbleGamepad`,
  large to the low-frequency motor). Source: ps2sdk (the alignment values,
  recalled); the mapping to SDL's motors is **own choice**. UNVERIFIED.
- **S-MC2-PERSISTENT** In play (`ServiceOptions::persistent_cards`) both slots
  are formatted cards in `data/user/memcards/slot1` and `slot2`, kept between
  runs; the accounting is `memcard::free_clusters` (the same rules as
  S-MC2-ACCOUNTING). When the overlay imports or deletes a save the next
  command sees "media changed" once (`memory_cards.md` M-CHANGED). Headless
  runs keep S-MC2-CARD exactly.
