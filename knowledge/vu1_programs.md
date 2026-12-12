# VU1 microprograms and their HLSL equivalents

DESIGN.txt section 4 gives every VU1 program a draw path uses an HLSL
equivalent: generated from its per-vertex arithmetic where its GIF output
layout is proven fixed, hand-written otherwise, checked against a model in the
tool. Hand-written; the generators never touch it. `vu_code.tsv` lists the 118
uploads (123,879 instructions, 505 XGKICKs), `vu_instructions.tsv` their
instructions, `renderware.tsv` the pipelines. Sources: the game's code and data
(`p3fes-tool inspect`), runs that draw (`P3FES_PIPE_DUMP`, `P3FES_PIPE_DEEP` in
`src/system/rw_pipelines.cpp`), the reference machine (last section) and
RenderWare 3.7's public structures (librw as the format reference). No emulator
source was read.

## State (2026-12-10)

- **Done.** One generic vertex shader (`src/render/shaders/vu1_ps2all.hlsl`:
  `VSMesh`, `VSMeshSkin`; C++ model `src/render/vu1_model.h`) stands in for
  RenderWare's PS2All bridge and the skin and MatFX bridges on it, for geometry
  with vertex arrays (the rules below). Im3D (the field shadow), battle world
  sectors, PS2fill and particle tanks are recorded at their bridges. In the
  tool-only reference machine the shader matches the game's own programs:
  colour exact for 95% of vertices and within 1 for 99.9%, fog within 1,
  positions within 1/16 pixel for 99.9% (the dormitory, the walk to school, the
  school entrance, Tartarus, The Answer's opening).
- **Pending.**
  - The 118 programs one by one: none has HLSL of its own; one gets its own
    only where a scene shows the generic shader cannot match.
  - Point and spot lights: counted (`ps2all_local_lights_not_applied`), not
    applied.
  - Native (instanced-only) geometry, the PS2xyz, PS2uv, PS2rgba and PS2normal
    clusters in their VIF unpack formats: counted (`ps2all_native_skipped`),
    not drawn; none met yet.
  - Bump maps (MatFX effects 1 and 3): not drawn; nothing on the disc uses them.
  - Clipping and culling are D3D11's; the programs' clipper and any back-face
    culling are not modelled.
  - In the comparison: program 1121 in The Answer, the seams, entries 1282 and
    1365.

## The 118 programs, by shape

The shapes are facts (from `vu_code.tsv`); the pipeline each group serves is a
hypothesis (UNVERIFIED) from addresses and sizes.

| Programs | Addresses | Instructions | XGKICKs | Hypothesis |
|---|---|---|---|---|
| 16 | 0x005a1d80 to 0x005a8b10 | 126 to 419 | 1 each | small single-kick programs; RenderWare's 2D and simple transform paths (the PS2stroke, PS2font and PS2fill pipelines of `renderware.tsv` have their names at 0x006b5658 to 0x006b5910, not here) |
| 12 | 0x005a9770 to 0x005c7750 | 1,134 to 1,531 | 5 or 6 | large programs in pairs and fours that differ by about 100 to 400 instructions: the stock PS2All and PS2AllMat transform and light paths (lit or unlit, clipped or not, skinned or not) |
| 13 | 0x005c9f30 to 0x005cdb10 | 4 to 333 | 0 to 2 | the small helpers around them (a 4-instruction program is a bare end) |
| 68 | 0x006b5e90 to 0x00777980 | 845 to 2,020 | 4 to 12 | the game's own microcode: sets of four consecutive programs share their XGKICK and LOI counts and differ by 100 to 600 instructions (variants of one effect) |
| 4 | 0x0077b260 to 0x0077c4f0 | 193 to 199 | 1 each, 31 LOIs | PS2PTank (the particle tank pipeline's data is at 0x0077b200, 0x60 bytes before the first program) |
| 5 | 0x0077cb40 to 0x0077d910 | 98 to 113 | 1 or 2 | PS2Im3DFastTransform (its data is at 0x0077ddf0, just after the last program) |

Read since, in the fourth group: the code array at 0x006b5170 holds 28
programs indexed by MatFX effect x 4 + variant (the first 0x006c2940; effect
2's four from 0x006d16d0); 0x006b5e90 and 0x006b8d40 are stock lit programs,
0x0074eb80 the UV-transform one, 0x0075a900 the school entrance floor's. The
uploads seen running in the dormitory are 0x0074b110, 0x006f8b10 and 0x007634a0.

## What a program's HLSL is fed

DESIGN.txt: inputs come from the renderer's own buffers, laid out by the binding
from the draw's meaning, never from the game's VIF streams. For an atomic: the
decoded geometry (immutable buffers cached by content hash), the camera from its
begin update (`rw_camera_begin_update`), the atomic's frame matrix, the
material, the world's lights and the skin's bone matrices. The program's GIF
output becomes draw list commands: primitive type, vertices after transform,
lighting and fog, and the GS state (`SetState`) its PRIM, TEX0 and ALPHA
registers would set.

## How the game's 3D reaches a VU1 program

- **Nodes** (`renderware.tsv`): PS2All at 0x0077de80 (`nodeBody` 0x0049f5d0),
  PS2AllMat at 0x0077e1e0 (0x004a35b0), PS2Im3DFastTransform at 0x0077de10
  (0x0049c7a0), PS2PTank at 0x0077b210 (0x0047a710). The bodies are referenced
  only from the pipeline tables (data words 0x0077de84, 0x0077b214).
- **Node body.** It takes the atomic (`RxPipelineNodeParam.dataParam`), calls the
  object set-up callback (private data +0x10, 0x004a09d0 by default), then per
  mesh of the mesh header the callback set's entries 0 (0x004a0c20: is the
  instance valid) and 3 (0x004a0e00: the bridge), with the pipe data
  (`RxPS2AllPipeData`) at sp+0x110: +4 the callbacks, +8 the atomic, +0xc the
  mesh header, +0x10 the instance data, +0x2c the RpMesh, +0x3c the surface
  properties, +0x44 the material colour. Entries 1 and 2 (0x004a0ce0,
  0x004a0dc0: allocate and build the instance) run when it is invalid; the
  Atlus pipelines replace entry 2 with their own (the twenty at 0x0046c5b0 to
  0x00472970, listed at 0x006b4ee4).
- **Bridge.** 0x004a0e00 builds the VU1 packet (texture state 0x004f0f30 and
  0x004f1020; material colour, surface properties and clip data with 0x0049ca50,
  0x0049cab0 and 0x0049cbd0; the instance's DMA chain 0x004d51c0) and selects
  the program by an index (0x0049cab0 gets 0x68 in the first call: UNVERIFIED
  which upload; row 104 of `vu_code.tsv`, 0x0076c4e0, is only a guess from the
  number). The translated bridge still builds the packet and nothing reads it;
  with the texture packet helper 0x004ec2b0 (TEX0, TEX1, CLAMP and palette from
  a texture description; also called by 0x0047a710 at 0x0047a7c0) it is the
  builder accounted to the mesh's `DrawMesh` (`graphics_bindings.md`
  G-PS2ALL-PACKETS).
- **What runs.** In the first 28,000 presents of The Journey every drawing
  pipeline ends in 0x004a0e00 and the PS2AllMat, PS2Im3DFastTransform and
  PS2PTank bodies are never called. The scenes through the title menu use only
  Im2D (G-IM2D), the Atlus image upload and the driver's raster upload. The
  report's `vu1_programs_uploaded` (a VIF1 transfer that starts at an upload
  header) stayed empty in the runs recorded here: the programs reach VU1 as MPG
  codes inside the queue's VIF1 chains, which only the reference machine reads.

## The generic vertex shader

`rw_probe_4a0e00` records each mesh as a `DrawMesh` from the standard
RpGeometry the game created: morph target 0's positions, the texture coordinate
sets, prelit colours and normals **as data**, the strip or list indices, the
frame LTM times the view matrix, the camera's projection constants, the
material colour and the lights. `run --selftest render` checks the shader's
pixels, depth and coverage against the model; `run --selftest graphics` checks
the binding on prepared guest memory (a tristrip with a degenerate triangle, the
transform, the colours, a native geometry skipped).

### V-PS2ALL-TRANSFORM (the PS2All path, done as a generic vertex shader)

- `p' = (position, 1) * model_view`, `model_view = LTM * view` (row vectors).
- RenderWare's view matrix (`RwCamera` +0x20) already holds the projection: it
  maps the view window, with its size and offset, to `p'.x / p'.z` and
  `p'.y / p'.z` from 0 to 1, top left to bottom right. So
  `x = p'.x / p'.z * raster_w`, `y = p'.y / p'.z * raster_h`; recipViewWindow and
  viewOffset are not applied again. For the camera 0x00c36880 (orthonormal frame
  LTM) the view matrix's columns are `-0.5 * recipViewWindow.x * right + 0.5 * at`,
  `-0.5 * recipViewWindow.y * up + 0.5 * at` and `at`.
- `z_gs = z_scale / p'.z + z_shift`, clamped to 0..65535 (camera 0x00c36880:
  near 100 gives 62,500, far 13,000 gives 0: `zBufferNear 65535, zBufferFar 0`);
  `q = 1 / p'.z`; `s, t` times `q`.
- A parallel camera (`projectionType` +0x14 = 2: the fields' 128 x 128 shadow
  camera) has no divide: `x = p'.x * raster_w`, `y = p'.y * raster_h`,
  `z_gs = z_scale * p'.z + z_shift`, `q = 1`.
- The colour is the vertex colour (prelit RwRGBA times 0x80 / 255, or 0x80 when
  unlit) times the material colour when the geometry has
  `rpGEOMETRYMODULATEMATERIALCOLOR`, lit as below; fog 255 unless V-PS2ALL-FOG.

Evidence: the camera at 0x00c36880 (view matrix +0x20, frame buffer raster
+0x60, recipViewWindow +0x70, near +0x80, far +0x84, zScale +0x8c = 6.3 million,
zShift +0x90 = -501). Applying the view window again magnified the picture 2.4 x
3.2 times around the top left and pushed 116 of a frame's 209 meshes off the
right edge; with this rule 6 of 77 fall outside, small ones at the edges, as a
bounding-sphere cull allows, and the framing matches the 4/7 references. The
reference machine confirms the positions. UNVERIFIED: the depth constants
against the programs' (the comparison checks q, not z; the parallel camera's
depth only by its range, near 65,528, far 7); that a mesh's texture is its
material's raster with MODULATE.

### V-PS2ALL-LIGHTING (RenderWare's lights, in the same vertex shader)

RenderWare's lighting set-up 0x004a06c0 (called by the object set-up for a
geometry flagged `rpGEOMETRYLIGHT` 0x20) gives the program the current world's
lights: the world is the word at 0x00960074, its global lights the list at +0x3c
(a light's link at +0x34), walked by 0x00499c20 with the callback 0x004a0430,
which takes a light whose flags (byte +2) have `rpLIGHTLIGHTATOMICS`
(`rpLIGHTLIGHTWORLD` for a world sector); then the point and spot lights of the
sectors the atomic is in (atomic +0x64, a sector's lights at +0x40) within
range of its bounding sphere. 0x0049ff10 writes each light: colour (+0x18), type
(`subType`, byte +1: 1 directional, 2 ambient, 0x80 point, 0x81 and 0x82 spot)
and its frame's direction or position. `ps2all_record` reads the same lights at
the draw (the game changes the set between passes; the shadow pass has its
own). Per vertex, in normalized units:

- `light = prelit + ambient * surface.ambient + sum over directional lights of
  colour * surface.diffuse * max(0, -N . at)` (up to four directional). A lit
  geometry without prelit colours starts from 0. `N` is the normal (morph
  target 0, +0x18) as V-PS2ALL-NORMALS gives it, through the LTM over s
  (V-PS2ALL-LIGHT-SCALE); `at` the light frame's LTM `at` axis; the surface
  ambient and diffuse are the material's +0xc and +0x14.
- Each RGB channel is `min(light, 1) * material colour * unit`, truncated
  (V-PS2ALL-COLOUR-TRUNC); alpha passes through unlit. `unit`, the GS colour of
  1.0, is 128 for a textured draw and 255 otherwise (the school's plain walls,
  flags 0x7b): the bridge 0x004a0e00 scales the material colour by 128 / 255 /
  255 (0x3b011b50) when PRIM's TME is set in the draw's primitive word (gp -
  0x4f30, bit 0x10), by 1 / 255 (0x3b808081) when not, and alpha always by 128
  / 255 / 255.
- The cap is the programs': the school entrance floor's program 0x0075a900
  loads 255 at 0x0075ad20, caps the accumulated channels with `MINIi` at
  0x0075ad50 and multiplies by the material vector from VU address 1019 at
  0x0075ad70; the stock programs 0x006b5e90 and 0x006b8d40 and the UV-transform
  program 0x0074eb80 do the same.
- The school's main pass: ambient (0.7, 0.8, 1.0), one directional light (0.9,
  1.0, 1.0) along (0, -0.707, -0.707); materials ambient 0.65, diffuse 0.5.

Point and spot lights are counted, not applied: neither campaign's
37,000-present script meets one. Captures of the reference run about 1.27 times
brighter than the console's output (the 2D date banner and dialogue box, from
the game's own palettes, measure 1.24 to 1.35 times ours). Doubling every colour
(prelit bytes as GS colours) gave walls 40% too bright and contradicts the
bridge's 128 / 255 / 255. UNVERIFIED: the hallway's brightness after the cap,
the specular coefficient (unused here), point and spot lights.

### Normals, colour and scale (from the reference machine)

- **V-PS2ALL-NORMALS** The programs read the normal from the instance data as
  integers (`itof0`) times I = 1/128 (0.0078125, program 1927 at 0x006f8d60),
  blend it through the skin's weighted bones and light with it as it is: no
  renormalization. Fitted to the kicked colours over 6.5 million vertices,
  trunc(n * 127) / 128 leaves 1,896 skinned and 148 unskinned vertices off by 2
  or more, against 50,961 for trunc(n * 128), 94,749 for round(n * 127) and
  101,249 for the normalized float normal. `ps2all_record` stores each normal as
  trunc(n * 127) / 128 (a world sector's is already a byte, / 128); the shader
  and model do not normalize. Observed (the instancer was not read).
- **V-PS2ALL-COLOUR-TRUNC** The programs convert the colour with FTOI0, which
  truncates: truncating the shader's colour makes 93% of kicked colours exact
  instead of 35%; the rest are one step apart where float rounding meets an
  integer. Shader and model truncate.
- **V-PS2ALL-LIGHT-SCALE** The programs light in object space: the light
  directions come in through M^T / s^2 (VU1 quadwords 976 to 978, rows 1 / s
  long) and are scaled back by s (quadword 979.w), so a scaled atomic is lit as
  if unscaled. s is the length of the LTM's up row (a character with right row
  0.9499 and up row 0.90218 shows 0.9022; a statue scaled 0.692 shows 0.692).
  The shader's normal matrix is the LTM over s. At the school entrance on 4/7
  (presents 32,000 to 35,000) it cut colour off by 4 or more, sampled over
  presents 24,000 to 36,000, from 14,482 to 3,961 vertices, off by 8 or more from
  1,914 to 210. Observed (`run --vu-dump-constants`).

### V-PS2ALL-FOG

With FOGENABLE (PRIM's FGE) set, a vertex gets fog from the constants the driver's camera
update 0x004eec20 writes: the end is `RwCamera::farPlane` (+0x84) when the word
at gp - 0x41dc is set, else the driver's fog distance (the float at gp -
0x41e0, written by 0x004d7ff8); the scale is `-255 / (end - RwCamera::fogPlane
(+0x88))` (0x004eee04 to 0x004eee3c; 0xc37f0000 is -255.0). The shader computes
`F = clamp((z - end) * scale, 0, 255)` from camera-space z; the pixel shader
applies FOGCOL (`render_rules.md` R-FOG). It travels in
`MeshTransform::colour_unit` y (fogged), z (end), w (scale); `vu1_model.h`
`ps2all_fog` is the model, `run --selftest render` checks four cases. 473,463 of
529,570 meshes are fogged in the Journey run to the lobby. UNVERIFIED: the clamp
and the use of camera z (fog was within 1 in the Journey sample below).

### V-PS2ALL-UV

A geometry flagged `rpGEOMETRYTEXTURED2` (0x80: two coordinate sets) without
`rpGEOMETRYTEXTURED` (4) is textured: its first set (RpGeometry +0x34) is the
material texture's. The 4/7 dormitory room (walls and floor, flags 0xfb) and
the lobby's tiled floor and carpets are such geometry (once a grey room, F9
capture `data/local/debug/frame_20261207_113947`). The second set (+0x38) is
MatFX's dual pass's: these pipelines instance it (the descriptor 0x006b5270
lists xyz, uv2, rgba and normal; `PS2uv2.csl` at 0x0077e2b0 unpacks both pairs as
one V4-32), but the stock program loads it as `.xy` only (`lq.xy vf7, 1(vi1)` in
the first of the 28 programs at 0x006b5170, 0x006c2940), so a mesh without
MatFX never reads the second pair. **Observed** (`P3FES_TEX_DEBUG`, the user's
reference, the program's disassembly).

### V-PS2ALL-SKIN

Skinned characters (the skin stubs 0x00472130 to 0x00472230 and the pipelines
whose instance callbacks are 0x004718a0 and 0x0046eb90) are deformed by
`VSMeshSkin`:

- RpSkin is the skin plugin's geometry extension (offset: the word at
  0x0095de18): +0 bone count, +0xc skin-to-bone matrices (0x0048a3e0), +0x14
  four bone numbers a vertex (a byte each, the first in the low byte), +0x18
  four float weights, +0x1c the split data the palette upload 0x0046b8e0 uses.
- RenderWare's skin set-up 0x0046b510 (observed by `skin_matrices_observe`)
  fills the matrix cache (`*0x0095de1c`, 64 bytes a bone) before the meshes are
  bridged: skin-to-bone times the bone's matrix from the atomic's
  RpHAnimHierarchy (atomic extension offset at 0x0095de14), times the inverse of
  the atomic's LTM unless the hierarchy keeps local-space matrices (flag
  0x4000); through the bone frames' LTMs when it has none (flag 2); identities
  without a hierarchy. The cache takes a bind-pose vertex to the atomic's own
  space, so V-PS2ALL-TRANSFORM is unchanged.
- `ps2all_record` keeps the bones and weights with the cached mesh
  (`graphics::SkinVertex`) and copies the cache into the draw list's bone pool
  once per set-up (12 floats a bone, shared by the atomic's meshes and MatFX
  passes). The renderer passes the bones as a second vertex stream and the
  matrices in constant buffer b2 (up to 256 bones). A weight of 0 or a bone past
  the count adds nothing; a vertex with no weight keeps its bind pose
  (UNVERIFIED), as `vu1_model.h` `ps2all_skin` does. `run --selftest render`
  checks the model and the GPU's coverage of a skinned triangle.

672,490 meshes are skinned from 154,919 bone sets in the Journey run to the
lobby; the 4/7 room shows the reference's poses (Yukari's arms down, the
protagonist's hands in his pockets).

### V-PS2ALL-BLEND

A mesh's blend and alpha test are what its bridge writes in the driver's
register images (`graphics_bindings.md` G-RW-BLEND) before the kick:

- ABE (PRIM bit 6) when the material alpha (pipe data +0x47) is not 255 (stored
  in the vertex alpha flag at gp - 0x423c) or the base texture has alpha;
- the texture has alpha when its raster's `cFormat & 0xf` is 1 (1555) or 5
  (8888) for the stock bridge 0x004a0e00 and the UV-transform bridge 0x00472270
  (0x004a0e44), and when it is anything but 6 (888) for the dual and environment
  bridges (0x0046cd90, 0x0046d6f0, 0x0046e170, 0x00472970: `li v0, 6` then `beq`);
- ATE follows the texture's alpha in the first two, always on in the others
  (0x004a134c, 0x00472b3c);
- ALPHA_1 is the render state's (no bridge writes it for the first pass);
- the texture's own address modes and filter (RwTexture +0x50) give CLAMP and
  TEX1, not the render states (0x004a0eb4, 0x0049ca50).

In the Journey run 1,598,476 meshes blend (almost every texture is 8888 or a
palette of 8888), 2,316 do not. **Observed** from the bridges' code.

### V-PS2ALL-MATFX

The six bridges of the table at 0x006b4ee4 are RenderWare MatFX's PS2 bridges,
one per effect type, picked by the dispatcher 0x0046ea80 from the material's
MatFX data (the material extension at the offset in the word at gp - 0x45b8;
two effect slots of 0x40 bytes, the effect type at +0x20; the material's effect
at +0x80): 0 none (the stock bridge), 1 bump map (0x0046c5b0), 2 environment map
(0x0046cd90), 3 bump and environment map (0x0046d6f0), 4 dual (0x0046e170), 5 UV
transform (0x00472270), 6 dual with UV transform (0x00472970). Each slot caches
its pass's GS registers: +0x28 ALPHA, +0x30 FOGCOL (0x01000000: the render
state's), +0x38 TEST.

- **UV transform** (5, 6): the base coordinates go through the 2D affine part of
  the RwMatrix at slot +0 (u' = u right.x + v up.x + pos.x, v' = u right.y + v
  up.y + pos.y; a null matrix is the identity, 0x00472ffc); the bridge puts both
  matrices' right, up and pos x and y in the program's constants (0x004731e4 to
  0x00473210). UNVERIFIED: the row-vector order (every matrix seen so far is an
  identity).
- **Dual** (4, 6): the program draws the triangles again in the GS's second
  context (the packet at 0x00473090: PRIM 0x258, that is CTXT, ABE, TME and IIP,
  FGE from the pipe data; TEX0_2, TEX1_2 and CLAMP_2 of the second texture;
  ALPHA_2 the slot's +0x28; TEST_2 the slot's +0x38 with TEST_1's depth test;
  FOGCOL the slot's +0x30; ZBUF_2 the depth buffer) with the second texture
  (effect 4: slot 0 +0; effect 6: slot 1 +0x40) and the second coordinate set
  (through the matrix at +4 for effect 6). The binding records a second DrawMesh
  with the first pass's vertex colours (UNVERIFIED: what the program gives the
  second pass). The dormitory's second textures are light maps (`f007_002_k1`
  to `k3`, source alpha over) and shadow maps (`f007_001_shadow01`); the
  school's draw the lobby's floor emblem and the light on the entrance's floor
  and lockers (reference frames 13:03 and 15:05). 82,649 dual passes in the
  Journey run.
- **Bump maps** (1, 3) are not drawn; nothing on the disc uses them. The census
  reads every MatFX material chunk (0x120) in every file it reads whole
  (`renderware_material_effects.tsv`): effects 2 (321 materials, in 92 files), 4
  (60, 21), 5 (357, 195) and 6 (463, 140), no 1 or 3. 0x0046c5b0 and 0x0046d6f0
  are RenderWare's MatFX code, linked in whole. UNVERIFIED that no compressed
  file holds one.

### V-PS2ALL-ENVMAP

The bridge 0x0046cd90 reads MatFX slot 0: +0 the environment frame (null: the
current camera's, the word at 0x00960070 then its frame at +4), +4 the texture,
+8 the coefficient, +0x28 ALPHA, +0x30 FOGCOL, +0x38 TEST. 0x0046b060 makes the
environment matrix: the atomic's LTM times the inverse of the frame's LTM (only
the inverse when the atomic's object type byte is 0xff), orthonormalised by
0x004c2fb0 unless flagged orthonormal, cached by atomic, frame and the frame
counter at 0x00960078. The bridge puts its right, up and at rows in the
program's constants with the coefficient in the third row's w (VU addresses
0x3c3 to 0x3c5, packet 0x0046d5a0 to 0x0046d5c0), {1, 1, 0.5, 0.5} from
0x006b5150 at 0x3c6, and the second pass's registers as the dual pass (context
2, PRIM 0x258).

Effect 2's programs (four from 0x006d16d0, index = effect x 4 + variant in the
code array at 0x006b5170; read at 0x006d4140 to 0x006d4230) compute per vertex
n' = n.x right + n.y up + n.z at (the model-space normal), s = (n'.x - 1) x
-0.5 and t = (n'.y - 1) x -0.5, each times q; the colour is the first pass's
from the input buffer times the coefficient (rgb only), clamped to 255. The
binding computes the matrix on the CPU (`env_matrix`; Gram-Schmidt, UNVERIFIED
against RenderWare's order, which matters only for a scaled frame) and records a
second DrawMesh whose `MeshTransform::env` holds the rows, the flag and the
coefficient; `VSMesh` replaces the coordinates and scales the colour
(`vu1_model.h` `ps2all_env_st` and `ps2all_colour`; `run --selftest render`
checks four cases). UNVERIFIED: that the input buffer's colour is the lit colour
before the clamp (the lighting stage writes it back as floats), and that these
programs read the normal at V-PS2ALL-NORMALS's scale.

Env materials met: the dormitory's `f007_003_env01` (coefficient 0.5) and
`f007_001_obj01` (0.3), ALPHA 0x68 (additive, FIX 0x80), FOGCOL 0 (fog fades the
sheen). In the Journey run to the school they are never on screen (the room's
mesh lies below the view, y 429 to 1,810 of 448; the hallway's to the right); in
The Answer the dormitory window shows them from present 5,156 to 13,263 (up to
10 levels on the near-white panes at present 6,000). `P3FES_NO_ENVMAP=1` leaves
the pass out; `P3FES_EXT_DEBUG` lists each present with an env pass and the
mesh's projected extent.

## Bridges and pipelines

- **Skin stubs.** The five 15-instruction stubs 0x00472130, 0x00472170,
  0x004721b0, 0x004721f0 and 0x00472230 (callbacks of the skinned pipelines)
  call 0x0046b8e0 when the skin state (the word at gp - 0x21c8) is set, then
  0x004a0e00 with the same pipe data.
  0x0046b8e0 (113 instructions) copies a bone palette of 64-byte matrices (`lq`
  and `sq` of four quadwords, chosen through two index tables of the skin state)
  into a packet nobody reads; the bones come from the matrix cache
  (V-PS2ALL-SKIN).
- **MatFX bridges.** 0x00472970 (627 instructions), 0x00472270 (448), 0x0046e170
  (578), 0x0046c5b0, 0x0046cd90 and 0x0046d6f0 (the table at 0x006b4ee4) each
  build their own VU1 packet. They were first bound like the stock bridge
  (`rw_bridge_*`) as an EXPERIMENT, because they add the lobby's curtains,
  windows, walls, trophies and pedestals that the reference (14:40) shows;
  V-PS2ALL-MATFX identifies them. 0x0046ea80, the bridge of the callback sets at
  0x006b5570 and 0x006b5600, only dispatches to that table.
- **The Im3D callback set** {0x004a26d0, 0x004a2780, 0x004a2790, 0x004a2ba0}
  (the table at 0x006b50f4; two packet builders per mesh, 14,902 runs in the
  lobby run) gets pipe data whose object is the engine's own (0x00960548) and
  whose mesh header is fixed in the image (0x0077dec0, 12 indices): not an
  atomic. Its bridge 0x004a2790 is RenderWare's Im3D. The 2D stroke, font and
  fill nodes' callback sets (0x006b5710, 0x006b5860, 0x006b59b0) share its
  allocator 0x004a26d0.
- `run --headless` lists unbound builders (`packet_builders`, `accounted`
  false) as the queue of what to bind next.

### Im3D and the field shadow

- **V-IM3D** RenderWare's immediate mode 3D reaches VU1 through the bridge
  0x004a2790 (`graphics_bindings.md` G-RW-IM3D): the stash's vertices, one draw
  per RwIm3DRender call. Its program is not read; the binding draws the
  triangles with the generic shader, unlit: the vertex colour times the fixed
  material's colour (0xfeffffff) in GS units, the stash's LTM (or world space)
  times the camera, fog as V-PS2ALL-FOG (UNVERIFIED for Im3D: the field shadow
  is not fogged), texture coordinates as given (the game computes a projected
  texture's on the EE).
- **The protagonist's shadow.** Each frame the game renders the protagonist with
  the shadow camera (parallel, 128 x 128, its own lights) into a camera texture
  raster cleared to 0: the figure has alpha 0x80, the rest 0. Three Im2D quads
  shape it (0x0019c4b0: rows 0 to 48 cleared, 48 to 76 a gradient from alpha 0
  to 0x80, 76 to 128 alpha 0x80, all black, the last two only on the figure;
  G-RW-DATE). One Im3D draw then lays the floor polygons under the protagonist
  with coordinates projected from the shadow camera and that raster as texture,
  alpha blended. It needs the raster read through the right handle at its own
  size (G-RW-CAMTEX). The owner's reference frame of the lobby (4/7 Early
  Morning) shows the shadow on the carpet beside the protagonist and none for
  the other students, as here. The shadow camera's program 1575 matches the
  reference machine exactly.

### Battle world sectors and 2D path fills

The PS2All bridge at `0x004a0e00` receives a leaf `RpWorldSector` (type -1) for
the static battle stage. Its setup at `0x004a4060` uses the current world's
flags and the camera view; positions are already in world space. The instancer
at `0x004a42f0` reads positions at sector +0x08, packed normals at +0x0c,
texture coordinates at +0x10 and +0x14, and prelit colours at +0x30; at
`0x004a4ba0` it indexes normals with a four-byte stride and reads three signed
bytes. The vertex count is a halfword at +0x82. In tutorial encounter `0x1d2`
these meshes carry the `f021_floor` and `f021_wall` materials.

`Rt2dPathFill` at `0x0046bd00` supplies the flattened path, inset, brush and
bounds to PS2fill. Its instancer at `0x00470e10` takes a point from each end of
the path in turn to make a strip. The bridge at `0x00471470` selects the fill
program from the callback table and enables alpha blending. The perspective
program at `0x00741470` uses the inset position in the path bounds to
interpolate UV and RGBA between the brush edges (`0x007416b0` through
`0x007417f0`), projects the strip and emits both windings. Mitsuru's tutorial
portrait is three fills: the monitor outline, then two textured ones (the
portrait, the scan lines). `run --selftest render` checks the textured pixels
against the C++ brush model with colours varying along both axes.

### Battle particle tanks

The All-Out Attack's smoke clouds and impact words go through the particle tank
material bridge at `0x00479900`; the expanding ring is a separate mesh. Pipe
data +8 holds the atomic and +0x40 its material texture; the atomic plugin
offset at gp -0x4580 leads to a tank with a live particle count at +4 and
cluster data at +0x50. The position callback `0x0047e9e0` builds four corners
from each particle's center, size and rotation; the setup `0x00479590` supplies
the camera's negated right axis and positive up axis for camera-facing
particles. The colour callback is `0x004838e0`; the UV callback selects a
rectangle per particle (`0x00485750`) or one for the tank (`0x00485ef0`). The
native bridge reads the clusters with their strides and submits textured quads
in particle order with the material's blend and test state.

### A region nothing submits

In the school's first-floor hallway (`data/local/input/lobby_walk_in21.txt`,
present 45,600) the right third of the view stays the clear colour: no mesh is
submitted there and the renderer culls nothing, while the reference (15:22)
shows a wall. Rechecked 2026-12-09: at present 45,600 beyond the blue door, and
at 43,500 above the nurse's office, the clear colour shows over a low ledge (the
wall on the camera's side ends at about waist height). In the real-hardware
video at 15:34 (900 to 940 s sampled) the camera stays near the centre line,
never beside a wall, and both walls are full height. **Settled 2026-12-09 by the owner, who plays the
game: the map's geometry cuts a wall down when the camera is near it, so this is
what the console shows. Not a defect.**

## Checks: the reference machine

**Owner-approved 2026-12-09:** an interpreter of the game's own microprograms,
in p3fes-tool only (`src/diagnostics/vu1_machine.*`), is the model the HLSL is
checked against: never linked into p3fes, never run while the game plays, the
same standing as Unicorn for the CPU.

**The machine.** `run --headless --vu-census` hands it every VIF1 transfer the
driver's queue starts (packets nothing else reads):

- **DMA:** the chain is walked as the DMAC does (tags' upper half as VIF codes).
- **VIF1:** STCYCL, OFFSET, BASE, ITOP, STMOD, STMASK, STROW, STCOL, MPG, DIRECT
  skipped, every UNPACK form with masks and modes, double buffering through
  TOPS. The register writes of DIRECT (PATH2) and GIF-path (PATH3) packets are
  read too, so each kick is placed in window pixels by the XYOFFSET the GS held
  (the draw state's offset is informational and was wrong for the shadow
  camera's raster).
- **VU1:** each MSCAL'd program runs on its state; upper instructions use
  `cpu/vu0.h`'s exact float model (checked by `cpu --model`); an upper result is
  written after its pair's lower one; MAC, status and clip flags become visible
  four cycles after issue, Q seven (RSQRT 13), with stalls on VF registers not
  yet written.
- **GIF:** XGKICK's output is decoded (PACKED, REGLIST and IMAGE).
- **UNVERIFIED** (recalled, not read): V2 unpack fills z and w with x and y, V3
  takes w from the next element, a filling write's extra quadwords, the EFU
  (computed in double precision), RNEXT's generator, the latencies of lower VF
  writes.

**The comparison.** `run --vu-check` also compares, each present, every kicked
vertex with `render/vu1_model.h`'s for the frame's meshes
(`src/diagnostics/vu1_compare.*`). A kick matches the nearest model vertex
within one pixel on each axis and 0.5% in q (among equals, the nearest colour),
in this frame's list or the previous one's (the queue sends a frame's packets
after its present: 54% of kicks match the previous list); then colour, alpha,
fog (only where PRIM.FGE is set: the GS ignores F otherwise) and q are compared.
`--vu-check-from N` and `--vu-check-every N` compare 12 presents in every N and
run the programs only around them (presents 24,000 to 36,000 every 500: 150 s
instead of 40 minutes); `worst_presents` names where differences gather;
`--vu-dump-constants` prints the VU1 memory a mismatching program read against
the shader's lights.

**Results, The Journey to present 24,500 (the dormitory at night).** 24,501
VIF1 transfers, no VIF code unhandled, no program past its instruction limit.
Eight entry points of three uploads ran: 0x0074b110 at 0, 1282, 1365, 1779, 1837
and 1858, 0x006f8b10 at 1927 and 0x007634a0 at 1948 (instruction indices in
micro memory). Of 6,742,625 vertices kicked, 6,490,692 matched:

| Value | Result |
|---|---|
| Colour | exact 6,162,845 (95%), off by 1 325,689, by 2 or more 7,546 (0.12%); before V-PS2ALL-NORMALS and V-PS2ALL-COLOUR-TRUNC 2,047,249 / 4,303,053 / 140,000 |
| Fog | 5,902,980 equal, 431,904 off by 1, none further |
| Alpha | off by 64 or more: 3,630 |
| q | within 0.1% for 99.5% |
| Position | skinned vertices within 1/16 pixel for 99.9% (against the nearer of the two frames) |

In Tartarus program 1575 (the field shadow's parallel camera, q = 1, colour
0 0 0) matches all 3,927,902 of its vertices exactly. The bench's image
fingerprints changed with these rules (intended).

**Findings.**

- **Unmatched vertices are the programs' clipper.** They lie on the near plane
  (q = 1/100 for the camera 0x00c36880) or just outside the screen (window x
  645, y -5): the programs split triangles crossing the near plane or the guard
  band into new vertices, which D3D11's clipping does not make. Nothing the
  console draws is missing. Most are program 1837's (174,359, 13% of its
  vertices).
- **Program 1927 is the skinned path:** per-vertex bone matrices at VU addresses
  696 to 699 through four `ilw` indices, then MULA/MADD chains. Before
  V-PS2ALL-NORMALS 115,806 of its 3,903,993 vertices were off by 2 or more, lit
  colours 4 to 8% darker on the console (VU1 109 90 84, shader 113.4 94.2 87.3).
- **Matching noise** is what is left: vertices of a small, distant character or
  of the shadow raster (q = 1 for every vertex of a parallel camera) lie within
  a pixel and the q tolerance of others, so some pairs are the wrong vertices;
  their differences go both ways.

**Tartarus check, 2026-12-11.** With `tartarus_walk.txt` through present 4,530,
`--vu-check-from 4100 --vu-check-every 100` compared 1,398,994 vertices.
Of these, 1,384,993 matched and all 14,001 unmatched positions fell outside
640 × 448. A separate check searched the same two frames for alternative
matches satisfying the position and q tolerances with RGB, alpha and fog
all within one unit after rounding. All 5,075 fog differences of two or
more had such a candidate within 1.05 sixteenths of a pixel on each axis
and 0.01% in q. All 988 alpha differences and 285 of 289 RGB differences
of two or more also had candidates within the usual tolerances. The other
four RGB differences were offscreen in program 1779. This establishes
ambiguity in the pairing. It does not establish pixel parity on hardware.

**Open.** About 4,400 vertices off by 16 or more sit at the same place and depth
in two meshes (seams). Program 1121 leaves 31,364 vertices unmatched in The
Answer. Entries 1282 and 1365 matched no model vertex in the first run. All
three are still to be looked at.
