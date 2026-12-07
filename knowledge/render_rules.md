# The renderer's rules (src/render/)

DESIGN.txt section 4 puts the game's drawing on Direct3D 11 without a GS: no
local memory, no register file, no packet. This file records how the
renderer turns the native draw list (`src/system/draw_list.h`) into pixels,
each rule with its source and what is UNVERIFIED. Hand-written; the
generators never touch it. `graphics_bindings.md` has the bindings that
record the list, `vu1_programs.md` the microprograms' place.

## What was read

- **The GS's documentation as recalled**: ps2tek's GS pages (registers,
  pixel pipeline, texture functions, blending, the frame and depth buffer
  formats) and Sony's GS manual's equations. Nothing was re-read in this
  step: a statement from there is marked **recalled** and is UNVERIFIED
  where the game or a reference video has not confirmed it.
- **librw** for RenderWare's raster formats; **no emulator source**.
- Anything else is **own choice**, UNVERIFIED.

There is no PS2 and no reference footage on this machine yet, so every rule
that no known answer settles stays UNVERIFIED until the first reference set
(DESIGN.txt section 6) is compared.

## How the draw list becomes pixels

- **R-ARCH** A frame's draw list (commands, states, vertices and the
  pixels of its uploads) is handed to the renderer at each present and
  drawn on a render thread with the immediate context. Resources (render
  targets, textures, palettes) are handles that persist across lists.
  Headless runs render offscreen on the GPU (WARP when there is none; the
  device must have rasterizer-ordered views, see R-ROV).
- **R-FORMATS** DESIGN.txt asked for 16-bit float render targets with
  fixed-function blending where that gives the GS's result. The renderer
  instead keeps a frame buffer and a depth buffer as `R32_UINT` textures
  holding the GS's own 32-bit words (R in the low byte, A in the high byte;
  Z as the integer the GS keeps) and does the whole pixel pipeline in the
  pixel shader on rasterizer-ordered views. Every operation is then the GS's
  integer arithmetic (a blend factor of 2.0 is just an 8-bit 0xFF), a frame
  buffer read as a texture needs no conversion, and depth read as colour is
  the same word. Fixed-function mapping of the common cases (opaque draws,
  source-alpha blends) is an optimisation for step 6 and has to match this
  path bit for bit (`run --selftest render` is the proof it is checked
  against). Textures are `R32_UINT` (one RGBA8 word per texel) or `R8_UINT`
  (a palette index per texel, 4-bit indexes unpacked); a palette is a 256 x 1
  `R32_UINT` texture, looked up in the pixel shader.
- **R-ROV** Rasterizer-ordered views make overlapping draws blend and test
  in submission order inside one draw. The renderer refuses a device that
  lacks them; the copy-of-the-target fallback of DESIGN.txt section 4 is
  PENDING (no such device was available to design it against).
- **R-VERTEX** The draw list's vertex: x and y in window pixels (XYOFFSET
  already applied by the binding), depth as the GS's Z in a float (exact up
  to 2^24: a 32-bit Z loses its low bits, UNVERIFIED whether any draw needs
  them), s, t and q (the shader divides: a perspective texture stores s and
  t multiplied by q, an affine one q = 1), colour in the GS's 0 to 255 units
  with alpha 0x80 = 1.0, fog 0 to 255. Everything is interpolated in screen
  space (`noperspective`). When the three vertices of a triangle share one
  depth it is passed flat, because interpolating three equal floats is not
  exact (found by the sweep against the model: a depth above 2^23 came out
  one too high). The depth is rounded, never offset by 0.5: adding 0.5 to a
  float above 2^23 rounds half the time up.
- **R-COVERAGE** A pixel is drawn when its centre (x + 0.5, y + 0.5) is
  inside the primitive and, on an edge, by D3D11's top-left rule. A sprite
  from (x0, y0) to (x1, y1) covers the pixels x0 <= x < x1, y0 <= y < y1.
  Source: recalled (the GS samples at pixel centres; ps2tek). UNVERIFIED for
  fractional coordinates and for edges: D3D11 snaps to 1/256, the GS to 1/16.
- **R-SPRITE** A sprite is two vertices, opposite corners; the colour,
  depth and fog of the second vertex hold for the whole sprite and the
  texture coordinates interpolate linearly (affine) across it.
- **R-FLAT** A flat-shaded triangle takes the colour of its last vertex
  (the GS's provoking vertex), so the renderer copies it into the other two.
- **R-POINT-LINE** A point covers the pixel containing it and a line is a
  one-pixel-wide quad around it. UNVERIFIED and not exercised by a draw the
  game makes yet.
- **R-COLOUR-ROUND** An interpolated colour, alpha and fog value is rounded
  to the nearest integer. The GS probably truncates its 9.4 fixed-point
  interpolants: a gradient can be one level off. UNVERIFIED.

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
  HIGHLIGHT2: the same colour and A = At. Colour and alpha are clamped to 255
  (COLCLAMP set) or masked with 255 (clear). Source: recalled (GS manual's
  texture function table). UNVERIFIED: the clamp of the texture function's
  result follows COLCLAMP.
- **R-TEXA** A PSMCT32 texel has its own alpha. A PSMCT24 texel's alpha is
  TEXA.TA0; a PSMCT16 texel's alpha is TA1 when its alpha bit is set and TA0
  when clear; with TEXA.AEM a texel whose colour is black has alpha 0. The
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
  (an index kept in the high bits of a 32-bit buffer) are PENDING: no draw
  needs them yet.
- **R-SAMPLING** Point sampling reads texel floor(s / q * width + 1/512);
  the bias makes a coordinate that lands on a texel boundary belong to the
  texel after it, as it does in the GS's fixed point, and is far below its
  1/16 texel precision. Bilinear reads the four texels around
  (s / q * width - 0.5) and blends them in float with the fractional part as
  the weight, rounding to the nearest integer. The GS's weights have 4 bits:
  UNVERIFIED. Mipmapping (TEX1's L, K, MXL) is PENDING: no TMX or raster the
  census found carries mipmaps and `mip_levels` is 1.
- **R-ADDRESS** CLAMP.WMS and WMT: REPEAT wraps the integer texel coordinate
  by the texture's size (any size, not only powers of two); CLAMP clamps it to
  0 .. size - 1; REGION_CLAMP clamps it to MINU .. MAXU (MINV .. MAXV);
  REGION_REPEAT is (u & MINU) | MAXU.
- **R-FOG** C = (F * C + (0x100 - F) * FOGCOL) >> 8 with F the fog value 0 to
  255 (F = 255 keeps 255/256 of the colour). Source: recalled (ps2tek writes
  0x100 - F). UNVERIFIED: 0xFF - F would make F = 255 exact.
- **R-ATEST** TEST.ATE compares the fragment's alpha (after the texture
  function) with AREF by ATST (NEVER, ALWAYS, LESS, LEQUAL, EQUAL, GEQUAL,
  GREATER, NOTEQUAL). On a failure AFAIL decides what is still written: KEEP
  nothing, FB_ONLY colour and alpha but no depth, ZB_ONLY depth only,
  RGB_ONLY colour without alpha and no depth. Source: recalled (GS manual).
  UNVERIFIED: whether the destination alpha test and the depth test still
  apply to the pixels AFAIL writes (they do here).
- **R-DATE** TEST.DATE passes where the frame buffer's alpha MSB equals DATM;
  a failure draws nothing. A PSMCT24 frame buffer reads alpha 0x80
  (UNVERIFIED), so DATM 1 passes and DATM 0 fails there.
- **R-ZTEST** ZTST: NEVER, ALWAYS, GEQUAL (z >= buffer), GREATER (z > buffer).
  TEST.ZTE = 0 is treated as ALWAYS (UNVERIFIED: the GS manual says a clear
  ZTE must not be used, and the library's own environments never clear it).
  ZBUF.ZMSK stops the depth write. A 24-bit or 16-bit depth buffer keeps the
  low bits of the depth it writes (`z & mask`); the comparison uses the
  fragment's full depth against the stored value. A draw with no depth
  target (`depth` = 0) tests and writes no depth.
- **R-BLEND** With ABE the colour is (((A - B) * C) >> 7) + D per channel,
  with A, B and D each Cs, Cd or 0 and C each As, Ad or FIX, in signed
  integer arithmetic with an arithmetic shift, then clamped to 0..255 (COLCLAMP
  1) or masked with 255 (COLCLAMP 0). The alpha written is the fragment's
  (after the texture function), never the blend's. A frame buffer without
  alpha (PSMCT24) reads Ad = 0x80 (UNVERIFIED). PABE: only fragments whose
  alpha MSB is set blend; the others are written as they are.
- **R-FBA** FBA ORs 0x80 into the alpha written. **R-FBMASK** FRAME.FBMSK
  keeps the old bits where it has 1 bits, of the 32-bit word (so also the
  alpha).
- **R-FB16** A PSMCT16 (or PSMCT16S) frame buffer keeps the high five bits of
  each colour and the alpha MSB; the value read back is that quantised
  colour in the 8-bit range (c & 0xF8) and alpha 0 or 0x80. The GS packs the
  five-bit values in 16 bits; the renderer keeps the 32-bit word. Dithering
  (TEST/DTHE with DIMX) is PENDING: it applies to 16-bit buffers only and
  the game's frame buffers are 32-bit.
- **R-DEPTH-BITS** PSMZ32 keeps 32 bits, PSMZ24 24 and PSMZ16(S) 16; the
  depth word is stored as an integer in the frame's `R32_UINT` texture.

## Presentation

- **R-PRESENT** A present shows the display area (DISPLAY's width over MAGH +
  1 and its height; 640 x 448 for the boot) of the frame buffer circuit 1
  selects (DISPFB's base page, offset and width). The shader stretches it to
  4:3 by keeping the width and making the height 3/4 of it (640 x 480), with
  a bilinear filter (a 1:1 pass is exact). `run --screenshots` also writes
  the area at 1x with no stretch (`_native.png`). The game's second circuit
  (the same buffer shown a line lower at half alpha, an interlace flicker
  filter) is not blended and no field combing is reproduced (DESIGN.txt
  section 4: output is progressive). UNVERIFIED: a reference video will show
  whether the missing vertical blur is visible. Pillarboxing for a wider
  window and the DXGI swap chain are step 5.

## Reinterpretations

- A frame buffer or depth buffer read as a texture: implemented, because
  both are `R32_UINT` textures a draw can sample (the draw state's
  `texture_is_target`); a draw whose texture is its own destination reads a
  copy. Tested.
- A depth buffer read as colour: the word is the depth itself, so a PSMCT32
  read of a PSMZ32 buffer sees Z with R as its low byte. Not exercised by a
  draw the game makes yet.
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
  render`), and the dialogue text is legible. T8 has no raw user yet: its
  column layout (words by row parity, halves swapped by row bit 1 xor column
  parity) is recalled from ps2tek and only checked as a one-to-one mapping:
  UNVERIFIED. Rasters smaller than a GS block are padded as the driver pads.
- Palette and channel tricks (a frame buffer used as a palette, PSMT8H and
  PSMT4H* reads of the alpha and high bytes): PENDING; none has been seen,
  because no draw after the first movie has run yet. Any draw whose texture
  is a target with a PSMT format, or whose palette is one, will need the
  function and draw named in the report.

## Not built, and why

- Fixed-function mapping of draws (R-FORMATS), the copy fallback without
  rasterizer-ordered views (R-ROV), mipmaps, dithering, the high-bit indexed
  formats, the DXGI swap chain and window (step 5) and the C++ checks of the
  VU1 programs (`vu1_programs.md`).

## Step 5 (RenderWare 3D)

- **R-MESH** A `DrawMesh` is a triangle list of model-space vertices drawn
  with the pixel pipeline above unchanged. The vertex shader
  (`src/render/shaders/vu1_ps2all.hlsl`, compiled by FXC at build time like
  the rest) gives the window position, the GS depth (the float the pixel
  shader rounds and compares), `q` and the colour; `src/render/vu1_model.h` is
  its C++ model and `run --selftest render` compares the pixels' coverage,
  colour and depth with it. D3D11 clips the homogeneous position (z' as w), so
  a triangle that crosses the camera plane is clipped in the guard band, as
  the microprogram's clipper would clip it (UNVERIFIED: the program's own clip
  and cull are not read). The depth range of the rasteriser is not used (depth
  clip is off; the pixel shader tests the GS's own depth).
- **R-MESH-FLAT** A mesh's `zconst` hint is off: a triangle's depth is
  interpolated in screen space from its vertices' (`z_scale / z + z_shift`, which
  is affine in window space only for constant z' = no perspective: UNVERIFIED
  whether the GS's interpolation of the same values matches: it interpolates
  the depth linearly in screen space, as here).