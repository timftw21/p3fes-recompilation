# VU1 microprograms and their HLSL equivalents

DESIGN.txt section 4 gives every VU1 program a draw path uses an HLSL
equivalent, chosen per program: generated from the program's per-vertex
arithmetic where its GIF output layout is proven fixed, hand-written
otherwise, each checked against a C++ model of the program (tool only).
Hand-written; the generators never touch it. `vu_code.tsv` lists the 118
uploads (123,879 instructions, 505 XGKICKs), `vu_instructions.tsv` their
instructions, `renderware.tsv` the pipelines.

## State of this step (updated 2026-12-09)

One generic vertex shader (`vu1_ps2all.hlsl`) stands in for PS2All and the
Atlus bridges; no program has HLSL of its own yet. Since 2026-12-09 the game's
own microprograms run in p3fes-tool's reference machine and the shader is
compared with them vertex by vertex ("Checks", below). The rest of this
section is the state of 2026-12-06, kept as it was.

### State on 2026-12-06: none of the 118 is implemented

**Done:** the grouping below (from `vu_code.tsv` alone), and the rule for
what a program's HLSL is fed (the last section).

**Pending, all 118:** per program, the draw path that uses it, its choice
(generated or hand-written), the HLSL, the C++ model and the check. The
reason is evidence, not time: `run --headless` reaches 314 frames before the
first movie stops it (0x004ffdb8, IPU_CTRL, step 5) and those frames draw
nothing but camera clears. No microprogram upload happens in them (the
report's `vu1_programs_uploaded` is empty: `sceDmaSend` of an upload header
is the only place the bindings recognise one) and no pipeline callback is
called. Which program a draw runs, which constants (VU1 data memory) it
reads and what its XGKICK sends can only be established from a draw that
runs it; the first reference set after the movie binding is merged (the
title, the dormitory, the first battle) is where the first programs get
their equivalents. Nothing has been guessed in the meantime: an HLSL
program written without a draw that runs it would be a guess at what it
computes.

## The 118 programs, by shape

Programs sit in three places of the executable. The shapes are the facts
(from `vu_code.tsv`); the pipeline each group serves is a hypothesis
(UNVERIFIED) from addresses and sizes, to be confirmed by the first draw that
uploads one.

| Programs | Addresses | Instructions | XGKICKs | Hypothesis |
|---|---|---|---|---|
| 16 | 0x005a1d80 to 0x005a8b10 | 126 to 419 | 1 each | small single-kick programs; RenderWare's 2D and simple transform paths (the PS2stroke, PS2font and PS2fill pipelines of `renderware.tsv` have their names at 0x006b5658 to 0x006b5910, not here) |
| 12 | 0x005a9770 to 0x005c7750 | 1,134 to 1,531 | 5 or 6 | large programs in pairs and fours that differ by about 100 to 400 instructions: the stock PS2All and PS2AllMat transform and light paths (lit or unlit, clipped or not, skinned or not) |
| 13 | 0x005c9f30 to 0x005cdb10 | 4 to 333 | 0 to 2 | the small helpers around them (a 4-instruction program is a bare end) |
| 68 | 0x006b5e90 to 0x00777980 | 845 to 2,020 | 4 to 12 | the game's own microcode: sets of four consecutive programs share their XGKICK and LOI counts and differ by 100 to 600 instructions (variants of one effect) |
| 4 | 0x0077b260 to 0x0077c4f0 | 193 to 199 | 1 each, 31 LOIs | PS2PTank (the particle tank pipeline's data is at 0x0077b200, 0x60 bytes before the first program) |
| 5 | 0x0077cb40 to 0x0077d910 | 98 to 113 | 1 or 2 | PS2Im3DFastTransform (its data is at 0x0077ddf0, just after the last program) |

The counts sum to 118.

## What a program's HLSL is fed

DESIGN.txt: inputs come from the renderer's own buffers, laid out by the
binding from the draw's meaning, never from the game's VIF streams. For a
RenderWare atomic that means the decoded native geometry (positions, UVs,
colours, normals, skin weights and indexes as immutable buffers, cached by
content hash), the camera's matrices from the begin update
(`rw_camera_begin_update` already records the camera), the atomic's frame
matrix, the material (texture, colour, surface properties), the lights of
the world and the skin's bone matrices. The program's GIF output is the draw
list's `Draw` commands: primitive type, the vertices after transform,
lighting and fog, and the GS state (`SetState`) the program's PRIM, TEX0
and ALPHA registers would set.

## Checks: the reference machine (2026-12-09)

The owner chose (2026-12-09) an interpreter of the game's own microprograms,
in p3fes-tool only, as the model the HLSL is checked against
(`src/diagnostics/vu1_machine.*`): never linked into p3fes, never run while
the game plays, the same standing as Unicorn for the CPU. `run --headless
--vu-census` hands it every VIF1 transfer the driver's queue starts (the
game's packets, which nothing else reads): it walks the DMA chain as the DMAC
does (tags with their upper half as VIF codes), runs VIF1's codes (STCYCL,
OFFSET, BASE, ITOP, STMOD, STMASK, STROW, STCOL, MPG, DIRECT skipped, every
UNPACK form with masks and modes, double buffering through TOPS), runs each
MSCAL'd program on its VU1 state and decodes what XGKICK sends to the GS
(GIF tags in PACKED, REGLIST and IMAGE mode). The upper instructions use the
exact float model of `cpu/vu0.h` (the same code `cpu --model` checks); an
upper result is written after its pair's lower one; MAC, status and clip
flags become visible four cycles after issue, Q seven (RSQRT 13), with stalls
on VF registers not yet written. UNVERIFIED (recalled, not read): V2 unpack
fills z and w with x and y, V3 takes w from the next element, a filling
write's extra quadwords, the EFU (computed in double precision), RNEXT's
generator, the latencies of lower VF writes. `run --vu-check` also compares,
at each present, every vertex the programs kicked with what
`render/vu1_model.h` (the vertex shader's C++ model) gives for the frame's
meshes (`src/diagnostics/vu1_compare.*`): matched by screen position within
1/8 pixel (XYOFFSET from the draw's state), then colour, alpha, fog and q.

First results, The Journey's script to present 24,500 (the dormitory at
night): 24,501 VIF1 transfers, no VIF code left unhandled, no program past
its instruction limit. Eight entry points of three uploads ran:
0x0074b110 at 0, 1282, 1365, 1779, 1837 and 1858, 0x006f8b10 at 1927 and
0x007634a0 at 1948 (instruction indices in micro memory). Of 6,742,625
vertices kicked, 6,490,692 matched one of the shader model's: colour within
1 for 98% (2,048,128 equal, 4,302,893 off by 1), off by 32 or more for
11,824. Fog is compared only where PRIM.FGE is set (the GS ignores F
else): 5,902,980 equal and 431,904 off by 1, none further. Alpha off by 64 or
more for 3,630 and q within 0.1% for 99.5%. Program 1927 is the skinned path
(per-vertex bone matrices at VU addresses 696 to 699 through four `ilw`
indices, then MULA/MADD chains): 3% of its vertices (115,806 of 3,903,993)
differ by 2 or more, some lit colours 4 to 8% darker on the console (VU1 109
90 84, shader 113.4 94.2 87.3); the largest differences pair vertices of
different passes at the same place (a known limit of matching by position).
Unmatched: 13% of program 1837's vertices (174,359), not yet explained
(clipping makes vertices the shader has no copy of). Open: program 1927's
lighting, 1837's unmatched vertices, the 1,282 and 1,365 entries (no match).

### What the comparison found (2026-12-09)

- **The queue sends a frame's packets after its present.** 54% of the kicks
  match the previous frame's list; compared with the nearer of the two frames,
  skinned positions agree within 1/16 pixel for 99.9% (the apparent drift of
  up to a pixel was an animated character compared one frame off).
- **Unmatched vertices are the programs' clipper.** They lie on the near plane
  (q = 1/100 for the camera of 0x00c36880) or just outside the screen's edges
  (window x 645, y -5): the programs clip triangles that cross the near plane
  or the guard band into new vertices; the shader leaves clipping to D3D11,
  which makes no such vertices. Nothing the console draws is missing.
- **Each kick carries the GS's XYOFFSET.** The reference machine also reads
  the register writes of DIRECT (PATH2) and GIF-path (PATH3) packets, so a
  kick is taken back to window pixels by the XYOFFSET the GS held; the draw
  state's offset is only informational in the renderer and was wrong for the
  shadow camera (its 128 x 128 raster). With it, program 1575 (the field
  shadow's parallel camera, q = 1, colour 0 0 0) matches all 3,927,902 of its
  vertices exactly in Tartarus.
- **V-PS2ALL-NORMALS** The programs read the normal from the instance data as
  integers (`itof0`) times I = 1/128 (0.0078125, program 1927 at 0x006f8d60),
  blend it through the skin's weighted bone matrices and light with it as it
  is: no renormalization anywhere. Fitting the quantization to the kicked
  colours over 6.5 million vertices: trunc(n * 127) / 128 leaves 1,896 skinned
  and 148 unskinned vertices off by 2 or more, against 50,961 for trunc(n *
  128), 94,749 for round(n * 127) and 101,249 for the float normal
  normalized (the rule before). So `ps2all_record` stores each geometry
  normal as trunc(n * 127) / 128 (a world sector's is already a byte, / 128),
  and `vu1_ps2all.hlsl` and `vu1_model.h` no longer normalize. Observed (the
  instancer itself was not read).
- **V-PS2ALL-COLOUR-TRUNC** The programs convert the vertex colour with FTOI0,
  which truncates: truncating the shader's colour makes 93% of the kicked
  colours exact instead of 35%; the rest are one step apart where float
  rounding meets an integer. `vu1_ps2all.hlsl` and the model truncate.
- **V-PS2ALL-LIGHT-SCALE** The programs light in object space: the light
  directions come in through M^T / s^2 (VU1 quadwords 976 to 978, rows 1 / s
  long) and are scaled back by s (quadword 979.w), so a scaled atomic is lit
  as if it were not scaled. s is the length of the LTM's up row (a character
  whose right row is 0.9499 long and up row 0.90218 shows 0.9022; a statue
  scaled 0.692 shows 0.692). The shader's normal matrix is the LTM over s.
  Found at the school entrance on 4/7 (presents 32,000 to 35,000, where the
  dormitory has no scaled atomics): colour off by 4 or more in the sampled
  check of presents 24,000 to 36,000 fell from 14,482 to 3,961 vertices, off
  by 8 or more from 1,914 to 210. Observed (VU1 memory read by the reference
  machine, `run --vu-dump-constants`).
- What is left is matching noise: vertices of a small, distant character or of
  the shadow camera's 128 x 128 raster (q = 1 for every vertex of a parallel
  camera) lie within a pixel and the q tolerance of others, so some pairs are
  the wrong vertices; their differences go both ways.
- The check runs in samples: `--vu-check-from N` and `--vu-check-every N` compare
  12 presents in every N and run the programs only around those windows
  (sampling presents 24,000 to 36,000 every 500 takes 150 s instead of 40
  minutes); `worst_presents` names where differences gather.
- Result with both: colour exact for 6,162,845 of 6,490,692 matched vertices
  (95%), off by 1 for 325,689, off by 2 or more for 7,546 (0.12%), against
  2,047,249 / 4,303,053 / 140,000 before. Fog and q as before. The remaining
  large differences (about 4,400 vertices by 16 or more) are vertices at the
  same place and depth in two meshes (seams) and are still being looked at.
  The bench's image fingerprints change with these rules (intended).


## Step 5: what the 2D scenes used (2026-12-07)

None of the 118 microprograms ran in the scenes reached through the title
menu: `vu1_programs_uploaded` stays empty, and no PS2All, PS2AllMat, skin or
material-effects callback was called. The scenes drawn so far (the opening and
title movies, the campaign select, the title menu, the Load Data screen, the
Press Any Button screen) use RenderWare's Im2D functions (bound, G-IM2D), the
Atlus image upload and the driver's raster upload, and no VU1 code.
`--stop-on-opaque` runs from the title to NEW GAME report no unaccounted packet
builder. With the analysis fixes (the engine's state tables and the script-command
table) NEW GAME runs on, and the first stop is the packet helper 0x004ec2b0 (a
TEX0, TEX1, CLAMP and palette packet from a texture description), called by
0x0047a710 at 0x0047a7c0 (1,591 presents in). 0x0047a710 and 0x0049f5d0 (callers
of 0x004ec2b0) are the render callbacks of RenderWare pipelines: the only
references are the data words 0x0077b214 and 0x0077de84, in the pipeline tables.
Without `--stop-on-opaque` a run of 6,000 presents from the title through NEW
GAME draws 4,403 packets each from 0x004a0e00 and 0x004ec2b0 and uploads no
microprogram header (`vu1_programs_uploaded` stays empty: the uploads of the
programs happen where the bindings do not see them yet, or in later scenes). The
scenes of that run show only 2D (a dialogue window over black). Which pipelines
the first 3D scene uses, and how often, is for the 3D work to record from
`packet_builders` and `--trace-calls`.

## Step 5 (RenderWare 3D): what was found and what is done

Hand-written like the rest. Sources: the game's code and data (`p3fes-tool
inspect`), runs that draw (`P3FES_PIPE_DUMP`, `P3FES_PIPE_DEEP`, in
`src/system/rw_pipelines.cpp`), RenderWare 3.7's public structures (librw as
the format reference: RpAtomic, RpGeometry, RpMeshHeader, RpMesh, RpMaterial,
RwCamera). No emulator source was read, and **no microprogram's code has been
read yet**.

### How the game's 3D reaches a VU1 program

- A pipeline is a set of nodes. The PS2All node's definition is at 0x0077de80
  (`nodeBody` 0x0049f5d0), PS2AllMat's at 0x0077e1e0 (0x004a35b0),
  PS2Im3DFastTransform's at 0x0077de10 (0x0049c7a0) and PS2PTank's at
  0x0077b210 (0x0047a710) (`renderware.tsv`).
- The node body takes the atomic (`RxPipelineNodeParam.dataParam`), calls the
  object setup callback (private data +0x10, 0x004a09d0 by default), then for
  each mesh of the geometry's mesh header the callback set's entries 0 (0x004a0c20:
  is the instance still valid) and 3 (0x004a0e00: the bridge), with the pipe
  data (`RxPS2AllPipeData`) at sp+0x110: +4 the callbacks, +8 the atomic, +0xc the
  mesh header, +0x10 the instance data, +0x2c the RpMesh, +0x3c the material's
  surface properties, +0x44 the material colour. Entries 1 and 2 (0x004a0ce0,
  0x004a0dc0: allocate and build the instance) run when the instance is invalid;
  the Atlus pipelines replace entry 2 with their own functions (the twenty at
  0x0046c5b0 to 0x00472970, listed at 0x006b4ee4).
- Every pipeline of the game that draws in the first 28,000 presents (all of
  them are Atlus's own user-interface objects; PS2AllMat, Im3D and the particle tank
  are never called) ends in the same bridge, 0x004a0e00.
- The bridge builds the VU1 upload packet (texture state 0x004f0f30 and
  0x004f1020, the material colour, surface properties and clip data with
  0x0049ca50, 0x0049cab0 and 0x0049cbd0, the DMA chain of the geometry's
  instance 0x004d51c0) and selects the microprogram by an index
  (0x0049cab0 is called with 0x68 in the first call: UNVERIFIED which of the 118
  uploads that is; row 104 of `vu_code.tsv`, 0x0076c4e0, is only a guess from the
  number).

### V-PS2ALL-TRANSFORM (the PS2All path, done as a generic vertex shader)

Instead of one HLSL program per microprogram, the first draws the game
makes (a ground quad per UI object, drawn into an off-screen camera) are
bound at the bridge. `rw_probe_4a0e00` (observed: the translated bridge still
runs and builds its packet, which nothing reads) records each mesh as a
`DrawMesh` command: the geometry's model-space vertices **as data** (morph
target 0's positions, the first texture coordinate set, the prelit colours,
decoded from the standard RpGeometry the game created; nothing of the instance's
VIF packets is read), the mesh header's strip or list indices, the atomic's frame
LTM times the camera's view matrix, the camera's projection constants and the
material colour. `src/render/shaders/vu1_ps2all.hlsl` is the vertex shader
(`VSMesh`) and `src/render/vu1_model.h` its C++ model:

- `p' = (position, 1) * model_view`, with `model_view = LTM * view` (RenderWare's
  row-vector matrices);
- RenderWare's view matrix (`RwCamera` +0x20) already holds the projection: it
  maps the view window, with its size and offset, to `p'.x / p'.z` and
  `p'.y / p'.z` from 0 to 1, top left to bottom right. So
  `x = p'.x / p'.z * raster_w`, `y = p'.y / p'.z * raster_h`; recipViewWindow
  and viewOffset are not applied again. The camera 0x00c36880 shows it: its
  frame's LTM is orthonormal, and the view matrix's columns are
  `-0.5 * recipViewWindow.x * right + 0.5 * at`,
  `-0.5 * recipViewWindow.y * up + 0.5 * at` and `at`. The first rule applied
  the view window a second time, which magnified the picture about 2.4 x 3.2
  times around the view's top left corner. That left the left part of many
  views empty and pushed 116 of one frame's 209 meshes, which RenderWare's
  culling had kept, off the right edge. With the rule, 6 of 77 meshes fall
  outside, small ones at the edges, as a bounding-sphere cull allows. The
  framing matches the reference frames of 4/7 (`references.json`);
- a parallel camera (`projectionType` +0x14 = 2: the 128 x 128 shadow camera of
  the fields) has no divide: `x = p'.x * raster_w`, `y = p'.y * raster_h`,
  `z_gs = z_scale * p'.z + z_shift`, `q = 1`;
- depth `z_gs = z_scale / p'.z + z_shift`, clamped to 0..65535 (for the camera
  0x00c36880: near 100 gives 62,500 and far 13,000 gives 0, which is the
  device's `zBufferNear 65535, zBufferFar 0`);
- `q = 1 / p'.z`, `s, t` multiplied by `q`; the colour is the vertex colour
  (prelit RwRGBA times 0x80 / 255, or 0x80 when unlit) times the material colour
  when the geometry has `rpGEOMETRYMODULATEMATERIALCOLOR`; fog 255 (none).

Evidence: the structures' offsets are the game's own (the dumps of the camera
at 0x00c36880: view matrix +0x20, frame buffer raster +0x60, recipViewWindow +0x70,
near +0x80, far +0x84, zScale +0x8c = 6.3 million, zShift +0x90 = -501) and the
run (2,633 meshes, 5,266 triangles by the 4,400th present, no native geometry).
`run --selftest render` checks the shader's pixels, depth and coverage against
the model; `run --selftest graphics` checks the binding on prepared guest
memory (a tristrip with a degenerate triangle, the transform, the colours, a
native geometry skipped).

### V-PS2ALL-LIGHTING (RenderWare's lights, in the same vertex shader)

RenderWare's lighting set-up 0x004a06c0 (called by the object set-up for a
geometry flagged `rpGEOMETRYLIGHT` 0x20) hands the microprogram the lights of
the current world: the world is the word at 0x00960074, its global lights the
list at +0x3c (a light's link at +0x34), walked by 0x00499c20 with the
callback 0x004a0430, which takes a light only when its flags (byte +2) have
`rpLIGHTLIGHTATOMICS`; then the point and spot lights of the world sectors the
atomic is in (atomic +0x64, a sector's lights at +0x40), each within range of
the atomic's bounding sphere. 0x0049ff10 writes each light for the program: its
colour (+0x18), its type (`subType`, byte +1: 1 directional, 2 ambient, 0x80
point, 0x81 and 0x82 spot) and its frame's direction or position.
`ps2all_record` reads the same lights at the moment of the draw (the game
changes the set between its passes: the shadow pass has its own) and the shader
computes, per vertex:

- In normalized units, `light = prelit + ambient * surface.ambient + sum over
  directional lights of colour * surface.diffuse * max(0, -N . at)`. Each RGB
  channel sent to the GS is `min(light, 1) * material colour * unit`. Alpha
  passes through unlit. Here `unit` is the GS colour of
  1.0: 128 when the draw is textured, 255 when it is not. The bridge 0x004a0e00
  shows the unit: it scales the material colour by 128 / 255 / 255 (0x3b011b50)
  when PRIM's TME is set in the draw's primitive word (gp - 0x4f30, bit 0x10)
  and by 1 / 255 (0x3b808081) when it is not, and the alpha always by
  128 / 255 / 255. Before this rule every untextured mesh (the school's plain
  walls, geometry flags 0x7b) was drawn at half brightness. In the school
  entrance, the floor uses program 0x0075a900. It loads 255 at 0x0075ad20,
  caps the accumulated vertex channels with `MINIi` at 0x0075ad50 and
  multiplies by the material vector from VU address 1019 at 0x0075ad70.
  The stock programs at 0x006b5e90 and 0x006b8d40 and the UV-transform
  program at 0x0074eb80 use the same sequence. `N` is
  the vertex's normal (morph target 0, +0x18) through the atomic's LTM,
  renormalised; `at` the light frame's LTM `at` axis; the surface properties are
  the material's +0xc (ambient) and +0x14 (diffuse). A lit geometry without
  prelit colours starts from 0, not white.
- The school's main pass has an ambient light (0.7, 0.8, 1.0) and one
  directional light (0.9, 1.0, 1.0) along (0, -0.707, -0.707), and its
  materials ambient 0.65 and diffuse 0.5. No sector lights were met in the 4/7
  scenes (`ps2all_local_lights_not_applied` stays 0); they are counted, not
  applied.

Measurements before correcting the lighting clamp: the capture was about 1.27 times
brighter than the console's output (the 2D date banner and dialogue box, drawn
from the game's own palettes, measure 1.24 to 1.35 times ours). Allowing for
that, the first-floor hallway (15:22) is about 20% darker here on its floor and
10% on its wall. A rule that doubles every colour (prelit bytes as GS colours)
was tried and gave walls 40% too bright, and it contradicts the bridge's 128 /
255 / 255. The hallway brightness after the correction, the specular coefficient
(unused here) and the point and spot lights remain unverified.

**Unverified at the initial implementation**: (1) the projection is confirmed by the framing of real-hardware
frames (`references.json`), not pixel for pixel, and the parallel camera's depth
formula only by its range (near 65,528, far 7); (2) that the
microprogram does the same (no VU code was read: the clip test and the guard
band, back-face culling if any, lighting, fog and the skin and effects
variants are all unmodelled; the vertex colour of an unlit mesh is white, not
the lights'); (3) the depth formula's constants against the program's;
(4) source-alpha-over blending is used for every mesh (the program's ALPHA
register was not read); (5) the texture of a mesh is the raster of its
material's texture, with MODULATE.

### Programs: done and pending

- Done, as the generic path above: PS2All and the Atlus pipelines on it, for
  meshes whose RpGeometry has vertex arrays (none of the 118 programs has been
  identified individually; `vu --model` and `vu --check` are PENDING).
- Pending, all 118 individually: reading each program's code, the native
  (instanced-only) geometry path (the PS2xyz, PS2uv, PS2rgba and PS2normal
  clusters in their VIF unpack formats: no native geometry was drawn yet),
  skinning (RpSkin's matrices), material effects, the particle tank, Im3D,
  lights and fog, clipping and culling.

### The Atlus bridges (found late in step 5; the picture of the lobby is the only check)

- **Skin bridges.** The five 15-instruction stubs 0x00472130, 0x00472170, 0x004721b0,
  0x004721f0 and 0x00472230 (callbacks of the skinned pipelines) call 0x0046b8e0
  when the engine's skin state (the word at gp - 0x21c8) is set, then the stock
  bridge 0x004a0e00 with the same pipe data. 0x0046b8e0 (113 instructions) opens a
  packet and copies 64-byte matrices (a bone palette: `lq` and `sq` of four
  quadwords each, chosen through two index tables of the skin state) into it for the
  VU1 program. The packet is not read: **the bone matrices are not applied**, so a
  skinned character is drawn in its bind pose through the stock bridge
  (UNVERIFIED that this is what the skin pipelines' atomics are; the protagonist
  and the students in the lobby are drawn this way and look upright).
- **Custom bridges.** 0x00472970 (627 instructions), 0x00472270 (448), 0x0046e170
  (578), 0x0046c5b0, 0x0046cd90 and 0x0046d6f0 are listed in the table at
  0x006b4ee4 and each builds its own VU1 packet. They are bound like the stock
  bridge (`rw_bridge_*`, observed): an EXPERIMENT whose only evidence is that
  they add curtain, window and wall meshes to the lobby (the picture at
  4/7 Early Morning is lighter and more complete). That their meshes are standard
  geometry, that a0 is the pipe data, and that their microprograms shade like the
  generic path (they may add, blend or light differently: their draws are drawn
  here as source alpha over with white or prelit colours) is UNVERIFIED. The
  reference frame of the school lobby (`references.json`, 14:40) shows the
  trophies, pedestals, windows and walls they draw, so they stay bound. The
  black area at the left of some lobby views was the projection (above), not a
  missing draw path. 0x0046ea80, the bridge of the callback sets at 0x006b5570
  and 0x006b5600, only dispatches to the table at 0x006b4ee4 by a material
  plugin's index, so its meshes reach these bindings.
- **Pipelines the bridge binding does not draw.** The pipeline whose callback set
  is {0x004a26d0, 0x004a2780, 0x004a2790, 0x004a2ba0} (the table at 0x006b50f4: two
  packet builders that run per mesh, 14,902 times in the lobby run) gets pipe data
  whose object is the engine's own (0x00960548) and whose mesh header is a fixed one in
  the image (0x0077dec0, 12 indices): not an atomic. Its bridge 0x004a2790 is now
  observed (`rw_bridge_4a2790`: `P3FES_PIPE_DUMP` prints its pipe data) and draws
  nothing yet; it runs twice a frame in the school, so it is small (a quad of the
  2D-like effects, PENDING). The callback sets of the 2D stroke, font and fill
  nodes (0x006b5710, 0x006b5860, 0x006b59b0) share its allocator 0x004a26d0.
- **A region nothing submits.** In the school's first-floor hallway
  (`data/local/input/lobby_walk_in21.txt`, present 45,600) the right third of
  the view stays the clear colour: no mesh is submitted there, the renderer
  culls nothing, and the reference (15:22) shows a wall. The game may hide map
  parts by zone: PENDING. Checked again on 2026-12-09 (after the frame-rate
  fix and the recompiler audit), with the same script: at present 45,600 the
  right side beyond the blue door, and at 43,500 the left side above the nurse's
  office, show the clear colour over a low ledge, so the wall on the camera's
  side ends at about waist height. In the real-hardware video at 15:34 (900 to
  940 s sampled) the camera stays near the hallway's centre line and both side
  walls are full height, with the camera never beside a wall. **Settled
  2026-12-09 by the owner, who plays the game: the map's geometry cuts a wall
  down when the camera is near it, so the clear colour beyond the ledge is what
  the console shows. Not a defect.** `run --headless` reports the unbound
  builders (`packet_builders` with `accounted` false) as the queue of what to bind next.

## Step 5 fixes: two coordinate sets, fog and skinning (2026-12-07)

Same sources (the game's code read with `p3fes-tool inspect`, runs that draw);
still no microprogram has been read, so the per-vertex arithmetic below is
RenderWare's as its EE code prepares it.

- **V-PS2ALL-UV** A geometry flagged `rpGEOMETRYTEXTURED2` (0x80: two texture
  coordinate sets) and not `rpGEOMETRYTEXTURED` (4) is textured too: its first set
  (RpGeometry +0x34) is the material texture's. The dormitory room at 4/7 Early
  Morning (walls and floor, flags 0xfb) and the school lobby's tiled floor and
  carpets are such geometry; they were drawn untextured, which the player saw as
  a grey room (the F9 capture `data/local/debug/frame_20261207_113947`). The
  second set (+0x38) belongs to MatFX's dual pass (V-PS2ALL-MATFX below): the
  pipelines of these meshes instance it (the descriptor 0x006b5270 lists the
  clusters xyz, uv2, rgba and normal; RenderWare's `PS2uv2.csl` definition at
  0x0077e2b0 unpacks both pairs as one V4-32), but the stock bridge's program
  loads that quadword as `.xy` only (`lq.xy vf7, 1(vi1)` in the first of the 28
  programs at 0x006b5170, 0x006c2940), so a mesh without a MatFX effect never
  reads the second pair. **observed** (the run's untextured-mesh diagnostic
  `P3FES_TEX_DEBUG`, the picture against the user's reference, the program's
  disassembly).
- **V-PS2ALL-FOG** With FOGENABLE set (PRIM's FGE), a PS2All vertex gets a fog
  value from the constants the driver's camera update 0x004eec20 writes for the
  program: the end is `RwCamera::farPlane` (+0x84) when the word at gp - 0x41dc is
  set, else the driver's own fog distance (the float at gp - 0x41e0, written by
  0x004d7ff8), and the scale is `-255 / (end - RwCamera::fogPlane (+0x88))`
  (0x004eee04 to 0x004eee3c; 0xc37f0000 is -255.0). The shader computes
  `F = clamp((z - end) * scale, 0, 255)` from the camera-space z and the pixel
  shader applies the GS's fog with FOGCOL (`render_rules.md` R-FOG). The draw
  list carries it in `MeshTransform::colour_unit` y (fogged), z (end), w (scale);
  `vu1_model.h` `ps2all_fog` is the model and `run --selftest render` checks four
  cases. In the Journey run to the lobby 473,463 of 529,570 meshes are fogged.
  UNVERIFIED: the clamp to 0 to 255 (the program's own arithmetic) and the use of
  camera z rather than another distance.
- **V-PS2ALL-SKIN** Skinned characters (the five skin stubs 0x00472130 to
  0x00472230 and the pipelines whose instance callbacks are 0x004718a0 and
  0x0046eb90) are deformed by the vertex shader `VSMeshSkin`
  (`src/render/shaders/vu1_ps2all.hlsl`):
  - RpSkin is the skin plugin's geometry extension (offset: the word at
    0x0095de18): +0 bone count, +0xc skin-to-bone matrices (0x0048a3e0), +0x14
    four bone numbers a vertex (a byte each, the first in the low byte), +0x18
    four float weights a vertex, +0x1c the split data the palette upload
    0x0046b8e0 uses (bone limit, remap, mesh run lengths).
  - RenderWare's skin set-up 0x0046b510 (translated, observed by
    `skin_matrices_observe`) fills the matrix cache (`*0x0095de1c`, 64 bytes a
    bone) for the atomic before its meshes are bridged: skin-to-bone times the
    bone's matrix from the atomic's RpHAnimHierarchy (atomic extension offset at
    0x0095de14), times the inverse of the atomic's LTM unless the hierarchy keeps
    local-space matrices (flag 0x4000); through the bone frames' LTMs when it has
    none (flag 2); identities without a hierarchy. So the cache takes a bind-pose
    vertex to the atomic's own space and the transform of V-PS2ALL-TRANSFORM is
    unchanged.
  - `ps2all_record` keeps each triangle vertex's four bone numbers and weights
    with the cached mesh (`graphics::SkinVertex`, read once from RpSkin), copies
    the cache's matrices into the draw list's bone pool once per set-up (12 floats
    a bone; every mesh of the atomic and its MatFX passes share them) and records
    the DrawMesh with both. The renderer puts the vertices' bones in a second
    vertex stream (only skinned ranges are filled; nothing else reads it) and the
    matrices, transposed to three rows a bone, in constant buffer b2 (up to 256
    bones; uploaded when they change). The shader weights the position and the
    normal through the four bones; a weight of 0 or a bone past the count adds
    nothing and a vertex with no weight keeps its bind pose (UNVERIFIED), as the
    C++ model `vu1_model.h` `ps2all_skin` does. `run --selftest render` checks the
    model and that the GPU's skinned triangle covers exactly the model's pixels.
    In the Journey run to the lobby 672,490 meshes are skinned from 154,919 bone
    sets. The 4/7 room shows the poses of the reference (Yukari's arms down, the
    protagonist's hands in his pockets). This is DESIGN.txt section 4's "skinning
    runs in the vertex shader from RpSkin's matrices"; the CPU version of the
    first fix is gone.
- **V-PS2ALL-BLEND** A PS2All mesh's blend and alpha test are what its bridge
  writes in the driver's register images (`graphics_bindings.md` G-RW-BLEND) before
  the program kicks the mesh:
  - ABE (PRIM bit 6) when the material colour's alpha (pipe data +0x47) is not
    255 (the bridge stores that in the vertex alpha flag at gp - 0x423c) or the
    base texture has alpha;
  - the texture has alpha when its raster's `cFormat & 0xf` is 1 (1555) or 5
    (8888) for the stock bridge 0x004a0e00 and the UV-transform bridge 0x00472270
    (0x004a0e44), and when it is anything but 6 (888) for the dual and
    environment bridges (0x0046cd90, 0x0046d6f0, 0x0046e170, 0x00472970: `li v0, 6`
    then `beq`);
  - ATE follows the texture's alpha in the first two and is always on in the
    others (0x004a134c, 0x00472b3c);
  - ALPHA_1 is the render state's: no bridge writes it for the first pass;
  - the texture's own address modes and filter (RwTexture +0x50) give CLAMP and
    TEX1, not the render states (0x004a0eb4, 0x0049ca50).
  Before, every mesh was drawn source alpha over with the render states' wrap and
  filter. In the Journey run 1,598,476 meshes blend (almost every texture of the
  game is 8888 or a palette of 8888) and 2,316 do not. **observed** from the
  bridges' code.
- **V-PS2ALL-MATFX** The six "Atlus bridges" of the table at 0x006b4ee4 are
  RenderWare MatFX's PS2 bridges, one per effect type, which the dispatcher
  0x0046ea80 picks by the material's MatFX data (the material extension at the
  offset in the word at gp - 0x45b8; two effect slots of 0x40 bytes, each with its
  effect type at +0x20; the material's effect at +0x80): 0 none (the stock
  bridge), 1 bump map (0x0046c5b0), 2 environment map (0x0046cd90), 3 bump and
  environment map (0x0046d6f0), 4 dual (0x0046e170), 5 UV transform (0x00472270),
  6 dual with UV transform (0x00472970). RenderWare's own effect numbers. Each
  slot caches the GS registers of its pass: +0x28 ALPHA, +0x30 FOGCOL (0x01000000:
  use the render state's), +0x38 TEST. What is drawn:
  - **UV transform** (5, 6): the base coordinates go through the 2D affine part of
    the RwMatrix at slot +0 (u' = u right.x + v up.x + pos.x, v' = u right.y +
    v up.y + pos.y; a null matrix is the identity, 0x00472ffc): the bridge puts
    the right, up and pos rows' x and y of both matrices in the program's
    constants (0x004731e4 to 0x00473210). UNVERIFIED: the row-vector order (the
    game's matrices seen so far are identities).
  - **Dual** (4, 6): after the first pass the program draws the triangles again in
    the GS's second context (the packet at 0x00473090: PRIM 0x258, that is CTXT,
    ABE, TME and IIP, FGE from the pipe data; TEX0_2, TEX1_2 and CLAMP_2 of the
    second texture; ALPHA_2 the slot's +0x28; TEST_2 the slot's +0x38 with TEST_1's
    depth test; FOGCOL the slot's +0x30; ZBUF_2 the depth buffer) with the second
    texture (effect 4: slot 0 +0; effect 6: slot 1 +0x40) and the second coordinate
    set (through the matrix at +4 for effect 6). The binding records a second
    DrawMesh with that state and the second set's coordinates; the vertex colours
    are the first pass's (UNVERIFIED: what the program gives the second pass). In
    the dormitory the second textures are the room's light maps (`f007_002_k1` to
    `k3`, source alpha over) and shadow maps (`f007_001_shadow01`); in the school
    they draw the lobby's floor emblem and the light on the entrance's floor and
    lockers, which the reference frames at 13:03 and 15:05 show. 82,649 dual
    passes in the Journey run.
  - **Environment map** (2): V-PS2ALL-ENVMAP below.
  - **Bump maps** (1, 3) are not drawn, and nothing on the disc uses them: the
    census reads every MatFX material chunk (0x120) in every file it reads whole
    (`renderware_material_effects.tsv`) and finds effects 2 (321 materials, in 92
    files), 4 (60, 21), 5 (357, 195) and 6 (463, 140), no 1 or 3. The bridges
    0x0046c5b0 and 0x0046d6f0 are RenderWare's own MatFX code, linked in whole.
    A material packed in a compressed file would not be counted (UNVERIFIED that
    the game has none).
- **V-PS2ALL-ENVMAP** MatFX's environment map pass. The bridge 0x0046cd90 reads
  slot 0 of the MatFX data: +0 the environment frame (null: the current camera's,
  the word at 0x00960070 then its frame at +4), +4 the texture, +8 the coefficient,
  +0x28 ALPHA, +0x30 FOGCOL, +0x38 TEST. 0x0046b060 makes the environment matrix:
  the atomic's LTM times the inverse of the frame's LTM (only the inverse when the
  atomic's object type byte is 0xff), orthonormalised by 0x004c2fb0 unless the
  product is flagged orthonormal; it is cached by atomic, frame and the frame
  counter at 0x00960078. The bridge puts the matrix's right, up and at rows in the
  program's constants with the coefficient in the third row's w (VU addresses
  0x3c3 to 0x3c5, packet 0x0046d5a0 to 0x0046d5c0) and {1, 1, 0.5, 0.5} from
  0x006b5150 at 0x3c6, and the second pass's registers like the dual pass's
  (context 2, PRIM 0x258). The program group for effect 2 (four programs from
  0x006d16d0, index = effect x 4 + variant in the code array at 0x006b5170; read
  at 0x006d4140 to 0x006d4230) computes per vertex: n' = n.x right + n.y up + n.z at
  (the model-space normal), s = (n'.x - 1) x -0.5 and t = (n'.y - 1) x -0.5, each
  times q; the colour is the first pass's colour from the input buffer times the
  coefficient (rgb only), clamped to 255. The binding computes the matrix on the CPU
  (`env_matrix`, Gram-Schmidt for the orthonormalisation: UNVERIFIED against
  RenderWare's own order, which only matters for a scaled frame) and records a
  second DrawMesh whose `MeshTransform::env` holds the rows, the flag and the
  coefficient; `VSMesh` replaces the texture coordinates and scales the colour
  (`vu1_model.h` `ps2all_env_st` and `ps2all_colour` are the model, `run
  --selftest render` checks four cases). UNVERIFIED: that the colour in the input
  buffer is the lit colour before the clamp (the program's lighting stage writes
  it back as floats), and the normals' scale (the program reads them from the
  instance; RpGeometry's float normals are used). The game's env materials met so
  far: the dormitory's `f007_003_env01` (coefficient 0.5) and `f007_001_obj01`
  (0.3), ALPHA 0x68 (additive, FIX 0x80), FOGCOL 0 (the fog fades the sheen out).
  In the Journey run to the school they are never on screen (the room's mesh lies
  below the view, y 429 to 1,810 of 448; the hallway's to the right); in The
  Answer the dormitory window's glass shows them from present 5,156 to 13,263 (a
  sheen of up to 10 levels on the near-white panes at present 6,000).
  `P3FES_NO_ENVMAP=1` leaves the pass out for comparison; with `P3FES_EXT_DEBUG`
  each present with an env pass is listed with the mesh's projected extent.

## Step 5 fixes: the field shadow (2026-12-07)

- **V-IM3D** RenderWare's immediate mode 3D reaches VU1 through the pipeline
  whose bridge is 0x004a2790 (`graphics_bindings.md` G-RW-IM3D): the stash's
  vertices, one draw per RwIm3DRender call. Its program is not read; the
  binding draws the triangles with the generic mesh shader, unlit: the vertex
  colour times the fixed material's colour (0xfeffffff) in the GS's units, the
  stash's LTM (or world space) times the camera, fog as V-PS2ALL-FOG
  (UNVERIFIED for Im3D: the field shadow is not fogged), texture coordinates as
  given (a projected texture's coordinates are computed by the game on the EE).
- **The protagonist's shadow** on the field: each frame the game renders the
  protagonist with the shadow camera (parallel, 128 x 128, its own lights) into a
  camera texture raster cleared to 0, so the figure's pixels have alpha 0x80 and
  the rest 0; three Im2D quads then shape it (0x0019c4b0: rows 0 to 48 cleared,
  48 to 76 a gradient from alpha 0 to 0x80, 76 to 128 alpha 0x80, all black and
  the last two only on the figure, G-RW-DATE); then one Im3D draw lays the floor
  polygons under the protagonist with coordinates projected from the shadow
  camera and that raster as the texture, alpha blended. Four things were
  missing: Im3D was not drawn, the raster was read through the wrong handle and
  at the whole target's size (G-RW-CAMTEX), and the mask ignored DATE. The reference (owner's frame of the
  school lobby, 4/7 Early Morning) shows the shadow on the carpet beside the
  protagonist; the other students have none, as here.

### Battle world sectors and 2D path fills

The PS2All bridge at `0x004a0e00` receives a leaf `RpWorldSector` (type -1)
for the static battle stage. Its setup at `0x004a4060` uses the current
world's flags and the camera view. Positions are already in world space.
The instancer at `0x004a42f0` reads positions at sector +0x08, packed normals
at +0x0c, texture coordinates at +0x10 and +0x14, and prelit colours at +0x30.
At `0x004a4ba0` it indexes normals with a four-byte stride and reads three
signed bytes. The vertex count is a halfword at +0x82. In tutorial encounter
`0x1d2` these meshes carry the `f021_floor` and `f021_wall` materials.

`Rt2dPathFill` at `0x0046bd00` supplies the flattened path, inset, brush and
bounds to PS2fill. Its instancer at `0x00470e10` takes a point from each end
of the path in turn to make a strip. The bridge at `0x00471470` selects the
fill program from the callback table. The perspective program at `0x00741470`
uses the inset position in the path bounds to interpolate both UV and RGBA
between the brush edges (`0x007416b0` through `0x007417f0`). It projects the
strip and emits both windings. The bridge enables alpha blending for the fill.

Mitsuru's tutorial portrait uses three fills in order. The first paints the
monitor outline. The next two use textures for the portrait and scan lines.
`run --selftest render` checks the shader's textured pixels against the C++
brush model with colours varying along both axes.

### Battle particle tanks

RenderWare submits the All-Out Attack's smoke clouds and impact words through
the particle tank material bridge at `0x00479900`. The expanding ring uses a
separate mesh. At the bridge, pipe data +8 holds the atomic and +0x40 holds
its material texture. The atomic plugin offset at gp -0x4580 leads to a tank
with a live particle count at +4 and cluster data at +0x50.

The position callback at `0x0047e9e0` builds four corners from each particle's
center, size and rotation. The setup at `0x00479590` supplies the camera's
negated right axis and positive up axis for camera-facing particles.
The colour callback is `0x004838e0`. The UV callback selects a rectangle per
particle (`0x00485750`) or one shared by the tank (`0x00485ef0`). The native
bridge reads those clusters with their individual strides and submits textured
quads in particle order, using the particle material's blend and test state.
