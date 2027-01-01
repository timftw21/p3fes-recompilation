# The renderer's rules (src/render/)

DESIGN.txt section 4 puts the game's drawing on Direct3D 11 without a GS: no
local memory, no register file, no packet. This file records how the
renderer turns the native draw list (`src/system/draw_list.h`) into pixels,
each rule with its source and what is UNVERIFIED. Hand-written; the
generators never touch it. `graphics_bindings.md` has the bindings that
record the list, `vu1_programs.md` the microprograms' place.

## What was read

- Sony's [GS User's Manual v6.0](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md)
  covers pixel centres, primitive setup and pixel operations in §§2.4 and 3.2–3.9,
  image transfers in §4.2, display mixing in §5.2 and memory layouts in §§8.3–8.6.
- James Lee's sprite measurements distinguish integer pixel centres from half-integer texel centres.
  [How to draw pixel perfect sprites on the PS2](https://lukasz.dk/files/gs-perfect-sprite.pdf)
- The verified SLUS-21621 disc supplies the font layout, raster upload dimensions and environment
  mapping constants. The checks below use both the Direct3D device and WARP. Physical-console parity is unverified.

## How the draw list becomes pixels

- **R-ARCH** A frame's draw list (commands, states, vertices and the
  pixels of its uploads) is handed to the renderer at each present and
  drawn on a render thread with the immediate context. An explicit image read
  submits the work up to the read first, without advancing the display.
  Resources (render
  targets, textures, palettes) are handles that persist across lists.
  Headless runs render offscreen on the GPU (WARP when there is none; the
  device must have rasterizer-ordered views, see R-ROV).
  Startup exercises the 2D, mesh, fill, skin and presentation shaders at 1x and 2x.
  A frame callback reads the results available at that callback. Waiting for
  its own list would deadlock the render thread. GPU timings remain pending
  until all three queries are available, following the
  [Direct3D GetData contract](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-getdata).
- **R-ERRORS** (own choice) A failure costs as little of the picture as it can. When a list cannot be drawn to its end,
  its remaining create, upload and destroy commands still run, because the recorder does not send a texture twice.
  Without the video memory for MSAA's samples the list is drawn without MSAA, and without the memory for a new internal
  resolution the targets keep the old one. Neither is tried again until the player asks for something else.
  `last_error()` is the last list's and clears with a good one. `first_error()` stays, for headless runs. A frame sink
  hears of each new message (`FrameSink::failed`). `GetDeviceRemovedReason` is asked after every list and failed
  readback. Once it says the device is gone, `device_lost()` is set, nothing more is drawn, and a new renderer refuses
  that device: drawing needs a [new
  one](https://learn.microsoft.com/en-us/windows/uwp/gaming/handling-device-lost-scenarios). With a sink the renderer
  keeps the statistics of the last 64 lists only. A missing texture, palette or target
  now identifies the command and handle, including a textured draw with no texture selected.
- **R-FORMATS** The renderer keeps a frame buffer and a depth buffer as `R32_UINT` textures
  holding the GS's own 32-bit words (R in the low byte, A in the high byte;
  Z as the integer the GS keeps) and does the whole pixel pipeline in the
  pixel shader on rasterizer-ordered views. Every operation is then the GS's
  integer arithmetic (a blend factor of 2.0 is just an 8-bit 0xFF), a frame
  buffer read in its own format needs no conversion, and other views map
  each texel to the word that supplied it. Fixed-function mapping of the common cases (opaque draws,
  source-alpha blends) is an optimisation for step 6 and has to match this
  path bit for bit (`run --selftest render` is the proof it is checked
  against). Textures are `R32_UINT` (one RGBA8 word per texel) or `R8_UINT`
  (a palette index per texel, 4-bit indexes unpacked). A palette is a one-row
  `R32_UINT` texture of 256 or 512 expanded entries, looked up in the pixel shader.
  Word textures and targets share the same partial transfer masks. A 24-bit transfer keeps
  the high byte. T8H replaces that byte and T4HL or T4HH replaces just the selected nibble.
  Packed Z16 and Z16S words expand on sampling, including when uploaded as standalone textures.
  See sections 3.9 and 8.3 of the [GS manual](https://www.scribd.com/document/784545197/GS-Users-Manual).
- **R-ROV** Rasterizer-ordered views serialize fragment updates within a draw. WARP is selected
  if the hardware device lacks this feature. The hardware copy fallback in DESIGN.txt is pending.
- **R-VERTEX** The draw list's vertex: x and y in window pixels (XYOFFSET
  already applied by the binding), depth as the GS's Z in a float (exact up
  to 2^24), with an integer override for camera clears and draw-environment clear sprites, s, t and q (the shader divides: a perspective texture stores s and
  t multiplied by q, an affine one q = 1), colour in the GS's 0 to 255 units
  with alpha 0x80 = 1.0, fog 0 to 255. Everything is interpolated in screen
  space (`noperspective`). When the three vertices of a triangle share one
  depth it is passed flat, because interpolating three equal floats is not
  exact (found by the sweep against the model: a depth above 2^23 came out
  one too high). The vertex depth is truncated to the integer in XYZ/XYZF.
  The pixel shader discards the remaining fraction after interpolation.
- **R-COVERAGE** GS pixel centres are integers. The 2D vertex shader snaps positions to sixteenths
  of a pixel and offsets them by half a D3D pixel. Meshes use the same grid and centre convention.
  Sprites and triangles include top and left edges and exclude bottom and right edges. Section 3.2.9
  of the GS manual gives the coverage rules. Mesh edge precision still depends on the D3D rasterizer.
- **R-SPRITE** The two opposite corners define a rectangle. The second supplies colour,
  depth, fog and Q. S changes along X and T along Y. Both triangles use the same origin
  and steps. Following the [reconstructed setup](https://github.com/aap/libgpu2/blob/master/src/pre1.c#L289-L339)
  and [sprite calculation](https://github.com/aap/libgpu2/blob/master/src/pcalc.c#L1529-L1675),
  the endpoints share an exponent with 14 fractional bits. The step has ten more
  fractional bits, of which [two reach the divider](https://github.com/aap/libgpu2/blob/master/include/txm.h#L384-L424).
  For example, a change of 2 over 96 pixels gives 174762 whole step units. Both
  triangles therefore take the same side of the repeated checkerboard's boundaries.
  The setup uses division followed by truncation. The low bits of the original
  reciprocal unit remain unverified.
- **R-FLAT** A flat-shaded triangle takes the colour of its last vertex
  (the GS's provoking vertex), so the renderer copies it into the other two.
- **R-POINT-LINE** A point covers the nearest pixel centre. Lines use D3D's aliased line
  rasterizer with the GS pixel-centre offset. Exact diagonal line ties remain unverified.
- **R-COLOUR-ROUND** Of an interpolated colour, alpha or fog value the integer part counts. In the reconstructed GS
  model the vertex's integer gets ten zero fraction bits
  ([setup](https://github.com/aap/libgpu2/blob/master/src/pcalc.c)) and the texture stage drops the fraction
  ([ClampC](https://github.com/aap/libgpu2/blob/master/src/txm.c)). A [comparison with a
  devkit](https://github.com/aap/libgpu2/blob/master/doc/HARDWARE.md) found 51 of 85 frames identical and the rest
  different in the lowest bits. The shader rounds the interpolated value to the nearest
  1/1024 step, then drops the fraction. This recovers an exact step from small GPU
  interpolation errors and keeps 127/128 below one. The GS also truncates slopes,
  so a gradient can still end one level apart. `run --selftest render` checks
  rising, falling and shallow gradients.

## The pixel pipeline (src/render/shaders/gs.hlsl; model in src/render/gs.h)

The order is the GS's: texture function, fog, alpha test, destination alpha
test, depth test, blend, clamp, frame mask, write. `src/render/gs.h` is an
exact C++ model of everything after the texel fetch; `run --selftest render`
checks the shader against it on 4,096 random states for each of the PSMCT32,
PSMCT24 and PSMCT16 frame buffers, and against hand-computed values for the
rest.

- **R-TFX** MODULATE: C = Ct * Cf >> 7 and A = At * Af >> 7 (with TCC; the
  vertex alpha without); DECAL: C = Ct and A = At (Af without TCC);
  HIGHLIGHT: C = (Ct * Cf >> 7) + Af and A = At + Af (Af without TCC);
  HIGHLIGHT2 uses the same colour and A = At. Each texture function saturates its result to 255.
  COLCLAMP controls the final framebuffer write. See section 3.4.9 of the GS manual.
- **R-TEXA** A PSMCT32 texel has its own alpha. A PSMCT24 texel's alpha is
  TEXA.TA0; a PSMCT16 texel's alpha is TA1 when its alpha bit is set and TA0
  when clear. AEM makes a zero RGB24 texel or an all-zero RGBA16 word transparent. A black RGBA16 texel with its alpha bit set still uses TA1. The
  same applies to the entries of a PSMCT16 palette. TA0, TA1 and AEM are part
  of the draw state; the defaults are the driver's start-up values (TA0 0,
  TA1 0x80, AEM off: read from the register packet it sends, see
  graphics_bindings.md G-GS-DEFAULTS). The game's own packets may set others:
  UNVERIFIED.
- **R-CLUT** An indexed texture (PSMT8, PSMT4) looks its index up in the
  draw's palette (the 256 entries of a PSMT8 palette; the 16 of a PSMT4
  palette plus `clut_offset`). The lookup is per texel, so the bilinear
  filter blends the palette colours, as the GS does. A 256-entry palette
  uploaded in CSM1 order (the order the GS stores it in: entries 8 to 15
  swapped with 16 to 23 in every group of 32) carries the flag
  `graphics::kCsm1` and is un-swizzled at upload. PSMT8H, PSMT4HL and PSMT4HH
  use the high byte or its low or high nibble when a 32-bit target supplies palette indexes.
  The GS palette buffer holds 1 KiB (§3.4.7). The starting entry and lookup wrap
  at 256 for CT32 and 512 for CT16 or CT16S. A RenderWare palette uploaded
  as its own resource starts at zero. The upper bank is covered by a controlled draw.
- **R-SAMPLING** Texel coordinates use four fractional bits. Bilinear filtering subtracts a half texel
  and truncates each horizontal interpolation and the vertical interpolation. Point sampling uses the
  integer part. Each unscaled texture axis truncates signed coordinates toward zero before the
  filter offset, including on an enlarged display. See the [GS coordinate model](https://github.com/aap/libgpu2/blob/master/src/txm.c#L169-L229).
  For both screen-space draws and meshes, the vertex shader discards the low eight mantissa bits
  of S, T and Q before interpolation, as specified in section 3.4.4 of the GS manual. The pixel
  shader multiplies S and T by a reciprocal with a 16-bit significand. For the minimap's Q
  (about 0.01), this gives a reciprocal of 100. The shader approximates the divider's lookup
  table with a truncated GPU reciprocal. [Reference texture divider](https://github.com/aap/libgpu2/blob/master/src/txm_div.c)

  Commit `26f0755` fixed the minimap's STQ precision. The extra frames introduced in `0b5a763`
  move the map by fractional pixels. Sampling relative to the screen then shifted flipped tiles by
  one pixel at some positions, even with the correct Q. For nearest-filtered rectangular strips
  with constant Q and one texel per GS pixel, `set_pixel_grid` computes the change in S and T along
  each edge from the same truncated endpoints as the vertex shader. Both triangles use one origin
  rounded to the nearest output pixel. Extra frames can move the art by one output pixel at a time.
  Enlarged tiles at whole GS positions also use this path to avoid rounding differences between
  adjacent samples in one block. The original 1× game path retains its GS coordinates.
  A temporary check replayed five captured tile geometries with a numbered texture at the captured
  offset and 16 more translations. All 1,360 comparisons per device matched on the RTX 5060 Ti and
  WARP across 1× to 8× at 4:3 and 16:9. See the [Thebel 2F run](frame_rate.md#coverage-and-limits).

  For mipmapped RenderWare textures, TEX1 selects the level from
  `K / 16 - (1 << L) * log2(abs(Q))`, clamped to 0 through MXL. Fixed LOD
  uses the bias alone. Perspective meshes use reciprocal camera depth for Q.
  Nearest-level filtering rounds the level. Linear mip filtering blends the
  two levels' sampled colours after palette lookup. The classroom window
  uses this last mode. The exact hardware logarithm at level boundaries
  remains unverified.
  [Filter reconstruction and comparisons](https://github.com/ran-j/PS2Recomp/issues/425)
- **R-ADDRESS** CLAMP.WMS and WMT: REPEAT wraps the integer texel coordinate
  by the texture's size (any size, not only powers of two); CLAMP clamps it to
  0 .. size - 1; REGION_CLAMP clamps it to MINU .. MAXU (MINV .. MAXV);
  REGION_REPEAT is (u & MINU) | MAXU.
- **R-FOG** The fragment weight is F and the distant-colour weight is 256 minus F. The sum
  is shifted right by eight. This preserves a constant colour. Section 3.5 of the manual gives
  a conflicting equation. The 256 denominator agrees with the reconstructed GS behavioural model
  and the published hardware comparison. Precision of the interpolated fog value remains unverified.
  [GS model](https://github.com/aap/libgpu2/blob/master/src/txm.c) · [Fog comparison](https://github.com/PCSX2/pcsx2/pull/13844)
- **R-ATEST** TEST.ATE compares the fragment's alpha (after the texture
  function) with AREF by ATST (NEVER, ALWAYS, LESS, LEQUAL, EQUAL, GEQUAL,
  GREATER, NOTEQUAL). On a failure AFAIL decides what is still written: KEEP
  nothing, FB_ONLY colour and alpha, ZB_ONLY depth. RGB_ONLY preserves destination alpha on CT32
  and acts as FB_ONLY on CT16. The surviving writes are subject to destination-alpha and depth testing.
- **R-DATE** A CT32 or CT16 fragment passes when the stored alpha MSB matches DATM.
  Every CT24 fragment passes the destination-alpha test. A CT24 write preserves the high byte of its word.
- **R-ZTEST** ZTST: NEVER, ALWAYS, GEQUAL (z >= buffer), GREATER (z > buffer).
  TEST.ZTE = 0 passes every fragment and writes no depth, as in the GS model below (UNVERIFIED on a console: the manual
  says a clear ZTE must not be used, and no draw of the game seen has one). The renderer's own clears write their exact
  depth without a test. ZBUF.ZMSK stops the depth write. A 16- or 24-bit depth buffer saturates incoming Z to its
  maximum before comparison and write. A Z24 read ignores the high byte and a Z24 write preserves it.
  A draw with no depth target (`depth` = 0) skips the depth test and depth write.
  [Depth test in the reconstructed GS model](https://github.com/aap/libgpu2/blob/master/src/memif.c)
- **R-BLEND** With ABE the colour is (((A - B) * C) >> 7) + D per channel,
  with A, B and D each Cs, Cd or 0 and C each As, Ad or FIX, in signed
  integer arithmetic with an arithmetic shift, then clamped to 0..255 (COLCLAMP
  1) or masked with 255 (COLCLAMP 0). The alpha written is the fragment's
  (after the texture function), never the blend's. A frame buffer without
  alpha (PSMCT24) reads Ad = 0x80. PABE: only fragments whose
  alpha MSB is set blend; the others are written as they are.
- **R-FBA** FBA ORs 0x80 into the alpha written. **R-FBMASK** FRAME.FBMSK
  keeps the old bits where it has 1 bits, of the 32-bit word (so also the
  alpha).
- **R-FB16** A PSMCT16 (or PSMCT16S) frame buffer keeps the high five bits of
  each colour and the alpha MSB; the value read back is that quantised
  colour in the 8-bit range (c & 0xF8) and alpha 0 or 0x80. The GS packs the
  five-bit values in 16 bits. The renderer stores the expanded values. With DTHE enabled the pixel
  selects a signed DIMX offset by its window coordinates before clamping and quantisation.
  The matrix is the RenderWare driver's, 0x6071243571603524, and DTHE is on for
  a camera on a 16-bit raster: the screen dissolve (`graphics_bindings.md`
  G-RW-DITHER).
- **R-DEPTH-BITS** PSMZ32 keeps 32 bits, PSMZ24 24 and PSMZ16(S) 16; the
  depth word is stored as an integer in the frame's `R32_UINT` texture.

## Presentation

- **R-PRESENT** At PMODE `0x8067`, the game reads 448 rows starting at row 0
  and 447 rows starting at row 1 from the same 640-wide buffer. The display mixer
  uses `(128 × first + 127 × second) / 255` on each channel. Outside the second
  rectangle it uses BGCOLOR for that input, including on the final row.
  [GS §§5.2.2–5.2.3](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md)
  give the rectangles, background and weights. This covers the aligned reads
  with fixed alpha observed in this game. The draw target itself stays unchanged.
  Output is progressive. The window, screenshots and fingerprints use the
  combined image before optional FXAA and aspect correction. With the width
  unchanged, the 448 to 480 row resize uses exact centre distances and rounds
  once at the output. `run --screenshots` also saves the first read before
  mixing, FXAA and resizing in `_native.png`. In play the picture fits the
  largest centred rectangle of the window with its shape, black around it.

## Reinterpretations

- A frame buffer or depth buffer read as a texture: implemented, because
  both are `R32_UINT` textures a draw can sample (the draw state's
  `texture_is_target`); a draw whose texture is its own destination reads a
  copy. Tested.
- **R-TARGET-VIEW** A different layout or pitch requires a new view of the
  same source. The renderer maps each requested pixel to its page, block,
  word and bit position, then reverses the source layout before filtering.
  For example CT32 (0,0) reads Z32 (32,16) with red in the low byte.
  Depth toggles block bits 3 and 4. CT16 and CT16S use different block orders.
  T4 and T8 select nibbles and bytes in their own column order. High-byte
  indices share CT32 addresses. A converted view uses the original GS pixel
  grid. A same-layout view retains the producer's resolution. The address
  calculations for all 34,816 positions in one page each of CT32, CT16, CT16S,
  T8 and T4 also agreed with [independent layout tables](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/GS/GSTables.cpp#L18-L202).
  This maps a selected producer. Overlap between independent allocations with
  different bases remains unverified. No such dependency was found in the samples.
- **R-REINTERPRET-T4 and R-REINTERPRET-T8** (step 5, text). RenderWare's PS2
  driver uploads a 4-bit raster as a PSMCT16 image and an 8-bit raster as a
  PSMCT32 image, each of half the width and half the height (0x004efa00 when
  the raster extension's flags at +0x36 have bit 2 with a PSMT4 TEX0, or bit
  1 with PSMT8; the prebuilt packet chains of file rasters say the same: DPSM
  2 or 0, TRXREG w/2 x h/2), then samples it as PSMT4 or PSMT8. A raster
  whose pixels are raw (locked with rwRASTERLOCKRAW, mode 9, as the font
  code 0x003b3f90 does for every dialogue glyph; or never write-locked)
  therefore holds the GS's own order. `render/gs_layout.h` converts it once,
  at the unlock or the residency upload, to the linear texels the renderer
  samples: a pure function, no GS memory. A plain write lock (mode 1) gives
  linear pixels (the driver converts them after our record) and is uploaded
  as it is. Evidence for T4: the game's glyph table at 0x006a28f0 equals
  this layout for all 1,024 texels of a 32 x 32 glyph (`run --selftest
  render`), and the dialogue text is legible. A digest over every address in a page for
  each of T4, T8, CT16 and CT32 matched the corresponding
  [published block and column tables](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/GS/GSTables.cpp#L18-L203).
  A raw T8 upload in the game remains unverified. The level-zero upload at 0x004efd70 (T4) or 0x004f01d8 (T8) passes
  raster width and height shifted right by one to the transfer builder at 0x004ef540.
  A texel outside that rectangle reads as zero. The conversion bounds each source row.
- A high-byte or high-nibble target view uses the draw's palette. A frame buffer used as the palette
  itself is pending.

## Internal resolution (an enhancement)

- **R-SCALE** (2026-12-10; DESIGN.txt section 12, off by default and behind the Original switch). Every render
  target is an `R32_UINT` texture of s x s pixels for each of the GS's (s from 1 to 8; 1 is the reference and draws
  exactly as before: the bench's fingerprints are unchanged). The draw list, the GS state, target sizes, scissor,
  uploads and readbacks stay in the GS's pixels; only the texture and the rasterization are scaled.
  - Sample points: the GS samples pixel (x, y) at the integer point (R-COVERAGE); scaled pixel (X, Y) samples (X / s,
    Y / s), so the top left pixel of each block is the GS's own sample. Both vertex shaders multiply the window position
    by s (the 2D one after its sixteenth-pixel snap, which stays the GS's) before D3D's half-pixel offset. An edge on a
    whole pixel covers whole blocks; the scissor is the GS's times s. For nearest-filtered
    2D artwork, each block samples its native pixel's STQ so adjoining tiles keep their shared edge.
  - A render target read as a texture is sampled at its own resolution: nearest takes the scaled texel under
    u x s, bilinear subtracts half a GS texel (s / 2 scaled texels), not half a scaled one. Then a 1:1 copy with the
    GS's half-texel offset stays exact and a chain of screen passes does not drift by (s - 1) / 2 pixels a pass.
    Address modes act on the GS's texel (REGION_REPEAT keeps the position inside it). A 128th of a texel is added
    above 1x because x / 3 interpolates a rounding error short of a texel edge. Textures from the disc are unchanged.
  - An upload into a target covers each block with the word; a partial-word upload (PSMCT24, PSMT8H, PSMT4HL/HH)
    merges into every scaled pixel, keeping its own colour or alpha. The dither matrix is the GS pixel's. A point is
    one GS pixel (a block). A line is a quad one GS pixel thick across its minor axis (D3D's line would be one scaled
    pixel); its last pixel follows the quad's edge rule (UNVERIFIED against the GS's line end rule, which 1x keeps).
  - Presentation: 4:3 at the display width times s. Where the output is smaller (a window smaller than
    the image, `_native.png`) the present pass averages up to 4 x 4 bilinear taps a pixel. Screenshots and fingerprints are
    of the scaled image, so `bench --scale` compares only with a baseline at the same scale.
  - Each list checks the current targets and the sizes that creates, clears, uploads, scissors and presents
    can require. Width and height must each fit the
    [Direct3D limit of 16,384 pixels](https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-resources-limits).
    Widescreen multiplies only the width by 4/3. A change of scale or aspect ratio resamples within each GS
    pixel's block, preserving its top-left sample even when adjacent blocks have different widths. The new
    mode takes effect once all replacements are ready. `read_target` returns each block's top-left sample.
    `read_target_scaled` returns the physical pixels.
  - The scaled paths are a pixel shader of their own (`PSMainScaled`, bound only above 1x), so 1x runs the same
    shader as before: with them in `PSMain` the 1x GPU time rose 8 to 19% (an integer divide a pixel and the
    flattened address code). Median GPU ms a present on the reference machine (`bench --quick`, 1x / 3x / 4x): title
    0.77 / 4.59 / 7.76 (full-screen 2D layers), station 1.26 / 2.42 / 3.38, movie 0.25 / 0.77 / 1.26, tartarus
    1.58 / 3.81 / 5.54; play at 3x keeps 59.94 vertical blanks a second with no hitch (`p3fes --smoke-test`).
  - Checks: `run --selftest render` at 2, 3 and 4 (coverage and scissor, uploads, nearest and bilinear copies of a
    target, lines, a mesh whose blocks read back as its 1x pixels, a change of scale, the present pass). Not compared
    with footage: no reference exists above 1x, so the scenarios of this enhancement are the same scenes as 1x read
    back block by block plus the eye.

## Widescreen (an enhancement)

- **R-WIDE** (2026-12-10; DESIGN.txt section 12, off by default and behind the Original switch). The game draws its
  widened 3D (graphics_bindings.md G-WIDE) into the GS's 640 columns: the picture is anamorphic. Every render target
  holds 4 s / 3 columns for each GS column (s the R-SCALE scale), so GS column x is columns ceil(4 s x / 3) up to
  ceil(4 s (x + 1) / 3); the GS coordinates in the draw list, the scissor, uploads and readbacks are unchanged, and the
  picture keeps the native density across. It is presented at 16:9 (640 x 448 at 1x: 854 x 480; `_native.png` 854 x
  448). A list says whether it is widescreen (`DrawList::widescreen`), so the targets change mode with the frames
  recorded in it and are resampled like a change of scale.
  - The renderer places 2D elements when a run or its sidebar reaches a display buffer.
    `anchor_elements` uses the size of the last successful present and `render/wide_layout.h` places the run.
    A copy of a display remains a screen effect across mode changes. A full overwrite, destruction or reuse of
    its handle ends that association. The game draws its HUD, menus and text boxes as runs of 2D draws, each run ended
    by a clear (one comes before each HUD element in the dormitory, the school and Tartarus; none in a battle's command
    phase), 3D, a present or a draw into another target. In a run:
    - A transparent depth mask stays with the artwork it clips. Tartarus draws four such rectangles around the
      minimap, which share the floor tiles' left anchor. The Command screen draws the masks for HP and SP between
      the panel frame and each bar's fill. Starting a new group there separated the bars from their panel as it opened.
    - A screen fill is independent of the elements on top of it. The loading card rotates in the bottom right
      even though both it and the background are untextured. The Tartarus block transition draws a full-screen
      grid of triangles with animated texture coordinates. The grid covers 16:9, with the heading and illustration
      still in the middle. A horizontal rule stretched from a single texture column can extend to the edge
      without stretching its cap or affecting the placement of other artwork.
    - A full-width band groups the contents within its upper and lower edges. HELP stays centred as its text
      appears, while the date panel crossing the top border stays at the right. The remaining visible untextured
      draws are grouped first by plane. Groups wider than a quarter of the display are backdrops, including
      tiled dims and the battle help bar. A backdrop reaching just one edge can stay against that edge.
    - The Result screen reveals the foreground through a depth wipe. The oversized blue triangles write depth
      unconditionally and cover the wide picture. The diagonal ribbon, lettering and rewards test depth with
      writes off. They occupy distinct planes, identified by their rounded GS depth. The ribbon and lettering
      stay on the left, the rewards in the middle and the portrait and status on the right.
    - Within a layer, draws whose boxes touch (6 GS pixels apart at most) join directly or through others into
      one element. This keeps a text box's frame pieces, glyphs and icons together. A battle's command wheel
      ends 15 pixels left of its help text.
    - Full-width strips along both horizontal edges frame a single composition. In the calendar transition
      the days scroll in steps of 87 GS pixels. Keep the row and its moon phases in the middle, with the
      original clipping and side fades. The top and bottom strips extend to the edges.
    - [Command and its submenus](command_widescreen.md) choose placement by task, sprite set and
      drawing routine (G-WIDE). Keep a panel's text, numbers, gauges and cursor with that panel as
      it slides. A confirmation window can cover both groups of buttons without moving either.
      Map each copy of a scrolling heading by its centre while keeping the glyphs at game size.
      In [Item](command_widescreen.md#item-panels), project the split between the two background
      colours once per page. Keep the heading, tabs, list, stats and description at their game
      offsets from that point. The split moves when Use expands the party panel.
      A centred table can still have a full-width line. In Equip and Quest the short cap and
      repeated column use the same texture, meet exactly and share both vertical bounds.
      Keep the cap at the left edge. Map the moving end across the wide picture during entry.
    - Keep the Velvet Room's fan of cards centred throughout its animation. Its corner prompts draw
      separately (G-WIDE). Otherwise the box around a tilted card can touch the top-right prompt and
      pull part of the fan to the right, or the folding fan can snap to the left as its bounds shrink.
      The blurred room behind the menus is a paletted sprite. Its quad ends just short of line 448.
      Use the room's backdrop callback to give it the same uniform zoom as the title background.
      Keep the portrait separate. In fusion, the card request and selected cards stay at the left,
      the validity key and player details at the right, and the table and result column in the middle.
      Their draw callbacks determine placement before they slide or fade, including when a hidden
      selection overlaps both headings.
    - Independent menu controls stay together when other tasks cross them (G-WIDE). The police station draws its lettering on
      moving ribbons behind the controls. Each word follows its own centre across the widened background.
      For controls placed by overlap, allow one character space in a row of values or prompts, or a label
      between matching cells in a column. A hidden sprite cannot connect visible elements if its alpha test prevents
      depth writes at zero alpha. Actual depth masks still belong to the controls they clip.
    - Shop panels use the game's draw callbacks (G-WIDE). During a crossfade the command row, item names,
      prices and logo can all touch, then separate again. Recomputing a shared anchor moved even stationary
      sprites by 107 or 214 columns at 1×. Keep the whole list, its heading, details and quantity selector
      centred. Keep cash and button prompts on the right. The command row stays centred in layouts 0 and 1,
      on the right in 2 and 4 and on the left in 3. Artwork stays on the left in 0–2, on the right in 3 and
      centred with the exchange frame in 4. Its floating decorations stay on the left. Each help banner
      follows its label's resting X, left in the first eighth, right in the right half and centred otherwise.
    - Screen reads and alpha-only masks form a separate layer. The Dark Hour draws a mask with RGB and depth writes
      disabled, then blends a copy of the display through it. The pair uses the whole picture. Previously, whenever
      a moving shadow overlapped a dialogue portrait in the same run, the portrait stretched with it.
    - A texture at least half the display height that meets the top or bottom forms its own layer. On the
      Command screen, the two halves of the Persona stay together in the middle. The protagonist stays against
      the right edge. The transparent parts of both images can overlap the menu controls without moving them.
    - The title and game select draw a separate background at Z = 0 with depth set to ALWAYS and writes off.
      When this layer contains a full-screen image, zoom the whole background uniformly to cover the display.
      This trims its top and bottom. The logo, silhouettes and controls keep their size on the foreground
      layer. Project the title logo from the middle to the right as its first quad slides (G-WIDE).
      The glow and lettering fade independently. Using their visible bounds moved the stationary
      logo when the glow appeared and again when it disappeared. Other sliding elements move through
      the space remaining after their width is subtracted, reaching the screen edges in the outer
      eighths. Other full-width artwork stays centred as a single composition.
    - Foreground triangle groups drawn by separate Im2D routines keep their own anchors (G-WIDE). In target
      selection the party stays on the right even when the enemy name overlaps it. The command wheel stays
      left and the text and icon drawn inside the help band stay with it. Hidden controls do not join visible
      groups. A target ring and its gauge share one projected centre. Map that point through the widened
      camera and preserve the local offsets of the artwork.
    - The party stays on the right and Rush on the left while damage, HP bars and hit effects
      follow their actors (G-WIDE). The encounter and impact lettering stays centred as it scales.
      Date and loading indicators stay on the right through fades. Keep both pieces of each HELP
      rule together and allow the advance arrow to cross the border by the usual six pixels.
    - Shuffle Time draws the backdrop and drifting cards at 0x0023b990. Zoom them together to
      cover the display. Depth testing always passes on these triangles. Using the first
      vertex's depth to identify the background split individual quads. Keep the
      lettering and banner centred. The selectable cards are 3D models (G-WIDE).
    - The Command screen draws its gold sidebar as a pair of unlit, untextured triangles with depth writes off.
      `panel_anchor` recognises a narrow vertical rectangle at a display corner after projection. The mesh keeps
      its original width as it grows into view. The controls drawn over it use the nearer edge, keeping the heading,
      selection and status panels on the left and the button prompts on the right. The background curves fill 16:9.
    - A group clipped at one side follows that edge, even when its translucent parts extend past the middle
      (the glow behind the navigator's battle portrait). Other elements keep the GS's proportions at the native
      density. An element goes left when its middle lies in the left third and it reaches within an eighth of
      that edge. The same rule applies on the right. Remaining elements stay in the middle of the 4:3 area.
      The date and moon phase panel and the party panel sit on the right, location labels on the left and
      dialogue boxes in the middle.
    - A centred untextured element (fades, dimmed screens, boxes) also has its vertices on the display's edges (x <= 0,
      x >= the display width) moved to the picture's: the dialogue screen dims with 8 x 7 untextured tiles of 80 x 64,
      whose edge tiles reach the sides. The scissor of a 2D draw moves with it.
    - Movies fit the display using a single scale factor for both axes (M-DRAW). The game draws a 640 × 368
      picture 40 lines down, centred in 448 lines. Scale that quad by 448 / 368 about the display centre.
      A full-height picture retains the original 4:3 presentation. Preserve any bars encoded in the movie.
  - Other meshes, Rt2d fills and 2D into targets no present showed (render-to-texture) are anamorphic.
  - `run --selftest render` places whole runs taken from the game's frames (a battle's command phase from an F9
    capture, the dormitory, Tartarus, full-width artwork) and checks each element's anchor.
  - Headless checks on 2026-12-14 covered the Command screen and Mitsuru's dialogue at 1× and 2× in the Tartarus
    entrance on 4/20, Akihiko's dialogue, the Command animation at 60 Hz and the minimap on Thebel 2F.
    Seven 4:3 frames covering the menu and dialogue matched the previous build byte for byte.
  - Further 1× and 2× headless checks covered the Tartarus block transition, loading card, both pages of HELP,
    the navigator's weakness and victory messages and the Result screen. Twelve 4:3 frames covering the transition,
    loading, HELP, battle targeting and Result matched the previous build byte for byte.
  - The title, both game selections, skill selection, targeting and the two opening movies were checked headlessly
    at 1× and 2×. At 1× the 640 × 368 opening draws 779 columns of the 854-column picture and the full-height
    opening draws 640. The latter contains both full-frame and letterboxed shots. Twenty-seven sampled
    4:3 frames matched the previous build byte for byte.
  - Checked the 4/23 to 4/24 calendar and the police shop at 1× and 2×. At 1× the central calendar area
    between the strips matched the 4:3 pixels in 13 frames including the scroll and fades. The shop buttons
    and cash display held their positions in 20 samples across two lettering cycles. Checks included returning
    to the menu, changing selection, browsing both item lists, confirming a purchase and comparing equipment.
    All 33 sampled 4:3 frames matched the previous build byte for byte.
  - Checked the Velvet Room on 4/23 at 1× and 2×, including the fan opening, all four choices, the fold
    into Normal Spread, returning and selecting Talk. In 15 settled frames, the shapes of all four icons
    matched the 4:3 samples after centring at both scales. All 36 sampled 4:3 frames matched the previous
    build byte for byte.
  - On 2026-12-30, headless runs through shop entry 0x003e0700 checked panel placement across transitions
    in layouts 0–4. In Aohige Pharmacy, Cross on ticks 4480 and 4590 entered Buy, Circle on 4650 returned,
    Right on 4690 and Cross on 4720 entered Sell, and Circle on 4780 returned. The ITEM heading kept its
    107-column offset from 4:3 at 1× through both transitions. At 2× and 60 Hz, 240 extra frames through
    tick 4800 kept the same panel anchors and `--check-timing` found no differences. All 79 sampled 4:3
    frames matched the previous build byte for byte.
  - Headless checks on 2026-12-30 entered the Velvet Room through 0x003d02f0 at tick 4300.
    Normal Spread, both card selections, the result preview and the return to the fan kept the
    same anchors throughout. All 77 sampled 4:3 frames matched the previous build byte for byte.
    At 2× the backdrop filled both edges after switching aspect ratios during selection. Triangle
    Spread through the third card and a return to Talk at 2× and 60 Hz kept the rows centred.
    `--check-timing` found no differences over 533 additional frames.
  - The [Command replay](command_widescreen.md) on 2026-12-30 loaded the 4/23 save and visited all
    seven choices and six System entries. All 119 sampled 4:3 frames matched the previous build byte
    for byte. At 2× widescreen and 60 Hz, `--check-timing` found no differences over 4,685 extra frames.
    The save had no entries to select in Quest or Fusion Spells.
  - Title replay on 2026-12-30 with `--skip-opening`, Start at tick 500 and Cross at 740, each
    held for three ticks. At 1× the logo used to shift 30 columns right at present 168 and one
    left at 252 while the first quad stayed at x = 188. The new offset was 107 in all 57 sampled
    pictures from 155 through 500. A separate idle run kept it fixed for 1,294 visible frames.
    All 143 sampled 4:3 frames at the original rate matched the previous build byte for byte.
    At 2× with `--fps 60 --fps-from 120 --frame-audit 120 --check-timing --ticks 640`, both
    aspect ratios passed the timing check across 520 extra frames.
  - Other facility screens, other Velvet Room menus, other battle phases and other projected markers remain unchecked. Pieces in separate
    runs or near other elements can still receive different anchors.
  - Both vertex shaders take the horizontal scale and offset. The 2D shader also centres vertically and moves edges. A target read
    as a texture has tnum / tden columns for each GS texel (PSMainScaled addresses CLAMP and REPEAT in whole
    columns at ceil(size * 4 s / 3)). At 4:3 the offset is zero.
  - Cost: a third more pixels. Median GPU ms a present (`bench --quick`; 4:3 / 16:9 / 16:9 at 3x): title 0.77 / 0.92 /
    4.87, station 1.26 / 1.46 / 2.97, movie 0.25 / 0.28 / 0.98, tartarus 1.58 / 2.06 / 4.61. Play at 3x and 16:9 keeps
    59.94 vertical blanks a second with no hitch. 4:3 is unchanged: the same fingerprints and GPU time as before.
  - Checks: `run --selftest render` (a target's width, a composition over full-width art, the edges, a full-width pass,
    elements anchored left, middle and right, a screen effect, the 16:9 present, the way back to 4:3); `run --widescreen
    --screenshots`.

- **R-FILTERS** Anisotropic filtering and anti-aliasing default to off. Enhancements offers one
  anti-aliasing choice (Off, FXAA, MSAA 4x or MSAA 8x). Older settings with both modes enabled
  keep the MSAA level. The render thread takes the settings at the start of each draw list.
  Original bypasses both settings. The camera, vertex positions and game code stay
  unchanged. The mesh paths include the PS2All bridge at `0x004a0e00` and Im3D at `0x004a2790` (G-RW-IM3D).
  - Anisotropic filtering uses the screen derivatives of mesh UVs to find the long and short axes of each
    pixel's footprint in texels. The short axis sets the mip level where the material has mipmaps. Taps
    along the long axis use the existing bilinear filter, wrapping, palettes and TEXA rules. The selected
    limit is 2, 4, 8 or 16 taps. Point sampling, 2D sprites and camera textures keep the original filter.
  - MSAA uses [D3D11 UAV-only multisampling](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm#3.5.6.4).
    The rasterizer supplies 4 or 8 coverage bits. A mesh fragment shades once and tests depth, destination
    alpha, blending and write masks separately at each covered sample. Sprites and clears use the original
    coverage for every sample. Each sample has its own slice of an integer texture array. A texture read,
    readback or present averages RGB and keeps sample zero for depth and the high byte, which can hold
    palette indices or mask bits. These reads leave the samples available for later drawing. Changing the
    sample count keeps the resolved image.
  - FXAA runs on a separate copy of the visible area at the internal resolution before the display
    stretch. The filter compares brightness along edges and limits the span to
    avoid crossing a second edge. It affects in-game text, movies, screenshots and image fingerprints.
    The settings overlay is drawn afterwards.
  - `run --selftest render` checks a striped texture, depth across a partially covered edge and the
    separation of FXAA from the original buffer. For diagnostics, `run --headless` and `bench` still
    accept `--anisotropy 16`, `--msaa 4` and `--fxaa` separately or together. Compare fingerprints
    with the same settings.

## Remaining implementation work

Fixed-function mapping, a hardware fallback on adapters without ROVs and the
individual VU1 program equivalents remain open. The window and swap chain are in `src/ui/`.
[RenderWare and Atlus microprogram status](vu1_programs.md)

## Step 5 (RenderWare 3D)

- **R-MESH** A `DrawMesh` is a triangle list of model-space vertices drawn
  with the pixel pipeline above unchanged. The vertex shader
  (`src/render/shaders/vu1_ps2all.hlsl`, compiled by FXC at build time like
  the rest) gives the window position, integer vertex depth, projected
  S, T and Q and the colour. `src/render/vu1_model.h` is
  its C++ model and `run --selftest render` compares the pixels' coverage,
  colour and depth with it. [Depth at integer boundaries](vu1_programs.md#depth-at-integer-boundaries)
  and [V-PS2ALL-FOG](vu1_programs.md#v-ps2all-fog) describe the coefficients,
  the order of the bone and camera operations, and the exposed bits of Z and F.
  D3D11 clips the homogeneous position (z' as w), including near and far
  clipping. The game can split a triangle five pixels outside the raster.
  D3D11 need not create the same extra vertices. The pixel shader tests GS depth.
- **R-MESH-FLAT** Flat lighting uses the final transformed colour of the last guest vertex.
  The leading vertex of each D3D triangle carries this colour and the matching skin attributes.
  For perspective the vertex shader forms S and T by multiplying UV by Q.
  It masks S, T and Q separately, interpolates in screen space and divides per pixel.
  Parallel cameras use Q = 1. Projected corners inside the camera's depth range
  snap to sixteenths before scaling, with integer Z. Outside that range the
  homogeneous position and depth plane extend to the clip boundary. Exact
  arithmetic at new clip vertices remains unverified.
- **R-MESH-CULL** RenderWare state 20 selects which faces a 3D draw rejects. The setter
  at `0x004d75a0` clears the culling bit for mode 1 and sets it for modes 2 and 3. It
  stores the mode at `gp - 0x4244`. Both the PS2All bridge at `0x004a1140` and the
  Im3D bridge at `0x004a29d4` read this word and reverse the cull direction for mode 3.
  With the draw list's triangle order, front faces wind counterclockwise on the D3D
  render target. A mesh draws both sides in mode 1, front faces in mode 2 and back
  faces in mode 3. MatFX passes inherit the mesh's mode. The 4/7 dormitory shaft draw
  uses mode 2.
