# Persona 3 FES renderer accuracy audit

**NTSC-U · SLUS-21621 v1.00 · Windows x64 · 25 December 2026**

Source revision `477a3d7eb1e2d9581dc99d93293bc025d128d542`. All 11 files and 4,828 lines under [src/render](../src/render) reviewed. Research only. No code, generated sources, game files, settings or reference catalogue changes.

**After the audit.** The original findings, line numbers and measurements below describe that revision. See the [renderer fixes](#follow-up), the [depth and fog investigation](#follow-up-on-one-unit-depth-and-fog-differences) and the [resolution of all 218 off-screen cases](#the-218-off-screen-depth-comparisons).

## What to take away

**The strongest evidence of a picture difference is at the final display step.** The game has the PS2 combine neighboring rows to steady the picture on an interlaced television. The PC output rescales one image. Even perfectly drawn artwork can therefore look sharper or shimmer differently. Keep the clean progressive image available for comparing earlier drawing stages.

**The PC can also choose a different texture pixel depending on the graphics device.** All 163 built-in checks passed on both the NVIDIA card and Microsoft's software renderer. When I compared their complete test images, 1,046 pixels differed by more than one color level. All fell on the boundaries of the same repeated checkerboard. The result is reproducible. Its effect in a game scene remains unproven.

**The three main game runs reached 59,132 pictures in total.** The Answer passed the sampled comparisons. The Journey flagged 18 particle triangles in [pictures 31,900–31,904](#isolation). The checker can associate one corner with several triangles, so the visible effect remains open. The Tartarus walk flagged one rejected triangle. None of the possible positions in its report covers a pixel center at the original resolution.

**Two other differences matter most at edges.** The PC keeps extra precision when placing 3D textures and does not apply the original grid of sixteenths to projected mesh positions. Either can change individual pixels on small lettering, fine patterns or nearly overlapping surfaces. Both deserve a closer comparison before changing the math.

| Order | Finding | What a player might notice | Certainty |
|---|---|---|---|
| 1 | [Display merge](#a1) | Different fine horizontal detail throughout play | Missing operation, game state observed |
| 2 | [Device-dependent texture boundaries](#a11) | One-pixel seams or shifts on repeated artwork | Measured on the synthetic test card |
| 3 | [Particle comparison](#a2) | A stray effect, or a false alarm in the checker | Failed comparison, visual outcome open |
| 4 | [Texture precision](#a3) | Fine patterns or transparent fringes shift slightly as the camera moves | Different math on a common path |
| 5 | [Triangle placement and depth](#a4) | Thin cracks, edge movement, the wrong overlapping surface winning | Different math, measured vertex differences |
| 6 | [Distance filtering](#a5) | Distant signs, floors or walls sharpen or soften at a different distance | Game modes match, level transitions uncertain |
| 7 | [Shared graphics memory](#a6) and [readback](#a7) | A reused picture, mask or shadow comes from the wrong place | Specific limitations, triggering cases partly unproven |
| 8 | [Lighting and shading](#a8), [pixel rules](#a9) and [optional filters](#a10) | Smaller color changes and differences in less common effects | Mixed evidence, itemized below |

**Reading the evidence.** A *present* is a completed game picture. A *draw* can contribute many triangles to one picture. A *mesh* is a collection of those triangles. A *vertex* is a corner. A *skinned* mesh moves with an animated skeleton. The PS2's VU1 is a small processor that transforms those corners. The Graphics Synthesizer (GS) fills in the pixels, keeps track of which surface is in front, and sends the finished image to the TV.

A *shader* is the PC graphics program doing part of that work. A *texture* is a picture used on a surface. A *texel* is one pixel of that picture. UV coordinates select a spot in it. A *render target* is an image the game is drawing into. RGB means red, green and blue. Alpha can control transparency or mark where a later draw may appear. Depth or Z tells the renderer which surface is closer. A register is a numbered hardware setting. Hexadecimal numbers such as `0x005cb8e0` let developers find specific locations in this version of the game.

I separated what the disc contains, what a play sequence used, what the source actually computes and what a viewer could see. “Observed” means a run, file comparison or calculation below supports it. “Conditional” means the code has a specific limit and I could not establish that a normal scene crosses it. An untested feature is not counted as a defect.

[Disc checks](#disc) · [Findings](#findings) · [File-by-file review](#files) · [Run results and coverage](#runs) · [Hardware reference check](#pictures) · [Sources](#sources)

<a id="disc"></a>

## How the game was identified and checked

The read-only source was `D:\fes-recompilation\Shin Megami Tensei - Persona 3 FES\Shin Megami Tensei - Persona 3 FES (USA).iso`. The [target record](supported_target.json) gives SHA-256 `f8b76ae4e9b9078410571947f2acbe25e4790b0314e9e58c08c69e3ac46f090f`. That is the project's recorded fingerprint. I did not rescan the entire 4,594,302,976-byte disc or the full executable.

I read the volume descriptor in sector 16, checked the 2,243,312-sector size and located `SLUS_216.21` in the disc directory at sector 2,228,615, length 9,096,860. Its first loadable segment begins 128 bytes in, maps 9,096,320 file bytes at game address `0x00100000` and covers the addresses below. To repeat an address check, start at `2,228,615 × 2,048 + 128 + (game address − 0x00100000)` bytes into the ISO. The corresponding extracted file offset omits the sector term. Game addresses below use hexadecimal.

| Disc check | Result | What this establishes |
|---|---|---|
| [VU upload index](vu_code.tsv), [program identities](../src/render/vu1_programs.h#L31-L76) and `inspect --vu-programs` | 118 of 118 indexed uploads agreed with the extracted executable and the recorded instruction hashes. 543 upload chunks, 123,879 instruction pairs. Largest individual read 16,240 bytes. | The programs being compared are from this build. This does not prove their replacements implement every branch. |
| Pointers in the program tables reported by the inspector | 166 of 166 slots agreed directly on disc. 90 distinct uploads referenced there, 28 outside that subset. | Several slots select the same program. A program outside those tables can still be used. |
| Font data at `0x006a28f0` and environment constant at `0x006b5150` | All 128 halfwords used by the [1,024-texel font fixture](../src/diagnostics/run_selftest_render.cpp#L1125-L1142) and all four lanes of the environment constant agreed. | Good anchors for the lettering and reflection paths. A single font sample cannot establish all fonts or all palette changes. |
| Additional 256-byte windows at 26 renderer-facing code and data addresses | All agreed with the extracted executable. Addresses listed below. | Ties the [binding notes](graphics_bindings.md) and local inspection to this ISO. Byte identity by itself says nothing about a function's meaning. |
| 24-byte headers of all 645 standalone TMX files located via the [disc index](disc_index.tsv) and [TMX reader](../src/install/assets.cpp#L52-L71) | 580 used 8-bit indices and 65 used 4-bit indices. All used 32-bit palettes, none advertised smaller distance versions of the image. | Indexed images are essential. The result applies to standalone TMX files, not every RenderWare texture. |

<details>
<summary>Additional addresses checked directly against the ISO</summary>

`00351a10`, `003b3f90`, `0046b510`, `00478c54`, `00479fe0`, `0047a710`, `0049cab0`, `004a06c0`, `004a0e00`, `004a1140`, `004a2790`, `004a29d4`, `004c9ad0`, `004d47f0`, `004d75a0`, `004d8794`, `004de0a0`, `004dfdd0`, `004e1060`, `004ec1d8`, `004edba0`, `004efd70`, `004f01d8`, `004f1e40`, `006b4ee4`, `0077ef80`.

</details>

I also used the project's existing disc census for embedded assets. The [texture table](texture_formats.tsv) totals 2,612 four-bit and 5,825 eight-bit images with 32-bit palettes, six eight-bit images with 16-bit palettes, seven direct 24-bit and 27 direct 32-bit images. Those rows include the standalone set. The separate [RenderWare chunk index](renderware_chunks.tsv) records 10,231 native texture chunks, 7,435 geometries and 50 worlds. A native *texture* is different from a native *geometry* that would need a special mesh reader.

The [material census](renderware_material_effects.tsv) records 321 environment effects, 60 dual layers, 357 texture transforms and 463 transformed dual layers. No bump material was identified. These are records in indexed assets, not counts of frames or calls. They explain why getting two layers and moving textures right takes precedence over speculative bump mapping. The [movie index](movies.tsv) also supplies real 640 × 448 content such as `P3CT001_01.SFD`. The renderer receives decoded pictures. Codec and timing accuracy before that point are outside this directory.

### What the original programs actually do

I counted specific instruction types in seven targeted ISO ranges, using the [decoder's fields](../src/recompiler/vu.cpp#L24-L99) and the [VU User's Manual](https://www.manuallib.com/download/VU-USER-MANUAL.PDF) entries for FTOI0, FTOI4, CLIPw, DIV and XGKICK. Each row starts at an upload header. “First ×16” is the address of the first instruction **pair** with that conversion. “Clip reads” counts FCEQ, FCAND, FCOR and FCGET. Immediate data in the lower half of a pair was excluded. These are static counts, including alternative branches.

| Upload | Use | Integer conversions | ×16 then integer | First ×16 | Clip tests | Clip reads | Divisions | Sends to GS |
|---|---|---:|---:|---|---:|---:|---:|---:|
| `005cb8e0` | Particle quad | 12 | 13 | `005cbb58` | 12 | 4 | 12 | 2 |
| `005cd980` | 2D | 3 | 3 | `005cda50` | 0 | 0 | 0 | 1 |
| `006b5e90` | Parallel mesh | 32 | 31 | `006b6c88` | 35 | 46 | 17 | 8 |
| `006b8d40` | Perspective mesh | 46 | 45 | `006b9bb8` | 40 | 49 | 75 | 12 |
| `006f8b10` | Animated mesh | 46 | 45 | `006f9c60` | 40 | 49 | 75 | 12 |
| `00756e80` | Two transformed layers | 33 | 30 | `00757dc8` | 44 | 50 | 60 | 4 |
| `0077b260` | Rotating sprite | 0 | 8 | `0077b660` | 8 | 2 | 4 | 1 |

All counted ×16 conversions included X, Y and Z. Some also included the fourth component. This supports investigating conversion order, clipping and the number of output strips. It does **not** identify every converted value as a screen position. The [tool's packed vertex reader](../src/diagnostics/vu1_machine.cpp#L705-L784) and the [project's instruction analysis](vu1_programs.md#L177-L218) connect those operations to actual output. The [EE manual](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md) explains the upload and packed transfer formats.

<a id="findings"></a>

## Findings and how to verify them

<a id="a1"></a>

### A1. The final picture omits the console's vertical blend

**Confirmed on both story routes.** The last display state in both long runs was `PMODE=0x8067` and `SMODE2=1`. Both read circuits were on in interlaced field mode. Both started at display position (636, 50) and read page 140, a 640-pixel-wide 32-bit color buffer. The first read a 2,560-clock × 448 rectangle with horizontal magnification four, starting at image row 0. The second read 2,560 × 447 starting at row 1. Within the overlap they address neighboring rows of the same picture.

[Sony GS §§5.2.2–5.2.3 and PMODE](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) specify a fixed blend here. MMOD selects the register value, SLBG selects the second circuit, and ALP is 128 on a scale where 255 means fully opaque. That is about half of each row. The ordinary drawing blend uses 128 for full strength, a different scale. A white horizontal rule next to black therefore contributes roughly mid-gray in the overlap. The last line needs separate border handling.

The [vertical blank handler](../src/system/graphics.cpp#L2015-L2040) updates both circuits. [Display selection](../src/system/graphics.cpp#L335-L359) counts the flip once, which is appropriate. [Present submission](../src/system/graphics.cpp#L254-L269) and [execution](../src/render/renderer.cpp#L2436-L2465) carry one rectangle. [Presentation](../src/render/renderer.cpp#L1985-L2052) and the [final shader](../src/render/shaders/gs.hlsl#L502-L577) sample that one image and resize it to 640 × 480 at 1×. A resize changes its mix from row to row. It cannot reproduce a separate, fixed two-source operation. [R-PRESENT](render_rules.md#L194-L207) acknowledges the omission.

**What to verify next.** Keep the project's [progressive 4:3 requirement](../DESIGN.txt#L432-L440). Compare the same static text or locker slats before resizing, with the display mix, and after resizing. Check the first and last rows separately. Combining rows within a single picture does not require weaving two different moments together. A TV, capture device and online video can each add further processing. The exact amount of visible softness remains unmeasured.

<a id="a2"></a>

### A2. A particle path fails the comparison, with a counting ambiguity

**Observed diagnostic failure.** The Journey run reached the requested picture count and returned exit 1. Its only reported failure concerned upload `0x005cb8e0`, selected through the slot at `0x0077b1fc`. This is a partial batch of camera-facing quadrilaterals. The disc upload contains 275 instruction pairs in two chunks. It performs explicit clip tests. The [offline arithmetic check](../src/diagnostics/vu1_programs.cpp#L283-L321) covers part of the texture calculation. It does not prove which triangles survive.

| Quantity for this upload | Result |
|---|---:|
| Particle draws in the sampled lists | 5 |
| Drawing vertices matched to the PC model | 24 of 24 |
| Texture coordinates outside tolerance | 0 of 24 |
| Identified triangle completions marked as suppressed by VU1 | 16 of 16 |
| Expected on-screen corners checked in the reverse direction | 54 |
| Corners without a matching emitted position | 0 |
| PC triangles flagged as drawn only on the PC | 18 |

The first example was mesh 206 near (328.56, 180.50), Q about 0.00124952. The counters have different denominators. The PS2 can send a corner while suppressing the triangle it would complete, for example to join two strips without connecting them. This is the ADC flag in [packed XYZF2/XYZ2](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md). [The reader](../src/diagnostics/vu1_machine.cpp#L705-L784) tracks this distinction.

The [native builder](../src/system/rw_pipelines.cpp#L888-L1025) splits a four-corner particle into triangles 012 and 023. [Shader selection](../src/render/renderer.cpp#L217-L234) and [particle projection](../src/render/shaders/vu1_ps2all.hlsl#L121-L166) rely on PC clipping. They do not reproduce every original suppress-draw flag. Meanwhile, the [checker](../src/diagnostics/vu1_compare.cpp#L171-L256) can mark **every** matching candidate in two adjacent pictures. A single completion increases its forward count once. The reverse check counts each marked list triangle separately. A non-drawing corner can also satisfy the corner-presence check [before it is excluded from color matching](../src/diagnostics/vu1_compare.cpp#L259-L278). The 16 and 18 counts can therefore coexist. The comparison cannot tell which pixels were actually written.

**What to verify next.** Pair each effect once by frame, batch and four corners. Compare the covered area of both triangles together, including the alternate diagonal, then compare the actual color and depth writes inside that area. Check strip restarts and the suppressed corner first. Only a remaining coverage difference would justify changing particle rejection. A blanket change to back-face culling could remove valid effects.

<a id="a3"></a>

### A3. Most 3D textures skip a precision step that 2D already implements

**Confirmed arithmetic difference.** A surface carries two texture coordinates and a distance factor, called S, T and Q. The GS drops the lowest eight bits of each floating-point mantissa before it uses these values. The [GS manual §§3.4.4 and 3.4.10](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) describes the loss of precision and the division by Q. The disc's perspective programs and the [projected texture calculations](vu1_programs.md#L177-L218) establish its relevance here.

[The 2D vertex shader](../src/render/shaders/gs.hlsl#L86-L108) clears those bits. [The 3D shader](../src/render/shaders/vu1_ps2all.hlsl#L151-L220) instead puts zeros and one in that channel and supplies unrounded texture coordinates for Direct3D's perspective interpolation. [The pixel shader](../src/render/shaders/gs.hlsl#L298-L327) takes the separate coordinates for meshes. Its masked reciprocal is bypassed for the mesh sample position. Reconstructing Q for the distance filter cannot restore the missing rounding. Reflections and transformed layers also feed this alternate path.

**An example small enough to check by hand.** Take a constant depth of 400, horizontal coordinate 0.625 and a 256-pixel texture. Q is 0.0025 and S is 0.0015625. Clearing eight low bits of their single-precision forms gives approximately 0.0024999976 and 0.0015624762. Dividing gives 0.62499106. In sixteenths of a texture pixel, the integer part is 2,559. The direct coordinate gives 2,560. With the half-texel offset, the horizontal blend weight changes from 7/16 to 8/16. This demonstrates the sensitivity of the arithmetic. It is an illustrative input, not a claim about a particular pixel in a capture.

The [C++ model](../src/render/vu1_model.h#L32-L86) and the comparison recover coordinates **before** GS texture sampling. A perfect vertex match could miss this difference. Even for 2D, masking a PC reciprocal and using zero for a zero denominator are approximations to the [reconstructed divider](https://github.com/aap/libgpu2/blob/master/src/txm_div.c). No on-screen zero denominator was established.

**What to verify next.** Compare the disc program's packed S, T and Q and the four exact texture samples for one slowly moving floor, one thin mask and one reflected layer. Keep precision loss in its original order. Rounding the final color cannot correct which texel was read.

<a id="a4"></a>

### A4. Mesh edges and depth can land on a different side of a boundary

**Position.** The PS2 places pixel centers at whole window coordinates and vertices on a grid of sixteenths. It includes a top or left edge through the sample and excludes a bottom or right edge. See [GS §§2.4.3–2.4.4 and 3.2.9](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and [Direct3D rasterization rules](https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-rasterizer-stage-rules). The [2D shader](../src/render/shaders/gs.hlsl#L86-L108) applies the sixteenth grid and the half-pixel shift for Direct3D. [Mesh projection](../src/render/shaders/vu1_ps2all.hlsl#L151-L166) has the shift but hands Direct3D a continuous projected position. The game's FTOI4 conversions truncate after scaling by 16. Offsets, division and clipping must be accounted for before comparing that result.

For example, a positive left edge at 10.03125 becomes 10.0 when truncated to sixteenths. It includes the sample at 10. Leaving the fraction intact excludes that sample. This is enough for a one-pixel edge difference. Adjacent triangles that share an identical edge can still fit together perfectly.

**Clipping and facing.** The game has separate face-test programs and sends new corners along clipped edges. The PC uses [Direct3D depth clipping and winding](../src/render/renderer.cpp#L588-L608) and [per-mesh state](../src/render/renderer.cpp#L1707-L1745). The [input bridge](../src/system/rw_pipelines.cpp#L557-L581) and [program table](../src/render/vu1_programs.h#L29-L76) carry different parts of that decision. The table's `face_tests` bit does not independently force triangle rejection. Native clipping at the camera is sensible, but equivalence at the game's wider clipping boundary or on thin faces is unproven. The [original program analysis](vu1_programs.md#L113-L131) also flags that boundary.

**A concrete exception in Tartarus.** The sampled walk returned exit 1 for one face the VU emitted and the PC model classified as rejected. It belonged to skinned program `0x006f8b10`, entry 1927, mesh 87. That entry had 136,485 matches, no missing vertices, 43,124 associated face completions and 22,075 suppressed. The reported corners were (309.1, 229.7), (308.2, 230.0), (308.4, 227.6).

There is unusually strong evidence about this example's visibility. [The report](../src/diagnostics/vu1_compare.cpp#L206-L239) prints the original window corners to one decimal. I enumerated every multiple of 1/16 within ±0.05 of each printed component, including both possible rounding ties. The six components admit 2 × 2 × 2 × 1 × 2 × 2 = **32 combinations**. For each triangle I tested the integer centers in its bounding box with the three signed edge products, counting even points on an edge as inside. Areas ranged from 0.9355 to 1.1192 square pixels. **Zero combinations cover a pixel center.** For ordinary single-sample triangles this particular rejection loses no filled pixel at 1×. This conclusion does not extend to PS2 edge antialiasing, higher resolutions, other triangles or the particle case.

**Depth.** The [packed vertex reader](../src/diagnostics/vu1_machine.cpp#L705-L747) handles integer GS depth, including the shifted packed XYZF2 field. [The CPU model](../src/render/vu1_model.h#L32-L58) retains floating depth. [The pixel shader](../src/render/shaders/gs.hlsl#L379-L398) uses [round-to-nearest-even](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-round), except for exact constants. For perspective meshes [it recomputes depth from interpolated camera distance](../src/render/shaders/gs.hlsl#L441-L445). Parallel meshes use a linear value. Both clamp to 65,535, fitting the game's observed Z16S target. The [reconstructed GS calculation](https://github.com/aap/libgpu2/blob/master/src/txm.c#L533-L566) drops fractional bits. The exact internal interpolation rules are less certain than the integer vertex format.

The Journey had 1,063,245 vertex-depth differences rounding to one unit and 72,614 rounding to two or more, including five in the 64+ bin. These totals include off-screen matches. **They are not counts of incorrectly hidden pixels.** One unit can change a greater-than-or-equal test or a second pass on the same surface. A 32-bit depth carried in a single-precision float also loses unit steps above 2²⁴. Exact integer clears avoid that limitation. I found no reason to widen the game's normal 16-bit mesh calculation based on this hypothetical case.

**What to verify next.** Check a stationary foreground silhouette, a near-plane crossing and two layers that should have equal depth. Record each original packed corner, the sample centers inside both triangles and the depth test outcome. Separate differences caused by clipping from those caused by rounding, and separate both from large differences outside the picture.

<a id="a5"></a>

### A5. The game's six filter settings agree, but the distance calculation is approximate

A *mipmap* is a smaller copy of an image used far away. *Bilinear* filtering blends four neighboring pixels of one copy. *Trilinear* filtering also blends two adjacent copies. Switching too early can blur a wall. Switching too late can make it sparkle in motion.

I followed the six mode targets in the ISO jump table at `0x007bccc0`. Each case clears TEX1 bits 5–8 and selects the following magnification and minification values. [The two helper functions](../src/system/graphics.h#L26-L28) reproduce every combination in this table. [GS §3.4.12](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) defines the numbers.

| Mode | Game case | MMAG / MMIN | Within one level | Between levels |
|---:|---|---|---|---|
| 1 | `004d7178` | 0 / 0 | Nearest | Base only |
| 2 | `004d718c` | 1 / 1 | Bilinear | Base only |
| 3 | `004d71a4` | 0 / 2 | Nearest | Nearest level |
| 4 | `004d71bc` | 1 / 4 | Bilinear | Nearest level |
| 5 | `004d71d4` | 0 / 3 | Nearest | Blend |
| 6 | `004d71ec` | 1 / 5 | Bilinear | Blend |

**Important qualification.** The GS permits different choices within a level for enlargement and reduction. [Draw constants](../src/render/gs.h#L79-L97) and [sampling](../src/render/shaders/gs.hlsl#L210-L244) share one switch for both. All six cases above fit. A mixed combination set by a different game routine would not. No such draw was established.

[The binding](../src/system/graphics.cpp#L1698-L1714) decodes signed K in sixteenths, the power of two for L, the fixed-level flag and the level count. The [renderer](../src/render/renderer.cpp#L1301-L1310) accepts levels 0 through 6 and [uploads authored levels](../src/render/renderer.cpp#L1109-L1152). The [shader](../src/render/shaders/gs.hlsl#L272-L285) clamps a per-pixel floating logarithm, picks the nearest level or blends in sixteenths. The [reconstructed Sony model](https://github.com/aap/libgpu2/blob/master/src/txm.c#L453-L514) approximates the logarithm and calculates one value for a group of up to 16 pixels. This suggests a possible boundary difference. The manual supplies the formula but leaves uncertainty about the low bits of the hardware calculation. It also cautions about very small levels.

**Evidence of use.** The local draw sample contained 146 textured mesh draws with multiple levels. [The known Classroom 2-F reflection](README.md#L751-L755) uses four levels, bias −4 and a 64 × 64 base image. That earlier observation explains why the no-mipmap result for standalone TMX art cannot be generalized. The best check is to follow this window during the documented camera turn, comparing level, weight and stability on both sides of a transition.

<a id="a6"></a>

### A6. Reusing a picture as a different kind of graphics memory has limits

**Confirmed implementation limits, scene impact conditional.** The PS2 stores color, depth and textures in shared memory. Two labels can refer to the same bytes even when their pixel coordinates differ. The renderer deliberately keeps separate [PC surfaces](../src/render/renderer.cpp#L104-L149). This works for matching formats. It needs a specific conversion when the game changes the meaning of an address.

1. **Color versus depth.** [Target selection](../src/render/renderer.cpp#L1556-L1590) changes the interpretation of a word. [The lookup](../src/render/shaders/gs.hlsl#L177-L205) still fetches the same X and Y. For an equal base page and stride, [GS §8.3.1](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) puts color CT32 (0,0) in block 0 and depth Z32 (0,0) in block 24. Block 0 of Z32 begins at (32,16). Reading a Z32 page as CT32 therefore requires different coordinates even at the first pixel. [The existing reinterpretation note](render_rules.md#L208-L216) correctly describes the byte order but leaves this address difference unresolved. This particular use is unconfirmed in play.
2. **Index formats.** T8H, T4HL and T4HH use the top byte or one of its halves in a 32-bit word. The target path recognizes those. Ordinary T8 or T4 reads of the same memory require a different block layout and do not enter that indexed target branch. CT16 and CT16S also have different page orders. The verified conversion in [gs_layout.h](../src/render/gs_layout.h#L25-L119) handles the game's special **uploads**. An ordinary 16-bit shadow drawn and read in its own format is not evidence of a defect.
3. **Target lifetime.** [Creating a target](../src/render/renderer.cpp#L2193-L2205) replaces the logical resource. Two handles cannot generally observe overlapping pages of each other's storage. Check for an actual producer and consumer with overlapping addresses, differing pitch or differing format before implementing a new mapping. A shared page number alone does not establish that the game needs the old contents.
4. **Palette size.** A palette translates small indices into colors. [GS §3.4.7](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) allows 256 entries for 32-bit colors and 512 for 16-bit colors. [Palette storage and upload](../src/render/renderer.cpp#L1311-L1337) stop at 256. [The offset](../src/system/draw_list.h#L171) is eight bits and the [lookup](../src/render/shaders/gs.hlsl#L192-L196) wraps at 256. With 16-bit colors a GS start index of 16 selects entry 256, which would alias entry 0 here unless the binding already moved the active palette down. Six indexed assets in the census have 16-bit palettes. None of the sampled local draws had a nonzero palette offset. Those six assets alone cannot prove use of an upper bank.

The current high-byte masks, 24-bit preservation and specific 4/8-bit upload conversions have much better support than a general claim that every pair of memory formats is interchangeable. The next check is to trace the address, format and rectangle at both ends of one real effect, keeping the project's [native binding requirement](../DESIGN.txt#L345-L390).

<a id="a7"></a>

### A7. A recorded image read can finish without returning any pixels

**Confirmed missing operation, unproven player impact.** A game can ask to read an image back after drawing into it. [GS §4.2.2](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) describes a local-to-host transfer. The game's read lock at `0x004de0a0` is observed by [rw_raster_lock](../src/system/graphics.cpp#L1014-L1035). Its command carries a handle and dimensions. [Execution](../src/render/renderer.cpp#L2375-L2393) only increments a counter. The [public read routines](../src/render/renderer.h#L121-L133) can retrieve pixels for tools, but that command does not invoke them or supply a destination for the game. The lower-level [store-image function remains a documented stop](graphics_bindings.md#L667-L678).

A read of a newer GPU picture could leave the CPU with an older copy or hit that stop. The sampled last-frame counters do not establish a read occurred earlier or that any consumer saw stale data. Confirm the next real read lock against the requested kind of resource, rectangle, level and destination. Preserve the stop if the meaning is unknown. Counts alone are insufficient.

Two other project requirements affect whether the game can observe up-to-date pixels. I compared the first 128 bytes of each routine listed here with the ISO, along with the sizing helper at `0x004db200` and display function at `0x004f94e0`. All eight windows agreed.

- **Waiting for results.** [DESIGN section 4](../DESIGN.txt#L424-L430) requires preserving guest waits. The [DMA sync at 0x004faec0](../src/system/graphics.cpp#L835-L841) and [graphics sync at 0x004f99d0](../src/system/graphics.cpp#L1928-L1936) record waits and return ready. [The renderer](../src/render/renderer.cpp#L2503-L2506) does nothing at a wait command. The first retained picture in each run had three waits. The order of later GPU draws is preserved. Guest access to an earlier result is a separate guarantee. Establish whether a caller needs a returned value or completed read before adding any costly synchronization.
- **Direct changes to image memory.** [The design](../DESIGN.txt#L404-L409) calls for noticing writes to texture memory. [Unlock at 0x004dece0](../src/system/graphics.cpp#L1130-L1155) copies explicitly written levels into the draw list. [Residency at 0x004efa00, called from 0x004f1780 and 0x004f02e0](../src/system/graphics.cpp#L1207-L1246), checks the contents of other levels when requested. There were 300, 149 and 61 residency uploads respectively. I found no general page-write tracking in this path. A later direct change bypassing both routes could leave a cached image stale. No specific stale game texture was established.

Three related checks matter when diagnosing lost graphics.

- **Drawing from the current picture.** [The scratch copy](../src/render/renderer.cpp#L1564-L1589) avoids reading and overwriting the same surface. [The distortion binding](../src/system/graphics.cpp#L1371-L1379) deliberately keeps several masks looking at one undistorted backdrop. Its identity is the handle. It resets at the next command list or when another scratch copy replaces it. [Create, destroy and upload](../src/render/renderer.cpp#L2193-L2240) and [clear](../src/render/renderer.cpp#L2393-L2424) can change the image while that identity survives. Two distinct effects on the same handle in a single list could reuse an obsolete picture. No such sequence was demonstrated. Invalidating after every mask would break the intended sharing.
- **Missing resources.** At [draw setup](../src/render/renderer.cpp#L1545-L1611), a textured state with handle zero can proceed as a solid draw. A missing nonzero texture or palette can return false and [increase the skip count](../src/render/renderer.cpp#L2426-L2434) without identifying the missing item in a device error. A missing texture upload destination can also [return early](../src/render/renderer.cpp#L1289-L1314). These are diagnostic blind spots. All three rendered routes recorded zero skipped renderer draws.
- **What the renderer never receives.** [Native geometry](../src/system/rw_pipelines.cpp#L388-L419) and [certain immediate 3D primitives](../src/system/rw_pipelines.cpp#L1162-L1173) have limits in the upstream bridge. The [binding notes](graphics_bindings.md#L667-L678) identify native PS2 geometry and Im3D points and lines. A complete downstream draw count cannot certify those inputs. No corresponding skips appeared in these routes. Treat wait and program markers as ordering or diagnostic information under the [native design](../DESIGN.txt#L345-L390). Hardware packet processing does not belong in the game renderer.

<a id="a8"></a>

### A8. Lighting and material behavior have strong, uneven evidence

**Common cases.** [VU program analysis](vu1_programs.md#L218-L398), the [shader](../src/render/shaders/vu1_ps2all.hlsl#L180-L220) and the [C++ color model](../src/render/vu1_model.h#L137-L173) agree on the main order. Start with baked-in vertex color, add ambient light and the positive part of each light's angle to the surface, cap that sum, apply material and unit factors, then truncate the result. The surface direction keeps its original length after animation. Normalizing it would change brightness. The small alpha factor of 128.1/128 corresponds to the game's material setup at `0x0049cab0`. All matched alpha values landed in the zero-difference bin on the three routes.

- **Moving characters.** The [bone setup](../src/render/renderer.cpp#L1492-L1508) rearranges three rows per bone. The [shader](../src/render/shaders/vu1_ps2all.hlsl#L252-L278) and [model](../src/render/vu1_model.h#L87-L116) use up to four weights, translate positions, leave translations out of normals and do not divide by the surviving weight total. This fits the [matrix cache at 0x0046b510](vu1_programs.md#L517-L566). Invalid indices are ignored and a zero weight sum restores the original pose. That last fallback still lacks a corresponding disc example.
- **Lights with a position.** There is space for four directional and 60 local lights. [The radial and cone calculations](../src/render/shaders/vu1_ps2all.hlsl#L45-L80) agree structurally with [the CPU model](../src/render/vu1_model.h#L119-L136). They distinguish point, hard spotlight and soft spotlight, with zero contribution at zero distance. The ISO includes the light loops, for example near `0x006b64e8`, `0x006b6660` and `0x006b6850`. The offline checks exercise parts of them. The fresh route counters for all three kinds were zero. Verify light selection, ordering, radius, coincidence with a vertex and the exact cone boundary in an actual lit room before declaring them complete.
- **Reflections and second layers.** The [environment formula](../src/render/vu1_model.h#L174-L181) agrees with the disc vector at `0x006b5150`. The reflection uses the transformed normal, scaled and offset into the texture. The [second layer and UV analysis](vu1_programs.md#L399-L514) supports a second draw and a separate pair of coordinates for the dual pass. The routes exercised reflections, transformed coordinates and dual draws. Bump offsets are implemented but the census has no known material. Its C++ formula divides by Q and the shader uses the algebraic equivalent with camera distance. A zero or exceptional divisor is outside that equivalence.
- **Brushes, particles and rotation.** [Brush code](../src/render/shaders/vu1_ps2all.hlsl#L224-L250) treats fill bounds, stroke displacement and glyph coordinates separately, in line with [the model](../src/render/vu1_model.h#L60-L85). [Rotated sprites](../src/render/shaders/vu1_ps2all.hlsl#L133-L150) use the folded polynomial associated with `0x0077b400`, not an arbitrary replacement sine. The dedicated particle and sprite entries are unlit and use perspective. A parallel quad may fall through to the general mesh path. The model relies on the caller setting the lighting flag appropriately. Only the quad case in A2 was seen in the sampled particle comparisons. Stroke, font and rotated sprite input layouts need separate live evidence.

**Numerical limit.** The [VU manual §2.2 and conversion instructions](https://www.manuallib.com/download/VU-USER-MANUAL.PDF) and [Direct3D floating-point rules](https://learn.microsoft.com/en-us/windows/win32/direct3d11/floating-point-rules) do not promise the same rounding, exceptional values or division results. [FXC compilation](../CMakeLists.txt#L252-L289) optimizes the shader. Ordinary dot products, reciprocal square roots and interpolations can differ from a sequence of VU instructions. The C++ model also uses host floats. An algebraic match and the excellent in-picture color results justify keeping the common path. They do not prove bit identity, and no claim about a specific fused instruction is made without its generated shader instructions.

<a id="a9"></a>

### A9. Several pixel rules look correct, two sources disagree, and a small bias can change a test

[The CPU fragment model](../src/render/gs.h#L135-L280) and [the GPU pipeline](../src/render/shaders/gs.hlsl#L289-L439) implement the same basic order. Texture and fog determine the incoming color. The source alpha test selects possible writes. Destination alpha and depth can reject those writes. Then come blending, dithering, range handling, format conversion and masks. [Sony GS §§3.4.6–3.9.5](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) is the main reference. The following cases are particularly easy to misread.

| Rule | Audit result and why it matters |
|---|---|
| Palette and alpha expansion | Each tap looks up its color before blending. CT24 supplies TA0. In CT16 the stored high bit selects TA0 or TA1. With AEM enabled, an all-zero CT16 word becomes transparent. Black with the high bit set still selects TA1. CT32 keeps its own alpha. This agrees with §3.4.6 and the [driver defaults](render_rules.md#L104-L119). See A6 for palette capacity. |
| Texture arithmetic | MODULATE uses 128 as the neutral factor. DECAL takes texture color. Both highlight modes add vertex alpha to the modulated color, and their alpha equations differ. With texture alpha disabled the original alpha survives. Results saturate before the final framebuffer clamp or wrap. The sampled real draws used MODULATE. The other modes rely largely on controlled checks. |
| Transparent fragments | KEEP, color-only, depth-only and RGB-only write sets agree with §3.7.2. RGB-only preserves destination alpha on CT32. It acts as color plus alpha on CT16. This difference matters when later passes use the high bit as a mask. |
| Destination alpha | CT32 and CT16 test the stored high bit. The current code lets CT24 pass either way, as §3.7.3 specifies. The [reconstructed memory model](https://raw.githubusercontent.com/aap/libgpu2/master/src/memif.c) can reject CT24 with DATM clear. Keep the documented rule pending direct evidence for that combination. The normal display buffer was CT32. |
| Depth | NEVER, ALWAYS, GEQUAL and GREATER and the independent write mask match §3.7.4. A zero ZTE disables comparison and normally prevents writes in this implementation. Sony explicitly warns against that setting. The valid no-test combination is ALWAYS with writes masked. Renderer-owned exact clears are a separate case. All sampled local draws enabled the test. |
| Blending | The selected subtraction stays signed, then multiplies, shifts right by seven and adds the last term. For example, a difference of −1 times 64 shifts to −1, so adding 1 gives 0. Rounding the product toward zero instead would give 1. PABE gates blending on the source high alpha bit. CT24 destination alpha is taken as 128. |
| Storage | The signed 4 × 4 dither matrix is used for 16-bit color before clamp or low-byte wrap. CT16 keeps five high bits per color and one alpha bit. FBA sets the alpha high bit subject to the write mask. The expanded CT16 representation lets framebuffer mask positions correspond to the preconversion channels, as §3.9.5 requires. CT24 and Z24 writes preserve the unused high byte. |

**One correction to the precision claim.** [The shader](../src/render/shaders/gs.hlsl#L294-L303) adds 1/64 before truncating each interpolated color, alpha and fog value. [R-COLOUR-ROUND](render_rules.md#L81-L89) describes this as protection for a constant. It also affects genuine slopes. A channel changing from 0 to 1 over 128 pixels reaches 127/128 at sample 127. The extra 1/64 makes that value exceed 1. Simple truncation gives 0, the current expression gives 1. An alpha comparison against 1 can flip. [The reconstructed setup](https://github.com/aap/libgpu2/blob/master/src/pcalc.c) and [fraction removal](https://github.com/aap/libgpu2/blob/master/src/txm.c#L533-L551) support checking both positive and negative slopes. This is a demonstrated math difference, with no identified scene showing a visible hole. The GPU interpolation error for perfectly constant values also deserves protection.

**Fog is a documented disagreement.** The manual's §3.5 uses a complement of 255 minus F. [The renderer](../src/render/shaders/gs.hlsl#L344-L349), [its CPU model](../src/render/gs.h#L202-L208), [the reconstructed fog unit](https://github.com/aap/libgpu2/blob/master/src/txm.c#L942-L955) and an [independent implementation report](https://github.com/PCSX2/pcsx2/pull/13844) favor 256 minus F with the combined sum shifted right eight. This keeps equal foreground and fog colors unchanged. Retain that choice provisionally. The coefficient itself is a separate issue. The Tartarus check recorded ten matched fog values in the 2–3 difference bin, at presents 4,332 and 4,433. It does not classify their visibility. Neither the vertex comparison nor an emulator screenshot could establish this game's exact final hardware fog color.

<a id="a10"></a>

### A10. Optional PC presentation changes must stay outside parity judgments

The original configuration is 1×, 4:3, one sample, one texture tap setting, FXAA off, no replacement art or intermediate game frames. I did not use enhancement results to judge PS2 accuracy. [Filters](../src/render/filters.h), [resolution changes](../src/render/renderer.cpp#L954-L1060) and [widescreen placement](../src/render/wide_layout.h) are separate from the baseline. These are the principal risks when comparing enhanced output.

- **Smoothing.** Anisotropic filtering follows the stretched footprint of a pixel on an angled surface and changes the choice of detail level. [The shader](../src/render/shaders/gs.hlsl#L247-L286) switches to footprint width when enabled. The normal game path uses Q. Only eligible bilinear mesh textures use this filter. [FXAA](../src/render/shaders/gs.hlsl#L532-L560) smooths contrast in the displayed image, including text, while preserving the game surface.
- **Extra coverage samples.** [Direct3D forced sample count](https://learn.microsoft.com/en-us/windows/win32/api/d3d11_1/ns-d3d11_1-d3d11_rasterizer_desc1) supplies 4 or 8 coverage samples. [The shader](../src/render/shaders/gs.hlsl#L461-L496) shades once, tests depth at each covered mesh sample and writes 2D over all samples. [Resolution to one image](../src/render/renderer.cpp#L954-L962) averages RGB, keeps alpha from sample zero and takes depth from sample zero. This protects high-byte indices but can leave an edge's color, mask and depth describing different portions of the pixel. The [GS supplement §2](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual_Supplement.md) specifies a different edge-alpha operation called AA1. I found no corresponding GS AA1 control in the renderer state and no evidence in these captures that the game requires it. Optional MSAA cannot establish AA1 support.
- **Resizing.** At higher resolutions, target sampling uses rational horizontal scaling, nearest representative pixels on mode changes, additional rounding offsets and special placement for some rectangular strips. These rules intentionally keep tile seams and interface elements stable. [The final resize](../src/render/shaders/gs.hlsl#L561-L577) caps the downsampling grid at 4 × 4. A much smaller output window is an approximation to a full area average.
- **Placement.** [Grouping](../src/render/wide_layout.h#L50-L77) uses a six-pixel gap and changes behavior above 1,024 draws. At 1,025, unassigned screen layers stretch and other unassigned items center. At 1,024, grouping still runs. [Art, ownership, depth and side thresholds](../src/render/wide_layout.h#L169-L211) can make a moving item change groups. No PS2 document defines a correct widescreen placement for this 4:3 layout.
- **Clipping risk.** [Position, movie and cover anchors](../src/render/renderer.cpp#L1631-L1651) alter the item's origin or zoom. [The scissor rectangle](../src/render/renderer.cpp#L1685-L1704) uses the wide viewport mapping for those anchors, with normal vertical scale. For example, at 1× a position anchor of 300 shifts an item's X by 100. Its local edge at X=120 becomes 220, while a viewport scissor at 120 becomes 160. This is correct for a screen-space clip and wrong for a clip meant to move with the item. Compare a partially clipped sliding panel and a cropped cutscene. Full-screen scissors do not demonstrate the problem.

The optional paths need their own acceptance criteria. None of the above justifies changing a 4:3 HUD to imitate a stretched online recording.

<a id="a11"></a>

### A11. The two PC renderers disagree at exact texture boundaries even when every built-in check passes

**Confirmed and reproducible on the existing synthetic card.** After each device's [self-test](../src/diagnostics/run_selftest_render.cpp#L1173-L1284), I compared the decoded RGBA pixels of its 640 × 480 `render_testcard.png`. I repeated the software then GPU sequence and got the same file fingerprint for each device on each repeat. The built-in card test only checks a few pixels and successful output. Both devices passed all 163 checks. The normal test command refreshes the existing local test card. The last run used the RTX.

| Comparison | Result |
|---|---:|
| Pixels compared | 307,200 |
| Identical | 302,405 |
| Different by at most one in the most affected channel | 3,749 |
| Different by more than one | **1,046** |
| Largest channel difference | **170** |

Every difference above one fell in the tinted, repeated, nearest-filtered checkerboard defined at [lines 1213–1215](../src/diagnostics/run_selftest_render.cpp#L1213-L1215). The game image is uninvolved in this example. The test stretches two copies of an eight-pixel-wide texture over 96 screen pixels, giving six screen pixels per texture pixel. The larger differences occur on exactly 15 columns, X = 518, 524, …, 602. Each is a boundary where the chosen square can switch. The plain and bilinear checkerboards, palette, blended discs, gradients, fog and crossing depth triangles had no differences larger than one.

**Why that pattern matters.** [The sprite expansion](../src/render/renderer.cpp#L1391-L1429) draws two triangles. [The shader](../src/render/shaders/gs.hlsl#L69-L108) interpolates S and T separately on them and [converts the result to a texture index](../src/render/shaders/gs.hlsl#L210-L237). An arbitrarily small shortfall at an exact boundary can choose the preceding square. All 1,046 large differences include at least one source row on the second triangle's side of the diagonal, and 1,029 have both contributing rows on that side. That localization strongly indicates interpolation or rounding at a texel boundary. It does not isolate a single hardware instruction.

For an independent arithmetic check I used `floor((x − 512) / 6)` horizontally and `floor((y − 32) / 8)` vertically in the unscaled image, alternating the two checker colors. I applied the declared tint and the [display resize](../src/render/shaders/gs.hlsl#L561-L577) at source row `(outputY + 0.5) × 448 / 480 − 0.5`. Fifteen different pixels touched an outer boundary, leaving 1,031 fully inside. On those 1,031 pixels the software renderer's blue channel was within one of the exact-coordinate result every time. The RTX reached that tolerance zero times. At output (560,153), the ideal blue and software value were 115, the RTX value was 30.

This is a **device-dependent rendering difference**, separate from the 3D coordinate bypass in A3. Ideal arithmetic does not tell us whether a real PS2 rounds a repeating slope up or down. Compare [Sony's sampling rules](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md), [James Lee's sprite analysis](https://lukasz.dk/files/gs-perfect-sprite.pdf) and the [reconstructed slope calculation](https://github.com/aap/libgpu2/blob/master/src/pcalc.c#L382-L453). The narrow pixel-grid special case at [renderer.cpp 2274–2281](../src/render/renderer.cpp#L2274-L2281) does not apply to this original-scale repeated sprite. In the 19 local captures only three textured 2D draws used nearest filtering and none used this explicit sprite primitive. No 1,046-pixel defect is claimed for a game scene.

**What to verify next.** Use the existing test card as a controlled example, inspect the two triangles before display resizing, and compare the boundary coordinates with a real nearest-filtered game draw. Determine which side of a texture boundary the PS2 takes before adopting a rounding rule. A global coordinate bias could move errors to other textures.

<a id="files"></a>

## File-by-file review

Line ranges refer to the revision at the top. This section accounts for the entire directory, including startup, presentation, the tool-side models and optional features. The numbered findings above carry the detailed evidence. For PC-only files the meaningful check is whether they preserve an identified game picture or change an original setting. A PS2 manual cannot specify a Windows PNG encoder or the layout of a new widescreen menu.

| File | Lines | Primary check | Result |
|---|---:|---|---|
| [filters.h](../src/render/filters.h) | 21 | Original defaults and allowed changes | Neutral defaults, optional AA differs from GS AA1 |
| [gs.h](../src/render/gs.h) | 280 | Format codes, shader constants and one-pixel model | Strong agreement on ordinary draws, model shares some assumptions with shader |
| [gs_layout.h](../src/render/gs_layout.h) | 119 | GS page addressing, converted uploads and font | All four single-page maps agreed |
| [png.cpp](../src/render/png.cpp) | 39 | Image dimensions, channel order and failure handling | No encoding defect found, capture stage matters |
| [renderer.cpp](../src/render/renderer.cpp) | 2,832 | Paths from draw list to display | Main limits in presentation, memory views, readback and clipping |
| [renderer.h](../src/render/renderer.h) | 178 | Public state, ordering and meaning of readbacks | Sound split between thread and caller, two descriptions can mislead |
| [shaders/gs.hlsl](../src/render/shaders/gs.hlsl) | 577 | Texture sampler, fragment math and display | 3D precision bypass, interpolation bias and single-source display |
| [shaders/vu1_ps2all.hlsl](../src/render/shaders/vu1_ps2all.hlsl) | 304 | Replacement for the game's vector processing | Common colors agree well, precision and clip rules differ |
| [vu1_model.h](../src/render/vu1_model.h) | 188 | Independent value of the reference calculations | Useful for comparing transforms, cannot certify final pixels |
| [vu1_programs.h](../src/render/vu1_programs.h) | 77 | Program identity, projection and variant selection | All referenced identities covered, execution coverage varies |
| [wide_layout.h](../src/render/wide_layout.h) | 213 | Enhanced composition, masks and anchoring | Optional heuristics, never a reference for PS2 framing |
| **Total** | **4,828** | | |

### Small files and interfaces

| Location | Checks, game evidence and limits |
|---|---|
| [filters.h 1–21](../src/render/filters.h#L1-L21) | A single settings value defaults to anisotropy 1, MSAA 1 and FXAA false. Allowed values are 1, 2, 4, 8, 16 for texture taps and 1, 4, 8 for coverage. [Application](../src/render/renderer.cpp#L2614-L2651) normalizes unrecognized counts to 1. The ISO's TEX1 modes remain in control when these features are off. See A5 and A10. |
| [png.cpp 1–39](../src/render/png.cpp#L1-L39) | The encoder accepts packed RGBA bytes, checks null, zero and large dimensions before narrowing to signed integers, passes four channels and releases the encoder allocation. It reports encode and file-write failures. It supplies no independent color correction. [The caller](../src/render/renderer.cpp#L2097-L2134) produced both 640 × 480 and 640 × 448 PNGs from the same game display in this audit. The [built-in PNG check](../src/diagnostics/run_selftest_render.cpp#L1108-L1123) also ran on both devices. |
| [renderer.h 1–87](../src/render/renderer.h#L1-L87) | A frame sink receives ordered callbacks on the drawing thread. Options distinguish GPU, WARP, captures, scaling, filters and replacement images. Counters separate commands, draws, uploads and skips. No emulated packet interface is exposed. Both devices reported the ordered-write capability. |
| [renderer.h 88–133](../src/render/renderer.h#L88-L133) | Settings are requested for the next list. Public reads wait for submitted work, with a callback exception to avoid waiting on the current list. A logical read returns one representative sample. A scaled read takes physical coordinates. The claim about raw storage needs care. CT16 color is returned expanded to four byte lanes, Z16 remains an integer and neither is a dump of the GS page layout. Width scaling is also nonuniform in wide mode. See A6. |
| [renderer.h 134–178](../src/render/renderer.h#L134-L178) | A last-picture request identifies a live target and rectangle. It is not an immutable copy of a past frame. For an exact frame, use the capture at the present command. The hash covers displayed RGBA at the chosen aspect and scale, including the wide path despite the 4:3 shorthand in the comment. Statistics and device-loss reporting are host diagnostics. |

### Pixel definitions, addressing and sampling

**[gs.h 1–78](../src/render/gs.h#L1-L78).** I checked the 13 named storage codes against [GS §§2.3–2.7 and TEX0](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and [PS2SDK register definitions](https://github.com/ps2dev/ps2sdk/blob/master/common/include/gs_gp.h). CT16S and Z16S share their channel widths with CT16 and Z16. That does not make their addresses identical. The depth code 10 in the game's target description becomes `0x3a` via [depth_psm](../src/render/renderer.cpp#L102). The 21 flags agree with the pixel shader. The draw block has 15 groups of 16 bytes, 240 total including padding. Both shaders declare the same field order, including the late vertical offset and the pixel-grid pairs, consistent with [HLSL packing](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-packing-rules). Unknown formats fall through to a broad default class, so validity depends on the producer.

**[gs.h 79–134](../src/render/gs.h#L79-L134).** Verified the texture-presence gate, indexed and packed flags, lesser of available and requested levels, independent depth write mask, exact clear override, 16-bit-only dither selection, blend selectors, fog channel order and wrap bounds. The effective TA0 comes from the draw state. The initializer on the constants alone does not establish the game's default. The shared filter and palette limits are in A5 and A6.

**[gs.h 135–280](../src/render/gs.h#L135-L280).** The model covers packing, all eight comparison functions, negative repeat, clamp, region clamp, bitwise region repeat, the four texture functions, fog, tests and final writes. Its one-fragment input already has a color and a depth. There is no independent triangle rasterizer, texture divider, clipping process or display model here. See A9 for the edge cases checked against Sony's rules.

**[gs_layout.h 1–57](../src/render/gs_layout.h#L1-L57) and [58–119](../src/render/gs_layout.h#L58-L119).** I evaluated the file's block order, alternating columns, row swaps, byte and nibble selection, then the inverse halfword and word offsets. I compared the formulas over one full 8 KiB page of each format against [Sony GS §8.3](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and the [independently maintained address tables](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/GS/GSTables.cpp#L18-L203). This used numerical tables only. No emulator image served as a visual reference.

| Format | Page dimensions | Units checked | Offset mismatches |
|---|---|---:|---:|
| PSMT4 | 128 × 128 | 16,384 half-bytes | 0 |
| PSMT8 | 128 × 64 | 8,192 bytes | 0 |
| PSMCT16 | 64 × 64 | 4,096 halfwords | 0 |
| PSMCT32 | 64 × 32 | 2,048 words | 0 |

The [driver conversion](graphics_bindings.md#L315-L333) uploads half width and half height at `0x004efd70` or `0x004f01d8`. The disc's glyph routine at `0x003b3f90` and the font table provide an independent game check. The “even texel” comment on line 35 can be misunderstood. An even **physical nibble address** selects the low half. Even X alone does not. For example X=0, Y=2 gives nibble 65. The code uses the correct address parity. Output packing uses linear index parity. Width and height are halved with integer division and missing bytes become zero. The page result does not cover every pitch, odd crop, padding rule or live overlap. No faulty valid game upload was identified.

**[gs.hlsl 1–135](../src/render/shaders/gs.hlsl#L1-L135).** Checked resource slots, semantics, 2D and mesh interpolation qualifiers, top-left alignment, extra-frame rectangular grid and ordinary 2D STQ truncation. Ordered views serialize overlapping fragment accesses, as specified by [Microsoft](https://learn.microsoft.com/en-us/windows/win32/direct3d11/rasterizer-order-views). That ordering cannot reconstruct a lost draw or an incorrect input coordinate.

**[gs.hlsl 136–288](../src/render/shaders/gs.hlsl#L136-L288).** Checked signed repeat, clamp and both region modes, level-relative bounds, palette lookups, packed depth expansion, TEXA and replacement views. For ordinary coordinates the shader uses signed truncation, a half-texel subtraction for bilinear and two horizontal blends followed by a vertical blend, each truncated. This is supported by [the reconstruction](https://github.com/aap/libgpu2/blob/master/src/txm.c#L169-L293) and [GS §§3.4.4–3.4.8](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md). The special handling beyond the signed coordinate range and the approximation to the reciprocal remain lower-confidence. A region or rounded-up texture extent can address outside a smaller PC texture. [Direct3D Load returns zero outside a resource](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-to-load), while neighboring PS2 memory depends on actual layout. See A3, A5 and A6.

**[gs.hlsl 289–460](../src/render/shaders/gs.hlsl#L289-L460) and [461–577](../src/render/shaders/gs.hlsl#L461-L577).** Traced the branch from flat or interpolated color through texture, fog, early rejection, destination tests, blend, dither, mask and depth, then the optional sample resolve, display clamp, FXAA and resize. A1, A3, A4, A9 and A10 explain the divergent paths. Display output forces opaque alpha, appropriate for viewing. Inspect the target itself for alpha-dependent shadow or masking errors.

**An extra disc check on blending.** I read the 6 × 6 table of 32-bit selectors at `0x0077ef80` using the [driver's factor order](graphics_bindings.md#L357-L365). Sixteen pairs carry the unavailable marker. Of the 20 usable expressions, 11 select source alpha, eight select destination alpha and one selects a fixed factor. For each I compared the source and destination coefficients of the GS expression against the requested factors at the four combinations of zero and full source and destination alpha. All 20 agreed. This checks the linear coefficients, including the additive case with FIX=128. It does not test intermediate integer rounding. [The binding](../src/system/graphics.cpp#L1282-L1306) keeps the last valid blend image on an unavailable entry. The zero word itself is valid.

### Program selection and the two versions of the vertex calculations

**[vu1_programs.h 1–29](../src/render/vu1_programs.h#L1-L29) and [30–77](../src/render/vu1_programs.h#L30-L77).** The effect order follows the driver's MatFX table at `0x006b4ee4`. Projection comes from the slot pair and the low bit indicates a face-test variant. Empty slots do not claim address zero. I checked the referenced set against the ISO and the [inspector](../src/diagnostics/vu1_programs.cpp#L525-L663). The manual [VU and GS transfer rules](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md) explain what the packets mean. The mapping of addresses to game effects comes from this disc.

| Header group | Distinct uploads | Basis and reach |
|---|---:|---|
| Stock meshes | 12 | Perspective, parallel, line and animated variants. Both skinned and ordinary mesh comparisons ran. |
| Bump, environment, bump plus environment | 8 + 8 + 8 | Reflection draws observed. Neither bump group has an identified material in this census. |
| Dual, transformed UV, dual with transformed UV | 8 + 10 + 8 | Second texture and transform paths exercised. Coverage of a family does not imply all projections or combinations ran. |
| Stroke, font, fill | 2 + 2 + 2 | Three projection pairs. [Brush arithmetic checks](../src/diagnostics/vu1_programs.cpp#L172-L282) cover selected calculations. The game's ordinary 2D font fixture is separate. |
| Quad particles, sprites, rotating sprites | 4 + 9 + 4 | [Particle checks](../src/diagnostics/vu1_programs.cpp#L407-L448) and [game layout notes](vu1_programs.md#L644-L680). See A2. |
| Immediate 2D and end marker | 4 + 1 | Handled in the native 2D path. The end marker does no drawing. |
| Unreferenced in this build | 28 | The existing [reference audit](vu1_programs.md#L39-L64) reports no game use. No dedicated replacement is selected for them. |
| **Total** | **118** | **90 referenced, 89 with partial arithmetic checks and one end marker.** |

[renderer.cpp 208–234](../src/render/renderer.cpp#L208-L234) selects 25 mesh-related entry points. Four effect passes each have two projection and two animation choices, plus six brush and three particle entries. A single shader can serve several uploads. Dual layering comes from multiple draws. A zero or unknown identity can fall back to the transform's projection and pass. Actual skin selection requires supplied buffers. This makes [the bridge's choice](../src/system/rw_pipelines.cpp#L557-L581) significant. A new, nonzero unknown program could silently resemble a normal pass. No such identity appeared in the sampled draw-program rows.

**[vu1_model.h 1–86](../src/render/vu1_model.h#L1-L86), [87–136](../src/render/vu1_model.h#L87-L136) and [137–188](../src/render/vu1_model.h#L137-L188).** Reviewed folded sprite rotation, perspective and parallel projection, the eye-plane early return, brush interpolation, UV transform order, bone influences, linear fog, point and spot lights, color truncation and reflection and bump offsets. The model returns a continuous screen position and camera depth. Its optional normalization path exists for comparison. It does not generate clipped polygons or fetch final pixels. The [diagnostic comparison](../src/diagnostics/vu1_compare.cpp#L39-L134) operates on this model. The game runs the native shaders. Reusing these formulas in a diagnostic cannot independently validate the shared formula.

**[vu1_ps2all.hlsl 1–122](../src/render/shaders/vu1_ps2all.hlsl#L1-L122), [123–222](../src/render/shaders/vu1_ps2all.hlsl#L123-L222) and [223–304](../src/render/shaders/vu1_ps2all.hlsl#L223-L304).** Matched the row-major camera matrix, material, normal, light, bone and brush buffers to [the draw structures](../src/system/draw_list.h#L185-L255). The view already encodes projection. Reapplying the view window would magnify the scene. The particle corner offset is a separate use of the reciprocal window size. The shader passes perspective texture coordinates and camera depth through Direct3D while color and fog vary linearly across the screen. Its opening description of multiplying S and T by Q overstates what reaches the pixel shader. See A3. Reviewed all generated combinations of the entry-point macro and all brush and particle entry points against A2, A4 and A8.

**[wide_layout.h 1–60](../src/render/wide_layout.h#L1-L60), [61–168](../src/render/wide_layout.h#L61-L168) and [169–213](../src/render/wide_layout.h#L169-L213).** Traced the anchor categories, masks, depth-only shapes, strips and owner metadata through connected boxes, background versus foreground separation, slide rules, full-width framing, sidebars and final thirds/eighths thresholds. [The game-specific examples](render_rules.md#L278-L334) include the Tartarus minimap, command gauges and layered screens. They justify keeping related items together. A10 identifies two failure boundaries. These are layout choices for an enhancement. The observed 640 × 448 game picture and the GS display rules establish the original composition.

### Renderer implementation from startup through presentation

[renderer.cpp](../src/render/renderer.cpp) accounts for over half the directory. The game supplies the pictures, state, geometry and ordering. The hardware manuals specify what must be preserved. Direct3D manages storage and scheduling on this PC. I checked the boundaries between those jobs separately.

| Lines | What was checked | Disposition |
|---|---|---|
| [1–103](../src/render/renderer.cpp#L1-L103) | Included precompiled shader blobs, device helpers, hashing and depth format conversion | [Build rules](../CMakeLists.txt#L252-L289) embed the programs. No runtime VU instruction dispatch or shader compilation here. Hash use for cache lookup is followed by data comparison. |
| [104–207](../src/render/renderer.cpp#L104-L207) | Target pixel mapping, texture shadows, palette storage, mesh buffers, 16-bit expansion and statistics | 1× maps each column once. CT16 expands by shifting each 5-bit field left three, so white is 248 in a color lane. One alpha bit expands to 128. Appropriate for subsequent GS math. See A6 on format reinterpretations. |
| [208–350](../src/render/renderer.cpp#L208-L350) | Program-to-shader selection, render resources, cache and state ownership | Four projection/animation combinations per effect, checked in the program review. Surface, copy and cache identities are host assumptions, with the reuse risk in A7. |
| [351–438](../src/render/renderer.cpp#L351-L438) | Waiting, spare lists, presentation record, timing, shutdown, error publication and lost devices | Ordered list handling and first-error retention support diagnosis. A presentation record points into a live target. An explicitly failed list must be excluded from parity comparisons. |
| [439–642](../src/render/renderer.cpp#L439-L642) | Adapter choice, restart, WARP fallback, ordered access, shader resources and raster state | Hardware and WARP both passed. If neither supports ordered writes, [startup stops](../src/render/renderer.cpp#L516-L525). The [alternative using a copy](../DESIGN.txt#L415-L421) is absent. This limits compatibility. Host depth and blending are disabled so the shader can do GS operations in integer order. Direct3D controls coverage. See A4 and A11. |
| [643–729](../src/render/renderer.cpp#L643-L729) | Warm-up against private resources, including optional filters | Startup touches representative shader paths and removes its dummy resources. This checks availability. A successful warm-up says nothing about the original game inputs. |
| [730–864](../src/render/renderer.cpp#L730-L864) | Dynamic streams, immutable cached geometry, second UV set, bone ordering, eviction and bindings | Cyclic order 2,0,1 puts the GS last corner first for flat shading without reversing the triangle. Normals, secondary UVs and bones follow the same corner. The same rotation appears in uncached draws. The cache depends on the recorder assigning stable, unique mesh IDs. |
| [865–989](../src/render/renderer.cpp#L865-L989) | Integer surface allocation, preservation on growth, optional samples, fallback and resolve | New allocations are zeroed. Enlarging an existing target preserves its old rectangle. New storage cannot imply the PS2 cleared all reused pages. The first multisample use copies prior contents into every sample. See A6 and A10. |
| [990–1073](../src/render/renderer.cpp#L990-L1073) | Mode changes, maximum texture dimension and cache eviction | Prepares changed targets before replacing the old set and preserves representative samples inside each old pixel. The effective scale can be reduced. Resampling involves readback and can stall a mode switch. This is a performance consideration separate from a persistent image defect. |
| [1074–1190](../src/render/renderer.cpp#L1074-L1190) | Streaming updates, immutable cache, dimensions, palette-sensitive replacement selection | An image that changes three times after GPU upload moves to the streaming route, relevant to the disc's movies. Cached storage is verified by dimensions, index class and full shadow equality. The selected palette is applied separately. Optional replacements force level zero and override sampled color, so exclude them from reference runs. |
| [1191–1385](../src/render/renderer.cpp#L1191-L1385) | Palette sync, packed index order, 24-bit and high-byte transfer masks, partial updates, level bounds and target uploads | CSM1 swaps index bits 3 and 4 for the full 256-entry case. Low nibble first in linear 4-bit input. Packed Z16 keeps its integer until sampled. Partial target uploads preserve unaffected bits. Missing source bytes can become zero and an absent destination can be ignored. See A6–A7 and [GS §4](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md). |
| [1386–1466](../src/render/renderer.cpp#L1386-L1466) | Point, line, line strip, triangle, strip, fan, sprite, equal depth and flat color | Nearest point and last-vertex flat color agree with [GS §§3.2.8–3.2.9](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md). Sprite color, fog and depth come from corner two. All corners inherit its Q, so verify a varying-Q sprite if encountered. Single-sample lines depend on the Direct3D diamond rule, leaving exact diagonal and endpoint ties open. Enhanced thick lines become quads. |
| [1467–1544](../src/render/renderer.cpp#L1467-L1544) | Draw ranges, bone constants, reuse within a list, nearest-neighbor pixel grid | At most 256 matrices match byte-sized indices. The special grid is gated at [lines 2274–2281](../src/render/renderer.cpp#L2274-L2281) for extra ticks or scaled whole-position strips. The unenhanced 1× path keeps original coordinates. |
| [1545–1655](../src/render/renderer.cpp#L1545-L1655) | Frame and depth selection, target-as-texture, self-copy, palette, replacements, samples and anchor transforms | A direct feedback draw copies its source when needed. A scene sample intentionally reuses a backdrop. The base pipeline remains separate from optional smooth filtering. See A5–A7 and A10. |
| [1656–1754](../src/render/renderer.cpp#L1656-L1754) | Binding views, viewport, inclusive scissor, cull mode, bone and brush streams, draw submission | The inclusive PS2 upper edge becomes an exclusive PC upper edge by adding one. Empty clips produce no draw. Ordinary integer mapping agrees with [GS §3.7.1](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md). A4 and A10 cover precision and moved clips. |
| [1755–1901](../src/render/renderer.cpp#L1755-L1901) | Narrow panel recognition, screen-copy tracking, grouping of a 2D run and obstructing commands | Sidebars require a specific six-corner, unlit, untextured rectangle. The layout collector uses command order, existing display identities and artwork metadata. This is useful for widescreen and cannot validate original geometry. |
| [1902–1984](../src/render/renderer.cpp#L1902-L1984) | Copy surface, staging texture, slice selection, mapped row pitch and logical readback | The CPU reads each row using the actual pitch. A logical read selects the first sample position in each enlarged block, unlike the mean used for a smaller displayed picture. The scratch surface has one outstanding copy. See A7. |
| [1985–2138](../src/render/renderer.cpp#L1985-L2138) | Resolve, optional filtering, presentation rectangle, size, hash, output and native PNG | All use one display source. The normal output has corrected aspect. The native PNG retains the original height but still passes through display processing. It cannot recover original alpha or the missing second circuit. See A1. |
| [2139–2241](../src/render/renderer.cpp#L2139-L2241) | Delayed GPU timing and creation, upload and removal of logical resources | A timing value can arrive later than the draw. Resource recreation forgets the prior presentation and tracked screen copy. A scene-sample identity is separate. See A6–A7. |
| [2242–2378](../src/render/renderer.cpp#L2242-L2378) | First pass through lists, normal and skin range checks, cached variants, brush data, clear rectangles and vertex upload | Only whole triangles are expanded. An absent second UV stream falls back to the first. Missing or incomplete normal or skin data can take a simpler path. Malformed ranges and missing cached meshes can instead raise explicit errors. Zero skipped draws cannot rule out every fallback. |
| [2379–2533](../src/render/renderer.cpp#L2379-L2533) | Second pass in order, exact-depth clear, state changes, present, diagnostics, no-op markers and totals | A clear can write an exact integer, bypassing ordinary float precision. A readback only counts. Program, wait and opaque commands do no drawing. Offscreen intermediate ticks are excluded from presented-frame totals. See A1, A4 and A7. |
| [2534–2610](../src/render/renderer.cpp#L2534-L2610) | Exception handling, remaining resource commands, frame sink, ordered worker queue and recycling | After a thrown draw error the renderer attempts pending resource commands to keep later lists usable. The failure is still reported. The [failure and busy-sink checks](../src/diagnostics/run_selftest_render.cpp#L213-L348) ran on both devices. |
| [2611–2832](../src/render/renderer.cpp#L2611-L2832) | Public creation, configuration, bounded submit queue, waits, reads, last picture, statistics and errors | Submission can wait behind six queued lists. Reads synchronize with the drawing context. The play statistics history is limited to 64 lists. The window and headless helpers share the display logic. The host monitor, overlay and OS color management are outside this folder. |

<a id="runs"></a>

## Run results and coverage

I used the existing `build/release/p3fes-tool.exe`. Its local timestamp was 22 December 2026 at 17:16:54, about eight seconds after the newest file in this directory. I did not rebuild. The time is consistent with the source under review, but is not a proof that the executable was built from the exact commit. The file and disc findings above are independent of that uncertainty.

| Existing check | Result | What it tells us |
|---|---|---|
| `inspect --vu-programs` | Exit 0 | 118 identities and load ranges, 166 table slots, 62 lighting programs, 66 material passes, six brush, four Im2D and 17 particle programs. No failed checks. Some programs have multiple passes. [Selection and success criteria](../src/diagnostics/vu1_programs.cpp#L610-L663). |
| `run --selftest render` | Exit 0, 163/163 on NVIDIA GeForce RTX 5060 Ti | Ordered views available, feature level 11.1. Includes controlled coverage, sampler, blending, masking, depth, animation, readback, display, enhanced and thread cases. |
| `run --selftest render --warp` | Exit 0, 163/163 on Microsoft Basic Render Driver | Same feature level and ordered views on the software device. Confirms portability of the checked results. The two devices share the same expectations. |

The [random-state sweep](../src/diagnostics/run_selftest_render.cpp#L966-L1035) includes 64 × 64 cases for each of CT32, CT24 and CT16, 12,288 cases within the checks above. It compares shader results with the C++ model. Its random Z32 inputs deliberately stay within exact float integer range. Other checks use explicit expectations. No new tests were added.

### Three rendered routes

All ran headless with the RTX 5060 Ti, ordered views, 1×, 4:3, one sample, anisotropy 1 and FXAA off. All reached the requested frame stop. Exit 1 here means a diagnostic failed after the run. The saved-game route used a scratch copy. Counts come from the [graphics report](../src/system/graphics.cpp#L2070-L2320) and [comparison report](../src/diagnostics/vu1_compare.cpp#L429-L514).

| Full-run counters | The Journey | The Answer | Tartarus walk |
|---|---:|---:|---:|
| Presents | 37,102 | 17,210 | 4,820 |
| Renderer draws including clears | 5,148,323 | 3,071,103 | 1,023,764 |
| Mesh draws | 1,798,921 | 1,630,617 | 407,205 |
| Skinned mesh draws | 722,188 | 472,154 | 126,026 |
| Immediate 2D draws | 3,195,747 | 1,371,636 | 595,173 |
| Immediate 3D draws | 5,237 | 0 | 2,096 |
| PS2All draws | 1,697,678 | 1,547,475 | 345,439 |
| PS2All lit / fogged | 1,630,587 / 1,579,995 | 1,475,309 / 1,433,779 | 336,979 / 324,137 |
| Environment passes | 1,484 | 8,125 | 38,566 |
| Dual passes | 94,431 | 74,486 | 21,104 |
| Texture transforms | 29,477 | 32 | 12,245 |
| Reinterpreted uploads | 1,539 | 1,745 | 179 |
| Renderer skips / PS2All skips / native geometry skips / Im3D skips | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| Exit | **1** · particle flags | **0** | **1** · one thin face |

These categories overlap. A character can be skinned, lit, fogged and drawn twice. None of the three recorded a bump pass, point light, hard spotlight or soft spotlight. Neither 2D draw counts nor a clean exit tell us how many final pixels matched a PS2.

### What was compared inside those routes

The [window settings](../src/diagnostics/vu1_compare.h#L28-L49) limit the expensive reference calculation. The tool observes transfers and runs a diagnostic version of the game's VU programs around selected pictures. [The comparison](../src/diagnostics/vu1_compare.cpp#L39-L134) expands cached geometry and evaluates mesh and fill commands on the CPU. It does **not** read vertex shader output from the GPU, compare all ordinary 2D draws or inspect the final color and depth buffers. The [reference machine's limitations](vu1_programs.md#L694-L768) include timing, approximated functions and transfer behavior. It is a diagnostic, not console hardware.

- Each window has a warm-up period. The first list supplies history. Reverse checks need both the list and the following picture. A five-picture window does not produce five independent reverse checks.
- [Matching](../src/diagnostics/vu1_compare.cpp#L16-L28) allows up to one pixel per axis and 0.5% relative difference in Q. [Candidate selection](../src/diagnostics/vu1_compare.cpp#L146-L168) also favors similar colors and texture coordinates. The previous list can supply a match. In The Journey it supplied 645,119 of them. This handles delayed output but makes the check less sensitive to a one-frame error.
- [Texture comparisons](../src/diagnostics/vu1_compare.cpp#L331-L370) are for eligible textured STQ draws with nonzero Q. The limit is 0.0001 after division. The RGB threshold is 1.5 units, effectively two for integers. Histogram bins use the rounded absolute difference. An apparent zero can include a fractional difference below one half. The position bin is in sixteenths of a pixel.
- [Failure rules](../src/diagnostics/vu1_compare.cpp#L429-L455) exempt unmatched vertices outside the raster and certain near-plane cases. They include missing or extra faces and specified on-screen vertex failures. They do not fail solely on the depth, alpha, fog or Q histograms. A vertex outside the screen can still affect a triangle that crosses it.

| Sampled comparison | The Journey | The Answer | Tartarus walk |
|---|---:|---:|---:|
| First present / repeat interval / window length | 23,900 / 400 / 5 | 3,600 / 600 / 3 | 4,230 / 100 / 4 |
| Matched drawing vertices | 2,166,979 | 729,480 | 466,855 |
| Unmatched / classified inside | 29,819 / 0 | 7,672 / 0 | 4,225 / 0 |
| Eligible texture comparisons | 2,101,495 | 705,506 | 431,317 |
| Texture offsets over tolerance / inside | 836 / 0 | 120 / 0 | 96 / 0 |
| RGB differences in bin 1 | 84 | 36 | 30 |
| RGB differences in bins 2+ / inside | 85 / 0 | 24 / 0 | 4 / 0 |
| Alpha differences outside bin 0 | 0 | 0 | 0 |
| Fog differences in bin 1 / bins 2+ | 1,621 / 0 | 0 / 0 | 69 / 10 |
| Depth differences in bin 1 / bins 2+ | 1,063,245 / 72,614 | 345,375 / 924 | 233,286 / 2,576 |
| Unskinned position differences in bins 2+ | 849 | 132 | 97 |
| Skinned position differences in bins 2+ | 0 | 0 | 0 |
| Q differences beyond 0.1% | 328 | 36 | 50 |
| Associated face completions / suppressed | 682,016 / 318,021 | 360,822 / 162,237 | 153,845 / 70,492 |
| Reverse on-screen corner checks / missing | 850,651 / 0 | 303,570 / 0 | 175,461 / 0 |
| Only VU1 drew / only PC model drew | 0 / 18 | 0 / 0 | 1 / 0 |
| Unsupported VIF operations reported | 0 | 0 | 0 |

**A useful positive result for A8.** The [normal comparison](../src/diagnostics/vu1_compare.cpp#L97-L112) evaluates lighting both with the stored direction length and after forcing it to one. Across 1,980,089 eligible skinned matches, keeping the length gave 1,980,088 in the zero RGB bin, one in bin 1 and none in bins 2+. Normalizing produced 5,030 in bins 2+ (1,512 Journey, 3,146 Answer, 372 Tartarus). This is strong game-specific evidence for keeping the current normal treatment. It concerns vertex color, before textures and fog.

### Programs reached versus programs compared

The [transfer observer](../src/diagnostics/run.cpp#L655-L685) can record a start even outside the comparison window. The union of reported positive start counts across the three runs was 15 uploads. Ten identities were represented in the sampled mesh and fill lists. The following counts are **sampled draw-list entries**, not starts or unique pieces of artwork.

| Upload | Path | Journey | Answer | Tartarus |
|---|---|---:|---:|---:|
| `005cb8e0` | Particle quad | 5 | 0 | 0 |
| `006b5e90` | Parallel mesh | 68 | 0 | 24 |
| `006b8d40` | Mesh | 10,326 | 4,962 | 1,712 |
| `006d6c00` | Environment | 30 | 84 | 640 |
| `006ef130` | Dual | 180 | 570 | 0 |
| `006f5980` | Skinned parallel mesh | 884 | 0 | 336 |
| `006f8b10` | Skinned mesh | 8,089 | 2,355 | 1,008 |
| `0074b110` | UV | 266 | 18 | 104 |
| `00756e80` | Dual UV | 2,152 | 180 | 480 |
| `007634a0` | Skinned UV | 96 | 0 | 28 |

The other five starts were `005ccb60`, `006c2940`, `006d16d0`, `006e9f20` and `00751ae0`. For example, The Answer recorded 481 starts of `005cb8e0` but no corresponding sampled draws. Its clean result cannot clear The Journey's particle warning. A zero here can also reflect a different native route, including the 2D path.

### Counters that can look like missing graphics

- All three runs listed one opaque transfer sender, `0x004d4350`, with 37,103, 17,211 and 4,821 transfers respectively. This is the [queue runner](graphics_bindings.md#L196-L223). The original handoff is still recorded after the higher-level native commands have been produced. This counter does not count missing pictures.
- [The builder classification](../src/system/graphics.cpp#L92-L102) chiefly recognizes addresses in the driver. Its `accounted=false` list included `0046b8e0` and `0046eb90` for skin data, `0046cd90`, `0046e170`, `00472270` and `00472970` for materials, `00479900` for particles, `004a0e00` for standard meshes, `004a26d0` and `004a2790` for immediate 3D, and `004ec2b0` for texture setup. These have [known roles](vu1_programs.md#L150-L171), [observations or bindings](platform-bindings.tsv#L210-L230) and [pipeline evidence](graphics_bindings.md#L572-L635). For example, the 1,570,338 Journey packets attributed to the standard bridge do not imply that many missing meshes. The classification cannot by itself rule out omitted work inside a known builder either.
- Every unclassified RenderWare state in these reports was state 16, value 1. There were 151,896, 86,593 and 15,402 sets respectively. [The game accepts linear fog here](graphics_bindings.md#L394-L400), already calculated by the vertex path. All three routes also recorded one unclassified blend pair. The setter counter and the [register image actually used for a draw](../src/system/graphics.cpp#L1282-L1306) are distinct. There is no evidence here for changing those thousands of draws.
- The four individual frame records retained in each report had zero readbacks, as did the last frame. The serialized renderer totals do not expose a run-wide readback count. No full-run claim of zero readbacks follows from those samples.

**Additional direct checks.** All 256 mappings derived from the four 32-bit entries of the ISO palette permutation table at `0x007bcf60` agreed with the swap in [renderer.cpp 1330–1336](../src/render/renderer.cpp#L1330-L1336). See [the palette writer at 0x004eb42c](graphics_bindings.md#L271-L286). A further 20 targeted 128-byte windows agreed with the extracted executable at `004eb42c`, `004f0c70`, `004defd0`, `004d6b90`, `0049ca50`, `00479900`, `00483434`, `0047fa00`, `0046b8e0`, `0046cd90`, `0046e170`, `0046eb90`, `00472270`, `00472970`, `004a26d0`, `004ec2b0`, `004d4350`, `004d7000`, `004d7f60` and `004f1250`.

### Additional draw-state sample

I also read the command and state metadata of 19 existing local F9 captures matching `data/local/debug/frame_20261214_*/draw_list.json`. I followed each state change to the indexed state and counted subsequent draw commands with that state. These are older observations from this PC. Their settings and coverage are not controlled like the new runs. They are useful for identifying heavily used features. They are not independent hardware evidence.

| What was observed | Draws or count |
|---|---:|
| Draw commands with state | 5,598 |
| Mesh / 2D | 2,576 / 3,022 |
| Textured meshes / bilinear among them | 2,389 / 2,389 |
| Meshes using two / three / four levels | 126 / 16 / 4 |
| Fogged meshes | 1,979 |
| 2D strips / triangle lists | 1,841 / 1,181 |
| Textured 2D / bilinear among them | 2,046 / 2,043 |
| Mesh / 2D draws reading a target | 8 / 98 |
| Depth GEQUAL / ALWAYS | 3,825 / 1,773 |
| Source alpha test / destination alpha test / blending | 5,279 / 263 / 5,488 |

All sampled states used smooth color, enabled depth testing, color clamping and texture function zero. Dither, AEM, forced high alpha, per-pixel blend enable, region repeat and nonzero palette offset were absent in this sample. This makes them lower priorities for scene diagnosis, even though controlled checks matter. The capture ending in `135158` alone contained 128 multiple-level draws, so the 146 observations are clustered. No timing or percentage here should be extrapolated to the whole game.

### How to reproduce the evidence

Use the existing [headless run implementation](../src/diagnostics/run.cpp#L576-L685) from the repository root. The path to the tool is `D:\fes-recompilation\build\release\p3fes-tool.exe`. For the table below, start with `run --headless --vu-check`, use the path under `data/local/input/` for `--input`, and supply the three window values using `--vu-check-from`, `--vu-check-every` and `--vu-check-length`. The two Journey runs use the same opening sequence. They are not independent game coverage.

| Input file | `--seconds` | `--frames` | From / every / length | Additional arguments |
|---|---:|---:|---|---|
| `journey_to_lobby.txt` | 550 | 37102 | 23900 / 400 / 5 | `--screenshots 35500` |
| `answer_text.txt` | 480 | 17210 | 3600 / 600 / 3 | None |
| `tartarus_walk.txt` | 300 | 4820 | 4230 / 100 / 4 | `--card-seed data/local/cards/user-20261209` |
| `journey_to_lobby.txt` | 620 | 32101 | 23900 / 400 / 5 | `--screenshots 27001,27501,28000,28101,28506,30974,31299,31301,31302,32101` |

The tool normally replaces `data/local/reports/run.json` and `inspect.json` for the corresponding command. I restored both previous files and verified their original hashes. The figures in this document are the durable audit record. Local input scripts, save data, output images and generated files are outside the deliverable.

<a id="isolation"></a>

### Isolating the particle failure

The 32,101-present repeat matched 701,427 drawing vertices and reproduced the same 18 flags as the longer run. I then narrowed the sample using the same Journey input, `--seconds 620`, repeat interval 400 and length 5, without requesting screenshots.

| First comparison | Stop at | Rendering | Matched vertices | Result |
|---:|---:|---|---:|---|
| 23,900 | 29,505 | `--no-render` | 476,304 | Exit 0, no sampled particle draws |
| 29,900 | 30,705 | `--no-render` | 0 | Exit 1 because the window had no comparable vertices. Inconclusive on its own. |
| 31,100 | 31,104 | On | 51,720 | Exit 0, no sampled particle draws |
| 31,500 | 31,504 | On | 56,048 | Exit 0, no sampled particle draws |
| **31,900** | **31,904** | **On** | **117,355** | **Exit 1, all five particle draws and all 18 flags from A2** |

The no-render passes only examined the command lists and the diagnostic machine. The last row independently reproduces the failure with the renderer enabled. Its particle totals, corner example and upload identity match the full run. This is the shortest **failing comparison window** established here. The game must still be played to that point. Other unsampled windows remain unknown.

<a id="pictures"></a>

## Hardware reference check

**The saved school-entrance timing is stale for the tested script and build.** The [reference catalogue](references.json#L1-L39) labels The Journey present 35,500 as the same view as [EWA Gamesroom at 13:03](https://www.youtube.com/watch?v=FrR6FCJ_ZLk&t=783s). Fresh pictures near 31,300 have much closer structure. I used the project's local reference stills, identified there as recorded on a PS2 through an Elgato Game Capture HD. I could not independently verify the original upload or capture chain. I used no emulator footage. No image is embedded in this report.

**Method.** To compare the stretched 16:9 capture with the game's 4:3 output, I mapped both full-frame extents onto a 64 × 48 grid. Each cell averages 16 regularly spaced midpoint samples in a 4 × 4 arrangement, rounding each source position down to an integer pixel. Brightness here means 0.299 times red plus 0.587 times green plus 0.114 times blue on the original 0–255 scale. No gamma change, brightness correction, search for a best crop or alignment warp was applied. Correlation measures whether the light and dark areas line up, with 1 indicating a perfect linear relationship. Mean absolute difference measures the average size of the error regardless of sign. Neither is a percentage of correct pixels.

| Video time | Fresh present | Correlation | Video mean | PC mean | Mean absolute difference |
|---|---:|---:|---:|---:|---:|
| [09:58](https://www.youtube.com/watch?v=FrR6FCJ_ZLk&t=598s) | 27,001 | 0.8789 | 122.983 | 91.609 | 37.614 |
| 09:58 | 28,000 | 0.8772 | 122.983 | 91.665 | 37.662 |
| [13:03](https://www.youtube.com/watch?v=FrR6FCJ_ZLk&t=783s) | 30,974 | 0.8506 | 169.523 | 127.568 | 43.222 |
| 13:03 | 31,299 | 0.9736 | 169.523 | 133.334 | 36.894 |
| 13:03 | **31,301** | **0.9737** | **169.523** | **133.309** | **36.918** |
| 13:03 | 31,302 | 0.9737 | 169.523 | 133.301 | 36.924 |
| 13:03 | 32,101 | −0.1799 | 169.523 | 122.133 | 77.548 |
| 13:03 | **35,500** | **−0.1799** | **169.523** | **122.110** | **77.560** |

The 13:03 mean ratio at 31,301 is 1.272. The earlier [project measurement on a 2D banner](README.md#L700-L706) found about 1.27. Within this new pair, the top-left quarter differs by 22.0 on average in signed brightness, the top-right by 31.7 and the bottom half by 45.6. The bottom-half correlation is 0.9934. The change spans large parts of the picture, well beyond subtle single-unit rounding. The source, capture range, compression, overlays and timing are all possible contributors. A ratio from one upload is insufficient evidence to alter every material, light or the final gamma. A second independently characterized hardware recording with a static palette reference would help separate the causes.

**Two more precise comparisons.** I repeated the coordinates from [the project's earlier scene investigation](README.md#L727-L738) on newly rendered 640 × 480 frames.

- Dormitory, present 28,506. The red increase from (520,115) to (525,115) was 4 levels. The earlier report gives 64 before the culling correction, 3 after and 4 in the reference. No sign of the old bright stripe at these coordinates.
- Entrance, present 30,974. The 5 × 5 patch centered at (330,309) averaged RGB (119.00, 119.28, 117.44). The earlier reference value was (118,119,118). At 31,301 the same coordinates average (162.76,167.68,174.80). A better whole-frame match for one comparison can be the wrong frame for an individual material check.

The 09:58 comparison is a scene lead. The catalogue itself warns of a different camera. I also screened the four later catalogue stills at 13:49, 14:40, 15:05 and 15:22 against the eleven new pictures. None exceeded 0.471 correlation. Those later views require other routes or times. They supply no usable paired verdict here. There is no equivalent matched hardware series for The Answer, Tartarus, battles or late-game effects in these six references.

<a id="sources"></a>

## Source guide and limits

I weighted the original manuals most heavily for defined behavior, the actual US game for what settings and programs it uses, and repeatable measurements for observed differences. When these disagree, the relevant finding identifies the conflict. This is a review of the directly applicable, accessible documentation and public technical evidence. A search cannot certify that every relevant page on the internet was found.

| Source | Use and limits |
|---|---|
| Sony Computer Entertainment, [GS User's Manual v6.0, searchable copy](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and [page-layout copy](https://www.scribd.com/document/784545197/GS-Users-Manual) | §§2.3–2.7 formats and sample centers, 3.2 primitive rules, 3.4 texture and palette, 3.5–3.9 fog, tests and writes, 4 transfers, 5.2 display and 8.3 memory layout. Public mirrors can lose diagrams or table alignment. |
| Sony, [GS User's Manual v6.0 Supplement](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual_Supplement.md) | §§1–2 explain parallel pixel work and AA1. The latter is important when interpreting optional PC multisampling. |
| Sony, [VU User's Manual v3.1](https://www.manuallib.com/download/VU-USER-MANUAL.PDF) | §2.2, §3.4.9 and the instruction entries, including [CLIPw](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=73), [FTOI4](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=76) and [XGKICK](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=194). These define operations. Only the game can identify its actual program variants. |
| Sony, [EE User's Manual v6.0](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md) | VIF program upload, GIF packet formats and XYZF2/XYZ2 draw suppression. Used to interpret disc data and the diagnostic output, with no runtime packet-processing proposal. |
| [PS2tek](https://psi-rockin.github.io/ps2tek/index.html), PS2SDK [drawing register definitions](https://github.com/ps2dev/ps2sdk/blob/master/common/include/gs_gp.h) and [display definitions](https://github.com/ps2dev/ps2sdk/blob/master/common/include/gs_privileged.h#L67-L117) | Independent checks of the names, fields and encodings. They are useful for reading registers but cannot settle undocumented rounding. |
| James Lee, [How to draw pixel perfect sprites on the PS2](https://lukasz.dk/files/gs-perfect-sprite.pdf), 2006, pp. 2–4 | Practical examples of endpoint and filtering sensitivity. An authored sprite recipe cannot automatically be applied to every in-game quad. |
| [libgpu2 reconstruction](https://github.com/aap/libgpu2) and [its hardware comparison](https://github.com/aap/libgpu2/blob/master/doc/HARDWARE.md) | Detailed secondary evidence for texture division, gradients, fog, alpha and depth. Its published comparison reports 51 of 85 other frames identical across GS memory. The tested software was not Persona 3 FES. [Raw destination-alpha routine](https://raw.githubusercontent.com/aap/libgpu2/master/src/memif.c) is an example where the manual and model differ. |
| [GS layout tables](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/GS/GSTables.cpp#L18-L203), [fog correction discussion](https://github.com/PCSX2/pcsx2/pull/13844) and [texture-filter investigation](https://github.com/ran-j/PS2Recomp/issues/425) | Secondary implementation evidence only. None supplied reference game footage. |
| Microsoft [rasterizer](https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-rasterizer-stage-rules), [ordered writes](https://learn.microsoft.com/en-us/windows/win32/direct3d11/rasterizer-order-views), [floating-point behavior](https://learn.microsoft.com/en-us/windows/win32/direct3d11/floating-point-rules), [constant packing](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-packing-rules) and [forced sample count](https://learn.microsoft.com/en-us/windows/win32/api/d3d11_1/ns-d3d11_1-d3d11_rasterizer_desc1) | Defines the PC side of the comparison only. |
| [Project design](../DESIGN.txt#L345-L440), [drawing rules](render_rules.md), [bindings](graphics_bindings.md), [program evidence](vu1_programs.md), [reference catalogue](references.json) | Build-specific requirements, prior discoveries and capture provenance. I checked important claims against targeted disc reads, the source and fresh runs. Generated indexes and the tool's CPU model are not independent PS2 observations. |

### Recommended order for later work

1. Keep a pre-display capture and a separate comparison of the two display circuits. Confirm the border rows and preserve the progressive presentation requirement.
2. Reuse the existing checkerboard and the isolated 31,900–31,904 particle window. Resolve which sample was taken and which area was covered before changing filtering or culling.
3. Follow one textured, animated mesh and one equal-depth second pass from packed VU output to the final winning pixel. This separates texture precision, coordinate snapping and depth rounding.
4. Validate the classroom reflection, live render-target copies and any true read lock with their exact game inputs. Prioritize observed use over theoretical format combinations.
5. Extend paired console coverage to The Answer, battles, cutscenes and later areas. Keep enhancements separate. The evidence here supports specific corrections and retained behaviors, not a whole-game certification of visual parity.

<a id="follow-up"></a>

## Follow-up on the renderer fixes

The hardware claims here refer to SLUS-21621 v1.00. I reopened the read-only ISO at the known executable extent and compared the relevant code and data with the extracted executable. The 118 uploads agreed with the recorded hashes, chunk counts and instruction counts across 543 chunks and 123,879 instruction pairs. All 166 program pointers, the 128 font offsets and the four environment coefficients matched. I checked 26 additional 256-byte windows and the call sites listed below. The 645 standalone TMX headers still showed no mip levels. The game's RenderWare materials do use them.

### Changes with direct evidence

- **[A1](#a1) — Display.** The ordinary picture now combines the two reads before resizing. The two driver calls at `0x004f94e0` and `0x004d47f0` supply both rectangles for the same flip. At the observed settings each channel gets 128 parts of one row and 127 of the next, divided by 255. The second read ends one line earlier, so the last row uses the background for its share. See [GS §5.2](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and [R-PRESENT](render_rules.md#presentation). The separate `_native.png` preserves the first read. At presents 30,974, 31,301 and 31,901 an independent calculation from those first reads matched the displayed image to within half a color level at all 46,080 samples, including both edges. Leaving the second read out missed by more than one level at 22,347 samples.
- **[A2](#a2) — Particles.** At presents 31,900–31,904 the game issued three overlapping particles per batch. The camera-facing quad callback at `0x0047e9e0` and texture callback at `0x00485750` supply the corners. The original program at `0x005cb8e0` sent them in order 0, 1, 3, 2. Its first two corners start a strip without drawing. The native triangles now use 013 and 312. The checker pairs whole quads once and counts only the two real completions. All 24 drawing vertices and 24 triangles matched, as did all 54 corners checked in reverse. See [the EE manual on ADC](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md) and [the program notes](vu1_programs.md).
- **[A3](#a3) and [A4](#a4) — Mesh edges, textures and depth.** The original perspective and parallel programs include the coordinate conversions, for example at `0x006b9bb8` and `0x006f9c60`. The vertex shader places projected corners on the sixteenth grid and supplies integer depth. It discards the low eight mantissa bits of S, T and Q separately before interpolation. The pixel shader divides the resulting coordinates and discards the fraction of interpolated depth. A controlled triangle now includes sample X = 10, selects texel 159 and writes depth 100. See [the VU manual, FTOI4](https://www.manuallib.com/download/VU-USER-MANUAL.PDF), [GS §§2.4, 3.2.9 and 3.4](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and [R-MESH](render_rules.md#step-5-renderware-3d).
- **[A6](#a6) — Reusing a picture.** The draw now locates the producer's word using the pitch and layout of each view. The upper half of a 16-bit palette is separately addressable. On both devices a live Z32 page supplied the expected CT32, CT16S, T8 and T4 texels. Palette banks 15 and 31 kept different colors. The address formulas also matched all 34,816 positions checked against [independent tables](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/GS/GSTables.cpp#L18-L202). This agrees with [GS §§3.4.7 and 8.3–8.6](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and the game's indexed upload paths at `0x004efd70` and `0x004f01d8`. The controlled cases establish the conversions. The sampled game draws did not establish a need for general overlap between allocations at unrelated addresses.
- **[A7](#a7) — Returning pixels.** The driver prepares an image request at `0x004de86c` or `0x004dea44` and executes it at `0x004de8d8` or `0x004deab0`. The renderer finishes earlier commands before returning the requested packed rows to guest memory. A read through both bound calls recovered all 32 pixels from a 16 × 2 subrectangle with a 64-pixel source stride. The guard word after the 128-byte result stayed intact. A lock on CPU-resident data alone requires no transfer. The native calls preserve ordering without delaying unrelated draws. See [GS §§3.2.7 and 4.2.2](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md) and [G-STORE-IMAGE](graphics_bindings.md#libgraph-and-libdma).
- **[A7](#a7) — Stale images and missing resources.** A write unlock used to exempt a texture level from later checks at `0x004efa00`. The driver can request another upload from `0x004f1a7c` or `0x004f0608`. The renderer now compares the bytes and their layout at each such request. Changing one byte after unlocking caused exactly one further upload. Clearing, replacing, destroying or uploading a target invalidates the copy shared by distortion masks. A missing texture, palette or target reports the command and handle. No stale picture caused by writes bypassing both the lock and the driver's upload was identified.
- **[A9](#a9) — Shallow gradients.** The 1/64 addition is gone. Recovering the interpolator's ten fractional bits before dropping them keeps the value 127/128 below one and preserves constant steps. The [setup](https://github.com/aap/libgpu2/blob/master/src/pcalc.c#L648-L657) and [fraction removal](https://github.com/aap/libgpu2/blob/master/src/txm.c#L533-L566) support this precision. Exact slope generation on a retail console remains uncertain.
- **[A11](#a11) — Device differences.** A rectangular sprite now uses one starting corner and one fixed step per axis. On the repeated checkerboard a step of one sixth truncates slightly low and one eighth is exact. All 12,288 original sprite samples passed the boundary check on both devices. The complete 640 × 480 cards from WARP and the RTX 5060 Ti were byte-identical, including the aspect resize. This resolves the measured device discrepancy. The [reconstructed sprite calculations](https://github.com/aap/libgpu2/blob/master/src/pcalc.c#L1529-L1675) provide supporting evidence for the boundary choice. The original disc's Im2D paths use triangle strips for the sampled nearest-filtered artwork. A retail PS2 capture of this synthetic sprite is unavailable.

### Other questions the audit raised

- **[A5](#a5) — Distant textures.** The six cases from `0x007bccc0` still agree with the six filter combinations in [GS §3.4.12](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md). The driver at `0x004f1e40` supplies the bias and scale. The sample included 146 draws with up to four levels. No mixed within-level filter was demonstrated. The new projection uses the reduced Q for the level calculation. The precise logarithm and grouping in the [older reconstructed model](https://github.com/aap/libgpu2/blob/master/src/txm.c#L453-L514) remain unconfirmed for this hardware.
- **[A8](#a8) and [A9](#a9) — Lighting, fog and tests.** The ISO's lighting loops, material setup and environment coefficients support the existing order. The filter and blend tables matched, including all 20 defined blend pairs. Retained the documented CT24 destination-alpha result and the existing 256-based fog calculation for the reasons under A9. No sample established a correction for point lights, spotlights, bump mapping or a zero-weight skin. The reconstructed model and the manual still disagree on some low bits.
- **[A10](#a10) — Optional settings.** The 19 local captures contained 5,598 draws. All 3,022 screen-space draws used a full 640 × 448 scissor. The largest list contained 320 such draws. Neither the moving partial clip nor the 1,025-item grouping case occurred. There were 106 target reads, no missing texture handles on textured draws and no nonzero palette offsets. The original 4:3 comparison keeps enhancements off. Widescreen placement, optional smoothing and higher resolutions have no direct PS2 reference.
- **Reference catalogue.** At [13:03](https://www.youtube.com/watch?v=FrR6FCJ_ZLk&t=783s), the same brightness-grid comparison gave 0.9734 at 31,301 and −0.1796 at 35,500. The [catalogue](references.json) now gives the matching range. The dormitory red step at 28,506 was 5 levels. The floor patch at 30,974 averaged (119.92, 119.92, 118.12). The overall brightness gap remains unexplained by a calibrated source. No global brightness adjustment was applied.

### Replay results after the fixes

All three routes finished with zero skipped draws. The draw counts below cover every picture. The triangle and corner counts cover the sampled windows only. I used the first three [input sequences](#runs) at 1× and 4:3 with the same comparison windows. The host time limits were 760, 650 and 300 seconds respectively.

| Route | Pictures | Draws | Matched corners | Triangle comparisons | Exact on-screen depth | Depth off by one |
|---|---:|---:|---:|---:|---:|---:|
| The Journey | 37,102 | 5,148,323 | 2,166,982 | 682,269 | 1,607,882 | 1,950 |
| The Answer | 17,210 | 3,071,103 | 729,480 | 360,573 | 670,136 | 318 |
| Tartarus | 4,820 | 1,023,764 | 466,864 | 153,834 | 362,173 | 396 |
| **Total** | **59,132** | **9,243,190** | **3,363,326** | **1,196,676** | **2,640,191** | **2,664** |

All compared triangles agreed on which surfaces were drawn. Looking back from the native side, all 1,330,492 corners checked had a counterpart. No matched on-screen depth differed by more than one unit. No on-screen corner failed the existing color or texture-coordinate limits. All 41,704 unmatched corners were outside the image. Some off-screen depth differences were larger. The fog value differed by one at 49 matched corners in The Journey and was exact in the other two samples.

**The Tartarus warning was a misidentified triangle.** A very small triangle overlapped the back of another material. Discarding small triangles before matching the corners assigned the draw to the wrong one. The [checker](../src/diagnostics/vu1_compare.cpp) now identifies the surface first. It also follows adjacent triangles across zero-area strip joints and handles identical front and back copies in the same draw. There were 1,333 such two-sided comparisons. The [matching rules](vu1_programs.md) keep the size and color limits unchanged. The renderer keeps its existing rule for rejecting back faces.

**What the checks establish.** The game’s original programs supplied the comparison data through the tool-only reference machine. The native side used the model of the vertex shader. The separate graphics and rendering checks exercised real draws, transfers and output images. The matching test cards and sampled routes give evidence for these fixes. They cannot establish exact hardware rounding on every pixel, especially at clipping edges, or coverage of unsampled scenes. No new measurement was made on a physical PS2.

**Release verification.** The updated guest code was rebuilt and the optimization profile retrained with all five [benchmark scenarios](bench_scenarios.tsv). The release build passed all 113 graphics checks and all 167 rendering checks on each of WARP and the RTX 5060 Ti. The complete test images agreed byte for byte. The release and training builds produced identical picture and audio fingerprints for all five scenarios. This compares two builds of the corrected renderer. In a single release run the lobby averaged 279 pictures per second and Tartarus 327, below the 360 benchmark target. The other three exceeded it. Those speeds are a separate performance measurement.

## Follow-up on one-unit depth and fog differences

The three replays now agree with the game’s original programs on all **2,642,855 on-screen depth comparisons** and **2,571,169 on-screen fog comparisons**. I also traced all 49 earlier fog differences, including those outside the image.

A corner can have a computed depth of 122.999992 where ordinary PC arithmetic gives 123. Both place it almost identically in the scene. The PS2 drops the fraction, so the numbers that decide which surface is in front are 122 and 123. A similar change in the fog number can move the final color by one step. A difference at a corner does not imply that a pixel actually changed.

### What caused the differences

**The projection math rounded in the wrong places.** The renderer used the familiar formula for perspective depth and a linear fade for fog. The game sometimes scales the entire camera depth axis by the fog scale first. It divides that same scale by the result. Those factors cancel on paper. On a PS2 each step loses some precision, so cancelling them in advance can change the last whole number. The clipping loop uses an unscaled depth instead. The [camera and object bindings](../src/system/rw_pipelines.cpp) read the game’s choice of loop and reproduce its constants. The [per-draw projection code](../src/render/vu1_projection.h) and [vertex shader](../src/render/shaders/vu1_ps2all.hlsl) now preserve the sequence.

**The placement of the bones and shadow mattered too.** For a character influenced by several bones, the game blends the transformations and applies the result to the corner. The old shader moved the corner separately for each bone and blended the answers. For shadows, the game also adds a depth shift to the camera translation before it moves the corner. These orders differ at rounding boundaries. The relevant programs are at `0x006f8b10` and `0x006f5980`. [The program notes](vu1_programs.md#depth-at-integer-boundaries) give the step-by-step evidence, including the EE camera calculation, the clipping flag and [the fog loops](vu1_programs.md#v-ps2all-fog).

**Even multiplying by one has a direction.** The game starts the perspective depth scale with one on the left. Sony describes [the rounding rule](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=25) and [the operand-order exception](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=89). [Hardware measurements](https://fobes.dev/ps2/detecting-emu-vu-floats) confirm the effect. The [shader arithmetic](../src/render/shaders/vu_float.hlsli) follows [the project's measured arithmetic model](fp_semantics.md) for those operations, including division. [FTOI4](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=76) leaves four fractional bits. [Packed XYZF2](https://github.com/glampert/ps2docs/blob/main/markdown/EE_Users_Manual.md#L13023-L13026) keeps the integer parts of depth and fog. The fixes use the original operations without adding a bias or changing a comparison limit.

### Checking the 49 fog readings in The Journey

Thirteen were inside the shadow image. The arithmetic changes left seven. At those seven the original search paired two frames with the same or nearly the same screen position, the same depth and the same perspective value. Their camera inputs differed. The [checker](../src/diagnostics/vu1_compare.cpp) now breaks these ties using the original camera axis in VU rows 1008–1011. It never uses the desired fog value to pick a frame.

The other 36 came from one point repeated across draws and pictures at X = 645, Y = 205.125. The picture is 640 pixels wide. The game creates a corner five pixels past the right edge. The old search selected an original endpoint only 7/16 of a pixel away. Its depth was ten units higher and its fog one unit higher. At `0x004eeef0–0x004eef6c` the game sets the five-pixel margin. The program at `0x006ef130` tests the edge with [CLIPw](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=73), computes the intersection before dividing and then projects it.

The program calculated the new point on the right edge at `0x006f1b08`. Rebuilding the point on the native triangle gave exactly the original X, Y and perspective value Q. Using its new distance from the camera reproduced both the depth and fog at all 36 occurrences. The raw comparison still shows all 36 differences so they remain visible to anyone checking the result.

### Results at the original settings

I repeated the same three [routes and sampling windows](#runs) with the release build at 1× and 4:3. Across 59,132 pictures the renderer submitted 9,243,190 draws, skipping none. The three runs exited successfully with a 950-second limit each. All 3,363,326 original matches remained in the counts. The 41,704 unmatched corners were outside the picture.

| Route | Earlier one-unit depth differences | Exact on-screen depths now | Exact on-screen fog values now | Triangles checked | Native corners checked in reverse |
|---|---:|---:|---:|---:|---:|
| The Journey | 1,950 | 1,609,832 | 1,560,903 | 682,259 | 851,659 |
| The Answer | 318 | 670,454 | 650,870 | 360,551 | 303,431 |
| Tartarus | 396 | 362,569 | 359,396 | 153,825 | 175,363 |
| **Total** | 2,664 | 2,642,855 | 2,571,169 | 1,196,635 | 1,330,453 |

Every sampled on-screen depth and enabled fog value agreed. The triangle checks and the search back from native corners also passed. The revised projection changed the set of corners meeting the existing screen and triangle-size tests. There were 41 fewer triangle checks and 39 fewer reverse checks. No on-screen color or texture-coordinate comparison failed.

**Why off-screen differences remain in the raw counts.** The nearest original corner can be on a different edge or even in the next animation frame. The [diagnostic](../src/diagnostics/vu1_compare.cpp) now also indexes cuts on the original triangle edges. It requires the same program, camera axis, X, Y and Q before comparing Z or fog. This step can test an intersection even when the old endpoint was the wrong one.

| Route | Raw depth differences outside | Of those, one unit | Explained by native edge cuts | Of those, one unit | All cuts checked | With fog |
|---|---:|---:|---:|---:|---:|---:|
| The Journey | 785 | 226 | 621 | 206 | 706 | 706 |
| The Answer | 132 | 36 | 84 | 36 | 84 | 84 |
| Tartarus | 106 | 6 | 100 | 5 | 100 | 99 |
| **Total** | 1,023 | 268 | 805 | 247 | 890 | 889 |

All 890 independently reconstructed cuts gave the exact depth and every enabled fog value agreed. These include 805 of the 1,023 raw off-screen depth differences. The other 218, including 21 one-unit cases, needed a second check at this stage. [A later replay](#the-218-off-screen-depth-comparisons) recovered them from the original strip geometry.

**Tracing the original programs.** During the investigation I traced the game’s new corners before projection. The temporary trace recorded the three coordinates at the end of the edge calculation. It has been removed. The relevant multiplication steps on the disc were `0x006bb390`, `0x006bb478`, `0x006bb560`, `0x006bb650`, `0x006f1b08`, `0x0074d808`, `0x0074dac8`, `0x00759640`, `0x00759730`, `0x00759818` and `0x00759900`. For all 1,023 raw depth differences, including all 268 one-unit cases, I could identify the newly created point by its exact X, Y and Q. Recalculating depth and fog from its distance reproduced the packed values. This establishes why those comparisons differ. At that time, the 218 cases without an independent reconstruction verified only the projection given the game’s intersection.

**What ran on the GPU.** All 113 graphics checks passed. Both the RTX 5060 Ti and Microsoft's software renderer passed 170 rendering checks and produced identical complete test images. The [depth and fog cases](../src/diagnostics/run_selftest_render.cpp) check the actual pixel and depth buffer. The same perspective triangle gives depth 87 and fog 170 in the direct loop, then 86 and 169 in the clipping loop. A two-bone parallel shadow gives depth 122 and fog 42. The [program notes](vu1_programs.md#v-ps2all-fog) give the inputs. The [build](../CMakeLists.txt) tracks the new shader include as a dependency and compiles the mesh variants with FXC ahead of time.

**Limits.** The replay comparisons use the model of the vertex shader and the game's original programs running in the tool. The two graphics devices verify controlled draws. There is no new physical PS2 capture here. Direct3D still clips triangles, and the exact pixels along a clipped edge and unsampled scenes remain unverified.

## The 218 off-screen depth comparisons

**All 218 are accounted for.** The checker used a list of drawable triangles that left out the edges joining two strips. Once it had those connections, it calculated the exact depth at every crossing.

### How a triangle with no area can still have an edge

The game stores a strip of triangles as a sequence of corner numbers. It can repeat a corner to end one strip and start another. In the sequence `A A B B`, each of the two triangles has two identical corners. Neither covers any area. Both still have the edge from A to B.

When that edge crosses the game's boundary five pixels beyond the screen, the game can create a new corner at the crossing. The PC renderer correctly skips the empty triangles. That left the checker looking for the new corner among nearby vertices, sometimes on a different surface. Sony describes [how triangle strips share corners](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md#L2421-L2425) and [how a vertex can advance the sequence without drawing a face](https://github.com/glampert/ps2docs/blob/main/markdown/GS_Users_Manual.md#L3258-L3266).

**Evidence from the disc.** I checked the relevant portions of the read-only SLUS-21621 executable and verified all 5,561 instruction pairs across the three affected uploads against the [recorded hashes](vu_code.tsv). The game reads each position index at `0x004a16bc` and copies the position through `0x004a16f8`, including repeated indices. The programs then [test the clipping planes](https://www.manuallib.com/download/VU-USER-MANUAL.PDF#page=73) and calculate the crossing before projection. The [instruction addresses and manual references](vu1_programs.md#strip-joins-at-the-clipping-boundary) cover all seven affected side calculations.

**What changed.** The [mesh recorder](../src/system/rw_pipelines.cpp#L545-L564) now preserves the endpoints of these edges for diagnostics, separate from the drawable triangles. The [checker](../src/diagnostics/vu1_compare.cpp#L267-L331) uses the original positions and current camera to calculate each crossing. It checks both candidate frames for a regular triangle edge first. It counts a join only when no regular edge matches. The program, camera axis, screen coordinates and perspective value must match exactly before it compares depth and fog. The checker uses no intermediate intersection from the game's program. No triangles were added to GPU draws and no tolerance changed.

### Replay verification

I reran the same [three routes and windows](#runs) in the release build at 1× and 4:3. The table counts off-screen cases in which the original proximity search reported different depths. The one-unit column is a subset of the newly explained cases.

| Route | From ordinary edges | From strip joins | Joins off by one originally | Total reconstructed | Depth differences at the crossing |
|---|---:|---:|---:|---:|---:|
| The Journey | 621 | 164 | 20 | 785 | 0 |
| The Answer | 84 | 48 | 0 | 132 | 0 |
| Tartarus | 100 | 6 | 1 | 106 | 0 |
| **Total** | 805 | 218 | 21 | 1,023 | 0 |

The raw proximity search still reports 1,023 off-screen differences. All now have independently calculated crossings. Including pairs that already agreed, the checker verified 1,108 crossings and 1,091 enabled fog values, with zero differences. The 2,642,855 on-screen depth checks and 2,571,169 on-screen fog checks still agree.

For reproduction, use `run --headless --vu-check` with the linked inputs and sample windows, `--seconds 950` and no screenshot options. Compare `vu1_check.guard_intersections.join_original_depth_off` with the strip-join column and `depth_off` and `fog_off` with zero. The [counter definitions](vu1_programs.md#strip-joins-at-the-clipping-boundary) explain how they relate to the raw histogram.

The release build passed all 113 graphics checks. The RTX 5060 Ti and the Microsoft software renderer each passed all 170 rendering checks and produced identical test images. These results verify the sampled geometry against the original programs running in the diagnostic tool. They do not establish final pixel coverage on a physical PS2.
