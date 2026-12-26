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

## Program coverage

`p3fes-tool inspect --vu-programs` checks each entry in `vu_code.tsv` against
the executable, reassembles its instruction chunks, lists the callback table
slots pointing to it and records each path's shader sequence. The `checks`
field separates arithmetic checks from identity checks. `ok` means the checks
listed for that entry passed.
It takes about one second here. The report contains an entry for every
upload. `src/render/vu1_programs.h` records the identities and variants.
All 118 hashes and load ranges match. Of the 90 referenced uploads, one
only ends execution and 89 have arithmetic checks. These checks cover
parts of each program. They cannot establish full frame parity.
A table reference establishes that a program is available to a pipeline.
It does not establish that a scene uses it.

| Uploads | Evidence | Native treatment |
|---:|---|---|
| 28 | 0x005a1d80 through 0x005c7750. [Reference and upload audit](#unused-uploads-in-slus-21621). | Unused in this build. No shader required. |
| 8 | Table at 0x0077b1e0. The builders at 0x00478c54 and 0x00479fe0 register four slots apiece. | Sprite and quad tanks, full and partial batches with fog on or off. |
| 4 | Im2D tables at 0x007bcf74 and 0x007bcf84. | `im2d_vertex` and `gs.hlsl` handle colour conversion and projected texture coordinates. |
| 1 | 0x005cdb10 is the four-instruction end in all 32 default slots at 0x0077f130 (0x004a356c). | No drawing instructions. |
| 62 | PS2All tables at 0x006b4f00, 0x006b5170, 0x006b5380, 0x006b5450, 0x006b5490 and 0x006b5d40. | Stock transforms and lights, skinning and all six MatFX combinations. The tool checks the local light loop in all 62 programs and 66 material passes. No bump material was found in the material census. |
| 6 | Three projection pairs at 0x007cdb78, 0x007cdb88 and 0x007cdb98. | Stroke, font and fill have a shader for each projection. Only fills have been observed during play. |
| 9 | Two slots per descriptor at 0x0077ac5c + 0xa0 × i for i from 0 to 7. Four uploads starting at 0x0077b260 contain angle reduction and sine polynomials. | PS2PTank node 0x0047a710. Straight and rotated sprite shaders. These layouts still need a captured draw. |

### Unused uploads in SLUS-21621

**Conclusion for NTSC-U 1.00, checked 2026-12-17.** The first 28 records
in `vu_code.tsv` are present in the executable but unused by its drawing
pipelines. The 28 packets occupy 0x005a1d80 up to, but excluding, 0x005c9f30.
They contain 20,416 VU instruction pairs. Each packet starts its load at
slot zero and ends with a DMA RET. The next packet in memory cannot run
by falling through. The packet at 0x005c9f30 is the first with a table
reference. The last reached EE instruction ends at 0x005a1cec, before
the first packet.

**Independent reference check.** Run `p3fes-tool inspect --vu-programs`.
The earlier table list alone could only show which uploads we had mapped.
The tool now also indexes data words that point into the executable during
EE analysis. It checks all five RAM aliases, ignoring the low four DMA
address bits, for pointers to either the packet header or its first
instruction. It also checks address constants and constant loads and stores
in reached EE code against the *entire* packet, including later chunks.
All 166 matching data words are accounted for by the known tables. They
select 90 distinct headers, including the end program. No extra reference
was found. The command fails if a reference is unaccounted for, a slot is
missing or a packet no longer returns. In `data/local/reports/inspect.json`
the 28 records have `unreferenced` set, `returns` set and empty
`table_slots` and `other_references`. The per-record `path` is still
`unassigned` because there is no shader selection for these addresses.

**Indirect selection.** The driver remembers the previous program at
gp − 0x41f8. The 31 accesses using that displacement comprise 16 reads
and 15 writes. At 0x004a1234 through 0x004a1278 the bridge loads a
pointer from the selected slot, compares it with this cache, puts that
same pointer into a DMA CALL on change and saves it. The scaled index
selects a word in a table. It does not step through a block of VU code.
The other selectors use the same source of addresses.

| Program source | Writes to the program cache |
|---|---|
| PS2All, Im3D and MatFX callback arrays | 0x004a1278, 0x004a2a88, 0x0046cb70, 0x0046d2e8, 0x0046dcb0, 0x0046e6bc, 0x00472770, 0x00472ed8 |
| Stroke, font and fill arrays | 0x004700dc, 0x00470cec, 0x0047177c |
| Sprite and quad tank arrays | 0x00478960, 0x00479d40 |
| PTank driver +0xf8, populated from the descriptor pair at 0x00475a20 through 0x00475a30 | 0x0047aa2c |
| Im2D helper 0x004ec100, argument t0 saved in s0. Its two callback slots immediately precede the Im2D pairs. | 0x004ec274 |

**Additional checks on this executable.** Targeted native searches for
split address construction included the high halves 0x005a through
0x005d, allowing both signed ADDIU and unsigned ORI low halves. The 30
LUI sites with 0x005a formed addresses from 0x0059a298 to 0x0059e558.
None used 0x005b or 0x005c. The 279 with 0x005d formed addresses starting
at 0x005cdb80. No mirror supplied a missing high half. Searches for the
28 headers encoded as word or quadword indices, image or file offsets,
or displacements from gp or the adjacent PTank table target 0x005c9f30
found no aligned words. As a positive control, the same little-endian
address search found all 166 slots for the 90 referenced headers.

**Runtime cross-check.** `run --headless --vu-usage` tracks the source
of MPG writes to slot zero and counts MSCAL/MSCALF starts and MSCNT
resumes without executing any VU instructions. `--vu-check` and
`--vu-census` also record `vu1_census.usage` across *all* transfers,
even between comparison windows. These counts cover the VIF1 chains
that reach the tool. A draw intercepted before its packet is built
can only be checked statically this way.

| Input and last present | VIF1 transfers | Uploads | Starts | Resumes | Distinct headers |
|---|---:|---:|---:|---:|---:|
| `tartarus_walk.txt`, card seed `user-20261209`, 4250, `--vu-usage` | 4,251 | 47,900 | 258,611 | 1,073,177 | 8 |
| `answer_text.txt`, 6020, `--vu-check-from 3600 --vu-check-every 300 --vu-check-length 3` with `--vu-check` | 6,021 | 11,657 | 60,652 | 280,711 | 9 |

All 59,557 uploads resolved to known programs, including 21 loads of
the adjacent particle family at 0x005cb8e0. No VIF command was unsupported.
Repeating The Answer with `--vu-usage` alone gave the same transfer,
upload, start and resume counts without executing the reference programs.
These samples corroborate the static result. They do not cover every
scene. A future trace showing one of the 28 headers, a copied program
or a new address builder would warrant reopening the finding.

### Selection at the draw

The PS2All bridge at 0x004a1210 and Im3D at 0x004a2a20 form the index
`((flags & 0x20) >> 5) | ((flags & 0x18) >> 2)` from the byte at pipe data
+0x28. The callback set at +4 holds the code array at +0x18. The MatFX
dispatcher at 0x0046ead8 has already moved this array by 16 bytes per effect
when the observed bridge starts. Applying the offset again would select the
wrong program. PS2fill at 0x00471720 uses the projection. PTank at 0x00479c80
selects by batch and fog.

The binding carries only the selected header address in `MeshTransform::program`.
All mesh paths use hand-written HLSL because a fixed packet layout has not
been established. Several programs write the vertex count from a register
or issue a different set of kicks after clipping. FXC compiles the base, UV transform, environment and bump
passes for rigid and skinned vertices with both projections. The six
brush variants and three particle variants bring the total to 25 vertex shaders. Programs with the same vertex arithmetic reuse
bytecode. Face rejection is a D3D11 rasterizer state (R-MESH-CULL), and dual
texturing is two draws. The native clipper still differs at the guard band.
Native geometry with no vertex arrays is still skipped.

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
  the program through the callback array described above. The translated
  bridge still builds the packet. Only the tool's reference machine reads it.
  With the texture packet helper 0x004ec2b0 (TEX0, TEX1, CLAMP and palette from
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

## The mesh vertex shaders

`rw_probe_4a0e00` records each mesh as a `DrawMesh` from the standard
RpGeometry the game created: morph target 0's positions, the texture coordinate
sets, prelit colours and normals **as data**, the strip or list indices, the
frame LTM times the view matrix, the camera's projection constants, the
material colour and the lights. `run --selftest render` checks the shader's
pixels, depth and coverage against the model; `run --selftest graphics` checks
the binding on prepared guest memory (a tristrip with a degenerate triangle, the
transform, the colours, a native geometry skipped).

### V-PS2ALL-TRANSFORM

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
- The game uses FTOI4 on the position before the GS consumes it. For example,
  there are 45 such instructions in the skinned perspective upload at
  `0x006f8b10`. The first is at `0x006f9c60`. Snap projected X and Y to
  sixteenths, keep integer Z and apply the PC pixel-centre adjustment last.
  XYOFFSET is already in sixteenths. Removing it first gives the same grid
  when the absolute coordinates are positive. See the
  [VU manual, FTOI4](https://www.manuallib.com/download/VU-USER-MANUAL.PDF)
  and [R-MESH](render_rules.md#step-5-renderware-3d).
- The colour is the vertex colour (the prelit RwRGBA; without one the instancer
  0x004a1430 writes 0xff000000, black with alpha 1) times the material colour when the geometry has
  `rpGEOMETRYMODULATEMATERIALCOLOR`, lit as below; fog 255 unless V-PS2ALL-FOG.

Evidence: the camera at 0x00c36880 (view matrix +0x20, frame buffer raster
+0x60, recipViewWindow +0x70, near +0x80, far +0x84, zScale +0x8c = 6.3 million,
zShift +0x90 = -501). Applying the view window again magnified the picture 2.4 x
3.2 times around the top left and pushed 116 of a frame's 209 meshes off the
right edge; with this rule 6 of 77 fall outside, small ones at the edges, as a
bounding-sphere cull allows, and the framing matches the 4/7 references. The
reference machine confirms the positions, and the depth to within 1 GS unit for
at least 97% of the vertices (its samples are in the last section). UNVERIFIED:
that a mesh's texture is its material's raster with MODULATE.

#### Depth at integer boundaries

The equations above give the geometry. Rounding at each step determines the
last bit. Even a very small change can move a depth across a whole number.
For the PS2All meshes in the sampled routes the following order comes from
the NTSC-U executable and the programs it uploads.

1. The object setup calls `RwMatrixMultiply` at `0x004a0abc`. Its VU0 sequence
   at `0x004c2f58–0x004c2f88` multiplies the view rows by the corresponding
   object components, in X, Y, Z order. The translation row adds the camera
   translation last. Each product and each sum rounds separately.
2. The program takes the camera axis from the W components in VU data rows
   1008–1011. For a vertex it starts with the translation and accumulates X,
   Y and Z in order. The fog loop can scale this axis first, as described in
   [V-PS2ALL-FOG](#v-ps2all-fog).
3. For perspective, the program puts **one on the left** of its multiply by
   the depth scale (`0x006b8d58–0x006b8dd0`). It multiplies that result by
   the quotient in Q, then adds the depth shift. The Q written with ST
   goes through a separate multiply by one. Using the stored STQ value
   to compute Z can change the answer.
4. For the parallel shadow camera, the program scales the four depth
   coefficients individually (`0x006f59d0–0x006f59e8`). The direct loop
   adds the shift to the translation **before** transforming a corner
   (`0x006f69a8–0x006f69f0`). Q stays at one.
5. FTOI4 produces four fractional bits. In the GIF's packed XYZF2 format
   the next stage keeps integer Z and F. The game uses a 16-bit depth
   range within the 24-bit Z field. See the [VU manual, p. 76](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=76)
   and [EE User's Manual, PACKED XYZF2, p. 154](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md#L13023-L13026).

The [VU manual, §2.2](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=25)
describes truncation. Its [multiply-add notes](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=89)
specifically warn that operand order can matter even for a factor of one.
[Console measurements](https://fobes.dev/ps2/detecting-emu-vu-floats)
demonstrate the effect. The manual alone does not specify the lost carry
or every low bit of division. [F-MUL, F-ADD-ALIGN, F-MADD-STAGES and F-DIV](fp_semantics.md)
give the arithmetic model, its sources and limits.

[The shared constants](../src/render/vu1_projection.h) use the CPU's
value operations. [The shader arithmetic](../src/render/shaders/vu_float.hlsli)
uses integer steps for the products, sums and divisions that feed mesh
depth and fog. This keeps [Direct3D's floating-point rules](https://learn.microsoft.com/en-us/windows/win32/direct3d11/floating-point-rules)
from choosing a different last bit. It covers the ordinary finite values
seen here. The shader does not simulate VU flags or accumulator overflow
latches. XY positioning, lighting, texture filtering and the rasterizer
remain separate accuracy questions.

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
  colour * surface.diffuse * max(0, -N . at)` (up to four directional). `N` is
  the normal (morph target 0, +0x18) as V-PS2ALL-NORMALS gives it, through the
  matrix of V-PS2ALL-LIGHT-SCALE. Local lights add the contributions below.
  `at` is the light frame's LTM `at` axis, not normalized (0x004a0128); the surface
  ambient and diffuse are the material's +0xc and +0x14.
- Each RGB channel is `min(light, 1) * material colour * unit`, truncated
  (V-PS2ALL-COLOUR-TRUNC); alpha passes through unlit. `unit`, the GS colour of
  1.0, is 128.1 for a textured draw and 255 otherwise (the school's plain walls,
  flags 0x7b): the bridge 0x004a0e00 scales the material colour by 128.1 / 255 /
  255 (0x3b011b50) when PRIM's TME is set in the draw's primitive word (gp -
  0x4f30, bit 0x10), by 1 / 255 (0x3b808081) when not, and alpha always by 128.1
  / 255 / 255 (0x0049cab0).
- The cap is the programs': the school entrance floor's program 0x0075a900
  loads 255 at 0x0075ad20, caps the accumulated channels with `MINIi` at
  0x0075ad50 and multiplies by the material vector from VU address 1019 at
  0x0075ad70; the stock programs 0x006b5e90 and 0x006b8d40 and the UV-transform
  program 0x0074eb80 do the same.
- The school's main pass: ambient (0.7, 0.8, 1.0), one directional light (0.9,
  1.0, 1.0) along (0, -0.707, -0.707); materials ambient 0.65, diffuse 0.5.

Captures of the reference run about 1.27 times
brighter than the console's output (the 2D date banner and dialogue box, from
the game's own palettes, measure 1.24 to 1.35 times ours). Doubling every colour
(prelit bytes as GS colours) gave walls 40% too bright and contradicts the
bridge's 128.1 / 255 / 255. UNVERIFIED: the hallway's brightness after the cap,
the specular coefficient (unused here).

### Light usage in SLUS-21621

**Point lights and both kinds of spotlight are unused in NTSC-U 1.00**
(2026-12-17). RenderWare includes the calculations, but the game only
supplies ambient and directional lights. Pools of light on surfaces can
also come from prelit vertex colours and textures, including the dormitory
light maps described under V-PS2ALL-MATFX.

**Creation.** `p3fes-tool inspect --callers 4947c0` finds four calls to
`RpLightCreate` and no references to it as a function pointer. The
constructor writes object type 3 at +0, its argument as the subtype at
+1 (0x00494818) and the flags at +2. The light writer 0x0049ff10 reads
the subtype at 0x0049ff1c. Its branches at 0x004a00d8 through 0x004a010c
distinguish soft spot (0x82), hard spot (0x81), point (0x80), ambient
(2) and directional (1).

| Constructor call | Source | Result |
|---|---|---|
| 0x00197b7c | Startup 0x00197350 | Ambient, stored at gp − 0x4c48 |
| 0x00197bd0 | Startup | Directional, gp − 0x4c44 |
| 0x00197c74 | Startup | Directional, gp − 0x4c40 |
| 0x00494624 | Light reader 0x00494580, called by the clump reader at 0x004927d0 | Subtype from the file |

**Model files.** The clump reader takes its light count from the second
word of its 12-byte structure. The light reader at 0x00494618 through
0x00494628 extracts bits 16 to 23 of the sixth word of the light's
24-byte structure. The low byte supplies the flags at 0x004946dc.
`p3fes-tool census` now records both the sum of the declared counts and
the light chunks it finds independently in [census.json](census.json)
under `assets.renderware_clump_light_count` and `assets.renderware_lights`.
The 2,090 clumps declare three lights in total. All three chunks have
subtype 2 and flags 3. The offsets below are bytes from the start of the
named file to the light chunk header.

| File in DATA.CVM/FIELD/PACK | Offset | Type |
|---|---:|---|
| F001_000.FPC | 607544 | Ambient |
| F006_014.FPC | 857428 | Ambient |
| F013_003.FPC | 1085228 | Ambient |

**Changes during play.** The world insertion routine 0x0049c3d0 reads
the subtype at 0x0049c3f4 and separates local lights (at least 0x80)
from the global list. Of its 29 calls, three use the lights just created
at startup, 24 pass the results of the three getters 0x00198560,
0x00198570 and 0x00198580, and two come from RenderWare callbacks
0x0049b760 and 0x0049bbf0 for existing lights. The latter callback runs
when a clump joins a world. Across the 16 functions that call the getters,
no store changes a light's subtype. The byte writes to +2 change flags.
The setter 0x004944b0 writes colour and a private flag at +3.

**Draw checks.** In the original settings the headless Tartarus walk
through present 4250 recorded 251,073 lit mesh draws. The Answer through
present 6020 recorded 55,404. The three counters `ps2all_point_lights`,
`ps2all_spot_lights` and `ps2all_soft_spot_lights` were zero in both runs.
These are samples. The creation, asset and world insertion checks are
the basis for the build-wide finding. There is no game scene identified
for a visual test of local lights.

### V-PS2ALL-LOCAL

The atomic setup from 0x004a07c4 to 0x004a08bc follows the sector ties at
+0x64. It visits a light once, requires flag 1 and compares the distance
from its position to the world sphere at +0x2c against the sum of radii.
For sectors, 0x004a42c0 calls 0x00499ca0 with 0x004a3f20, which requires
flag 2. The sector list starts at +0x40 and each link points to a light
at +8. The native binding deduplicates without touching guest visit stamps.
0x0049ff10 limits the list to 124 quadwords including four for the inverse
matrix. Points cost two, spots three. The draw list allocates a separate
constant block only on draws with local lights.

The loops in 0x006b5e90 start at 0x006b64e8 (point), 0x006b6660 (hard
spot) and 0x006b6850 (soft spot). They use the post-skin position and normal.
For inverse object basis B, let s be the reciprocal length of B's at row.
The vector D points from the vertex to the lamp in object space. With
q = 1 / length(D), light radius R (+0x14) and normal N, diffuse intensity is
`max(0, dot(N,D)) * max(0, q - s/R)`. A coincident vertex contributes zero.
For a spot, A is the frame's at axis through B times s. The cone value is
`c = s * minusCosAngle - dot(A,D) * q` with minusCosAngle from +0x28.
Type 0x81 rejects negative c. Type 0x82 multiplies by
`max(0,c) / (s * (1 + minusCosAngle))`. The VU multiplies all four
components of the spot direction by s, including the threshold. The scaled
fixture exposed this difference. Alpha is unchanged.

`inspect --vu-programs` enters the original light dispatch loop at
`ILWR.w vi3,(vi2)` and stops when it reaches the next light. It checks
RGB for six vertices, three scales and three light types in all 62 PS2All
programs. All 10,044 channels agreed within 0.001 before quantization.
`run --selftest graphics` checks two sectors sharing a spot on a scaled
atomic. `run --selftest render` draws one tile per PS2All upload. Each
tile checks the GPU result for a point, both kinds of spot and an excluded
cone, with the skinned variants moving the vertices into place first.
These checks use controlled inputs because the game leaves the local
light paths unused. Degenerate cones remain unverified.

### Normals, colour and scale (from the reference machine)

- **V-PS2ALL-NORMALS** The programs read the normal from the instance data as
  integers (`itof0`) times I = 1/128 (0.0078125, program 1927 at 0x006f8d60),
  blend it through the skin's weighted bones and light with it as it is: no
  renormalization. Fitted to the kicked colours over 6.5 million vertices,
  trunc(n * 127) / 128 leaves 1,896 skinned and 148 unskinned vertices off by 2
  or more, against 50,961 for trunc(n * 128), 94,749 for round(n * 127) and
  101,249 for the normalized float normal. The instancer (0x004a1a10 to
  0x004a1a54) multiplies by 127.0, converts with `cvt.w.s` and stores the low byte,
  so a component beyond the byte wraps and one beyond a word becomes -1 or 0: on the
  disc only garbage normals do (203 vertices of F009_006.FPC and F014_003.FPC). A
  geometry without normals gets zeros. `ps2all_record` stores that byte / 128 (a
  world sector's is already a byte); the shader and model do not normalize.
- **V-PS2ALL-COLOUR-TRUNC** The programs convert the colour with FTOI0, which
  truncates. Shader and model truncate. With the bridge's scale of 128.1 every
  matched colour and alpha of the Tartarus sample below is exact (56,720 vertices);
  a scale of 128 leaves 12,381 colours one step low.
- **V-PS2ALL-LIGHT-SCALE** The programs light in object space: a light's direction
  goes through the inverse of the atomic's LTM (VU1 quadwords 976 to 978; the
  lighting set-up 0x004a06c0 calls RwMatrixInvert 0x004c32a0, the transpose for a
  matrix flagged orthonormal) and is scaled by s (quadword 979.w), so an evenly
  scaled atomic is lit as if unscaled. s is the reciprocal length of the inverse's
  at row (0x004a074c to 0x004a0798), 1 for a matrix flagged orthonormal: 0.9022 for a
  character with rows 0.9499, 0.9022 and 0.9023 long, 0.692 for a statue scaled
  0.692. The shader's normal matrix is the inverse's transpose times s, whose dot
  with the world direction is the program's. **Observed** (the code and
  `run --vu-dump-constants`).

### V-PS2ALL-FOG

The camera update at `0x004eec20` selects the end distance. When the word at
`gp - 0x41dc` is set, it uses the camera's far plane (+0x84). Otherwise it
uses the driver's distance at `gp - 0x41e0` (written by `0x004d7ff8`).
At `0x004eee04–0x004eee3c` the EE subtracts the fog plane (+0x88) and divides
−255 by that range. The binding uses the EE arithmetic for both steps.
`MeshTransform::colour_unit` carries the fog enable, end and scale in Y, Z
and W. The product of end and scale is the fog origin.

The geometric rule is a linear fade from 255 to zero. Where the operations
round depends on the loop. The object test at `0x004a064c–0x004a06a8` sets
bit 1 of the byte at pipeline data +0x28 for clipping. The bridge reads
this choice at `0x004a10b4–0x004a10d4`.

- **Direct perspective.** At `0x006b9eb0–0x006b9fc0` the program multiplies
  each W coefficient by the fog scale before the transform, then divides
  the scale by the resulting W. It clamps W between the origin and the
  origin plus 255 before subtracting the origin. Replacing this quotient
  with one divided by camera depth also changes some depth values.
- **Clipped perspective.** At `0x006baf88–0x006bb010` and
  `0x006f2890–0x006f2920` the program divides one by unscaled W. It
  multiplies W by the scale, subtracts the origin and clamps to 0–255.
  This order applies to the original corners in that loop too.
- **Direct parallel.** At `0x006f69b0–0x006f6a50` the scaled translation
  already includes the subtraction of the origin. The three scaled axes
  contribute afterwards. The result is clamped to 0–255.

The [model](../src/render/vu1_model.h) and [vertex shader](../src/render/shaders/vu1_ps2all.hlsl)
discard the fractional part of F before interpolation. With the fog bit
set, the pixel stage then mixes in FOGCOL ([R-FOG](render_rules.md),
[GS User's Manual, §3.5](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md)).
The render selftest uses a triangle at camera depth 3, fog plane 0, end 9,
depth scale 261 and shift 0. The direct loop gives Z 87 and F 170. The
clipping loop gives Z 86 and F 169. Both start from the same geometry.
In the parallel case the two bones translate equally in opposite directions.
With a camera translation of 6.5, depth scale −17.6 and shift 255, the result
before conversion is 122.999992. Blending the two transformed positions or
adding the shift last gives 123. The correct packed depth is 122 and F is 42.
473,463 of 529,570 meshes are fogged in the Journey run to the lobby.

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
- At `0x006f8de8–0x006f8e80` and `0x006f6748–0x006f67e0` the program blends
  the matrix entries in weight order, with the weight on the right. It then
  transforms the vertex once, starting with the blended translation. Moving
  the corner once per bone and blending the positions changes where the
  products round. This matters for both a moving character and its shadow.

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
  TEX1, not the render states (0x004a0eb4, 0x0049ca50). The first two bridges set
  them only when the raster changes (0x004a0e74, 0x00472304); in 560,000 draws with
  the raster unchanged (Tartarus, The Answer, the lobby) they already held the
  texture's own values.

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
  0x00473210). The programs accumulate translation, then right times u
  and up times v (0x0075b668 and 0x0075d790). The shaders take these rows
  directly, so animating either matrix leaves cached vertices unchanged.
- **Dual** (4, 6): the program draws the triangles again in the GS's second
  context (the packet at 0x00473090: PRIM 0x258, that is CTXT, ABE, TME and IIP,
  FGE from the pipe data; TEX0_2, TEX1_2 and CLAMP_2 of the second texture;
  ALPHA_2 the slot's +0x28; TEST_2 the slot's +0x38 with TEST_1's depth test;
  FOGCOL the slot's +0x30; ZBUF_2 the depth buffer) with the second texture
  (effect 4: slot 0 +0; effect 6: slot 1 +0x40) and the second coordinate set
  (through the matrix at +4 for effect 6). A geometry with one set gives it to both
  passes: its pipeline (0x00469d60 picks 0x1100d) unpacks the set as V2-32, which
  fills z and w with x and y, and the program reads the second set there. The
  binding records a second DrawMesh with the first pass's vertex colours. Only the
  ST values change (0x006ec870). The dormitory's second textures are light maps (`f007_002_k1`
  to `k3`, source alpha over) and shadow maps (`f007_001_shadow01`); the
  school's draw the lobby's floor emblem and the light on the entrance's floor
  and lockers (reference frames 13:03 and 15:05). 82,649 dual passes in the
  Journey run. With one set: the drifting red haze over the lounge's floor in The
  Answer's first fight (`f230_002effect_02`, additive, from present 24,872 of
  `answer_text.txt`).
- **Bump maps** (1, 3). 0x0046c5b0 and 0x0046d6f0 take the bump frame at
  slot +0, the texture at +4 (falling back to the material texture), and the
  product of the floats at +0xc and +0x10 as coefficient b. 0x006c7eb8 and
  0x006e01d8 rotate the normal into this frame, then add
  `N.xy * b * min(1 - far*q, 0) / (far - near)` to the first ST. The
  shader applies the corresponding offset before perspective division. The
  first sample contributes Cs × (1 − As) and the offset sample adds Cs × As
  (0x0046c7e4 and 0x0046c818). Effect 3 takes a third pass with the environment
  at slot +0x40. Blending in a real draw is unverified. The census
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
coefficient. `VSEnvironment` and its variants replace the coordinates and scale the colour
(`vu1_model.h` `ps2all_env_st` and `ps2all_colour`; `run --selftest render`
checks four cases). The programs scale the normal as V-PS2ALL-NORMALS says, lit or
not (0x006d6ec0, 0x006d78e8). UNVERIFIED: that the input buffer's colour is the lit
colour before the clamp (the lighting stage writes it back as floats).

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
  per RwIm3DRender call. Its callback chooses the program and the binding draws the
  triangles with the selected mesh shader, unlit: the vertex colour times the fixed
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

### 2D strokes and text

The callback sets at 0x006b5710, 0x006b5860 and 0x006b59b0 select bridges at
0x0046fdd0, 0x004709e0 and 0x00471470 respectively. They index their program
pairs by camera projection. The brush colour rows are two bases with their
horizontal deltas. Each channel has a GS scale of 128/255 for a textured
brush. Untextured strokes and fills use full RGB.

- PS2stroke's instancer 0x0046f400 reads position, path normal and distance
  from each 24-byte point. 0x00738ee8 expands the two edges by the width
  with inset, and uses distance divided by path length for colour and UV.
- PS2font's instance callback 0x00470780 jumps to 0x00470200, which advances
  the string and overwrites the initial pen position. The observer saves
  these two inputs. The bridge looks up each glyph in the font's own
  character map and metric list. 0x0073d158 draws a quad with the glyph's
  UV rectangle and brush colour along the line of text. The native draw
  omits the duplicate strip corners that separate glyphs.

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

The Journey, presents 31,900–31,904, selected the quad upload `0x005cb8e0`
via `0x0077b1fc`. Numbering corners in callback order, the emitted strip
is 0, 1, 3, 2. The first two set ADC to start a new strip without drawing.
The triangles are 013 and 312, including the original last vertex on each.
The other sprite paths have different inputs and retain their own topology.
See the [EE manual, packed XYZF2 and XYZ2](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md)
and [GS §§3.2.6–3.2.9](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md).

The callback selection at 0x0047bf80 and 0x00476030 distinguishes matrices,
positions, constant and per-particle size and angle, shared or per-vertex
colours and two or four UVs.

0x00478520 and 0x00479900 select their batch program with the same test.
0x00478520 supplies centre and size for sprites. 0x00478684 computes
one quarter of the raster dimensions times the reciprocal view window.
0x005ca8f0 multiplies this by size, and 0x005ca918 and 0x005ca930 apply
the negative and positive offsets before perspective division. The sprite
shader uses this scale in normalized camera coordinates. 0x00479900
takes corners expanded by the EE callbacks.

The PS2PTank node at 0x0047a710 takes the atomic from the parameter block,
the texture and colour from the first material, and the upload identity
from driver +0xf8. 0x0077b400 to 0x0077b4e8 reduces the angle in turns. A
second lane starts a quarter turn earlier. Both lanes evaluate the same
odd polynomial in the folded phase, with terms through degree nine.
`VSParticleRotated` and `particle_cos` use these coefficients. The GPU
check covers sprite extents and a quarter turn. The offline checks cover
material modulation in eight programs, opposite corners in five, and
six angles in each of the four rotating programs. The less common cluster
layouts and exact edge clipping remain unverified in play.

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
  four cycles after issue (FCSET's and FSSET's too), Q seven (RSQRT 13).
  - **V-VU1-STALL** An instruction waits for each *field* of a VF register it
    reads, four cycles after the instruction that writes it; Q, P, I and ACC are
    never waited for (ps2tek, "VU Pipelining"). Some programs are timed to the
    cycle: the quad tanks 0x005cb8e0 and 0x005ccb60 start the next corner's
    division four pairs before they multiply by the last one's Q, and the face
    tests read an OPMSUB's flags with an FMAND exactly four pairs later.
  - **V-VU1-BRANCH** A conditional branch in the pair right after an integer
    operation reads the register's old value; the flag tests (FMAND, FCAND, ...)
    are exempt (VU User's Manual 3.4.8). PS2fill relies on it: its loop lowers
    the output address by one vertex and compares it with TOP in the next pair,
    which writes all N vertices (0x00741470 at pairs 116, 135, 154 and 173,
    0x007437c0 at 111, 130, 149 and 168). A branch waits for an ILW's register.
- **GIF:** XGKICK's output is decoded (PACKED, REGLIST and IMAGE). Q is 1.0 at
  each GIFtag, PRE counts only in PACKED mode, and with NLOOP 0 only EOP does.
- **UNVERIFIED** (documented as indeterminate or not read in a primary source): V2
  unpack fills z and w with x and y, V3 takes w from the next element, STMOD 3, a
  filling write's extra quadwords, the EFU (computed in double precision) and
  RNEXT's generator. Not modelled: an XGKICK that waits for the one before it.

**Offline workflow.** `inspect --vu-programs` reassembles the original
instructions for each census row. It starts the machine at a known arithmetic
loop with synthetic registers, vertices and constants, and stops before
the next stage. This isolates lights, both texture transforms, dual STQ,
bump and reflection passes, the three brush paths, particle calculations
and Im2D coordinates and colours. Three checks hold the machine to V-VU1-STALL
and V-VU1-BRANCH on the programs that depend on them: a whole PS2fill batch, the
first corner's STQ of the perspective quad tanks, and the flags each face test
reads after an OPMSUB. The Im2D checks cover two- and
three-vertex batches, both with and without texture modulation. A failed check gives
the upload and loop entry in `data/local/reports/inspect.json`. GPU checks
in `run --selftest render` exercise the compiled shaders separately.

**The comparison.** `run --vu-check` captures the upload at invocation,
before the next program can overwrite slot zero. It compares kicked vertices
with the C++ shader model for draws with the same upload in this or the
previous draw list. The queue can transfer a frame after its present.
Candidates must be within one pixel on each axis and 0.5% in q. The score
uses position, q, colour and UV to distinguish shared corners and MatFX
passes. Colour and UV counts depend on that pairing. The check compares
fog only with FGE on and compares UV after dividing ST by q for textured
STQ vertices. For otherwise equal perspective candidates the closer Q wins.
A parallel camera gives every vertex Q = 1. Two successive poses can send
identical XY, colour and integer Z while their fog differs. The checker
therefore keeps the four input W coefficients (VU data rows 1008–1011) at
each kick. Among tied parallel mesh candidates it prefers the one from the
same view before using the nearest Z to separate layers. This compares
the camera input independently of the fog result.

It also compares triangles with all three corners in the raster. A program
leaves a rejected face undrawn (ADC) and the renderer culls it (R-MESH-CULL), so
a triangle only one of the two draws is a difference. A strip's joint can leave
undrawn a triangle that another kick draws, and that is not. The other way
round, each vertex of a triangle the renderer draws in the raster must be at a
place some kick of its own or the next present was.

The checker identifies the triangle by its three packed corners, colours and
available texture coordinates before testing size and facing. When more than
one triangle fits, it checks the neighbouring triangles in the strip, allowing
for zero-area joints that the native list omits. A new kick can restart the
strip in either order. Some meshes contain both sides of the same surface.
If culling is enabled, the last corner is the same and the first two are
swapped, the two copies cover one visible triangle. This requires the same
mesh in the same draw and exact agreement in XYZ, Q, UV, RGBA and fog.
`faces_two_sided` counts these completions. The checker records drawn and
suppressed completions separately. A visible surface with only suppressed
completions still fails.

Intact particle strips match one unused four-corner quad each, so three
overlapping effects in a batch stay separate even when their corners coincide.
The first two corners of each such strip are excluded from triangle completions.
Clipped strips still go through the general comparison.

**Depth and fog counters.** `depth_difference` and `fog_difference` include
all pairs selected by the proximity search, even outside the raster.
`depth_difference_inside` and `fog_difference_inside` count the pairs whose
kicked coordinates are inside the target. Each program also reports
`depth_off_inside` and `fog_off_inside`, including differences of one unit.
These counters do not measure the final depth test or pixel colour.

**Edges outside the picture.** The game can split a triangle at a boundary
just beyond the screen, creating a corner which the native vertex stream
does not contain. If it is within a pixel of the old endpoint, the ordinary
search can pair the two. `guard_intersections` checks these pairs separately.
It retains the original histograms and the same matching tolerances.

- The camera setup at `0x004eeef0–0x004eef6c` adds five to each integer
  half extent and computes its reciprocal. At 640 × 448 the right edge is
  X = 645. [CLIPw, VU manual p. 73](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=73)
  tests the scaled coordinates against W. The distance is the game's
  choice, independent of the instruction.
- For a perspective mesh using the clipping loop, the checker reconstructs
  triangle edges from the positions after skinning. It follows the
  centred transform at `0x006ef168–0x006ef1c0` and `0x006f12b0–0x006f12e8`.
  Near and far clipping come first, then the two Y planes, then the two X
  planes. Each cut uses the surviving segment. For endpoints A and B with
  opposite signed distances to a side plane, the program forms
  `(A × dB − B × dA) × (1 / (dB − dA))` before projection
  (`0x006f20b8–0x006f25d8`, also `0x006bb300–0x006bb638`). Products and sums
  round at each step.
- Each of the two frames has an index of cuts by packed Q. A nearby
  original vertex can belong to another triangle or even another frame.
  For a point with a different Q from its original match, the checker
  requires the same program, camera axis and exact X, Y and recorded Q.
  Only then does it calculate depth and fog from the intersection's W and
  compare them with the packed output. `original_depth_off`,
  `original_depth_off_by_one` and `original_fog_off` count differences
  against the nearby vertex. `depth_off` and `fog_off` count differences
  against the intersection. This covers cuts of native triangle edges.
  It does not rebuild the whole clipped polygon or verify the Direct3D
  rasterizer. The extra work runs in `p3fes-tool` only.

The run fails (`vu1check::failures`) when nothing was compared, when a vertex
in the raster is unmatched or differs in colour or ST, when a triangle or a
shader vertex has no counterpart, and when the machine met something it does not
know. Vertices the programs' clipping makes, outside the raster or on the near
plane, do not count.

Use `--vu-check-from N --vu-check-every K --vu-check-length L` for L
presents every K starting at N. L defaults to 12 with a minimum of 2.
The first present supplies the previous draw list. The reference machine
also runs during the short lead-in to each sample. `worst_presents` names
the largest colour and fog differences. `--vu-dump-constants` records
the constants from a mismatching draw for diagnosis.

#### Strip joins at the clipping boundary

An index is a reference to a mesh vertex. Repeating an index allows the
game to join triangle strips without drawing a surface between them.
For example, in `A A B B` both triples have zero area. There is still
an edge from A to B. Sony describes the shared vertices of a
[triangle strip](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md#L2421-L2425)
and the distinction between [advancing the queue and drawing a face](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md#L3258-L3266).
The reason to keep that edge for comparison comes from the game itself.

- In SLUS-21621 the position instancer at `0x004a1430` tests bit 0 of
  the mesh header at `0x004a14d8`. The strip branch at `0x004a2058`
  selects a two-vertex overlap. On the indexed path, `0x004a1508–0x004a1514`
  obtains the index stream. The loop at `0x004a16bc–0x004a16f8` reads a
  16-bit index and copies the three position components. Repeated indices
  pass through this loop.
- The stock perspective program transforms the positions and tests them
  at `0x006badb0–0x006bae20`. Its clipping code loads successive corners
  at `0x006bb090–0x006bb0a0`. For a crossing at the top, the signed
  distances feed [DIV](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=127)
  at `0x006bb358`, [MULAbc](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=112)
  at `0x006bb370`, [MSUBbc](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=100)
  at `0x006bb378` and [MULq](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=107)
  at `0x006bb390`. This gives an edge intersection before the final
  perspective divide. The same sequence for the other sides ends at
  `0x006bb478`, `0x006bb560` and `0x006bb650`. The affected texture
  transform programs end the corresponding calculations at `0x0074d808`,
  `0x00759818` and `0x00759900`.
- [The bridge](../src/system/rw_pipelines.cpp) keeps both endpoints of a
  repeated-index triangle's nonzero edge for the diagnostic observer. It
  records them at mesh creation, since a later use of the same geometry
  can require clipping. They carry model positions and any bone inputs.
  The draw list associates them with the current transform, including
  the first draw, before a GPU buffer is cached. The GPU receives the
  same triangle list as before.
- [The checker](../src/diagnostics/vu1_compare.cpp) applies the draw's bone
  matrices where needed and runs the same edge calculation as for drawable
  triangles. Ordinary edges in both candidate frames have priority.
  `guard_intersections.strip_joins` counts matches available only from
  joins. `join_original_depth_off` counts those where the nearby vertex had
  a different depth, and `join_original_depth_off_by_one` the subset off
  by one. These are subsets of the original counters. Z and fog never
  select an intersection. See the [replay results](render_accuracy_audit.md#the-218-off-screen-depth-comparisons).

**Samples, 2026-12-22.** Three presents per window, original settings. Vertices
and triangles are counted individually. No sample reported an unsupported VIF
operation or instruction, and all three passed.

| Input | First, interval, last present | Matched | Unmatched | RGB off by more than 1 | UV off by more than 0.0001 | Triangles, of them undrawn | Shader vertices looked for |
|---|---|---:|---:|---:|---:|---:|---:|
| `tartarus_walk.txt` with card seed `user-20261209` | 4230, 500, 4250 | 56,580 | 536 | 0 | 0 | 16,038, 7,424 | 13,547 |
| `answer_text.txt` | 3600, 300, 6020 | 30,491 | 840 | 0 | 0 | 9,894, 3,966 | 9,480 |
| `answer_text.txt` | 7000, 600, 17210 | 708,818 | 7,424 | 32 | 155 | 354,747, 159,143 | 298,864 |

Every unmatched vertex and every colour or UV difference lies outside the
raster. Both draw the same side of every triangle compared, and every shader
vertex looked for was kicked. The GS depth is within 1 for 97% to 99.97% of the
vertices and never off by more than 31. A pair is chosen among the vertices at
one place by whether all its values agree first: a figure's seams put several
vertices with different UV within a pixel. No local input script reaches a 2D
path fill, so PS2fill is checked offline only. No run had point or spot lights.

**Earlier results, The Journey to present 24,500 (the dormitory at night).** 24,501
VIF1 transfers, no VIF code unhandled, no program past its instruction limit.
The original report grouped entry indices 0, 1282, 1365, 1779, 1837,
1858, 1927 and 1948 by PC alone. The same PC can occur in several uploads,
so its upload attribution was unreliable. Of 6,742,625 vertices kicked,
6,490,692 matched.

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

- **Clipping accounts for many unmatched vertices.** They lie on the near plane
  (q = 1/100 for the camera 0x00c36880) or just outside the screen (window x
  645, y -5): the programs split triangles crossing the near plane or the guard
  band into new vertices, which D3D11's clipping does not make. Most in that sample were entry 1837's (174,359, 13% of its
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

**Open.** The earlier run found about 4,400 large differences at seams,
31,364 unmatched vertices at entry 1121 in The Answer, and no matches for
entries 1282 and 1365. The new samples did not exercise those three
continuations. A fresh capture using upload and entry is needed to
attribute them reliably.
