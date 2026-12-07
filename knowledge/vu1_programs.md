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
- `ndc = (p'.xy / p'.z + view_offset) * recip_view_window`,
  `x = (ndc.x * 0.5 + 0.5) * raster_w`, `y = (0.5 - ndc.y * 0.5) * raster_h`;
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

**UNVERIFIED**, all of it: (1) the projection formula and the sign of y
(RenderWare's own, recalled; the camera's view matrix in the dump is not
orthonormal, so the formula was not confirmed by a picture: every mesh the run
draws has material alpha 0, drawn into an off-screen target); (2) that the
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
  here as source alpha over with white or prelit colours) is UNVERIFIED. A
  black area at the left of some lobby views (presents 41,500 and 51,000) is covered
  by no mesh drawn here, even with every mesh drawn red: another draw path is missing
  (UNVERIFIED which).
- **Pipelines the bridge binding does not draw.** The pipeline whose callback set
  is {0x004a26d0, 0x004a2780, 0x004a2790, 0x004a2ba0} (the table at 0x006b50f4: two
  packet builders that run per mesh, 14,902 times in the lobby run) gets pipe data
  whose object is the engine's own (0x00960548) and whose mesh header is a fixed one in
  the image (0x0077dec0): not an atomic, so `ps2all_record` skips it (counted:
  `ps2all_skip_reasons[1]`). What it draws is not known (a quad of the 2D-like
  effects, or the architecture): PENDING. `run --headless` reports the unbound
  builders (`packet_builders` with `accounted` false) as the queue of what to bind next.
