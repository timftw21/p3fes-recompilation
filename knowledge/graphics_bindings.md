# Graphics bindings in src/system/

How the graphics libraries are bound where their meaning is (DESIGN.txt
sections 3 and 4: never an emulated GS, DMAC, VIF, GIF or VU): each rule, its
source and what is UNVERIFIED. Hand-written; the generators never touch it.
The code is `src/system/graphics.cpp`, `rw_pipelines.cpp` and `draw_list.h`.
Related: `platform-bindings.tsv` (every bound function and its evidence),
`renderware.tsv` (the RenderWare device), `kernel_semantics.md`,
`iop_services.md`, `render_rules.md` (the pixel rules) and `vu1_programs.md`
(the PS2All rules, V-PS2ALL-*).

## Sources and status words

- **observed**: the game's code in the disassembly (`p3fes-tool inspect`).
- **recalled**: ps2tek (https://psi-rockin.github.io/ps2tek/) for the register
  maps and the NTSC timing, PS2SDK's libgraph and libdma for the structures,
  not re-read. UNVERIFIED where the game's behaviour does not confirm it.
- librw is the format reference for RenderWare 3's structures (standard
  function ids, raster layout, render states). No emulator source was read.
- **own choice**: anything else, and UNVERIFIED.

## The draw list

Bound calls record their meaning in the native draw list (`draw_list.h`):
resource handles, draw state, vertices in float, meshes, uploads, readbacks,
clears, waits, VU1 programs, presents and opaque transfers. Nothing in it is
read from a GIF tag, a VIF code or a DMA chain.

- **G-STATE** `GraphicsState::state` is the GS state between draws (the draw
  environment's, then what draw calls set). It persists across presents and
  the list does not, so a frame's first draw appends its state again. A list
  is self-contained: resources are handles that persist in the renderer, and
  uploads copy their pixels into the list's pool at the call (the guest may
  reuse its buffer before the render thread draws).

## Registers the native services answer

A load or store that the generator proves is at a constant register address
becomes a runtime call (`hw_load32`, `hw_store32` and the doubleword forms),
as the EE timers do (`kernel_semantics.md` K-TIMER-*). `ps2::hardware_hooked`
lists them and `boot --plan` leaves them out of the hardware frontier. Any
other register (VIF, GIF, IPU, the other DMA channels) stops with
HardwareReached naming it.

- **G-FLOW** Constants reach a load or store across branches (a forward flow
  per function; constant only where every path agrees; a call keeps the
  registers the EABI saves). The generated code checks the real address
  against the constant first, so a wrong constant only misses a hook.
  `explore` still forgets constants at each basic block, so
  `hardware_sites.tsv` lacks these references.
- **G-INTC** `I_STAT` (word) is the kernel's interrupt state: a read gives the
  pending causes, a write acknowledges the causes written as 1. `I_MASK` is the
  kernel's mask: a write toggles the bits written as 1. libkernl's vertical
  blank wait (0x005035f0, 0x00503680) polls `I_STAT` with interrupts off.
  Recalled (ps2tek). UNVERIFIED.
- **G-DMAC** `D_CTRL`, `D_STAT`, `D_PCR`, `D_SQWC`, `D_RBSR`, `D_RBOR` and
  `D_STADR` keep what was written. `D_STAT`'s low half clears the status bits
  written as 1, its high half toggles the masks. `D_ENABLEW` reads back through
  `D_ENABLER` (reset value 0x1201). Recalled (ps2tek). UNVERIFIED.
- **G-SPR** The scratchpad channels 8 (from) and 9 (to) answer CHCR, MADR,
  QWC, TADR and SADR. A CHCR store with STR set in normal mode copies `QWC`
  quadwords at once between the scratchpad at SADR (14 bits, wrapping at
  16 KB) and main memory at MADR, then clears STR, zeroes QWC, advances MADR
  and SADR and sets the channel's `D_STAT` bit. MADR, TADR and SADR are
  quadword aligned. DIR remains 0 for transfers from scratchpad and 1 for
  transfers to scratchpad ([PS2tek](https://psi-rockin.github.io/ps2tek/)).
  DMAE and the enable bits are
  ignored; chain and interleave modes stop naming D8_CHCR or D9_CHCR (never
  reached). So the game's copy helper 0x0010e630, the packet buffer's flush
  (0x004d4a60, 0x004d5e90) and the pipelines' transfers stay translated. The
  wrappers 0x00580f10, 0x00580fe8 and 0x00581070 are native: they store SADR
  through a channel pointer the guest window does not map. Source: the game's
  code; the registers recalled (ps2tek). UNVERIFIED: the status bit.
- **G-CPCOND0** `bc0f` and `bc0t` test "every channel D_PCR selects is idle".
  Nothing is ever in flight, so the condition is true and the 201 wait loops
  fall through. Documented by the game's code.
- **G-VIF-ERR** `VIF0_ERR` and `VIF1_ERR` keep their low three bits (the
  queue's set-up masks the error interrupts). Nothing raises one.
- **G-GS-REGISTERS** The GS privileged registers (PMODE, SMODE1, SMODE2, SRFSH,
  SYNCH1, SYNCH2, SYNCV, DISPFB1 and 2, DISPLAY1 and 2, EXTBUF, EXTDATA,
  EXTWRITE, BGCOLOR, CSR, IMR, BUSDIR, SIGLBLID) are doublewords; a word access
  uses the low half. Display registers read back what was written (write-only
  on the console; the game reads only CSR). IMR is the kernel's (K-GS-IMR).
- **G-CSR** CSR reads ID 0x55 and REV 0x1B (bits 24-31 and 16-23), FIFO empty
  (bit 14), FINISH (bit 1) always, VSINT (bit 3) when a vertical blank has
  started since it was last cleared, and FIELD (bit 13) the last vertical
  blank's parity (K-VSYNC-CSR). Writing 1 to VSINT, or RESET (bit 9, counted),
  clears VSINT. SIGNAL, HSINT and EDWINT are never set. Recalled (ps2tek).
  UNVERIFIED: the revision (G-CSR-ID in the code: libgraph stores it and
  sceGsPutDispEnv, 0x004f94e0, compares it with 1, so 0x1B takes the DISPFB2
  branch) and FINISH (G-CSR-FINISH), set as soon as drawing is sent, not when
  the renderer finishes.

## The virtual display and presents

- **G-PRESENT** A present is a store to DISPFB1 or DISPFB2 that changes the
  page, X or Y of the circuit that counts, while PMODE enables it: circuit 1
  when enabled, else circuit 2 (the game flips both together, showing one
  buffer twice, a line apart, blended at half alpha). A circuit's first
  selection is the display set-up, not a frame. Showing a buffer makes its
  render target when no draw environment named it. Each present keeps a frame
  summary (number, virtual time, vertical blank, counts by command kind,
  buffer, circuit) and ends the run when `run --frames N` asked for N (reason
  `frames`). UNVERIFIED: a game that flips by rewriting the same page would
  never present.
- **G-PRESENT-LIST** A present appends a Present command (the target and the
  display area: DISPLAY's width over MAGH + 1, its height over MAGV + 1,
  DISPFB's offset) and hands the list to the renderer, which returns drawn
  lists for reuse (`Renderer::recycle`). `run --screenshots` and
  `--screenshot-every` write the area after the list is drawn.
- **G-DISPLAY-MODE** The mode is the registers the game writes (PMODE, SMODE2,
  DISPLAY1 and 2, DISPFB), the `SetGsCrt(interlace, mode, frame)` call
  (K-SETGSCRT) and the driver's variables at 0x00965748 (width), 0x0096574C
  (height), 0x00965750 (bits per pixel) and 0x00965754 (flags), read at each
  present; the report carries all four. The game sets PMODE 0x8067 (both
  circuits, alpha 0x80), interlaced field mode (SMODE2 1), DISPLAY 2,560 x 448
  (MAGH 4) at (636, 50), 640-wide PSMCT32 frame buffers at pages 0 and 140, a
  depth buffer at page 280, and driver variables 640 x 448 at 32 bits. The
  first present comes after 919,648,402 EE cycles (3.118 s, vertical blank
  187). The call at `0x004f94e0` supplies the second read before
  `0x004d47f0` selects the first. Submit the present with both rectangles
  from this flip. The second reads 447 rows at Y = 1. See
  [R-PRESENT](render_rules.md#presentation) for the blend.

## libgraph and libdma

- **G-DRAWENV** `sceGsPutDrawEnv` (0x004f9850) takes a giftag and the entries
  of a `sceGsDrawEnv1`. When the eight A+D addresses are where
  `sceGsSetDefDrawEnv` (0x004f9668) puts them (FRAME_1, ZBUF_1, XYOFFSET_1,
  SCISSOR_1, PRMODECONT, COLCLAMP, DTHE, TEST_1: the fixed layout, not a walk
  of the tag), it records the frame and depth targets and a state: frame and
  depth masks, offset, scissor, colour clamp, dither, alpha test (method,
  reference, fail mode), destination alpha test and depth test. The scissor
  gives the frame target's height. Any other layout is an opaque transfer,
  counted (`draw_env_nonstandard`).
- **G-DRAWENV-2** `sceGsSwapDBuff` (0x004fa738) sends both contexts in one
  17-quadword sceGsPutDrawEnv packet: the first context's eight entries, then
  the second's (FRAME_2 page 140, ZBUF_2 page 280, XYOFFSET_2, SCISSOR_2
  640 x 448, PRMODECONT, COLCLAMP, DTHE, TEST_2: addresses 0x4d, 0x4f, 0x19,
  0x41, 0x1a, 0x46, 0x45, 0x48 in the library's order). They are decoded into
  `GraphicsState::state2` when the addresses match (`draw_env_context2`). No
  draw uses the second context yet; one whose PRIM names it would.
- **G-DRAWENV-CLEAR** A clear packet after a double buffer's environment
  (sceGsClear: TEST_1, PRIM, RGBAQ, XYZ2 twice, TEST_1, in the library's order)
  is drawn as a sprite under the environment's state (`draw_env_clears`);
  other content stays opaque. The boot sends none, so only the layout check
  covers it.
- **G-DMA** Native: `sceDmaReset` (clears the shadow registers, returns the old
  DMA enable bit), `sceDmaSend`, `sceDmaSendN`, `sceDmaRecvN`, and
  `sceDmaSync` and `sceGsSyncPath` (never busy). The channel is the register
  block's address `sceDmaGetChan` returns from the table at 0x0077f2d0: a
  scratchpad channel copies, VIF1 and the GIF record a transfer, any other
  stops. `sceGsResetPath` clears VU1's visible enables and forced break. The display reset
  at 0x004d6b10 resets both units ([K-VU-CONTROL](kernel_semantics.md#vu-control-registers)).
  There is no native VIF or GIF queue to clear. A wait keeps the command order. The CPU-visible transfer
  below completes synchronously, before its caller can consume the bytes.
- **G-STORE-IMAGE** At `0x004de86c` and `0x004dea44`, RasterLock calls
  `sceGsSetStoreImage` (`0x004f9ce8`) for one row group at a time. Observe
  the request pointer, base block, row width in units of 64 pixels, format,
  origin and dimensions. At `0x004de8d8` and `0x004deab0` it calls
  `sceGsExecStoreImage` (`0x004f9e28`) with that pointer and the destination.
  Finish earlier draws, read the requested rectangle and pack the rows into
  guest memory. A CT16 colour recovers its five bits per channel and one alpha
  bit. CT24 returns three bytes. Depth keeps the integer bits. See
  [GS §§4.1–4.2.2](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md).
  The caller advances by the packed row size times the number of rows.
  It retries on −1. Success returns zero as at `0x004fa484`. An unknown
  target, format, pitch or request stops with the call's name. This binding
  covers the page-aligned requests prepared by the driver. No packet is parsed.
- **G-PROGRAM** A VIF1 transfer from the header of a microprogram upload in
  `vu_code.tsv` records the program (a Program command and
  `vu1_programs_uploaded`). No microprogram runs.
- **G-GS-DEFAULTS** The driver's display set-up (0x004e1060) sends two packets
  before the first frame, read once by hand (`--stop-on-opaque` and
  `P3FES_DUMP_OPAQUE=1` print them; nothing interprets them at run time):
  - a 13-quadword register packet (0x00965770): ALPHA_1 0, FRAME_1 page 0
    1024 wide, PRMODECONT 1, SCISSOR_1 0 to 1023, TEST_1 ZTE with ZTST ALWAYS,
    XYOFFSET_1 0, ZBUF_1 page 256 PSMZ16S with depth writes off, then PRIM 6
    and a sprite from (0, 0) to (1023.9, 1023.9) in colour 0: the start-up
    clear of the first 1024 x 1024 pixels to transparent black;
  - the VIF1 chain at 0x007b5080 (sent by 0x004e1af8): GIF register writes
    with TEXA 0x0000008000000000 (TA0 0, TA1 0x80, AEM 0), ALPHA_1 0x44 (Cs,
    Cd, As, Cd: source alpha over) and TEST_1 0x0005140b (alpha test GEQUAL
    0x40 failing to FB_ONLY, depth test GEQUAL), and VIF codes of the driver's
    VU1 set-up that were not read.

  The render targets start black and every draw environment sets the
  registers again, so both packets are accounted (`display_setup_packets`),
  not opaque. `GsState`'s TEXA defaults are the chain's; its alpha and test
  defaults are RenderWare's, for draws no render state call has set up.
  UNVERIFIED: that nothing else in the chain (the VU1 set-up) matters.

## The driver's DMA queue and its packets

- **G-QUEUE** The driver's display set-up 0x004e1060 initialises its DMA
  queue and RasterShowRaster 0x004d9460 queues the display flip. The runner
  0x004d4350 (called by the DMAC interrupts of channels 1 and 2, and by
  software with -1) and the vertical blank handler 0x004d47f0 are native
  transcriptions of the translated code with the hardware starts replaced. An
  entry is 8 bytes, a command byte and an argument: `C` nothing, `O` a
  callback (the queue waits for the next completion while it returns 0), `A`
  and `@` a pending display flip, `B` a counter decrement, 0x7f a jump, 1 a
  VIF1 transfer, 2 a GIF transfer, 0x21 both (the VIF1 chain, then the GIF
  chain in the next entry); the names come from the characters, not
  documentation. Each transfer is recorded, raises the busy count and
  completes after 512 cycles with its channel's DMAC interrupt, which lowers
  it: the console's sequence with a made-up duration (**G-TRANSFER-TIME**, own
  choice, UNVERIFIED). The vertical blank handler puts the field's display
  environment (sceGsPutDispEnv, translated), writes DISPFB1 and DISPLAY1 from
  the flip's block, patches the field bit in the draw environment packets,
  and starts the next draw environment's GIF chain (a record) or runs the
  queue.
- **G-OPAQUE** A transfer of GS packets whose builder is not bound is recorded
  with its path (VIF1 or GIF), address, the quadwords the call gave (0 for a
  chain) and the sending function, and never read. The report ranks the
  senders (`opaque_transfer_senders`, also per frame). A sender other than the
  queue runner 0x004d4350 (which hands over what was enqueued) or the display
  set-up is an unbound builder.
- **G-QUEUE-CLOSE** The packet close and enqueue 0x004d4df0 is observed to
  count its callers (`packet_queue_closed_by`). In the 314 frames before the
  first movie (8.4 s of virtual time) it runs once a frame, from the queue
  wait 0x004d53f0 that the camera begin update and clear call: that frame's
  opaque transfer is the packet buffer the camera functions filled, whose
  clears their natives record.
- **G-PACKET-OPEN** The packet open functions 0x004d59d0, 0x004d54e0 and
  0x004d5fe0 (they reserve room in the scratchpad packet buffer) are observed.
  Every builder of GS packets calls one first, so their callers are the
  builders, ranked in the report (`packet_builders` with an `accounted` flag,
  in total and per frame). Before the first movie they were the render state
  setter 0x004d6b90 (50,612 packets, recorded as state), the register setter
  0x004d7f60 (5,898), the helpers 0x004ec100 (3,696) and 0x004f1020 (3,101),
  the camera begin update (3,170) and clear (1,270), the flip queue 0x004d5270
  (316), 0x004d6250 (62) and 0x004dfdd0 (1, the start-up render states). The
  driver's own functions (0x004d4000 to 0x004e3000) are accounted, bound by
  meaning. The helpers' packets, once or twice per camera begin update, are
  inferred to be camera set-up (matrices) from that rate and the black frames;
  nothing reads them (UNVERIFIED). The other callers of 0x004d59d0 are twenty
  functions at 0x0046b8e0 to 0x0047a710, four at 0x003294d0 (natives,
  G-EFFECT-MASK), three at 0x004a0e00 to 0x004a2790 (the PS2All and Im3D
  bridges) and three at 0x004f0c70 to 0x004f1b30.
- **G-HELPERS** 0x004ec100 and 0x004f1020 open packets for the driver's camera
  functions (accounted) and for the engine's own drawing and Im2D handlers
  (not). `rw_helper_enter` records the caller of the last run;
  `--stop-on-opaque` names that caller.
- **G-OPAQUE-STOP** `run --stop-on-opaque` ends the run (reason
  `opaque_transfer`) naming the function: a builder that is not accounted, at
  its open, before anything is sent (`stopped_at` says so), or a transfer sent
  by a function other than the queue runner (address, quadwords, path). It
  prints a transfer's first 16 quadwords as raw hex on stderr. The boot to the
  first movie (320 opaque transfers in 314 frames, all from the queue runner)
  and the title to NEW GAME run without stopping; PS2All packets stop it
  (G-PS2ALL-PACKETS).

## RenderWare 3.7.0.2's PS2 driver: rasters

The device is at 0x0077f0f0 and its standard function table at 0x0077f010
(`renderware.tsv`). Its raster, camera, render state and packet functions are
**observed** (`platform-bindings.tsv` kind `observe`): they stay translated,
because RenderWare's raster bookkeeping and the driver's GS memory management
are guest state the game reads back; a native runs first with the arguments,
records the call and changes no register. RwRaster: parent +0, pixels +4,
palette +8, width +0xc, height +0x10, depth +0x14, type +0x20, format byte
+0x23; the driver's extension is at the offset in the word at gp - 0x4248.

- **G-RW-RASTER** `RasterCreate` (0x004db350) records a CreateTarget (camera,
  depth and camera texture rasters: types 2, 1, 5) or a CreateTexture (type 4
  and others) with the width, height and a GS pixel format. Type and format
  come from the creation flags (a2), the sizes from the raster addressed by
  a1. The routine copies a1 at
  0x004db370 (create) and 0x004dd2f4 (destroy); lock, unlock and palette
  unlock read the raster through a1 at 0x004de0dc, 0x004decf0 and 0x004defdc.
  Flags without a format leave it to the raster's depth (0x004d95f4: 32 is
  8888, 24 is 888, 16 is 1555, 8 and 4 are palettes). UNVERIFIED: the pixel
  format mapping of the less common formats (G-RW-FORMAT in the code).
- **G-RW-PAL-FLAGS** rwRASTERFORMATPAL8 is 0x2000 and PAL4 is 0x4000
  (RenderWare 3's header). Indexed pixels are linear unless the extension says
  they are in the GS's order (`render_rules.md` R-REINTERPRET-T4 and -T8).
- **G-RW-POW2** A texture raster (type 4) is made at the next powers of two of
  its width and height; uploads fill its top-left corner. UNVERIFIED for
  textures whose sizes are not powers of two and that the game addresses by
  texel.
- **G-RW-LOCK** A read lock (mode & 2) can return the existing CPU pixels.
  The translated driver requests a transfer only when needed (G-STORE-IMAGE).
  A write lock
  (mode & 1) then the unlock copies the raster's pixels (width x height texels
  of its depth, rows packed, from the pointer at +4; the level in mode bits
  8-15) into the list as an Upload in the raster's format. A raw lock
  (mode & 8, rwRASTERLOCKRAW) of a raster in the GS's order is converted to
  linear first. UNVERIFIED: that a plain lock hands out linear pixels (the
  driver converts them to the GS's layout at the unlock, so it should).
- **G-RW-PALETTE** `RasterUnlockPalette` (0x004defd0) creates the raster's
  palette once and uploads its entries (RwRGBA words from the pointer at +8,
  256 for PAL8, 16 for PAL4) verbatim: the driver copies the bytes
  (0x004f0c70), and the game's palettes already carry the GS's 0 to 0x80
  alpha (most top out at 0x80, the dialogue glyphs ramp to 0x6f). Values up to
  0xFF survive and can give blend factors above one (halving them dimmed every
  blended indexed texture). The texture raster state selects the palette with
  the texture.
- **G-RW-PAL-CSM1** A 256-entry palette in guest memory is always in the GS's
  order: CSM1, entries 8 to 15 and 16 to 23 swapped in every group of 32. It
  is sent with `kCsm1`, at a palette unlock and at the residency upload alike,
  and the renderer un-swizzles it. The driver's own writer stores that order
  (0x004eb42c: `(i & 0xe7) | table[(i >> 3) & 3]`, the table at 0x007bcf60),
  the Atlus TMX loader 0x0010e880 copies the file's palette as it is, the lock
  0x004def10 and unlock 0x004defd0 change nothing, and both upload paths send
  16 x 16 entries under a TEX0 whose CSM bit is 0. **observed**.
- **G-RW-RESIDENT** `0x004efa00` (raster, GS address), the driver's upload of
  a raster to GS memory, is native; its callers, the residency functions
  0x004f1780 and 0x004f02e0, stay translated (their page cache is guest
  state). Calls at `0x004f1a7c` and `0x004f0608` request the raster's current
  contents. Compare each level with the previous upload, including a write
  unlock. Track a wide hash (`common/fast_hash.h`) of the pixels and their
  layout. A plain lock supplies linear pixels before the driver can convert
  them in place at `0x004dedd4` or `0x004deed8`. A subsequent upload reads
  the layout the guest now supplies. The palette has its own hash including
  the CSM1 layout. A CPU change with neither an unlock nor an upload request
  remains unverified. A CPU store alone does not send pixels to the GS.
- **G-RW-ADOPT** The Atlus sprite code keeps arrays of 0x90-byte RwRasters
  (one at 0x0157f428 + n * 0x90 in the 4/7 run). The first comes from
  RwRasterCreate (0x004ce0f0, flags 0x4504); the code fills in the others
  itself (parent = the raster, pixels, palette, width, height, depth, stride,
  type 4, format byte) without RasterCreate. The dialogue portraits are such
  rasters (512 x 512 PAL8, format byte 0x25, set as the texture by
  0x001059b0). `rw_render_state_set` (texture raster) and
  `rw_raster_resident` adopt an unknown raster from its own header when it is
  a type 4 raster that is its own parent, with a size the GS holds and a depth
  its format agrees with; it then uploads like any other (a palette made at
  its first upload goes to the current state when it is the texture). The
  report counts `adopted_rasters` and lists `unknown_texture_rasters` (sets,
  setter, first header words). None is adopted in The Journey to present
  42,500, The Answer to 18,000 or Tartarus to 4,500: every raster those runs
  draw came through RasterCreate.
- **G-RW-MIP** The level-count query `0x004df0e0` checks the raster's mipmap
  flag and returns one plus MXL from extension byte +0x16. The texture state
  helper `0x004f1e40` combines that byte, the K and L fields at +0x14 and the
  RwTexture filter mode; mode 6 blends neighbouring texels and levels. The
  raster lock at `0x004de38c` selects the storage layout from extension flag
  bit 0. Its native level walk at `0x004deb60` uses the minimum storage
  rectangle from `0x004db200` (2 texels wide for PSMCT32, 4 for PSMCT16, 8 for
  PSMCT24 and linear indexes; 16 x 4 for PSMT8 and 32 x 4 for PSMT4 in the
  GS's order), rounds the byte count to 16 and skips 0x50 bytes before the
  next level's texels. The classroom's 64 x 64 PSMT4
  reflection has levels of 64, 32, 16 and 8 pixels square; the two smallest
  occupy 32-pixel-wide storage, and all share the material palette.
- **G-RW-TEX0** The texture setter at `0x004f1250` takes TEX0 from words +8
  and +12 of the selected raster's extension: bit 34 selects RGB or RGBA,
  bits 35-36 the texture function. Evidence: the Tartarus encounter blur
  samples alternating display buffers as RGB and blends by vertex alpha (128
  to copy the previous picture, lower for two enlarged quads); using the
  buffer's alpha erased the field image.
- **G-GAME-UPLOAD** 0x00191d70 (raster, data, width / 16, height / 16) is the
  Atlus engine's upload of a picture to a raster's GS memory: an Upload of
  PSMCT32 pixels, rows packed (`movies.md` M-DRAW).

## Render states and the driver's register images

- **G-RW-STATE** `RwDevice.fpRenderStateSet` (0x004d6b90) keeps RenderWare's
  states as the GS state a draw would use: texture raster, depth test, depth
  write, texture filter (the table at 0x007bccc0 and the PS2All helper
  0x0049ca50 select bilinear within a level for modes 2, 4 and 6), fog enable
  and colour. The blend, the alpha test and the addressing come from the
  driver's images (G-RW-BLEND, G-RW-CLAMP); the recalled pairs (source alpha
  over, additive by alpha, additive) are only the fallback before those
  images hold a value. Other states are counted (`unmapped_render_states`).
  UNVERIFIED: the numbers are RenderWare 3's, recalled.
- **G-RW-VERTEXALPHA** SHADEMODE (state 7) is flat 1 and Gouraud 2.
  VERTEXALPHAENABLE (state 12) turns blending on through the PRIM image
  (G-RW-BLEND).
- **G-RW-BLEND** A RenderWare draw's blend and alpha test are what the
  translated render state setter 0x004d6b90 leaves in its images of the GS
  registers, read when the draw is recorded (`rw_draw_state`):
  - PRIM at gp - 0x4f30: ABE (bit 6) when VERTEXALPHAENABLE is set or the
    texture raster's format is not 888 (`cFormat & 0xf != 6`, the word at
    gp - 0x4238, 0x004d6cc4); FGE (bit 5) follows FOGENABLE; TME (bit 4) a
    texture raster.
  - ALPHA_1 at gp - 0x4288 (register 0x42): SRCBLEND and DESTBLEND map through
    the jump tables at 0x007bcc90 and 0x007bcc60 to an index 0 to 5 (ZERO 1,
    ONE 2, SRCALPHA 5, INVSRCALPHA 6, DESTALPHA 7, INVDESTALPHA 8; any other
    value returns 0 and changes nothing). The pair picks a word of the 6 x 6
    table at 0x0077ef80 (`[destination][source]`); FIX is 0x80 for ONE, ONE.
    A pair the GS has no form for is -1: the image becomes -1 and no register
    write is queued, so the GS keeps its ALPHA (the binding keeps the last
    valid image). The starting indices are SRCALPHA and INVSRCALPHA (data
    words 2 and 3 at gp - 0x4f28 and gp - 0x4f24).
  - TEST_1 at gp - 0x42b0 (register 0x47): ATE follows the texture raster's
    alpha as ABE does; ALPHATESTFUNCTION (29, table 0x007bcc30) and
    ALPHATESTFUNCTIONREF (30: `value * 0.50196`) set ATST and AREF and turn
    AFAIL to KEEP.

  Zero is a valid register image. The title screen's glow, logo and "press any button" box
  match `data/local/references/user-2026-12-07/4-title-reference.jpg`. The
  PS2All bridges set ABE, ATE and CLAMP themselves (`vu1_programs.md`
  V-PS2ALL-BLEND).
- **G-RW-CLAMP** A RenderWare draw's texture addressing is the driver's
  CLAMP_1 image at gp - 0x4298, read when the draw is recorded
  (`rw_draw_state`). The setter (TEXTUREADDRESS 2, U 3 and V 4: 0x004d6df8,
  0x004d6e88, 0x004d6f30) takes only wrap (1) and clamp (3); for mirror (2) and
  border (4) it returns 0 and changes nothing. 18 calls ask for border, among
  them the sprite helper 0x001127d0 and the portraits 0x001058a0, so those
  sprites use what the last accepted call or the last 3D draw left: the PS2All
  and MatFX bridges put their material's addressing in the image (0x004a0eac
  to 0x004a0ef8). The one exception is a screen effect's own CLAMP_1
  (0x003295c0, G-EFFECT-MASK), sent past the image: it holds
  (`GsState::clamp_override` in `rw_state`) until 0x00329630 restores the image
  or an accepted address state sends it. **observed**.
- **G-RW-DEPTH** The setter at 0x004d7000–0x004d70f0 selects GEQUAL
  or ALWAYS in TEST_1 and controls depth writes separately through bit 32
  of ZBUF_1 at gp - 0x42c0. Draws take the alpha, destination alpha and
  depth tests together. The MatFX bridges at 0x0046cd94, 0x0046e1d0 and
  0x004729d4 combine the pass's test word with bits 16–18 of TEST_1.
  A clear ends with the test word supplied after the sprite. Observed on
  the disc and checked against the [GS register layout](https://psi-rockin.github.io/ps2tek/).
- **G-BLEND-UNMAPPED** Superseded by G-RW-BLEND. The movie sets source blend 5
  (source alpha) and destination blend 9 (destination colour); 9 is outside
  the driver's table, so the destination stays what it was.
- **G-FOGCOL** FOGCOLOR (15) is stored as FOGCOL with red and blue swapped
  (`((v >> 16) & 0xff) | (v & 0xff00) | ((v & 0xff) << 16)`, image at
  gp - 0x42a0), as `rw_render_state_set` does. FOGTYPE (16) accepts only 1
  (linear); 2 and 3 return 0. **observed**.
- **G-RW-DATE** The driver's register setter 0x004d7f60 (register, value)
  writes ALPHA_1 (2: the image at gp - 0x4288) or TEST_1 (3: the low 16 bits,
  ATE to DATM, into the image at gp - 0x42b0, keeping its depth test bits) and
  sends the register at once. The game uses it for what no render state sets:
  the field shadow's mask quads (0x0019c4b0, through 0x001997e0) draw with
  TEST_1 0x317fb (alpha test GEQUAL 127, AFAIL FB_ONLY: the top rows cleared)
  and 0x3c803 (alpha test ALWAYS, DATE and DATM: only where the destination
  alpha has bit 7 set, the protagonist's pixels). `rw_draw_state` takes DATE
  and DATM from the image. **observed**.
- **G-EFFECT-MASK** The Dark Hour's moving shadows take two draws. Before the
  mask draw, 0x003294d0 sets the low 24 bits of FBMSK in the driver's FRAME_1
  image (gp - 0x42b8), keeping all destination RGB; 0x00329550 restores the
  saved mask. The next draw blends a screen sample by the alpha just written;
  the subtractive form in the capture is
  `destination RGB - source RGB * destination alpha / 128`. Where the caller
  limits screen sampling, 0x003295c0 sets CLAMP_1 from its argument and
  0x00329630 restores the driver's image (gp - 0x4298); at 0x00348ec4 the
  region is x = 0..639, y = 0..447, at 0x0034f5b0 the argument is 0 (repeat).
  All four are natives (the addressing: G-RW-CLAMP).

## The camera

- **G-RW-CAMERA** The camera functions are observed.
  `CameraBeginUpdate(0, camera, 0)` (0x004d84c0) records the camera's frame and
  depth targets; `CameraClear(camera, RwRGBA, flags)` (0x004d8f40) records one
  Clear over the raster's rectangle: colour (flags bit 0, the alpha scaled by
  0x3f008312 to the GS's 0x80 = 1.0 as the driver does) and depth 0 (bit 1).
  A camera raster is the render target of the page the driver gave it. A
  camera texture (type 5) holds it in its extension at +8: the page in bits
  5-13, the width in 64-pixel units in bits 14-19, the pixel format in bits
  20-25, which the camera functions turn into FRAME_1. The display camera
  (type 2) has none: the driver draws it into its double buffer's back buffer,
  FRAME_1 being the word at 0x009649f0 or 0x00964b60 by the parity of the
  flip counter at gp - 0x4278, ZBUF_1 the word at gp - 0x42c0 (0x004d8dd8 and
  0x004d940c read exactly this). Source: the game's code. UNVERIFIED beyond
  what those functions read.
- **G-RW-DITHER** CameraBeginUpdate sends DTHE 1 when the camera's raster has
  fewer than 24 bits, else 0 (0x004d8794 to 0x004d87c4). DIMX is
  0x6071243571603524, sent once by the driver's start-up render states
  0x004dfdd0; only register 1 of 0x004d7f60 could change it, and no call uses
  it. The one 16-bit camera raster is the screen dissolve's: the task
  0x00351a10 (started by 0x00351bb0 with a length of 8 or 12 frames, from 16
  calls in 0x002a4c70 to 0x002e8820) copies the shown picture to 512 x 256
  PSMCT16S and fades that copy out over the new picture. **observed** (the
  packets of a dissolve started by hand carry FRAME_1 0x0a0801d8 and DTHE 1).
- **G-RW-PAGE** The driver hands GS pages out again. When a camera texture
  brings another pixel format to a page a target already stands for,
  `target_at` sends CreateTarget again for the same handle: the old picture is
  gone. **own choice**; not reached in the runs so far (the field shadow is at
  page 504, the dissolve at 472).
- **G-RW-CAMTEX** A camera texture raster (type 5) read as a texture is the
  render target of its GS page (the target a camera drawing into it writes),
  not the handle RasterCreate gave it, and its texture is the raster's own
  size (at the next powers of two, as TEX0's TW and TH) at the target's top
  left corner, not the whole target (`GsState::target_texture_size`).
  Evidence: the field shadow's 128 x 128 raster. **observed**;
  `run --selftest render` checks the size.
- **G-WIDE** (2026-12-10; an enhancement, DESIGN.txt section 12, off by
  default) Widescreen widens the game's own cameras, so its projection and
  its culling agree. `RwCameraSetViewWindow` is 0x004c9f90: it stores the
  window at camera +0x68 and +0x6c, 1 / x and 1 / y at +0x70 and +0x74, then
  calls RwFrameUpdateObjects (0x004cb270) on the camera's frame. Its callers
  (0x00195980 from the raster's aspect, 0x0019c4b0 twice, the field of view
  setter 0x001a4580: x = c * tan(fov / 2), y = tan(fov / 2), 0x001f2080, and
  RenderWare's 0x004bec20 and 0x004c7b90) compute the window; none reads it
  back first, except 0x004bec20, which copies a camera's into a new camera.
  RenderWare's camera sync 0x004c9ad0 (installed by RwCameraCreate
  0x004ca090 at 0x004ca0f8) makes a perspective camera's view matrix
  (0x004c9270, from recipViewWindow +0x70 and viewOffset +0x78) and frustum
  planes (0x004c8a60, from the window +0x68), then the frustum's bounding box
  (0x004c7a50). `rw_camera_sync` observes it: for a display camera (frame
  buffer raster of type 2, the double buffer's back buffer) with a
  perspective projection, it first makes the window 4 / 3 as wide (x times
  4 / 3, its reciprocal anew; y kept), keeping the game's four words to put
  back when widescreen ends; a window the game rewrote since is taken as the
  game's. The 3D the bridges record through the camera's view matrix, and
  everything RenderWare culls against its frustum, are then 16:9 squeezed
  into the GS's 640 columns: the renderer draws them anamorphic
  (`render_rules.md` R-WIDE). Camera texture rasters (type 5: the field
  shadow, reflections) and parallel cameras keep their windows. A mode change
  is taken at the next present (`request_widescreen`, the frame's mode goes
  with its list as `DrawList::widescreen`); `rw_camera_begin_update` syncs a
  display camera again first when its window is not yet what the frame's
  mode wants (`widescreen_camera_resyncs`; in the scenes checked the game syncs its camera every frame, so a switch in mid-run never needed it). A camera never widened is never
  written: 4:3 runs only the game's code (the bench's fingerprints are
  unchanged). `run --widescreen`; `P3FES_WIDESCREEN_AT=<present>[,...]` turns
  it over at those presents. UNVERIFIED: culling the game does with
  constants of its own (none seen yet: the scenes checked show no objects
  missing at the sides); the Rt2d paths drawn through a widened camera (the
  battle navigator's portrait, `vu1_programs.md`) move with it.
  - Im2D triangles carry the drawing function in widescreen. In a battle,
    0x0022df10 draws the party and 0x00243150 draws target selection. Their
    boxes overlap even when their visible pixels do not. For example the name
    banner extends to x = 480 and the first portrait begins at x = 476.
  - On the title screen, 0x00265e30 calls 0x00268e20 to draw the logo and
    light effects. The first eight triangle calls (returns 0x00268f48 through
    0x00269124) draw four quads at s0 +0x10, +0x110, +0x310 and +0x410.
    The loop that follows draws full-width effects separately. The update
    at 0x00267430 moves the first quad from x = 188 to 405. It adds the
    slide in f25 to 188 at 0x002677b8 and writes the corners through
    0x0021d8e0. The first half travels 108.5 columns in ten ticks. The
    smaller logo covers the remaining 108.5 in twenty ticks after the fade.
    Use that same progress for all four pieces in widescreen (R-WIDE).
  - Within 0x00243150 the loop at 0x00243278 advances through one record per
    target (s0, stride 0xa40). Each quad consists of two calls through
    0x0096009c using corners 0,1,2 and 0,2,3. The rotating ring uses s0 + 0x10
    at 0x002436a8 and 0x002436c8. Its opposite corners give the projected
    centre. All pieces of the marker and its gauge use that centre, including
    when the camera moves. The loop advances at 0x00243a18. The name banner
    after it uses the ordinary HUD layout. Observed on Thebel 2F.
  - In battle, 0x0023f540 projects each hit's actor at 0x0023f69c. It
    centres a two-pixel guide on that X at record +0xd40. Both loops in
    0x00241910 draw from this array (s7, stride 0xf50), including the
    animated digits at +0x320. Use the guide's centre for all the pieces.
    The HP bar is separate. 0x002bce10 projects at 0x002bcee4 and saves
    X at sp +0x48. It calls 0x002bc9c0 twice, for the frame and fill.
    The helper saves the return address at sp +0x40 in a 0x150-byte
    frame and submits indexed quads at 0x002bcc94. Only returns
    0x002bcf94 and 0x002bd028 use that projection.
  - The battle particles at 0x0034eae0 and 0x003282e0 project through the
    camera matrix (0x0034f2c0, 0x003288b0 and 0x003290bc) and draw strips
    with opposite corners 0 and 3. The hit
    flash at 0x0034b010 uses 0x00348bd0 for both indexed passes, placing
    the opposite corners at vertices 0 and 2. Keep each effect centred on
    its own projection even when it expands past the screen edges.
  - The game places 3D menu models by converting their desired size and
    position in pixels into camera space. 0x0020c500 divides by view
    window X to find the distance. 0x0020c320 and 0x0020c400 multiply by
    window X and that distance to place the model. All three use the
    original window (loads at 0x0020c568, 0x0020c398 and 0x0020c488).
    The camera still projects and culls with its widened window. Otherwise
    Shuffle Time brings the cards a quarter closer, cancelling the wider
    field of view. 0x0025aad0 projects the selected card at 0x00250f80.
    Its ring and pointer in 0x0025a440 share the centre of the ring at
    s0 +0x10, independent of the prompts above and below.
  - Field icons (task 0x001dcb60) use the camera projection at 0x001dd530
    for both the player prompt (0x001cd4f0) and markers attached to character
    models (0x001dcc60). The strips drawn at 0x001dd36c and 0x001dd3b0 share
    a centre even as the second changes size. Map the midpoint of opposite
    corners 0 and 3 across the full display and keep offsets from that point
    in game pixels.
  - The movie manager 0x0010a860 issues a four-vertex strip through the
    primitive slot (return address 0x0010b75c). Identifying it at the draw
    also covers repeated pictures and aspect changes between uploads (M-DRAW).
  - The Dark Hour fade runs under task 0x00198f90. Its transition dispatcher
    0x00107060 calls 0x00107b20, which expands a square about (320, 224)
    from a base side of 640 and calls 0x001140d0 at 0x001081c0. The first
    square at the Tartarus entrance was 765 pixels wide. Centring clipped
    every frame to 640 pixels, and removing the clip alone would still
    leave the first square short of 854. Use the uniform backdrop scale for
    this task's textured square. The date and portraits have separate tasks.
  - Four-vertex Im2D strips often share the same sprite helper 0x001127d0.
    The dispatcher stores the active task at gp − 0x4c68 at 0x00193f94,
    loads its function from task + 0x34 at 0x00194040 and calls it at
    0x0019405c. This identifies which task placed a menu sprite in widescreen.
    On 4/24 at the police station, 0x004012c0 draws the animated lettering
    via 0x0040e930, 0x003e0870 draws the shop controls and 0x003a84c0 draws
    the dialogue. Each moving strip follows its own centre on the diagonal
    background. Other tasks may cooperate
    on one element, as with the minimap and its markers, so task boundaries
    alone do not separate them. The calendar transition runs in 0x00184f00, distinct from
    the date in the corner of the HUD (0x00183410).
  - [Command and its submenus](command_widescreen.md) use distinct tasks and
    share drawing helpers within each task. The list and party can even
    move in opposite directions during one call. `command_space` identifies
    the panel at the Im2D strip, before the renderer groups unassigned draws.
    - Tasks 0x0011b420, 0x00160800, 0x0014c5c0, 0x001311d0 and 0x0012c430
      draw Command, Skill, Item, Persona and Equip. The character and Persona
      cards (0x00121ff0 and 0x00122940) also appear in Status. Its lettering,
      character, attributes and Persona sheet use 0x001230c0, 0x00125d70,
      0x001269a0 and 0x00127c00. 0x001355c0 draws S.Link and 0x0014f7d0
      draws System. The confirmation windows use the separate dialogue task.
    - 0x001158b0 records the sprite set and index at +8 and +0x0c.
      0x001127d0 keeps the sprite in s1 and saves ra at sp +0x50. The
      wrappers returning at 0x00115a4c, 0x00115b38 and 0x00115c40 save their
      own ra at +0x30, +0x40 and +0x60 above its 0x220-byte frame. The pointers at 0x00833ba0
      and 0x00833ba4 select the shared button sets, 0x00833b78 the character
      art and 0x00833b40 the S.Link background. In the S.Link list set
      (0x00833b48), indices 8–12 form the scrollbar. 0x001140d0 saves ra
      at sp +0x90. The card returns to 0x0013742c and the two portrait
      passes to 0x0013a2e0 and 0x0013a388.
    - Skill and Item draw a full gauge and hide the missing HP or SP with
      a transparent depth mask. The rectangle helper 0x00113a30 saves ra
      at sp +0x80. Its HP and SP returns are 0x001600c4 and 0x001603d4 in
      Skill, 0x00145a3c and 0x00145d4c in Item. Following that caller puts
      the mask on the same party panel as the gauge during target selection.
    - A glyph from 0x003b38f0 returns to 0x003b1514 (sp +0x70). The next
      return at +0x240 identifies a label through 0x003b3558 (owner at
      +0x2d0), or a paragraph through 0x003b1344. For the latter, the returns
      at +0x250 and +0x2f0 are 0x003a56a8 and 0x003c81ec. The caller at
      +0x3b0 distinguishes the upper S.Link description via 0x003c7e40 from
      the member biographies at 0x0013ac40 and 0x0013ae00. For 0x003c7e40
      the wrapper's caller is at +0x410, above the 0x110-byte frame of
      0x003c7e50. Check each intermediate return before following that path.
    - In Item, Use (0x00145520), Equip (0x00148880) and Key (0x0014c290)
      draw their lists through 0x001406d0, 0x0013e710 and 0x00140e30.
      Two pages can draw during the same tick. The icon and paragraph
      wrappers above lead back to the list that owns each draw. The controller
      loads the page data from task +0x3c at 0x0014c5ec. The pointer at
      data +0xbc leads to the Use heading. 0x0018bb20 writes its animated x
      at +0x38, which 0x0014558c reads for the sprite returning at 0x001455a0.
      The Maestro panels meet 180 columns from that heading's left edge at
      rest and when targeting. Equip and Key share a split at x = 386.
  - Persona level-up combines two tasks on the same left-hand sheet.
    0x003ca660 calls the function at status +0xe4. For 0x003cd0b0 the
    sheet includes the stat labels, resistances, name and experience.
    The sprite set at +0xd0 includes the screen dim (2) and alternate
    right shoulder button (22). The set at +0xd4 holds the heading (0–1),
    shoulder buttons (2–3) and prompts (13–14). The portrait uses 0x00114450.
    Task 0x001f0940 calls 0x00278550 for the skill names, slots, stat bars
    and digits, then 0x00275cb0 for the separate level-up banner. The
    single-digit quad spans x = 77–93, between labels ending at 64 and
    bars starting at 104. Overlap alone cannot keep this row together.
  - Within the shop task, 0x003e6d40 passes the menu at gp − 0x4668 to
    0x003c5760. This walks the panels in draw order, calling 0x003c5870
    with each node in a1. The dispatcher reads the pointer at node +0x14
    and calls the function at +0x24 of that object. `game_menu_draw`
    observes this dispatch before the panel calls shared sprite and text
    helpers. 0x003c5460 follows the pointer at menu +0x24 and then +0x0c
    to the shop data. Its first word is the shop ID
    written at 0x003e0998. IDs 0–4 use the command row at 0x00400690.
    ID 8 takes the separate path to 0x0040cad0 at 0x003e9730.
    - The callbacks are 0x003e96f0 for the commands, 0x003ea4d0 for Buy,
      0x003eac40 for Sell, 0x003ebfe0 for the exchange, 0x003ee920 for cash
      and 0x003efca0 for animated artwork. Both item lists draw the quantity
      selector through 0x003fbc00.
    - For the help banner, 0x003ef2b0 keeps a pair of sprite IDs in the
      record at s6 (0x003ef518). The second is the label (0x003ef904).
      0x0040e3c0 loads the sprite set at gp − 0x4650. Its +0x0c points to
      entries of eight bytes. The signed X at +4 (0x0040e678) precedes
      the animated offset computed at 0x003ef14c–0x003ef16c. This gives
      the same side for the label and all its frame pieces throughout the slide.
    - After the menu walk, 0x003e089c sets bit 5 at shop +8 for a foreground
      pass through 0x003e6400, then 0x003e08c4 clears it. The button prompts
      use 0x0040e3c0. The exchange's floating decorations use 0x0040e3f0 at
      0x003e60e8. Its rotated sprite helper calls 0x001127d0 at 0x0040e8d8,
      which saves the return address at sp +0x50.
  - The file selector task 0x0041eb50 draws the vertical LOAD DATA heading,
    the file numbers and the rows as a single menu. During a load, the heading
    strips at x = 18 and 48 and the numbers at x = 86 can switch between left
    and centre as the list and confirmation window animate. Keep the task's
    textured strips centred together. Its untextured fill and bands still
    extend to the display edges.
  - The Velvet Room task 0x003d0400 gets the menu at gp − 0x466c and calls
    0x003c5460 to follow its +0x24 pointer and then +0x0c to the room state.
    The switch at 0x003d2244 reads state +8. The card menu enters phase 9 at
    0x003d23d0. The panel dispatch at 0x003c5870 identifies panel 0x003d3b00.
    On 4/23 it drew both the fan (0x003dfae0) and the selected icon during
    the fold (0x003d38b0).
    The fusion list uses 0x003d4c80 in phase 13 and Talk uses 0x003d53e0
    in phase 17.
    - Tasks 0x003d0470 and 0x003d0400 draw the same animation list through
      0x003e0680, before and after the panels respectively. The latter sets
      bit 1 at state +0 at 0x003d0428 and clears it at 0x003d0454. The
      callback 0x003d1df0 checks this bit and dispatches on the kind at
      a1 +0x10 (table at 0x007bb540). Kind 0 draws the blurred room
      (sprite 0x5f at 2.5×, 0x003d1ec0) and the tint (0x19). Kind 1 draws
      the portrait. The foreground uses 2 for the room label, 3 for the
      question and 4–9 for the button prompts.
    - The fusion list calls 0x003db580. Its decoration callback 0x003db650
      also reads a1 +0x10. In the table at 0x007bb860, kind 12 draws the key,
      name and level. Kinds 15–19 draw the request for a card and 20–21 the
      cards already selected. The other visible kinds draw column headings
      and markers. The list routines call 0x003c4e70 at 0x003dc258 and
      0x003debc8 to draw the rows after the headings. This gives the rows
      their own placement even when the last heading was a corner label.

## 2D drawing (Im2D)

- **G-IM2D** RenderWare's four Im2D functions in the engine instance's copy of
  the device (words 6 to 9 at 0x00960098, filled by the driver's open; the
  report's `engine_device_words`), `RwIm2DRenderLine` 0x004eca60,
  `RenderTriangle` 0x004ecce0, `RenderPrimitive` 0x004edba0 and
  `RenderIndexedPrimitive` 0x004eeb50, are native and record a Draw. The
  vertex is the PS2 driver's RwIm2DVertex, 0x40 bytes: x, y, z at +0, +4, +8,
  u and v at +0x10 and +0x14, reciprocal camera depth Q at +0x18, and
  colour as four floats of 0 to 255 at +0x20. Both Im2D triangle programs
  multiply u and v by Q (MULz.xy at 0x005cda08 and 0x005cd660) and send
  the products and Q to the GS. The binding records those three values.
  The draw uses `rw_draw_state` (the draw environment's state with RenderWare's
  render states on top) and the camera's targets when a camera update is
  open. **observed** (the movie manager's quad, the menus' sprites).
- **G-IM2D-COLOUR** The driver tests PRIM.TME at 0x004ec1d8. A textured draw
  uses the four factors at 0x009659f0 (each float has bits 0x3f008312); an
  untextured draw uses the vector at 0x009659e0, 0x3f800149 for RGB and the
  same alpha factor. The Im2D VU program multiplies the vertex colour by that
  vector and truncates each component, so white contributes 128 to texture
  modulation and 255 to an untextured draw.
- **G-IM2D-FOG** An Im2D vertex is recorded with F 255, no fog. The programs
  used without FOGENABLE (0x005cd820, 0x005cd980) send exactly that. With it,
  bit 0 of gp - 0x41fc selects 0x005cd3b0 and 0x005cd5b0, which turn the
  vertex's camera z (+0x0c) into an index and read F from a table in VU1
  memory. The driver builds such tables (linear at 0x00965610, two
  exponential ones before it: 0x004e01b0), but nothing in the executable sends
  one, and the programs multiply by a scale they never load (vf5.z). Their F
  is therefore whatever VU1 holds. No Im2D draw has FOGENABLE set in The
  Journey to present 42,500, The Answer to 18,000 or Tartarus to 4,500.
  **observed** (the programs); F 255 for a fogged draw is **own choice**.

## 3D drawing (PS2All, Im3D)

- **G-PS2ALL-BRIDGE** `rw_probe_4a0e00` (observed) is the PS2All pipeline's
  stock bridge callback 0x004a0e00, called once per mesh with the pipe data
  (`renderware.tsv`); the six Atlus bridges (0x00472970, 0x00472270,
  0x0046e170, 0x0046c5b0, 0x0046cd90, 0x0046d6f0) are bound the same way (an
  EXPERIMENT in `renderware.tsv`). It
  records a `DrawMesh` from the standard RpGeometry: model-space positions
  (morph target 0, the pointer at +0x14 of the target array at geometry
  +0x5c), texture coordinates (geometry +0x34), prelit colours (+0x30), the
  mesh header's indices (a strip when its flag word has bit 0, degenerate
  triangles skipped and odd triangles' winding flipped, else a triangle
  list), the atomic's frame LTM (frame +0x50), and the camera of the last
  `CameraBeginUpdate` for the view matrix, projection constants and raster.
  When a diagnostic observer is attached, the cache also preserves
  [strip joins](vu1_programs.md#strip-joins-at-the-clipping-boundary) for
  the clipping comparison. They never enter the drawable triangle list.
  The state is the draw environment's with the camera's targets and the
  material's texture; lighting, fog, skinning, blend and MatFX follow
  `vu1_programs.md` (V-PS2ALL-*). A geometry flagged native (0x01000000: the
  PS2 clusters only) is counted (`ps2all_native_skipped`), not drawn. Counters:
  `ps2all_draws`, `ps2all_triangles`, `ps2all_skipped`. Source: the game's code
  and structures; RenderWare 3's layouts recalled and confirmed by dumps.
  UNVERIFIED: that skipping the instance's VIF packets loses nothing (no
  native geometry is drawn yet), and the winding.
- **G-PS2ALL-PACKETS** The bridge's own packet (texture upload, VU1 code
  upload, the geometry's DMA data) is still built by the translated code and
  queued as an opaque transfer that nothing reads. Its builders are 0x004a0e00
  and the helper 0x004ec2b0; `accounted_builder` does not list them, so
  `--stop-on-opaque` stops at them.
- **G-RW-MESHCACHE** `ps2all_record` decodes a mesh once into an immutable
  `graphics::CachedMesh` (`ps2all_cache`), keyed by its scalars (geometry,
  mesh, flags, strip, counts) and a wide hash (`hash_wide`) of the full index
  list and the range from the lowest to highest vertex it references in each
  source array (positions, texture coordinates, prelit colours, normals,
  bone numbers and weights). This catches in-place edits while avoiding
  repeated reads of unrelated vertices in a geometry shared by many materials. A first
  sighting is copied into the list (`DrawList::draw_mesh`); later ones are
  `Cmd::DrawCached`, which only refers to the mesh. The renderer keeps
  immutable vertex and index buffers per mesh id (`Renderer::Impl::mesh_gpu`), so a mesh
  whose arrays change every frame never gets a GPU copy; it drops them when
  neither the cache nor a queued list holds the mesh (checked every 16
  lists), and the least recently drawn past 256 MB. Draws that make their own
  vertices (the UV transform, a dual pass with a matrix, the diagnostic
  colour, Im3D, fills) still copy. A DrawCached draw equals the DrawMesh
  `DrawList::resolve_cached` makes of it (`run --selftest render` compares
  them). The key is not stable between builds and nothing stores it.
  The renderer uses the source vertex numbers to share identical vertices across
  triangles. The indices retain triangle order and put the GS flat colour first
  for D3D. A stream-output pass runs the mesh shader once per distinct vertex
  per draw, including skinning and lighting. Only the viewport conversion needs
  the target. `VSProject` does that at the original command, keeping the order
  of texture reads, target writes and blending. Uncached meshes and lists too
  large for the stream buffer use the same shader with direct projection.
  At 20,000 entries the recorder retires the oldest insertion on each miss. Animated
  meshes during an All-Out Attack filled the old cache twice in 20 ticks at 120 fps.
  Freeing every mesh at once stalled the EE thread and evicted the static stage with
  the animated effects. Queued lists keep their own references until rendering finishes.
- **G-RW-IM3D** The pipeline whose callback set is {0x004a26d0, 0x004a2780,
  0x004a2790, 0x004a2ba0} (the tables at 0x006b5060 and 0x006b50f0) is
  RenderWare's immediate mode 3D. Its object set-up 0x004a2560 takes the
  engine's stash at 0x00960548 (+0 the RwIm3DTransform flags: 1 UV, 8 XYZ,
  0x10 RGBA; +4 the LTM, null for world space, multiplied by the camera's view
  matrix with 0x004c2f30; +0xc the vertices; +0x24 the RwPrimitiveType; +0x28
  the 16-bit indices, null when unindexed; +0x2c the index count) and puts in
  the pipe data a fixed mesh header (0x0077dec0, flags from the primitive type
  through the table at 0x00960070 + 0x27, rpMESHHEADERUNINDEXED 0x100 without
  indices) and a fixed material (0x0077dee0, colour 0xfeffffff). The instancer
  0x004a2bb0 reads a vertex (RxObjSpace3DVertex, 36 bytes) as the position at
  +0, the colour bytes R, G, B, A at +0xc and u, v at +0x1c and +0x20; the
  normal (+0x10) is not sent. The bridge 0x004a2790 scales the material colour
  like the stock bridge (128.1 / 255 / 255 with PRIM's TME, else 1 / 255) and
  turns ABE on when the material alpha is not 255 or the texture has alpha
  (gp - 0x423c, gp - 0x4238): with the fixed material's 0xfe, Im3D always
  blends. `im3d_record` (observed at 0x004a2790) records the triangles as one
  unlit DrawMesh through the stash's LTM and the current camera, with the
  render states' texture, ALPHA_1, TEST_1 and fog. Triangle lists, strips and
  fans are drawn; lines and points are counted (`im3d_skipped`).
  **observed**.

## Related engine facts

- **G-LOADER** The Atlus loader converts a loaded file on a worker thread
  (entry 0x0010c7d0, priority 28; the slots at 0x007e5a44 + n * 0x1dc: state
  0x1a4 (1 read, 2 converting, 3 done), kind 0x1ac, the data 8, the result
  0xc). Its `malloc` grows the C heap through `sbrk` (0x00503860), which asks
  `EndOfHeap` (`kernel_semantics.md` K-HEAP).
- **Function pointers in data.** 0x0055e320 and 0x0058c308 are reached only
  through tables of function pointers (CRI's object method tables, the
  engine's plug-in callbacks). A data word counts as a code pointer in a run
  of at least four such words (up to three zero words between them), each a
  known function or a plausible start by the delay-slot rule; the run keeps
  switch case labels out. A label inside a function another function's flow
  reaches drops out afterwards. Exploration takes the lowest pending address
  first, and a jump table's resolution does not stop at the root of the
  exploration that reached it.

## Diagnostics (off unless set)

- **G-DUMP** `P3FES_DUMP_UPLOADS=<dir>` writes the first 80 raster uploads as
  PNGs (`P3FES_DUMP_FROM_PRESENT` starts later).
- **G-DUMP-DRAWS** `P3FES_DUMP_DRAWS_AT=<present>` prints that frame's clears,
  meshes and draws in order, with each one's target, texture, blend and box.
- **G-DUMP-TARGET** `P3FES_DUMP_TARGET=<present>:<handle>` writes a render
  target at that present (colour, and alpha doubled) as two PNGs in the
  screenshot folder.
- Also `P3FES_IM2D_AT=<present>` (that present's Im2D draws with their caller
  and the PRIM, ALPHA_1 and TEST_1 images), `P3FES_IM3D_DEBUG=1` (each
  present's first Im3D draw with its vertices), `P3FES_NO_IM3D=1` and
  `P3FES_DUMP_OPAQUE=1` (every opaque transfer's first quadwords).

## Unbound and open

- The development devices' `sceWrite`,
  `sceSync` and `sceLseek64` are unbound rows that stop naming themselves.
- The IPU and its DMA channels 3 and 4 are never reached: Sofdec's player is
  bound at its API (`movies.md`), so IPU_CTRL (0x004ffdb8) is never touched.
- The second draw context is decoded but unused (G-DRAWENV-2).
- Native PS2 geometry and Im3D lines and points are not drawn. Local light
  selection and falloff are covered in `vu1_programs.md` under V-PS2ALL-LOCAL.
- The PS2All bridges' packets stop `--stop-on-opaque` (G-PS2ALL-PACKETS).
