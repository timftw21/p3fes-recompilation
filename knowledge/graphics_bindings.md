# Graphics bindings in src/system/

DESIGN.txt sections 3 and 4 bind the graphics libraries where their
meaning is and never emulate the GS, the DMAC, the VIF, the GIF or a VU.
This file records what each binding means, the rules it follows, where
each rule comes from, and what is UNVERIFIED. Hand-written; the generators
never touch it. `platform-bindings.tsv` lists every bound function and its
evidence, `renderware.tsv` the RenderWare device, and `kernel_semantics.md`
and `iop_services.md` hold the kernel's and the IOP services' rules.

## What was read

- **The game's code**, in the disassembly (`p3fes-tool inspect`): the call
  sites, the arguments, what each function does with the hardware.
  Marked **observed**.
- **ps2tek** (https://psi-rockin.github.io/ps2tek/) for the register maps
  (GS privileged registers, DMAC, INTC, VIF) and the NTSC timing, and
  **PS2SDK**'s libgraph and libdma interfaces for the structures. This run
  recalled them and did not re-read the pages: a statement taken from there
  is marked **recalled** and is UNVERIFIED where the game's behaviour does
  not confirm it.
- **librw** as the format reference for RenderWare 3's structures (its
  standard function ids, raster layout and render states).
- No emulator source was read.

Anything else is **own choice**, and UNVERIFIED.

## Where the line with step 4 falls

Step 3 draws no pixels. A bound call records what it means in a native
draw list (`src/system/draw_list.h`): resource handles (render targets,
textures, palettes, destroyed handles), the GS state of a draw, vertices in
float, uploads, readbacks, clears, waits, the VU1 program a draw path
uses, presents and opaque transfers. The list of a frame is counted and
summarised at its present and then dropped: nothing submits it until step
4. Nothing in the list was read from a GIF tag, a VIF code or a DMA chain.

## The registers the native services answer

A load or store of a register that the generator proves is at a constant
address becomes a call into the runtime (`hw_load32`, `hw_store32` and the
doubleword forms), as the EE timers do (`kernel_semantics.md`
K-TIMER-*). `ps2::hardware_hooked` lists them; `boot --plan` leaves them
out of the hardware frontier, and anything else stops with
HardwareReached naming the register.

- **G-FLOW** Constants reach a load or store across branches (a forward
  flow over each function; a register is constant only where every path
  agrees; a call keeps the registers the EABI saves). `explore` forgets its
  constants at each basic block, which is right for the census and missed
  every register access after a branch (the timer 0 handler's second
  access among them). The generated code compares the real address with
  the constant before it takes the hardware path, so a wrong constant could
  only cost a missed hook. The census does not use the new references:
  `hardware_sites.tsv` is as before.
- **G-INTC** `I_STAT` (word) is the kernel's interrupt state: a read gives
  the pending causes, a write acknowledges the causes written as 1.
  `I_MASK` is the kernel's mask: a write toggles the bits written as 1.
  libkernl's wait for the vertical blank (0x005035f0, 0x00503680) polls
  `I_STAT` with interrupts off. Source: recalled (ps2tek). UNVERIFIED.
- **G-DMAC** `D_CTRL`, `D_STAT`, `D_PCR`, `D_SQWC`, `D_RBSR`, `D_RBOR` and
  `D_STADR` keep what was written. `D_STAT`'s low half clears the status
  bits written as 1 and its high half toggles the masks. `D_ENABLEW`
  is read back through `D_ENABLER` (reset value 0x1201). Source: recalled
  (ps2tek). UNVERIFIED.
- **G-SPR** The scratchpad channels 8 (from) and 9 (to) answer CHCR, MADR,
  QWC, TADR and SADR. A CHCR store with STR set in normal mode copies
  `QWC` quadwords between the scratchpad at SADR (14 bits, wrapping at 16
  KB) and main memory at MADR (mirrors folded by the guest window) at once,
  then clears STR, zeroes QWC, advances MADR and SADR by the bytes moved
  and sets the channel's `D_STAT` status bit. DMAE and the enable bits are
  not consulted. Chain and interleave modes stop, naming D8_CHCR or
  D9_CHCR (none is reached). This is "the functions that start them bound
  as native copies" (DESIGN.txt section 3) at the instruction that starts
  them: the game's own copy helper 0x0010e630, the packet buffer's flush
  (0x004d4a60, 0x004d5e90) and the pipelines' transfers are translated
  unchanged. The library wrappers that write SADR through the channel pointer
  (0x00580f10, 0x00580fe8, 0x00581070) are bound natively because they
  store through a pointer the guest window does not map. Source: the
  game's code; the registers' behaviour recalled (ps2tek). UNVERIFIED for
  the status bit.
- **G-CPCOND0** `bc0f` and `bc0t` test "every channel D_PCR selects is
  idle". Nothing is ever in flight (the scratchpad copies finish at once,
  the GS paths are records), so the condition is true and the 201 wait
  loops fall through. Source: the game's code. Documented by the code.
- **G-VIF-ERR** `VIF0_ERR` and `VIF1_ERR` keep their low three bits (the
  queue's set-up masks the error interrupts). Nothing raises one.
- **G-GS-REGISTERS** The GS privileged registers (PMODE, SMODE1, SMODE2,
  SRFSH, SYNCH1, SYNCH2, SYNCV, DISPFB1 and 2, DISPLAY1 and 2, EXTBUF,
  EXTDATA, EXTWRITE, BGCOLOR, CSR, IMR, BUSDIR, SIGLBLID) are answered as
  doublewords, and a word access reads or writes the low half. A read of
  a display register returns what was written (on the console they are
  write-only; the game reads only CSR). IMR is the kernel's (K-GS-IMR).
- **G-CSR** A read of CSR gives ID 0x55 and REV 0x1B (bits 24-31 and
  16-23), the FIFO field "empty" (bit 14 set), FINISH set (bit 1), VSINT
  (bit 3) set when a vertical blank has started since it was last cleared,
  and FIELD (bit 13) the field parity of the last vertical blank
  (K-VSYNC-CSR). A write of 1 to VSINT clears it; a write of RESET (bit 9)
  is counted. SIGNAL, HSINT and EDWINT are never set. Source: recalled
  (ps2tek's CSR layout). UNVERIFIED: the revision (the game stores it in
  libgraph's environment and compares it with 1 in sceGsPutDispEnv,
  0x004f94e0; 0x1B takes the DISPFB2 branch), and FINISH, which is set
  as soon as drawing is sent. When a render thread draws (step 4) FINISH
  follows its completion.

## The virtual display and presents

- **G-PRESENT** A present is a change of the frame buffer an enabled
  circuit shows: a store to DISPFB1 or DISPFB2 whose frame buffer page,
  X or Y differs from the circuit's last, when the circuit's PMODE enable
  is set and it is the circuit that counts (circuit 1 when it is enabled,
  else circuit 2: the game flips both together and shows one frame buffer
  twice, a line apart, blended at half alpha). The first selection of a
  circuit is the display set-up, not a frame. The call that shows a buffer
  makes its render target (CreateTarget) when no draw environment named
  it. Each present writes a frame summary (the frame number, the virtual
  time and vertical blank count, the counts of commands, draws, vertices,
  state changes, render targets, textures, palettes, uploads, readbacks,
  clears, waits, VU1 programs and opaque transfers, the buffer and
  circuit), drops the list and ends the run when `run --frames N` asked
  for N of them (reason `frames`). UNVERIFIED: a game that flips by
  rewriting the same page would never present.
- **G-DISPLAY-MODE** The mode the game selects is the registers it writes
  (PMODE, SMODE2, DISPLAY1 and 2, the DISPFB buffers), the call
  `SetGsCrt(interlace, mode, frame)` the kernel records
  (K-SETGSCRT), and the RenderWare driver's variables at 0x00965748
  (width), 0x0096574C (height), 0x00965750 (pixel depth in bits) and
  0x00965754 (flags), read at each present. The report carries all four.

## libgraph, libdma and the game's DMA queue

- **G-DRAWENV** `sceGsPutDrawEnv` (0x004f9850) takes a giftag and the
  entries of a `sceGsDrawEnv1`. When the eight A+D addresses are where
  `sceGsSetDefDrawEnv` (0x004f9668) puts them (FRAME_1, ZBUF_1,
  XYOFFSET_1, SCISSOR_1, PRMODECONT, COLCLAMP, DTHE, TEST_1: the
  structure's fixed layout, not a walk of the tag), the call records
  render targets for the frame and depth buffers and a state: frame mask,
  depth mask, offset, scissor, colour clamp, dither, alpha test (method,
  reference, fail mode), destination alpha test and depth test. The
  height of the frame target comes from the scissor. Entries after the
  eighth (the clear packet of the double buffer) and any other layout are
  an opaque transfer: their content is never read. A struct that does not
  match is counted (`draw_env_nonstandard`).
- **G-OPAQUE** A transfer of GS packets whose builder is not bound is
  recorded with its path (VIF1 or GIF), its address, the quadwords the
  call gave (0 for a chain) and the function that sent it, and is never
  read. It is not drawing the renderer can reproduce: step 4 binds the
  builders (sprites, fonts, fades) and the transfers go to zero. The
  report ranks the senders (`opaque_transfer_senders`).
- **G-PROGRAM** An address that is the header of a microprogram upload in
  `vu_code.tsv`, sent to VIF1, records the program (Program command and
  `vu1_programs_uploaded`). No microprogram runs.
- **G-DMA** `sceDmaReset` (clears the shadow registers and returns the old
  DMA enable bit), `sceDmaSend`, `sceDmaSendN`, `sceDmaRecvN` (the channel
  is the register block's address `sceDmaGetChan` returns from the table at
  0x0077f2d0; a scratchpad channel copies, VIF1 and the GIF record a
  transfer, any other channel stops) and `sceDmaSync` (never busy) are
  native. `sceGsSyncPath` is native and never busy. `sceGsResetPath` and
  the VU, VIF and GIF reset 0x004d6b10 have no state to reset.
  `sceGsExecStoreImage` (the GS readback) is unbound and stops naming
  itself; only a read lock of a RenderWare raster reaches it.
- **G-QUEUE** The RenderWare PS2 driver's DMA queue (its display set-up
  0x004e1060 initialises it and RasterShowRaster 0x004d9460 queues the
  display flip) is the runner 0x004d4350, called by the DMAC interrupts of
  channels 1 and 2 and by software with -1, and the vertical blank handler
  0x004d47f0. The entries are 8 bytes (a command byte and an argument):
  `C` nothing, `O` a callback (the queue waits for the next completion
  while it returns 0), `A` and `@` a display flip left pending, `B` a
  counter decrement, 0x7f a jump, 1 a VIF1
  transfer, 2 a GIF transfer and 0x21 both (the VIF1 chain, then the GIF
  chain in the next entry). The names are from the characters, not from
  documentation. Each transfer is recorded, raises the queue's busy count
  and completes after 512 cycles with its channel's DMAC interrupt, which
  lowers it: the same sequence the console's DMA would give, with a
  made-up duration (G-TRANSFER-TIME, own choice, UNVERIFIED). The vertical
  blank handler puts the display environment of the field (sceGsPutDispEnv,
  translated, through the registers above), writes DISPFB1 and DISPLAY1
  from the flip's block, patches the field bit in the draw environment
  packets, and starts the next draw environment's GIF chain (a record) or
  runs the queue. Both are transcriptions of the translated code with the
  hardware starts replaced.

## RenderWare 3.7.0.2's PS2 driver

The device is at 0x0077f0f0 and its standard function table at 0x0077f010
(`renderware.tsv`). Five of its functions are **observed**
(`platform-bindings.tsv` kind `observe`): they stay translated, because
RenderWare's raster bookkeeping and the driver's management of the GS's
memory are guest state the game reads back, and a native runs first with the
arguments, records the call and changes no register.

- **G-RW-RASTER** `RasterCreate` records a CreateTarget (camera, depth
  buffer and camera texture rasters: type 2, 1, 5) or a CreateTexture
  (type 4 and the others) with the raster's width, height and a GS pixel
  format. Type and format come from the creation flags (a2). The width,
  height and depth come from the raster structure at +0xC, +0x10 and +0x14,
  addressed by a1. The disc routine copies a1 at 0x004db370 (create) and
  0x004dd2f4 (destroy). Lock, unlock and palette unlock also read the raster
  through a1 at 0x004de0dc, 0x004decf0 and 0x004defdc. The pixel format
  mappings for less common raster types remain unverified.
- **G-RW-LOCK** A read lock (mode bit 2) records a Readback, a write lock
  followed by an unlock (mode bit 1) an Upload of the raster's pixels.
- **G-RW-STATE** `RwDevice.fpRenderStateSet` keeps RenderWare's states
  as the GS state a draw would use: texture raster, texture address
  (clamp, else repeat), depth test, depth write, texture filter (the table at 0x007bccc0 and PS2All helper at 0x0049ca50 select bilinear within a level for modes 2, 4 and 6), the source and destination blend pairs (source
  alpha over, additive by alpha and additive map to the GS blend
  equation; other pairs are counted), fog enable and colour. Other states
  are counted. UNVERIFIED: the numbers are RenderWare 3's, recalled.
  Nothing appends the state to the list until a RenderWare draw is bound:
  Im2D, Im3D and the pipelines' render callbacks are step 4.

## Code the analysis had missed

The first run that reached the game's engine stopped at an indirect call
to 0x0055e320 and at 0x0058c308: functions only tables of function
pointers hold (CRI's object method tables, the engine's plug-in
callbacks), whose address follows a function's delay slot. Words in data
now qualify when they are in a run of at least four such words (up to three
zero words may separate them) and every one of them is a known function or
a plausible start by the delay-slot rule. The run's check is what keeps the
case labels of a switch out: some are inside code already reached and
the ones that follow a branch do not follow a function end. A label inside
a function that another function's flow reaches drops out afterwards.
Exploration takes the lowest pending address first and a jump table's
resolution no longer stops at the root of the exploration that reached it.
The census moved from 10,565 to 12,154 functions.

## First present

`run --headless --frames 1` ends at the first present, after 919,648,402
EE cycles (3.118 s, vertical blank 187), with 409 commands: 344 textures
and 9 render targets created, 44 uploads, 1 state, 3 waits and 6 opaque
transfers (21 quadwords) from the driver's DMA queue (3), its display
set-up (2) and the double buffer swap (1). Display: PMODE 0x8067 (both
circuits, alpha 0x80), interlaced field mode (SMODE2 1), DISPLAY 2,560 x
448 (MAGH 4) at (636, 50), frame buffers at pages 0 and 140 of 640 pixels in
PSMCT32, a depth buffer at page 280, the driver's variables 640 x 448 at 32
bits. It draws nothing yet: the queue carries packets of builders no
binding stands for.

## Left off the path, unbound

- The IPU and its channels 3 and 4 (libipu, CRI's MPEG decoder): movies,
  step 5. The first movie begins at about 8.4 s
  of virtual time and stops at 0x004ffdb8 (IPU_CTRL).
- `sceGsExecStoreImage` and `sceWrite`, `sceSync` and `sceLseek64` (the
  development devices): unbound rows, stop naming themselves.
- Im2D, Im3D, the PS2All, PS2AllMat and skin pipelines' instance and render
  callbacks: reached through pointers after the first present.
- Every packet builder (RenderWare's and the game's own): the opaque
  transfers above.

## Step 4: the renderer and the camera functions

The draw list's consumer is `src/render/` (`render_rules.md` has the pixel
rules); this section is what the bindings record for it.

- **G-STATE** `GraphicsState::state` is the GS state between draws (the draw
  environment's frame, depth, scissor and tests, then what the draw calls
  set). It persists across presents; the list does not, so a frame's first
  draw appends its state again. A list is self-contained: its resources
  (render targets, textures, palettes) are handles that persist in the
  renderer, and its uploads carry their pixels in the list's pool, copied at
  the call (the guest may reuse its buffer before the render thread draws).
- **G-PRESENT-LIST** A present appends a Present command naming the target
  and the display area (DISPLAY's width over MAGH + 1, its height, DISPFB's
  offset) and hands the list to the renderer. `run --screenshots` and
  `--screenshot-every` write the area after the list is drawn.
- **G-RW-CAMERA** The device's camera functions are observed (they stay
  translated; the native runs first and records what the call means).
  `CameraBeginUpdate(0, camera, 0)` (0x004d84c0) records the camera's frame
  and depth targets; `CameraClear(camera, RwRGBA, flags)` (0x004d8f40) records
  one Clear over the raster's rectangle: colour (flags bit 0, the alpha
  scaled by 0x3f008312 to the GS's 0x80 = 1.0 the way the driver does it) and
  depth 0 (bit 1). A camera raster is a render target by the page the driver
  gave it: a camera texture (raster type 5) has it in its extension plugin
  (the extension's offset is the word at gp - 0x4248 and the packed address at
  +8: the page in bits 5-13, the width in 64-pixel units in bits 14-19, the
  pixel format in bits 20-25, which the functions turn into FRAME_1); the
  display camera (type 2) has none, and the driver draws it into the back
  buffer of its double buffer, FRAME_1 being the word at 0x009649f0 or
  0x00964b60 by the parity of the flip counter at gp - 0x4278 and ZBUF_1 the
  word at gp - 0x42c0 (0x004d8dd8 and 0x004d940c read exactly this).
  Source: the game's code. UNVERIFIED beyond what those functions read.
- **G-RW-LOCK** (replaces the step 3 rule's upload) A write lock then unlock
  of a raster copies its pixel data (width x height texels of the raster's
  depth, rows packed, from the pointer at +4) into the list and records an
  Upload in the raster's pixel format (G-RW-RASTER's mapping). UNVERIFIED:
  whether the pixels a lock hands out are linear (the driver converts to the
  GS's layout at the unlock, so they should be).
- **G-RW-PALETTE** `RasterUnlockPalette` (0x004defd0) creates the raster's
  palette once and uploads its entries (RwRGBA words from the pointer at +8,
  256 for PAL8 and 16 for PAL4) verbatim: the driver copies the bytes
  (0x004f0c70), and the game's palettes already carry the GS's 0 to 0x80
  alpha (most top out at 0x80 and the dialogue glyphs ramp to 0x6f). Values up to 0xFF
  survive the upload and can provide blend factors above one. Step 5's first
  rule halved the alpha and dimmed every blended indexed texture. The raster's render state
  texture selects the palette with the texture.
- **G-QUEUE-CLOSE** 0x004d4df0, the driver's packet close and enqueue, is
  observed to count its callers (`packet_queue_closed_by` in the report). In
  the 314 frames before the first movie it is called once a frame, by
  0x004d53f0 (the wait for the queue, which the camera begin update and the
  camera clear call): the one opaque transfer of each frame is the packet
  buffer the camera functions filled, whose clears now carry their meaning.
  The report lists the opaque senders per frame; a sender that is not
  0x004d4350 (the queue runner, which hands over whatever was enqueued) or
  the display set-up is a builder to bind next.
- **G-PACKET-OPEN** The driver's three packet open functions (0x004d59d0,
  0x004d54e0, 0x004d5fe0: they reserve room for a packet in the scratchpad
  buffer) are observed, because every function that builds GS packets calls
  one first: their callers are the packet builders, and the report ranks them
  (`packet_builders`, with an `accounted` flag, in total and in each frame's
  summary). In the 314 frames before the first movie: the render state setter
  0x004d6b90 (50,612 packets: each state change writes GS registers, which
  `rw_render_state_set` records as state), the camera begin update
  (3,170) and clear (1,270), 0x004d7f60 (5,898), the flip queue 0x004d5270
  (316), 0x004d6250 (62), 0x004dfdd0 (1, the raster unlock's upload
  packet), and outside the driver 0x004ec100 (3,696) and 0x004f1020 (3,101),
  which run once or twice per camera begin update. All are accounted: the
  driver's own functions (0x004d4000 to 0x004e3000) are bound by meaning, and
  the other two are inferred to be camera set-up (matrices) from their rate
  and from the black frames; their packets are never read (UNVERIFIED).
  Twenty functions at 0x0046b8e0 to 0x0047a710, four at 0x003294d0, three at
  0x004a0e00 to 0x004a2790 and three at 0x004f0c70 to 0x004f1b30 are the other
  callers of 0x004d59d0: none runs before the first movie, and they are the
  builders `--stop-on-opaque` will name first (the Atlus 2D drawing is the
  likeliest of them).
- **G-DRAWENV-2** `sceGsSwapDBuff` (0x004fa738) sends its two draw
  environments in one sceGsPutDrawEnv packet of 17 quadwords: the first
  context's eight entries (G-DRAWENV) and eight more, the second context's
  (FRAME_2 page 140, ZBUF_2 page 280, XYOFFSET_2, SCISSOR_2 640 x 448,
  PRMODECONT, COLCLAMP, DTHE and TEST_2, addresses 0x4d, 0x4f, 0x19, 0x41,
  0x1a, 0x46, 0x45, 0x48 in this order, the library's layout). They are
  decoded into `GraphicsState::state2` when the addresses match
  (`draw_env_context2` in the report). The draw list does not use the
  second context yet: a draw whose PRIM names it will.
- **G-GS-DEFAULTS** The display set-up (0x004e1060) sends two packets before
  the first frame; their raw words were read once, by hand, for this file
  (`--stop-on-opaque` and `P3FES_DUMP_OPAQUE=1` print them; nothing
  interprets them at run time):
  - a 13-quadword register packet (0x00965770): ALPHA_1 0, FRAME_1 page 0
    1024 wide, PRMODECONT 1, SCISSOR_1 0 to 1023, TEST_1 ZTE with ZTST
    ALWAYS, XYOFFSET_1 0, ZBUF_1 page 256 PSMZ16S with the depth write off,
    then PRIM 6 and a sprite from (0, 0) to (1023.9, 1023.9) in colour 0:
    the start-up clear of the first 1024 x 1024 pixels to transparent black;
  - the VIF1 chain at 0x007b5080 (sent by 0x004e1af8): among its codes are GIF
    register writes with TEXA 0x0000008000000000 (TA0 0, TA1 0x80, AEM 0),
    ALPHA_1 0x44 (Cs, Cd, As, Cd: source alpha over) and TEST_1 0x0005140b
    (alpha test GEQUAL 0x40 failing to FB_ONLY, depth test GEQUAL), and VIF
    codes of the driver's VU1 set-up that were not read.
  The render targets start black and every draw environment sets the
  registers again, so both packets are accounted (`display_setup_packets`),
  not recorded as opaque. `GsState`'s TEXA defaults (TA0 0, TA1 0x80) are
  the chain's; its alpha and test values are RenderWare's defaults for draws
  whose state the render state calls have not set yet. UNVERIFIED: that
  nothing else in the chain matters (the VU1 set-up).
- **G-DRAWENV-CLEAR** A clear packet after a double buffer's draw environment
  (libgraph's sceGsClear: TEST_1, PRIM, RGBAQ, XYZ2 twice and TEST_1) is
  drawn as a sprite under the environment's state when its six entries are in
  the library's order (`draw_env_clears`); any other content stays an opaque
  transfer. The boot does not send one (its environment's extra eight
  quadwords are G-DRAWENV-2), so only the layout check covers it.
- **G-OPAQUE-STOP** `run --stop-on-opaque` ends the run with the stop reason
  `opaque_transfer`, naming the function: at a packet builder that is not
  accounted (G-PACKET-OPEN: the stop is at the open, before anything is
  sent, with `stopped_at` saying so) or at a transfer sent by a function
  that is not the queue runner (the packets' address, quadwords and path).
  It also prints the first 16 quadwords of a transfer as raw hex on stderr.
  The whole boot to the first movie runs without stopping: nothing is
  unaccounted before it. The remaining opaque transfers (320 in 314 frames,
  sender 0x004d4350) are the queue runner handing over what the accounted
  builders enqueued.
## Step 5: the 2D drawing

- **G-IM2D** RenderWare's four Im2D functions in the engine instance's copy of
  the device (words 6 to 9 at 0x00960098, filled by the driver's open; the
  report's `engine_device_words`): `RwIm2DRenderLine` 0x004eca60,
  `RenderTriangle` 0x004ecce0, `RenderPrimitive` 0x004edba0 and
  `RenderIndexedPrimitive` 0x004eeb50 are native and record a Draw. The
  vertices are the PS2 driver's RwIm2DVertex, 0x40 bytes: x, y, z at +0, +4, +8,
  u and v at +0x10 and +0x14, the colour as four floats of 0 to 255 at +0x20.
  The draw uses the draw environment's state (frame, scissor, tests) with
  RenderWare's render states on top (`rw_draw_state`) and the camera's targets
  when a camera update is open. **observed** (the movie manager's quad and the
  menus' sprites).
- **G-IM2D-COLOUR** The driver tests PRIM.TME at 0x004ec1d8. A textured draw
  uses the four factors at 0x009659f0 (each float has bits 0x3f008312).
  An untextured draw uses the vector at 0x009659e0, with 0x3f800149 for RGB
  and the same alpha factor. The Im2D VU program multiplies the vertex colour
  by that vector and truncates each component before rasterization. White
  therefore contributes 128 to texture modulation and 255 to an untextured draw.
- **G-RW-TEX0** The texture setter at `0x004f1250` takes TEX0 from words +8
  and +12 of the selected raster's driver extension. Bit 34 selects RGB or
  RGBA and bits 35–36 select the texture function. The Tartarus encounter
  blur samples alternating display buffers with RGB modulation. Its first
  quad uses vertex alpha 128 to copy the previous picture. Two enlarged
  quads blend that picture back at lower vertex alpha. Using the sampled
  framebuffer alpha for these passes erased the field image.
- **G-RW-MIP** RenderWare's level-count query at `0x004df0e0` checks the
  raster's mipmap flag and returns one plus MXL from extension byte +0x16.
  The texture-state helper at `0x004f1e40` combines that byte, the K and L
  fields at +0x14, and the RwTexture filter mode. Mode 6 blends both
  neighbouring texels and neighbouring mip levels.
  The raster lock at `0x004de38c` selects the storage layout from extension
  flag bit 0. Its native level walk at `0x004deb60` uses the minimum storage
  rectangle from `0x004db200`, rounds the byte count to 16 and skips 0x50
  bytes before the next level's texels. For the classroom's 64 × 64 PSMT4
  reflection the logical levels are 64, 32, 16 and 8 pixels square. The two
  smallest occupy 32-pixel-wide storage. Each level shares the material palette.
- **G-EFFECT-MASK** Atlus uses two draws for the Dark Hour's moving shadows.
  Before the mask draw, 0x003294d0 sets the low 24 bits of FBMSK in the
  driver's FRAME_1 image (gp - 0x42b8), preserving all destination RGB.
  Its companion 0x00329550 restores the saved mask. The next draw blends a
  screen sample using the alpha just written. The subtractive form in the
  capture is `destination RGB - source RGB * destination alpha / 128`.
  Where the caller limits screen sampling, 0x003295c0 sets CLAMP_1 from
  its argument and 0x00329630 restores the driver's image (gp - 0x4298).
  At 0x00348ec4 the region is x = 0..639, y = 0..447.
- **G-BLEND-UNMAPPED** (superseded by G-RW-BLEND: destination 9 is outside the driver's table, so the destination stays what it was) The movie sets source blend 5 (source alpha) and
  destination blend 9 (destination colour), a pair the GS has no form for;
  any pair with source alpha not otherwise mapped is drawn as source alpha over.
  UNVERIFIED: what the driver's table does with it.
- **G-GAME-UPLOAD** 0x00191d70 (raster, data, width / 16, height / 16) is the
  Atlus engine's upload of a picture to a raster's GS memory: an Upload of
  PSMCT32 pixels, rows packed (M-DRAW).
- **G-RW-POW2** A texture raster (type 4) is made at the next powers of two of
  its width and height. Uploads fill its top-left corner. UNVERIFIED for
  textures whose sizes are not powers of two and that the game addresses by
  texel.
- **G-RW-PAL-FLAGS** rwRASTERFORMATPAL8 is 0x2000 and PAL4 is 0x4000 (RenderWare 3's
  header); step 4 had them swapped, which showed as noise in every indexed
  texture. Indexed pixels are linear.
- **G-RW-RESIDENT** `0x004efa00` (raster, GS address) is the driver's upload
  of a raster to GS memory, called by the residency functions 0x004f1780 and
  0x004f02e0 (which stay translated: their page cache is guest state). It
  records an Upload of the raster's pixels and palette when they changed since
  the last one, but not for a raster whose pixels already reached the renderer
  at a write unlock (the driver converts them in place afterwards: reading them
  again gave noise). UNVERIFIED for rasters filled by direct stores with no
  lock. "Changed" is a wide hash (`common/fast_hash.h`) of the pixels' bytes
  (seeded with whether they are in the GS's order) and of a palette's entries
  (seeded with the CSM1 layout), taken where they are in guest memory at every
  residency call; the palette's bytes are copied into the list only when the
  hash changed.
- **G-RW-MESHCACHE** `ps2all_record` decodes a PS2All mesh once and keeps it as an
  immutable `graphics::CachedMesh` (`system/graphics.h` `ps2all_cache`), keyed by
  the mesh's scalars (geometry, mesh, flags, strip, counts) and by a wide hash
  (`common/fast_hash.h`, `hash_wide`) of each source array's bytes: positions,
  indices, texture coordinates, prelit colours, normals, bone numbers and
  weights, so an in-place edit of any of them makes a new key. A range is read
  where it is in guest memory (RAM is one stretch whichever mirror the address is
  in; `guest_ram_range` checks it as before). A mesh's first sighting is copied
  into the draw list (`DrawList::draw_mesh`); every later one (a cache hit) is a
  `Cmd::DrawCached`, which only refers to the mesh (the list holds a
  `shared_ptr`), and the renderer keeps one immutable vertex buffer per mesh id
  (`Renderer::Impl::mesh_gpu`: the vertices as DrawMesh expands them, with
  normals; a second buffer with the second texture coordinate set for MatFX's
  dual pass without a matrix; a skin buffer), so a mesh whose arrays change every
  frame never gets a GPU copy. The renderer drops a mesh's buffers when neither
  the cache nor a queued list holds the mesh (checked every 16 lists), and the
  least recently drawn ones past 256 MB. Draws that make their own vertices (the
  UV transform, a dual pass with a matrix, the diagnostic colour, Im3D, fills)
  still copy. A DrawCached draw is identical to the DrawMesh
  `DrawList::resolve_cached` turns it into (a frame capture resolves its list;
  `run --selftest render` draws both and compares them). The key is not stable
  between builds and nothing stores it. Drawn lists are recycled
  (`Renderer::recycle`): the vectors keep their capacity from frame to frame.
- **G-RW-VERTEXALPHA** (the blend part is superseded by G-RW-BLEND below) Im2D draws blend only while VERTEXALPHAENABLE (render state 12) is set; SHADEMODE (state 7) flat is 1 and Gouraud 2. The two were counted as unmapped (80,000 sets in a menu run). UNVERIFIED: that the driver ignores the blend pair otherwise.
- **G-HELPERS** 0x004ec100 and 0x004f1020 open packets and are run by the
  driver's camera functions (accounted) and by the engine's own drawing and
  Im2D handlers (not): `rw_helper_enter` records the caller of the last run and
  `--stop-on-opaque` names that caller. Step 4 had accounted both by rate only.
- **G-DUMP** `P3FES_DUMP_UPLOADS=<dir>` writes the first 80 raster uploads as
  PNGs (a diagnostic for whoever binds a texture path).
- **G-RW-ADOPT** The Atlus sprite code keeps arrays of 0x90-byte RwRasters (one
  at 0x0157f428 + n * 0x90 in the 4/7 run). The first comes from RwRasterCreate
  (0x004ce0f0, flags 0x4504); the others it fills in itself: parent = the raster,
  pixels, palette, width, height, depth, stride, type 4 and the format byte, with
  no RasterCreate. The character portraits behind the dialogue are such rasters
  (512 x 512 PAL8, format byte 0x25, set as the texture by 0x001059b0). Their
  draws had no texture, a grey 512 x 512 quad at x = 256, where the real-hardware
  frames (`references.json`) show the portrait. `rw_render_state_set` (texture
  raster) and `rw_raster_resident` now take an unknown raster from its own header
  when it is a type 4 raster that is its own parent, with a size the GS holds and
  a depth its format agrees with. Its pixels and palette then upload like any
  other's. A palette made at the first upload is given to the current render
  state when the raster is its texture. The report counts `adopted_rasters` (20 by
  4/7) and lists `unknown_texture_rasters` (sets, setter, first header words) for
  any raster still refused.
- **G-RW-PAL-CSM1** A 256-entry palette of a raster whose pixels are in the
  GS's order (the driver's extension, G-RW-REINTERPRET) is in the GS's order
  too: CSM1, entries 8 to 15 and 16 to 23 swapped in every group of 32. Read at
  the residency upload, it is sent with `kCsm1` and the renderer un-swizzles it.
  Evidence: the dormitory's and the school's 256 x 256 textures, written out
  through their palettes, are clean only with the swap; without it every
  palettised map and character texture carried speckles (the uniforms looked
  like camouflage). Palettes uploaded at a palette unlock, and the portraits
  (G-RW-ADOPT), are linear.
- **G-DUMP-DRAWS** `P3FES_DUMP_DRAWS_AT=<present>` prints that frame's clears,
  meshes and draws in order, with the target, texture, blend and box of each.

## Step 5 (RenderWare 3D): the pipelines' bridge and the loader's allocator

- **G-PS2ALL-BRIDGE** `rw_probe_4a0e00` (observed, `platform-bindings.tsv`) is
  the stock bridge callback of the PS2All pipeline, called once per mesh
  with the pipe data (`renderware.tsv` has the identification). It records a
  `DrawMesh` (`draw_list.h`) from the standard RpGeometry the pipe data names:
  model-space positions (morph target 0, the pointer at +0x14 of the target
  array at geometry +0x5c), texture coordinates (geometry +0x34), prelit colours
  (+0x30), the mesh header's indices (a strip when its flag word has bit 0, with
  degenerate triangles skipped and the winding flipped on odd triangles, else a
  triangle list), the atomic's frame LTM (frame +0x50) and the camera the last
  `CameraBeginUpdate` named (`rw_camera_begin_update`) for the view matrix,
  projection constants and raster. The GS state is the draw environment's with
  the camera's targets, the material's texture raster (through `rasters`),
  MODULATE and source alpha over. A geometry flagged native (0x01000000: the
  PS2 clusters only) is counted (`ps2all_native_skipped`) and not drawn.
  Counters in the run report: `ps2all_draws`, `ps2all_triangles`,
  `ps2all_skipped`. Source: the game's code and structures; RenderWare 3's
  layouts recalled and confirmed by the dumps. UNVERIFIED: that skipping the
  instance's VIF packets loses nothing (no native geometry was drawn yet), the
  blend, the winding and the lack of lighting.
- **G-PS2ALL-PACKETS** The bridge's own packet (texture upload, VU1 code upload,
  the geometry's DMA data) is still built by the translated code and handed to the
  queue as an opaque transfer: it is the PS2All pipeline's accounted builder
  (0x004a0e00 and 0x004ec2b0) when `DrawMesh` records the mesh. Nothing reads
  the packet.
- **G-LOADER** The Atlus loader converts a loaded file on a worker thread (entry
  0x0010c7d0, priority 28; the slots at 0x007e5a44 + n * 0x1dc: state 0x1a4 (1
  read, 2 converting, 3 done), kind 0x1ac, the data 8, the result 0xc). Its
  `malloc` grows the C heap through `sbrk` (0x00503860), which asks `EndOfHeap`:
  see K-HEAP in `kernel_semantics.md`.

## Step 5 fixes: the driver's own register images (2026-12-07)

- **G-RW-BLEND** A RenderWare draw's blend and alpha test are what the PS2
  driver's render state setter 0x004d6b90 (translated) leaves in its images of
  the GS registers, read when the draw is recorded (`rw_draw_state`):
  - PRIM at gp - 0x4f30: ABE (bit 6) is set when VERTEXALPHAENABLE is set or
    the texture raster's format is not 888 (`cFormat & 0xf != 6`, the word at
    gp - 0x4238, 0x004d6cc4); FGE (bit 5) follows FOGENABLE; TME (bit 4) a
    texture raster.
  - ALPHA_1 at gp - 0x4288 (register 0x42): SRCBLEND and DESTBLEND map through
    the jump tables at 0x007bcc90 and 0x007bcc60 to an index 0 to 5 (ZERO 1,
    ONE 2, SRCALPHA 5, INVSRCALPHA 6, DESTALPHA 7, INVDESTALPHA 8; any other
    value returns 0 and changes nothing), the pair picks a word of the 6 x 6
    table at 0x0077ef80 (`[destination][source]`), FIX is 0x80 for ONE, ONE,
    and a pair the GS has no form for is -1: the image becomes -1 and no
    register write is queued, so the GS keeps its ALPHA (the binding keeps the
    last valid image). The starting indices are SRCALPHA and INVSRCALPHA (the
    data words 2 and 3 at gp - 0x4f28 and gp - 0x4f24).
  - TEST_1 at gp - 0x42b0 (register 0x47): ATE follows the texture raster's
    alpha as ABE does; ALPHATESTFUNCTION (29, table 0x007bcc30) and
    ALPHATESTFUNCTIONREF (30: `value * 0.50196`) set ATST and AREF and turn
    AFAIL to KEEP.
  The title screen's glow, logo and "press any button" box were drawn as source
  alpha over by the recalled pairs of G-RW-STATE; with the driver's table they
  match the reference (`data/local/references/user-2026-12-07/4-title-reference.jpg`).
  An image of 0 (the setter never ran) keeps the old defaults. **observed** from the
  setter's code; exact by construction for every state the game sets. The PS2All
  bridges set ABE, ATE and CLAMP themselves (`vu1_programs.md` V-PS2ALL-BLEND).
- **G-FOGCOL** FOGCOLOR (15) is stored as FOGCOL with red and blue swapped
  (`((v >> 16) & 0xff) | (v & 0xff00) | ((v & 0xff) << 16)`, image at gp - 0x42a0),
  which is what `rw_render_state_set` already did. FOGTYPE (16) accepts only 1
  (linear); 2 and 3 return 0. **observed**.

## Step 5 fixes: immediate mode 3D and the field shadow (2026-12-07)

- **G-RW-IM3D** The pipeline whose callback set is {0x004a26d0, 0x004a2780,
  0x004a2790, 0x004a2ba0} (the tables at 0x006b5060 and 0x006b50f0) is
  RenderWare's immediate mode 3D. Its object set-up 0x004a2560 takes the
  engine's stash at 0x00960548 (+0 the RwIm3DTransform flags: 1 UV, 8 XYZ,
  0x10 RGBA; +4 the LTM, null for world space, multiplied by the camera's view
  matrix with 0x004c2f30; +0xc the vertices; +0x24 the RwPrimitiveType; +0x28
  the 16-bit indices, null when unindexed; +0x2c the index count) and puts in
  the pipe data a fixed mesh header (0x0077dec0, flags from the primitive type
  through the table at 0x00960070 + 0x27, rpMESHHEADERUNINDEXED 0x100 without
  indices) and a fixed material (0x0077dee0, colour 0xfeffffff). The
  instancer 0x004a2bb0 reads a vertex (RxObjSpace3DVertex, 36 bytes) as the
  position at +0, the colour bytes R, G, B, A at +0xc and u, v at +0x1c and
  +0x20; the normal (+0x10) is not sent. The bridge 0x004a2790 scales the
  material colour like the stock bridge (128 / 255 / 255 with PRIM's TME, else
  1 / 255) and turns ABE on when the material alpha is not 255 or the texture
  has alpha (gp - 0x423c, gp - 0x4238): with the fixed material's 0xfe, Im3D
  always blends. `im3d_record` (observed, `platform-bindings.tsv` 0x004a2790)
  records the triangles as one unlit DrawMesh through the stash's LTM and the
  current camera, with the render states' texture, ALPHA_1, TEST_1 and fog.
  Triangle lists, strips and fans are drawn; lines and points are counted as
  `im3d_skipped`. `P3FES_NO_IM3D=1` leaves Im3D out; `P3FES_IM3D_DEBUG=1`
  prints each present's first Im3D draw with its vertices. **observed**.
- **G-RW-CAMTEX** A camera texture raster (type 5) read as a texture is the
  render target of its GS page (the word at +8 of its raster extension, the
  target a camera drawing into it writes), not the handle RasterCreate gave
  it, and the texture is the raster's own size (at the next powers of two, as
  TEX0's TW and TH) at the target's top left corner, not the whole target
  (`GsState::target_texture_size`). Before, the field shadow's 128 x 128 raster
  was drawn into as target 12 and read as the empty target 10, and then as the
  whole 640 x 448 target. **observed**; `run --selftest render` checks the size.
- **G-RW-DATE** The driver's register setter 0x004d7f60 (register, value)
  writes ALPHA_1 (2: the image at gp - 0x4288) and TEST_1 (3: the low 16 bits,
  ATE to DATM, into the image at gp - 0x42b0, keeping its depth test bits) and
  sends the register at once. The game uses it for what no render state sets:
  the field shadow's mask quads (0x0019c4b0, through 0x001997e0) draw with
  TEST_1 0x317fb (alpha test GEQUAL 127, AFAIL FB_ONLY: the top rows cleared)
  and 0x3c803 (alpha test ALWAYS, DATE and DATM: only where the destination's
  alpha has bit 7 set, the protagonist's pixels). `rw_draw_state` now takes
  DATE and DATM from the image too. **observed**.
- **G-DUMP-TARGET** Diagnostics, off unless set: `P3FES_DUMP_TARGET=<present>:<handle>`
  writes a render target as it is at that present (colour, and alpha doubled)
  as two PNGs in the screenshot folder; `P3FES_IM2D_AT=<present>` prints that
  present's Im2D draws with their caller and the driver's PRIM, ALPHA_1 and
  TEST_1 images; `P3FES_IM3D_DEBUG=1` prints each present's first Im3D draw.
