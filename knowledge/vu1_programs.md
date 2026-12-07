# VU1 microprograms and their HLSL equivalents

DESIGN.txt section 4 gives every VU1 program a draw path uses an HLSL
equivalent, chosen per program: generated from the program's per-vertex
arithmetic where its GIF output layout is proven fixed, hand-written
otherwise, each checked against a C++ model of the program (tool only).
Hand-written; the generators never touch it. `vu_code.tsv` lists the 118
uploads (123,879 instructions, 505 XGKICKs), `vu_instructions.tsv` their
instructions, `renderware.tsv` the pipelines.

## State of this step: none of the 118 is implemented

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

## Checks

The C++ models (`p3fes-tool vu --model`) and the comparison of the HLSL
with them on captured draws (`vu --check`) come after the pixels are right
(the brief of step 4 lets them slip): PENDING, with the programs above.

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

- `colour = min(255, (prelit + ambient * surface.ambient + sum over
  directional lights of colour * surface.diffuse * max(0, -N . at)) *
  material colour * unit)`, alpha not lit, where `unit` is the GS colour of
  1.0: 128 when the draw is textured, 255 when it is not. The bridge 0x004a0e00
  shows the unit: it scales the material colour by 128 / 255 / 255 (0x3b011b50)
  when PRIM's TME is set in the draw's primitive word (gp - 0x4f30, bit 0x10)
  and by 1 / 255 (0x3b808081) when it is not, and the alpha always by
  128 / 255 / 255. Before this rule every untextured mesh (the school's plain
  walls, geometry flags 0x7b) was drawn at half brightness. Only the GS's 8 bits
  clamp: a lit colour above 1 brightens the texture up to twice. `N` is
  the vertex's normal (morph target 0, +0x18) through the atomic's LTM,
  renormalised; `at` the light frame's LTM `at` axis; the surface properties are
  the material's +0xc (ambient) and +0x14 (diffuse). A lit geometry without
  prelit colours starts from 0, not white.
- The school's main pass has an ambient light (0.7, 0.8, 1.0) and one
  directional light (0.9, 1.0, 1.0) along (0, -0.707, -0.707), and its
  materials ambient 0.65 and diffuse 0.5. No sector lights were met in the 4/7
  scenes (`ps2all_local_lights_not_applied` stays 0); they are counted, not
  applied.

Measured against the reference frames: the capture is about 1.27 times
brighter than the console's output (the 2D date banner and dialogue box, drawn
from the game's own palettes, measure 1.24 to 1.35 times ours). Allowing for
that, the first-floor hallway (15:22) is about 20% darker here on its floor and
10% on its wall. A rule that doubles every colour (prelit bytes as GS colours)
was tried and gave walls 40% too bright, and it contradicts the bridge's 128 /
255 / 255. UNVERIFIED: the remaining difference; where the clamp falls in the
microprogram; the specular coefficient (unused here); point and spot lights;
that the microprograms light exactly this way.

**UNVERIFIED**: (1) the projection is confirmed by the framing of real-hardware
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
  parts by zone: PENDING. `run --headless` reports the unbound
  builders (`packet_builders` with `accounted` false) as the queue of what to bind next.
