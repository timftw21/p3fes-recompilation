# Persona 3 FES CPU and movie accuracy audit

**USA, SLUS-21621, version 1.00** · Source revision `6148c1d69e490c82fc8529e2978a0cc5049330c7` · 31 December 2026 UTC

**Follow-up** · [Results after the fixes](#results-after-the-fixes) covers the rebuilt player and CPU, comparison with the disc routines, additional physical PS2 tests and remaining uncertainties. The original audit below describes revision `6148c1d`. Its source line numbers refer to that revision.

I read all **22 files and 4,894 lines** in the two requested directories. The strongest evidence for a correction is in movie playback. **All 42 movies decode to the end, yet two calculations change their contents.** The picture conversion rounds some colors differently from a physical PS2. The sound decoder uses different arithmetic from the game's own copy of CRI's audio library. Both issues survive checks that only count pictures or sound samples.

The CPU results are more encouraging. I found **no unexplained failures** in the existing CPU comparisons or the two opening routes. An independent comparison with published console results also supports the unusual arithmetic in this project. The most concrete CPU risk is a write in the original exit routine that the runtime rejects. I did not see that routine execute in play.

[What to address first](#what-to-address-first) · [Disc checks](#disc-and-build-evidence) · [Sound](#movie-sound) · [Color](#movie-color) · [Playback](#movie-playback) · [CPU findings](#cpu-findings) · [Arithmetic](#arithmetic-on-the-ps2) · [File ledger](#file-by-file-review) · [Runs](#checks-and-game-runs) · [All 42 movies](#movie-by-movie-results) · [Limits](#limits-and-next-evidence)

## What to address first

Priority reflects evidence and likely reach. A one-unit color difference can break an exact comparison and still be hard to see. A difference in a sound sample does not imply an audible glitch.

| Order | Finding | Evidence and reach | What a later change should establish |
|---|---|---|---|
| 1 | [M1 · Movie sound](#movie-sound) | **Strong disc evidence.** On the first 32 ms of each movie with audio, the two calculations disagree on 87,914 of 125,952 individual left or right values, across 32 of 41 files. The scale difference alone is sufficient. | Reconcile the movie path with the disc's stereo decoder at its output, before mixing. Preserve declared sample counts. |
| 2 | [M2 · Movie color](#movie-color) | **Confirmed against a published PS2 capture.** The source formula misses 262 of 768 test pixels. On the same decoded inputs the two formulas differ in 37 of the 42 opening pictures. | Match the capture in both the eight-pixel and single-pixel paths. Revisit the existing test and written rule. |
| 3 | [C1 · SDK exit](#c1-the-original-exit-path-can-stop-early) | **Conditional, specific to this executable.** The 32 MiB teardown path writes a CPU register that always raises an unsupported-instruction stop here. Normal frame-limited runs did not exercise it. | Follow the original exit through cleanup and verify the intended exit status. Keep unexpected register writes visible. |
| 4 | [M3 · Timing and delivery](#movie-playback) | **Known assumptions.** No skipped frames reported on the measured routes. The first-frame delay, reconstructed clock, loop handoff and final presentation have no matched console trace. Work can block the game thread. | Check start, final frame and restart on a common clock, including sound at the handoff. |
| 5 | [C2 · VU control](#c2-vector-control-registers-differ-in-isolated-cases) | **Confirmed hardware differences, low exposure.** Several reads, reset timing and forced breaks differ on a measured console. The game's affected setup and polling routines are replaced. | Keep the distinction between game-visible behavior and wider hardware coverage explicit. |
| 6 | [C3 · Fault reports](#c3-a-fault-report-can-point-at-the-wrong-instruction) | **Confirmed reporting limitation.** A protected-page fault can identify only a function, or no function. Register values may predate the failing instruction. | Distinguish a precise instruction address from an estimate and missing state. |
| 7 | [C4 · Time, mapping and traps](#c4-where-the-native-runtime-draws-the-line) and [M4 · Decoder status](#m4-what-a-successful-decode-guarantees) | **Scope and verification limits.** Several deliberate simplifications and comments can make a passing run sound more decisive than it is. | Retain the project's native boundaries. Correct the claims and investigate observable differences first. |

The **Emotion Engine** (EE) is the PS2's main processor. Its **FPU** does arithmetic on fractional numbers. **VU0** works on up to four numbers at once. A **register** is a small storage location inside one of these units. **IPU** is the PS2 image-processing unit. **Sofdec** is the movie player and **ADX** is the compressed sound format inside these movies. A **sample frame** is one moment of sound with both channels. A stereo frame therefore contains two individual values.

For the more technical sections, a **lane** is one of several values operated on together. A **mask** selects which bits or lanes to change. A **flag** records a condition such as overflow. A **sticky** flag remembers an earlier condition until cleared. The **accumulator** stores an intermediate result for the next calculation. A **binding** is a native replacement for an original game or system routine. An **oracle** is the independent source of an expected result.

### How to read the evidence

- **Disc** means a direct read of the owner's image at a named location, or a result clearly attributed to a checked-in index. Addresses beginning with `0x00` in the executable are EE virtual addresses. The storage calculation is below.
- **Console** means a result published by someone who ran a probe on physical hardware. I used the captured numbers where available, distinct from the author's explanation or the behavior of an emulator. I did not have a PS2 recording of this copy of the game.
- **Measured here** means the existing local program ran, or I repeated an explicitly named calculation in memory. Repeating the formula in another language helps isolate the arithmetic. It does not execute the compiled C++ path.
- **Conditional** means the consequence follows if the specified path or input is reached. **Open** means the evidence cannot yet resolve the question. Neither label means a player encountered a bug.

The standard for this audit is the game's behavior within the [native CPU design](../DESIGN.txt#L108-L205), [player binding](../DESIGN.txt#L323-L342) and [accuracy requirements](../DESIGN.txt#L479-L540). A title-specific native port can legitimately omit physical mechanisms when the game sees the same result. Host-only details such as Windows error translation were checked against their own contracts and the game paths that use them. Sony does not specify those APIs.

## Disc and build evidence

The image was opened read-only at `D:\fes-recompilation\Shin Megami Tensei - Persona 3 FES\Shin Megami Tensei - Persona 3 FES (USA).iso`. The [target record](supported_target.json#L1-L30), [two boot files](disc_index.tsv#L28-L29) and [executable census](census.json#L1-L54) supply the reference identity.

| Check | Result and provenance |
|---|---|
| Disc size and volume | 4,594,302,976 bytes. The volume descriptor at sector 16 gives 2,243,312 sectors of 2,048 bytes. |
| Boot configuration | Read 51 bytes at disc offset `0x110970800`. SHA-256 matched `4c118e55bb17875fe87d872c5cdd816eb325745d29595a33e1ae93152b75a630`. The target is NTSC, version 1.00. |
| Executable | `SLUS_216.21` at sector 2,228,615, offset `0x1100C3800`, length 9,096,860 bytes. First 128 bytes agree with the local extraction. Entry `0x00100008`, ELF flags `0x20924000`. One file-backed load starts at file offset `0x80` and covers `0x00100000` through `0x009ACC7F`. The second load has no file contents. |
| Recorded complete hashes | ISO `f8b76ae4e9b9078410571947f2acbe25e4790b0314e9e58c08c69e3ac46f090f`. Executable `d1b163eb20cb72d8764d2b94a8751abfc9e82fce7ae9e692dfaf97d64e3957bc`. These are prior whole-file results from the project. I did not rescan either large file for a new digest. |
| Targeted comparison | A dedicated group of 98 selected executable ranges totaled 132,816 bytes, with the largest 6,520 bytes. Every range matched the local extracted executable. I separately checked the startup, exit, movie sound and IPU paths discussed below. |
| Movies | [One file under SOUND](disc_index.tsv#L6166) and [41 under SFD](disc_index.tsv#L12008-L12048), 2,068,389,888 bytes in total. I checked the first 16 KiB of each at its indexed absolute offset, then made bounded reads for the arithmetic comparisons. The native movie tool streamed each named member to completion separately. |

**How to locate a CPU observation.** For an address in the load above, the position in the ISO is `0x1100C3800 + 0x80 + (address − 0x00100000)`. For example, the potentially rejected Wired write at `0x0050CE90` is at `0x1104D0710`. I used the [function boundaries](functions.tsv), [instruction totals](instruction_mnemonics.tsv), [hardware accesses](hardware_sites.tsv) and indexed searches of existing local translation output to select small ranges. I decoded the relevant fields from the original little-endian words, checked branch targets and call sites and compared those ranges with the extraction. The index helped find locations. The disc supplied the instructions.

**How much code this represents.** The [census](census.json#L5-L54) identifies 1,162,449 instruction locations, 225 distinct mnemonics and 13,014 functions. It follows 6,785 functions from the entry alone. Other starts come from calls, tail jumps and pointers. It reports 552 jump tables with 6,686 entries, no unresolved indirect jumps and no undecodable reached words. The 5,048 indirect **call** sites can still supply new targets at run time. The local generation report counts 119 replaced functions covering 9,050 instructions and 1,153,399 translated instructions. These numbers describe the program on disc, never how often an instruction ran.

| Family | Locations | Relevance |
|---|---:|---|
| Integer operations and multiplication or division | 582,900 + 3,499 | Signed results, overflow, the two result pipelines |
| Branches and jumps | 104,202 + 83,800 | Delay slots, returns and exact lookup of indirect targets |
| Reads and writes | 177,765 + 131,141 | Addresses, alignment, mirrors and partial updates |
| Multimedia integer instructions | 1,695 | Packed operations on several values in one 128-bit register |
| FPU and VU0 arithmetic or transfers | 72,588 + 3,634 | Precision, comparison flags, accumulator state and vector ordering |
| System control and other system operations | 262 + 963 | Interrupts, privileged registers, synchronization and native calls |

The checks used the **existing release executable** and its linked translation. I did not rebuild, regenerate the guest, change a test, edit source or change a binding. No new game data, screenshots, generated code or audio are part of this report. Runtime results apply to the installed build. The source review and the disc comparisons stand separately from its build provenance.

## Movie sound

### M1. Correct lengths hide different sample values

The [movie worker](../src/media/movie.cpp#L216-L238) selects FFmpeg's decoder. It [interleaves and trims its output](../src/media/movie.cpp#L334-L365), then passes those signed 16-bit values to the [movie queue](../src/system/movie.cpp#L28-L51). There is no step that restores the arithmetic of the original decoder. This finding concerns **sound inside Sofdec movies**. Other ADX streams use the game's translated decoder and [PS2RNA calls](platform-bindings.tsv#L149-L156).

An ADX block stores small changes to a predicted sound wave. Each new value depends on two previous values. A small error can therefore affect many later samples even when playback lasts exactly the right amount of time.

The 41 soundtracks have the same relevant header fields. They use version `0x0400`, encoding 3, two channels, 48,000 sample frames per second, cutoff 500 Hz, 18 bytes per channel per block, four bits per change and a 288-byte header. Every stereo block holds 32 moments of sound in 36 bytes. Six headers supply nonzero starting values. The [movie table](#movie-by-movie-results) identifies them individually.

| Calculation | Evidence from this disc | FFmpeg 8.1.3 path | Effect |
|---|---|---|---|
| Size of each change | Mask the block scale to 13 bits, then add 1. Both stereo routines contain this operation for both channels. | [Reads the stored scale directly](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/adxdec.c#L115-L149), reserving the top bit for the end marker. | When a block stores zero, CRI can still add a small change. FFmpeg multiplies that change by zero. |
| Predictor coefficients | The EE converts the two calculated coefficients to integers toward zero. The disc rate and cutoff predict **7,400 and −3,342**. | [Uses `lrintf`](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/adx.c#L23-L34) with [12 fractional bits](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/adx.h#L25-L60). Default nearest rounding gives **7,400 and −3,343**. | A one-unit weight difference feeds back through the previous samples. |
| Starting history | The version 4 header reader extracts two signed big-endian values per channel from byte offsets 24, 26, 28 and 30. | [Header parsing and initialization](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/adxdec.c#L48-L114) do not install those histories. A fresh decoder starts with zeros. | Six movies begin with different predictor state. |
| Combining the terms | Add both products before a single signed shift by 12. Add the scaled signed change and clip to 16 bits. | [Same broad recurrence](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/adxdec.c#L132-L149). | Combining the two terms this way is well supported. Shifting each product separately would introduce a further difference. |

**Evidence inside the game.** These are static observations of the original code under the player binding. The [native creation and playback calls](platform-bindings.tsv#L192-L205) bypass this part of CRI during the headless runs. The addresses let a reviewer check the derivation without redistributing the game.

| Step | Observed EE locations and meaning |
|---|---|
| Movie starts an audio stream | In the [Sofdec area](functions.tsv#L12328-L12332), `0x00587898` calls `0x005484E0`. Its call at `0x00548500` reaches [`adxt_StartSj`](functions.tsv#L11069-L11070) at `0x00548520`. The first routine is indexed through a pointer, so the static link alone does not prove a particular live callback order. |
| Recognize the ADX header | A call at `0x00542264` leads to `0x00537D90`. The ADX arm at `0x00537DEC` reaches [`ADXB_DecodeHeaderAdx`](functions.tsv#L10702) at `0x005379F8`. |
| Set initial history | `0x00537BF4` calls [`0x00539CD8`](functions.tsv#L10761). Version 4 accesses the four header fields at `0x00539D7C–0x00539DDC`. The call at `0x00537C28` goes to [`0x0054CCC0`](functions.tsv#L11151-L11152), storing the values in decoder state at offsets 40, 42, 44 and 46. |
| Calculate the weights | `0x00537C18` goes through `0x0054CC98` to [`0x00539858`](functions.tsv#L10756). The final `CVT.W.S` operations at `0x0053998C` and `0x00539994` precede halfword stores at `0x0053999C` and `0x005399A4`. See [Sony’s instruction manual, CVT.W.S, page 356](https://docs.alexrp.com/mips/ee_insns.pdf#page=356) and [the port's conversion rules](fp_semantics.md#L1-L19). |
| Reach stereo processing | `0x005385E4` goes through `0x00538460` to `0x0054CDB8` for the two-channel setting. From `0x00542B48` the decode path passes through [`0x005389B0` and `0x00538860`](functions.tsv#L10739-L10740) to [`0x0054CE90`](functions.tsv#L11166). The stereo arm supplies state and coefficients at `0x0054CF08–0x0054CF38`. |
| Check both stereo implementations | [`0x0053AD00`](functions.tsv#L10767-L10769) selects `0x0053A9B8` or `0x0053A5F0`. The scale sequences are at `0x0053AA90–0x0053AA9C` and `0x0053AAF4–0x0053AB00`, and at `0x0053A6C4–0x0053A6D0` and `0x0053A728–0x0053A734`. The predictor shifts include `0x0053AB48` and `0x0053A780`. The separate mono routine at `0x0053A410` was not used to infer stereo behavior. |

An independent implementation documents the same [version 4 history and weight calculation](https://github.com/vgmstream/vgmstream/blob/cd98dc3337de202a7bf641a3e6e718546f1ecb99/src/meta/adx.c#L189-L215) and [scale increment, nibble order and single shift](https://github.com/vgmstream/vgmstream/blob/cd98dc3337de202a7bf641a3e6e718546f1ecb99/src/coding/adx_decoder.c#L22-L79). Its distinction between decoder versions matters. The instructions on this disc decide which rule to use. With the given rate and cutoff the mathematical weights before conversion are approximately 7,400.338 and −3,342.591. I inferred the CRI integer pair from that calculation and the observed conversion instructions. I did not capture the intermediate results of the game's trigonometric routine on a console.

### First-packet comparison

I read the 2,048-byte sector at file offset `0x2000` in each of the 41 sound-bearing movies. In each case the first audio payload begins 25 bytes into this sector, with 2,016 bytes of payload. Removing the 288-byte header leaves 48 complete stereo groups, **1,536 sample frames per file**. The comparison used 83,968 bytes of sector reads. It produced counts only.

I took signed four-bit changes high half-byte first, kept the two channels separate, shifted the sum of both predictor products right by 12 and clipped each result before using it in the next prediction. I also streamed just those packets through the locally installed FFmpeg 8.1.1 command-line decoder, one at a time. **All 125,952 values agreed with the FFmpeg side of the calculation.** The project links [8.1.3](../third_party/ffmpeg/VERSION.txt#L1-L21). The local 8.1.3 copies of `adx.c`, `adx.h` and `adxdec.c` were byte-for-byte identical to the versioned upstream files cited above. The command-line cross-check is independent of the project's executable.

| Change from the FFmpeg calculation | Individual channel values changed | Files with any difference | Largest absolute difference in one value |
|---|---:|---:|---:|
| Scale only | 88,125 | 32 | 472 |
| Integer coefficients only | 43,132 | 32 | 380 |
| Starting history only | 3,689 | 6 | 86 |
| All three together | **87,914** | **32** | **682** |

The rows overlap. Feedback can cancel a difference as well as create one. Of 74,959 nonzero changes in the input, **35,250 occur with a stored scale of zero**. All sampled scales fit in 13 bits. The scale increment alone therefore establishes a real issue even if a later trace refines the coefficient or history calculation. The largest combined gap was in `P3CT006`. The first packet in the other nine files agreed. This leaves later packets untested. This sample cannot establish how often a player would hear a difference.

**What to verify when changing code.** Compare the very same compressed blocks through the original stereo routine and the movie worker before either goes to the mixer. Include a zero-scale block with nonzero changes, a nonzero initial history, a later non-silent passage and a partial final block. Keep the [existing length and end checks](../src/media/movie.cpp#L387-L411). Changing a volume slider cannot repair a difference that depends on earlier samples.

## Movie color

### M2. Dark pixels and negative products

[Both conversion paths](../src/media/movie.cpp#L67-L111) differ from a published physical PS2 measurement. The first issue is treating every brightness value below 16 as 16. The second is how negative numbers are rounded. Cutting a negative fraction toward zero takes −1.4 to −1. The signed right shift in this code takes it to −2. The difference often survives the final rounding step.

Sony's [EE User's Manual, section 8.6.1, printed pages 205–207](https://studylib.net/doc/25813272/emotion-engine-user-s-manual) describes the color coefficients, precision, rounding, clipping and alpha thresholds. The description of the intermediate brightness and discarded bits is insufficient to predict these two edge cases reliably. A [SCPH-30001 color conversion probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ipu-hardware.md#L19-L41) and its [measured arithmetic](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ipu-hardware.md#L65-L87) supply the missing evidence.

**Why this is relevant to FES.** The disc contains [IPU color conversion commands](hardware_sites.tsv#L990-L996) at `0x0050237C` and `0x00502404` in the picture-processing code. The first uses command `0x700003FF`, the other the same command family with a count. The [threshold setup](hardware_sites.tsv#L1127-L1130) at `0x00502CA4` writes `0x90000000`. Those settings support an unsigned RGB32 comparison with zero thresholds for the selected conversion. The original library is bypassed at runtime, so this is static evidence of the intended mode. It does not trace every picture through the IPU.

| Step | Current source | Result supported by the capture |
|---|---|---|
| Center the input | [Vector line 86](../src/media/movie.cpp#L78-L89) uses saturating subtraction. [Scalar line 102](../src/media/movie.cpp#L101-L107) uses a lower bound of zero. | Keep signed `Y − 16` all the way into the brightness product. Keep `Cb − 128` and `Cr − 128` as already implemented. |
| Reduce each product | The arithmetic right shifts at lines 84 and 102–106 round down. | Divide each signed product by 64, dropping the fractional part toward zero. Use 149 for brightness, 204 for red, 50 and 104 for green, 258 for blue. |
| Combine and pack | Red adds the red term. Green subtracts both chroma terms. Blue adds the blue term. Each result adds one, shifts by one and clips to 0–255. | Keep these steps, one chroma pair per 2 × 2 block, red/green/blue/alpha byte order and alpha 128 for the measured mode. |

### Repeating the console measurement

I used the published [probe definition](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/ipu-probe#L1131-L1152) and [raw hardware results](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results). The uncompressed SHA-256 prefixes of `ipu-csc.in.gz` and `ipu-csc.out.gz` were `22d093b7fbaf4128` and `5c24cd82ff4cacc4`. The first zero-threshold RGB32 case has three 16 × 16 blocks. The input begins at byte 32 with 256 brightness, 64 blue-chroma and 64 red-chroma bytes per block. The output begins at byte 48 with 1,024 bytes per block. I evaluated the expressions independently in memory against those recorded outputs.

| Calculation | Pixels with any wrong channel, out of 768 | Red | Green | Blue | Largest channel error |
|---|---:|---:|---:|---:|---:|
| Current formula | **262** | 102 | 120 | 126 | **20** |
| Keep negative brightness only | 166 | 66 | 59 | 55 | 1 |
| Cut products toward zero only | 160 | 75 | 82 | 81 | 19 |
| Both changes in the calculation | **0** | 0 | 0 | 0 | 0 |

All 768 alpha values were 128. Channel counts can exceed pixel counts because one pixel can have two or three wrong components. The zero result applies to this measured mode and set of inputs. It does not validate every IPU setting.

**The current test explicitly expects two of the old results.** With blue and red chroma at 90 and 240, brightness 0 currently gives red 179. The hardware-supported formula gives **160**. At brightness 235, green changes from 179 to **178**. The [graphics self-check](../src/diagnostics/run_selftest_graphics.cpp#L1081-L1087) is two pixels wide. It exercises bottom-up row addressing and the scalar tail. All real widths here are multiples of eight, so the movies use the vector loop for the entire row. The [written pixel rule](movies.md#L89-L96) also endorses 179 for that green example. A passing check today preserves the discrepancy.

### How much changes in game pictures

For each indexed movie I followed 2,048-byte packs from the start, selected video payloads, verified an independently decodable first picture (an I-picture) and stopped at the next picture. Sequence data began at relative byte 6,174 in the silent file and 10,270 in the others. The header and picture pass made 1,367 bounded reads totaling 3,401,728 bytes including overlaps. The largest read was 16 KiB. The separate FFmpeg 8.1.1 command-line decoder supplied one planar 4:2:0 picture at a time in memory. Both color calculations received exactly the same decoded pixels.

- **4,313,610 of 10,602,496 pixels** differed in at least one channel, about **40.68%**. There were 5,989,750 changed channel values. The largest change was **4 out of 255**. Five first pictures matched completely.
- 4,152 input pixels had brightness below 16. Only 1,327 of those changed after clipping. Most of the differences in these pictures therefore come from rounding the chroma products.
- In the opening `P3CTOP2`, 166,229 of 286,720 pixels changed. The largest channel difference there was 4. The [per-movie counts](#movie-by-movie-results) make clear how much the first pictures vary.

These figures describe how often **the two conversions** disagree on game inputs. They are neither a full-film error rate nor a physical capture of the game. The MPEG decompression stage, including the inverse transform and prediction of later pictures, can introduce separate differences before the color function runs. The [IPU measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ipu-hardware.md) and the [FFmpeg decoder](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/mpeg12dec.c) do not establish bit-for-bit agreement of that earlier stage.

## Movie playback

### M3. Lengths agree, presentation timing has limits

**What worked.** The [header inventory](movies.tsv#L1-L43), the fields read directly from the ISO and the [full native decodes](../src/diagnostics/movie_command.cpp#L17-L93) agreed on the formats. There are 39 MPEG-1 and three MPEG-2 movies. The three MPEG-2 files are `P3CTOP`, `P3FCT003` and `STAFF_ROLL_F`. Aspect codes are 12 for MPEG-1 and 2 for MPEG-2. The code returns the stored pixels. Aspect correction, placement and the final frame drawn by the game are separate questions.

| Group | Count | Stored size | Exact pictures per second | Embedded sound |
|---|---:|---|---|---|
| SFD, shorter image height | 27 | 640 × 368 | 30,000 / 1,001 | One stereo ADX stream each |
| SFD, taller image | 14 | 640 × 448 | 30,000 / 1,001 | One stereo ADX stream each |
| SOUND/P3CT003 | 1 | 512 × 448 | 30 | None |

Directory selection matters. `SOUND/P3CT003.SFD` has 749 pictures. `SFD/P3CT003.SFD` has 1,200 and audio. The [path resolver and reader](../src/system/movie.cpp#L119-L189) and [game wrapper](movies.md#L48-L63) explain the distinction. The Journey run requested the latter. Both files decoded separately. A test based on the bare filename would be ambiguous.

**Clock arithmetic is sound for the indexed rates.** [`frame_at` and `duration_ticks`](../src/media/movie.cpp#L19-L25) use [FFmpeg's directed integer rounding](https://ffmpeg.org/doxygen/8.0/group__lavu__math.html). At a 294,912,000 Hz EE clock an ordinary movie frame spans 9,840,230.4 ticks. The silent 30 fps file uses 9,830,400. Rounding the current index down and rounding the end of the entire run up make the boundary consistent. For the first rate, tick 9,840,230 remains in frame 0 and tick 9,840,231 enters frame 1. Multiplying a rounded per-frame duration repeatedly would accumulate error. The code avoids that. All observed lengths and clock rates fit the signed arithmetic used here.

**Timing is reconstructed.** A presentation timestamp tells a player when a picture or sound packet belongs on the clock. The [video parser](../src/media/movie.cpp#L368-L386) receives unspecified timestamps, the [new video packet](../src/media/movie.cpp#L326-L332) carries the compressed content, and [`VideoFrame`](../src/media/movie.h#L27-L34) retains only display index, size and pixels. The player relies on the decoder's picture ordering, then a constant frame rate. Audio uses the total number of prior sample frames divided by rate. An offset, a later change in cadence or an intentional gap would not be preserved by these interfaces.

The first video timestamps were zero in all 42 files. All 41 first audio timestamps were also zero. The project's earlier [full walk of sound packet headers](audio_accuracy_audit.md#L227-L234) recorded 95,786 audio packets and 95,745 consecutive pairs, all advancing 3,360 ticks on a 90 kHz clock. That equals 1,792 sample frames, the capacity of 2,016 bytes of stereo blocks. **The first packet holds only 1,536 actual sample frames** because its first 288 bytes are header. Assigning every packet's timestamp directly to its first decoded sample could itself insert a 256-frame gap. The evidence favors counting actual samples for continuous audio here. Full validation of video timing would also need presentation order, repeated fields and the original player's behavior.

**The end of the audio and the end of the picture are different measurements.** At 48 kHz each usual picture spans 1,601.6 sample frames. Of 41 soundtracks, four end exactly with the video, 31 run slightly longer and six end earlier. The longest excess is 18.2 sample frames or 0.379 ms in each of `STAFF_ROLL_A` and `STAFF_ROLL_B`. Three shortfalls exceed one sample frame.

| Movie | Sound ends before video by | Meaning |
|---|---:|---|
| `P3CT019_01` | 1,200 sample frames, 25 ms | The header declares exactly 25 seconds of sound for 750 pictures at 30,000 / 1,001. |
| `STAFF_ROLL_F` | 880 sample frames, 18.33 ms | The decoded audio count reaches the declared count. |
| `P3FCT007` | 432 sample frames, 9 ms | The last picture can legitimately outlast the audio. |

These differences are present in the source durations. The [audio drain](../src/media/movie.cpp#L334-L365) trims block padding to the declared length. **35 of 41** declarations end partway through a 32-frame block, so that check has practical value. The [caller](../src/system/movie.cpp#L200-L260) tells the mixer about an exhausted non-looping track after the queue empties. Stretching the audio to eliminate these differences would change the original duration.

### Start, delivery and restart

| Observation | Assessment and evidence |
|---|---|
| Preparation | The [caller sets 100 ms](../src/system/movie.cpp#L69-L84) before playback. The [project rule](movies.md#L75-L81) explicitly identifies this as a choice. Disc timestamps start at movie time zero and cannot establish the delay between a game call and the first visible picture. |
| Delivery | A request for a later picture drops older ones and keeps the exact requested picture available. A normal request consumes it once. [`reach_frame`](../src/media/movie.cpp#L416-L436) checks the queue before the finished flag, so a finished worker can still have pictures to display. |
| Skipped pictures | [The skip counter](../src/system/movie.cpp#L368-L405) measures gaps before a newly delivered picture. It cannot count an unrequested tail. In the extended title run `P3CTOP` decoded 2,800 pictures, delivered 2,790, reported zero skipped and was followed by a new opening. This is a real ten-picture difference between two counters, about a third of a second. It could be the game's own transition. There is no basis yet to force those pictures on screen. |
| Sound | The worker submits copied blocks with a sample-based time. The [caller](../src/system/movie.cpp#L28-L51) rounds how much of a late block to omit. It moves whole blocks starting before the lesser of the desired lead and reported progress. The 0.25-second lookahead describes how much to queue. Actual playback alignment needs a separate measurement. |
| Restart | [The loop branch](../src/system/movie.cpp#L222-L254) replaces the decoder, moves the origin by complete movie lengths and resets both indices. Audio for the reopened decoder can wait for the next update. The first `P3CTOP` soundtrack runs five sample frames past nominal video time. Check a true loop at the mixer boundary before diagnosing a gap or click. The title sequence recorded a new start request, which leaves this internal loop branch unverified. |
| Blocking | [Opening](../src/media/movie.cpp#L152-L274) allocates buffers, performs the stream probe and waits for first-picture information on the calling thread. [Frame and audio requests](../src/media/movie.cpp#L416-L451) can wait, and [destruction](../src/media/movie.cpp#L142-L150) joins the worker. This conflicts with the [goal of avoiding blocking work on the EE thread](../DESIGN.txt#L561-L571). It can affect wall-clock smoothness even if the virtual frame counts repeat. No wall-clock hitch was measured here. |

A later timing comparison should separate the **start call**, **first visible frame**, **first audible sample**, **last delivered picture** and **next start**. Headless virtual time can settle ordering inside this port. Only a matching recording or a trace from the original player can settle the intended delay and transition.

### M4. What a successful decode guarantees

- **Reader.** [The custom input callbacks](../src/media/movie.cpp#L29-L61) bound reads to the movie's extent, distinguish a true end from a premature zero read or exception, reject negative positions and checked-add overflow, and handle size queries and forced seeks. A seek past the end leads to an end indication on read. The [volume adapter](../src/system/movie.cpp#L164-L189) bounds it again. This fits the [FFmpeg custom IO contract](https://ffmpeg.org/doxygen/8.0/avio_8h.html).
- **Selection and parsing.** [The probe](../src/media/movie.cpp#L178-L252) uses 256 KiB and half a second, chooses the first video and the requested audio stream and allows the silent file. A missing video codec identifier selects the MPEG-2 decoder, which can read these MPEG-1 pictures too. The first returned frame refines the rate and reports the codec. The actual results agreed with the independent sequence headers including the 30 fps exception. A future unknown file could still hit the default rate.
- **Ordering and end.** The [parser and drain loops](../src/media/movie.cpp#L316-L413) consume each chunk, reject a stalled parser, receive output until more input is needed and flush the parser before the final decoder drains. That order protects delayed pictures. It agrees with the [parser interface](https://ffmpeg.org/doxygen/8.0/group__lavc__parsing.html) and [send and receive rules](https://ffmpeg.org/doxygen/8.0/group__lavc__encdec.html). I found no lost final block or reported read error on this disc.
- **Buffering.** [Queue state](../src/media/movie.h#L86-L113) and [worker waits](../src/media/movie.cpp#L300-L315) normally keep 12 pictures for this caller. A pending audio request can raise that to 90 to get past video multiplexed before sound. A stalled producer only satisfies the audio wait if the queue is still full under the current limit. At 640 × 448 the 90 pictures alone occupy about 98.4 MiB. One more converted picture can wait outside the queue. Ninety is not an absolute cap if a different caller explicitly asks for more.
- **Status wording.** [The public comments](../src/media/movie.h#L61-L84) imply stronger guarantees than the worker provides. `open` can succeed as soon as dimensions and rate are known, before that picture is converted or queued. A later exception also sets `finished` and freezes the partial total. Always inspect `error()`. `audio_samples()` counts even with no sink. The tool and [native player](../src/system/movie.cpp#L207-L229) check the error. Counts alone cannot certify presentation or sound output.
- **Bad-input limits.** [The worker](../src/media/movie.cpp#L276-L303) rejects the wrong pixel format and invalid dimensions. It uses the first dimensions for metadata. No per-picture comparison with those first dimensions or explicit corrupt-frame flag check appears here. FFmpeg can conceal decode problems. The final length check requires that an ADX header actually arrived, so a declared audio stream that supplied no packets could evade that particular check. [Global logging is silenced](../src/media/movie.cpp#L157-L161). These are diagnostic limits for unexpected data. The indexed disc supplied all 41 expected audio counts.

## CPU findings

### C1. The original exit path can stop early

**Conditional failure.** When the original program returns through its 32 MiB cleanup routine, it tries to set a register named **Wired**. This register reserves a group of address translations on a PS2. The port already maps this memory permanently. It handles the later calls that set individual mappings, yet the earlier register write is rejected. This can turn an otherwise orderly game exit into an unsupported-instruction report.

1. The [entry routine](functions.tsv#L2-L3) calls the game at `0x00100208` and has a tail path to [`0x0051F6A0`](functions.tsv#L10376). At `0x0051F720` that cleanup code references `0x00100218`. The latter jumps to [`0x0050DA58`](functions.tsv#L10177-L10178). Its call at `0x0050DA64` goes through `0x0050D998` to [`0x0050CE00`](functions.tsv#L10160-L10161).
2. The call at `0x0050CE08` asks `GetMemorySize`. The [default is 32 MiB](../src/system/kernel.h#L61) and [the service returns this option](../src/system/kernel_calls.cpp#L471). The comparison at `0x0050CE0C–0x0050CE14` selects `0x0050CE40` via `0x0050CE1C` for that size. A different size takes the separate [`_InitTLB` path](platform-bindings.tsv#L59-L61).
3. After a call at `0x0050CE88` to `0x00505EC8` returns, **`0x0050CE90` writes zero to COP0 register 6**. There is no conditional branch between entry into this routine and that write. A second write at `0x0050CF68` sets the reserved count. [Sony's Core User's Manual, page 68](https://docs.alexrp.com/mips/ee.pdf#page=68) identifies the register. [PS2SDK's corresponding 32 MiB setup](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/ee/kernel/src/tlbfunc.c#L135-L177) independently shows why it is written twice.
4. [The emitter](../src/recompiler/emit_insn.cpp#L838-L842) passes `MTC0` to [`mtc0_write`](../src/cpu/runtime.cpp#L168-L182). The only accepted destination is Status, register 12, and only its coprocessor-enable bits may change. Register 6 always stops. I verified the current translated owner contains both write calls. The first comes before the first `_SetTLBEntry` call at `0x0050CEE0`. [The later service](../src/system/kernel_calls.cpp#L480-L490) only records the call, consistent with [K-TLB](kernel_semantics.md#L67). Its existence cannot cover the earlier write.
5. [`KExit`](platform-bindings.tsv#L6) would follow at `0x0050DA78` through the stub at `0x00502D80` after the helper returns. The [binding inventory](platform-bindings.tsv#L43) names the same cleanup chain.

**Scope.** Neither completing a frame-limited run nor closing the Windows application proves that the game's entry function returned through this chain. I saw zero TLB entries set during the measured opening routes. Earlier cleanup calls may themselves end execution. The specific prediction is a stop **if execution reaches `0x0050CE90`**. A later correction should honor the SDK's cleanup operation and guest exit status within the fixed map. Unrelated privileged writes should still be diagnosed.

**I checked all five `MTC0` writes in the reached program.** The [instruction index](instruction_mnemonics.tsv#L201-L217) contains five `MTC0` and one `ERET`.

| EE location | Register and action | Exposure |
|---|---|---|
| [`0x004E01D0`](functions.tsv#L9690) | Status, enabling CU2 | Supported when the other bits are unchanged. This is what the surrounding read and bit operation intend. |
| `0x0050CE90` and `0x0050CF68` | Wired, clear and restore count | Both rejected as discussed above. |
| [`0x0050DC60` and `0x0050DC6C`](functions.tsv#L10184) | Status and ErrorEPC, followed at `0x0050DC74` by return from exception | Limited Status support, no ErrorEPC write and an explicit stop for `ERET`. The [timer service bindings](platform-bindings.tsv#L68-L73) replace the public path into this low-level helper. No evidence to treat it as a second active exit bug. |

### C2. Vector control registers differ in isolated cases

**What a PS2 does.** A register can have more than one number, and some commands take several instructions to become visible. Sony documents the main transfers in the [VU User's Manual, page 234 onward](https://docs.alexrp.com/mips/ee_vu.pdf#page=234). The [physical control-register measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/vu-hardware.md#L177-L212) cover 227 cases, repeated on a SCPH-30001. I also checked the published [`vu0-control.out.gz` data](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) with uncompressed digest prefix `1e0a91b2a712b4b4`. The [ps2autotests transfer capture](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/vu0_macro/transfer.expected) is a second reference for the circumstances of those transfers.

| Register or action | [Current implementation](../src/cpu/vu0.cpp#L546-L594) | Physical evidence and consequence |
|---|---|---|
| 16, 17, 18, 20, 21, 22 | Writable sticky status bits, read-only multiply flags, 24 clipping bits, 23 random-register bits, full I and Q values | The observed write masks support these widths. The game uses I and Q heavily relative to the other controls. |
| 19 and 23 | Unsupported read | Revision `0x2E20` and zero respectively on the measured unit. A revision value is machine dependent. |
| 24 through 27 | 24 and 25 stop. 26 reads zero. 27 stores a 16-bit address. | Alternate numbers for 28 through 31. A read of 25 can reflect a forced break. The program counter at 26 can change after reset. |
| 28, FBRST | Retains the two debug-enable pairs under mask `0xC0C`. Reset clears the affected pair immediately. | The capture retains those enables during the first few instructions. The exact window depends on pairing and stalls. A fixed delay inferred from one run would overstate the evidence. |
| 29, VPU_STAT | Always zero | A forced break can leave bit 3 or 11 set even with no running program. Reset clears the corresponding condition. |
| 30 and 31 | Unsupported read and write | 30 also reads the program counter. 31 reads the address shared with 27. Writing 31 can start VU1. Stopping such a launch is consistent with the native design. A readable alias and starting a program are different operations. |

The [existing VU checks](../src/cpu/selftest.cpp#L602-L616) expect immediate clearing and an idle unit. They establish the port's current policy. Hardware does not guarantee the same adjacent read. The global FBRST state is intentionally separate from a thread's saved registers.

**Which differences can this game see?** I accounted for the 17 reads and 83 writes of VU control registers in the original functions, including the routines replaced by bindings. The [instruction list](instruction_mnemonics.tsv) and the counts from the targeted EE ranges agree.

| Register | Reads | Writes | Disc evidence |
|---|---:|---:|---|
| I, number 21 | 0 | 78 | Scalar input to vector arithmetic. |
| Q, number 22 | 9 | 2 | Root and reciprocal-root results, plus the explicit Q setup described [below](#vector-results-and-waiting). |
| FBRST, number 28 | 3 | 3 | `0x004D6B14`, `0x004D6B34`, `0x004D6B38`, `0x004D6B40`, `0x004F9078` and `0x004F9080`. The [two reset wrappers](platform-bindings.tsv#L159-L160) are replaced. |
| VPU_STAT, number 29 | 5 | 0 | `0x004D448C`, `0x004D45B0`, `0x004F9AB4`, `0x004F9AD4` and `0x004F9CB0`. These are inside [the queue runner and path synchronization bindings](platform-bindings.tsv#L167-L168). |
| Other controls, including the aliases and vector flags | 0 | 0 | No direct exposure in the reached instruction inventory. |

The reset and busy-state discrepancies are real for a general CPU model. The currently bound FES paths give them low priority. A change to the bindings or the introduction of new guest code would justify revisiting this conclusion.

### C3. A fault report can point at the wrong instruction

The program counter, shown as `pc`, normally identifies an instruction. Three different sources feed that field.

| Source | What can safely be inferred |
|---|---|
| [Explicit guest checks](../src/cpu/guest.h#L105-L167), [known hardware accesses](../src/cpu/runtime.cpp#L88-L111) and [stop helpers](../src/cpu/stop.cpp#L85-L107) | An emitter-supplied instruction address and access width can be precise. The width is stored alongside the load or store flag. |
| [Protected-page and stack faults](../src/cpu/fault.cpp#L31-L110) | Windows supplies the host faulting address and access type. The code tries to recover a unique registered **function start** from unwind information. It stores that start or zero as `pc`. It has no instruction-sized guest map or width here. A host-stack overflow carries a host address. |
| [Function attribution](../src/cpu/runtime.cpp#L58-L65) | The nearest known start at or below an address is a useful clue. No end bound is checked. Gaps, extra entry points and addresses beyond code can therefore produce misleading names. |

For a concrete example, the local registered table has **13,078 distinct increasing entries**. Its last is `0x005A1CE0`. The [last indexed function](functions.tsv#L13015) ends just before `0x005A1CEC`. Calling `function_containing` on `0x005A1CEC` still returns `0x005A1CE0`. That is an inference about the report. [Actual target lookup](../src/cpu/runtime.cpp#L35-L56) requires an exact match, even after a cache hit. It would reject the end address. I found no bypass of the verified target table.

The [Windows exception record](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record) and [unwind lookup](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtllookupfunctionentry) explain the limits. A leaf can lack unwind metadata. Two identical functions can share one machine-code address. The filter deliberately declines unrelated exceptions and ambiguous attribution. [The header](../src/cpu/fault.h#L10-L26) already describes this fallback. The [JSON writer](../src/cpu/stop.cpp#L120-L187) still uses the same `pc` field for both cases and omits unknown widths.

The JSON correctly warns that saved registers reflect the last write-back. Promoted values still in native locals can be newer. It prints the low 64 bits of each general register, both pairs of multiply results, the shift amount and internal FCR31. It omits the upper general lanes, floating and vector registers, both accumulators and overflow history. The stored FCR31 also lacks the fixed bits that [the guest reads through CFC1](../src/cpu/ps2float.h#L99-L117), and optimized code can omit unused flags. A stop report alone cannot reconstruct a precise multimedia or floating-point failure.

For an unresolved call [the outer runner](../src/system/program.cpp#L51-L57) correctly attempts to save four target bytes while the arena exists. It checks the entire range first. An invalid target can therefore have no byte field. A future report should identify the quality of the address, which values were saved, and whether target memory was unreadable.

### C4. Where the native runtime draws the line

**Address space.** The [layout](../src/cpu/layout.h#L16-L60) and [arena](../src/cpu/arena.cpp#L80-L159) reserve a 4 GiB address range beginning at host address 16 TiB. A single 32 MiB section appears at guest bases `0x00000000`, `0x20000000`, `0x30000000`, `0x80000000` and `0xA0000000`. Writes through any mirror reach the same bytes. The 16 KiB scratchpad at `0x70000000` and the two 4 KiB VU0 ranges at `0x11000000` and `0x11004000` are separate. The protection gaps are deliberate. This fits the [target map](../DESIGN.txt#L153-L169), [Sony memory organization](https://docs.alexrp.com/mips/ee.pdf#page=113), [scratchpad description](https://docs.alexrp.com/mips/ee.pdf#page=125) and [PS2SDK mapping tables](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/ee/kernel/src/tlbfunc.c#L91-L133).

There is a wording error in [`layout.h` lines 35–36](../src/cpu/layout.h#L35-L36). VU1 code and data **do have EE address ranges** on the PS2, `0x11008000` and `0x1100C000`. See [PS2tek's EE memory map](https://israpps.github.io/ps2tek/) and [Sony's system manual](https://studylib.net/doc/25813272/emotion-engine-user-s-manual). They are inaccessible in this port because of the designer's binding boundary. Opening those pages to make a stray access succeed could hide a missing binding.

The arena validates every load range before modifying RAM and clears the memory-only portion. Copying `image.image()` for the file-backed load is valid because [the ELF reader](../src/recompiler/elf.cpp#L51-L65) rejects a second file-backed segment and the actual disc has just one. The fixed base remains a host availability assumption. [Windows placeholder allocation](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc2) and [mapping replacement](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-mapviewoffile3) allow this construction. Reservation failure is reported, and partial construction is unwound. I found no mapping or loader error for this target.

**Caches and privilege.** Mirrored bytes are always coherent in the port. A physical PS2 can have dirty cache lines, different privilege levels and a changing address map. [The emitter](../src/recompiler/emit_insn.cpp#L625) sends 17 cache operations, 348 `SYNC` and 364 `SYNC.P` sites to a compiler barrier. Four TagLo reads at `0x005039CC`, `0x00503A08`, `0x00503B0C` and `0x00503B48` are in [cache-related routines](functions.tsv#L10043-L10045). No physical cache tag is built here. The other 87 `MFC0` reads are Status. None reads Count. The [fallback increment of 256 per Count read](../src/cpu/runtime.cpp#L154-L167) is for a missing clock service. It is not a timing discrepancy demonstrated in this executable. Compare [Sony on Count, Status and TagLo](https://docs.alexrp.com/mips/ee.pdf#page=70), pages 70, 73–74 and 86.

**Interrupts and time.** [Context setup](../src/cpu/context.h#L94-L120) supplies a running kernel with both interrupt enables set. It checks exception and error level, privilege and the permission bit before `EI` or `DI` changes the second enable. The disc contains 92 `EI` and 73 `DI` sites. This is a post-boot starting state. A console resetting into firmware starts differently, as described by [Sony](https://docs.alexrp.com/mips/ee.pdf#page=73) and the [hardware notes](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L32-L47). The port does not implement general coprocessor-unusable traps. Numeric operations can proceed without reproducing every enable and privilege transition.

The [runtime budget](../src/cpu/runtime.h#L59-L85) charges 16 EE cycles per loop back-edge. [Kernel calls](../src/system/kernel.cpp#L812-L831) also advance virtual time. This makes a busy loop progress predictably. It cannot reproduce data-dependent CPU stalls, simultaneous instruction issue, cache misses or exact interrupt latency. The 201 `BC0F` sites depend on a [service-provided condition](../src/cpu/runtime.cpp#L183-L192), with a named stop if missing. The [timer comment](../src/cpu/runtime.h#L94-L102) groups HOLD with the registers for all four timers. Only timers 0 and 1 have HOLD according to [Sony, timer chapter, pages 33–39](https://studylib.net/doc/25813272/emotion-engine-user-s-manual). The [actual handler](../src/system/timers.cpp#L53-L61) already restricts it correctly.

**Hooks and exceptions.** The [partial-step hooks](../src/cpu/runtime.h#L31-L56) and [visual timing helpers](../src/cpu/guest.h#L77-L103) belong to optional enhanced presentation. The normal fraction is zero. The write hook sees selected bytes before a store. Some guards are downstream in [kernel handling](../src/system/kernel.cpp#L812-L825) and [graphics handling](../src/system/graphics.cpp#L590-L601), with explicit exceptions. A missing guard at the immediate CPU wrapper alone does not prove an unintended effect. All measured accuracy runs used original settings.

An arithmetic trap, break or bad address becomes a structured stop. The port does not build and resume a complete guest exception frame with the branch-delay indicator, exception program counter and cause registers. This follows the [project's decision to stop](../DESIGN.txt#L170-L183). It limits comparisons with [measured exception behavior](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L128-L151) if a future route depends on recovery. I found no such recovery dependency on these routes.

## Arithmetic on the PS2

### Integer operations, memory and packed data

I found **no demonstrated error in the reached integer calculations**. Several cases that look suspicious under ordinary desktop arithmetic are deliberate PS2 behavior. The checks below combine the disc's [instruction inventory](instruction_mnemonics.tsv), the [EE Core Instruction Set Manual](https://docs.alexrp.com/mips/ee_insns.pdf) and recorded hardware results. Sony's rules take precedence over a generic MIPS reference where the two architectures differ.

| Area | What the code does and what the game uses | Assessment |
|---|---|---|
| Registers and effective addresses | [The saved context](../src/cpu/context.h#L13-L94) has 32 aligned 128-bit general registers, two 128-bit result registers, the funnel shift amount, raw floating registers and vector state. [Address calculation](../src/cpu/guest.h#L678-L698) takes the low 32 bits plus the offset, with 32-bit wrap. | Fits the [EE core](https://docs.alexrp.com/mips/ee.pdf) and Sony's [load address calculation](https://docs.alexrp.com/mips/ee_insns.pdf#page=82). A scalar write generally leaves the upper 64 bits alone. Full-width transfers such as `LQ` and `QMFC2` do replace them. The blanket statements about all non-MMI operations in the headers are too broad. |
| Ordinary loads and stores | [Access helpers](../src/cpu/guest.h#L60-L78) use volatile memory so a discarded load can still fault. Byte and halfword signed loads extend the sign. Unsigned loads keep their value. Word and doubleword alignment is checked. | The disc has 76,812 `LW`, 44,592 `SW`, 21,687 `LD` and 20,433 `SD` locations. The [emitter](../src/recompiler/emit_insn.cpp#L782-L837) also has paths for known hardware addresses. Native page faults have the reporting limits in C3. |
| Sixteen-byte transfers | Integer `LQ` and `SQ` drop the bottom four address bits. Floating vector transfers `LQC2` and `SQC2` require 16-byte alignment. The game contains 20,970, 21,340, 662 and 618 sites respectively. Two vector loads are at `0x002B981C` and `0x002B9880` in [this routine](functions.tsv#L3818). | Correct distinction in [the helpers](../src/cpu/guest.h#L135-L166). Compare Sony's [LQ](https://docs.alexrp.com/mips/ee_insns.pdf#page=141) and [SQ](https://docs.alexrp.com/mips/ee_insns.pdf#page=287) with [LQC2](https://docs.alexrp.com/mips/ee_vu.pdf#page=236) and [SQC2](https://docs.alexrp.com/mips/ee_vu.pdf#page=239). The [physical load results](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/lsu.expected#L93-L101) show the same integer quadword at offsets 0 and 11. |
| Partial words | [Left and right helpers](../src/cpu/guest.h#L169-L222) merge the addressed bytes on little-endian memory. The game has 29 each of `LWR` and `LWL`, 19 each of `SWR` and `SWL`. [One function](functions.tsv#L1940) uses pairs at `0x001E6F48/4C` and `0x001E70CC/D0` on the same destination, offsets 4 and 7. | [Sony, LWR page 82](https://docs.alexrp.com/mips/ee_insns.pdf#page=82) supports preserving bits 63–32 for a partial right load. If bit 31 is loaded the result is sign-extended. The [recorded load results, especially the second offset-one case](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/lsu.expected#L70-L82) also preserve those bits. This explains all **86** reported form differences with Unicorn. Partial stores touch only the selected bytes and give the observer one range. |
| Signed arithmetic and traps | [Word and doubleword helpers](../src/cpu/guest.h#L225-L281) separate wrapping operations from signed overflow checks and explicit traps. The mask on variable shifts limits the count to the operand width. | Consistent with [Sony's integer instruction definitions](https://docs.alexrp.com/mips/ee_insns.pdf). The consequence of an exception is a project stop, as discussed in C4. Compiler flags alone are not being relied on for trapping arithmetic. |
| Multiply and divide | [`mult32` through the division helpers](../src/cpu/guest.h#L281-L338) split the result into high and low words and sign-extend each, including unsigned multiplication. Pipeline 1 uses the other halves. Accumulation takes the low word of each prior result. The disc uses 1,604 `MULT`, 268 `MULT1`, 1,046 `DIV`, 398 `DIVU` and 51 `DIV1` sites. | [Sony, DIV](https://docs.alexrp.com/mips/ee_insns.pdf#page=51) does not give a portable answer for all exceptional inputs. The [physical scalar multiply/divide results](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/muldiv.expected) support a zero-divisor remainder equal to the dividend, a quotient of −1 or +1 according to sign, and minimum signed integer divided by −1 returning that minimum and remainder zero. Both result pairs were checked below. |
| Packed arithmetic | [Packed helpers](../src/cpu/guest.h#L339-L482) keep element widths separate, clamp saturating operations, compare signed lanes and shuffle or pack in EE order. The [routine starting at `0x004FD8A8`](functions.tsv#L9897) contains the 16 signed halfword maxima and the corresponding minima in this area. The sole `PROT3W` is at `0x0032FFC8` in [another routine](functions.tsv#L5318). | No discrepancy found in the reached forms. The generic desktop integer reference cannot check the PS2 multimedia extension. I used the [project's separate lane definitions](../src/diagnostics/mmi_reference.cpp), Sony's packed instructions and the external results below. |
| Shift register SA | [Funnel shift](../src/cpu/guest.h#L516-L532) treats SA as a byte count modulo 16 and shifts the 256-bit concatenation of two registers. Zero selects the low input without a full-width host shift. There are 32 `MTSAB`, seven `MTSAH` and 48 `QFSRV` locations. [At `0x004FDC98`](functions.tsv#L9899), the setup at `0x004FDCB0` precedes the use at `0x004FDCD0`. | Supported by [Sony on shift setup](https://docs.alexrp.com/mips/ee_insns.pdf#page=152), [QFSRV](https://docs.alexrp.com/mips/ee_insns.pdf#page=286) and [the raw funnel results](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/funnel.expected). The halfword form counts twice the number of halfwords in bytes. |
| Packed products and special registers | [The wide products](../src/cpu/guest.h#L533-L635) retain results in the correct positions in HI and LO. `PHMADH` occurs 12 times in [`0x0054F8C8`](functions.tsv#L11230), including `0x0054F8EC` and `0x0054F8F8`. [`PMFHL.LW`](../src/cpu/guest.h#L636-L676) reads the even words from the two pairs. | [Sony, pages 209–211](https://docs.alexrp.com/mips/ee_insns.pdf#page=209) describes the main sums. [Console results](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/muldiv.expected) additionally show the upper product in odd words, complemented in the subtract form. They also support full-word `PDIVBW` remainders. Some of these helpers are wider than the disc inventory. |

**Control flow.** A delayed branch normally executes the following instruction before changing course. A branch-likely instruction can skip that instruction when the condition is false. This affects both register writes and whether a memory access happens. There are 67,713 `BEQ` and 26,523 `BNE` locations, plus 807 `BEQL` and 1,009 `BNEL`. The CPU directory supplies poll points, return checks and the verified-call table. Branch translation itself is outside the requested directories. The [branch checks](../src/diagnostics/cpu_unicorn.cpp) covered all reported groups. This does not certify unusual control transfers nested in delay slots. Real measurements show [placement-sensitive cases](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L71-L118). I found no evidence in these checks that the game depends on such a case.

**Independent integer comparison.** I recomputed the ordinary two-input rows of the published [scalar tests](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/muldiv.cpp) and [packed tests](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/muldiv.cpp), using the declared [scalar constants](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/shared.h) and [packed constants and immediate loader](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/shared.h). The packed immediate loader repeats a sign-extended doubleword. Treating an immediate as four identical words would give the wrong input. I used integer arithmetic wide enough for the intermediate products and compared the defined destination and both result pairs, including the untouched pipeline. Single-register transfer rows and special register-overlap variants are outside this subtotal.

| Published result set | Rows checked | Differences |
|---|---:|---:|
| [Scalar DIV, DIVU, DIV1, DIVU1](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/muldiv.expected) | 104 | 0 |
| [Scalar MULT and MADD, both signs and pipelines](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/muldiv.expected) | 192 | 0 |
| [Packed PDIVBW, PDIVUW, PDIVW](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/muldiv.expected) | 102 | 0 |
| [Ten packed product, horizontal and accumulation forms](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/muldiv.expected) | 320 | 0 |
| **Total** | **718** | **0** |

### Floating-point results and flags

A PS2 can store bit patterns that a PC would treat as infinity or an invalid number. Multiplication can even change its last bit when the inputs trade places. The goal is to reproduce the bits the game reads, including state that affects the next operation. The [disc inventory](instruction_mnemonics.tsv#L23-L58) includes 8,190 `ADD.S`, 7,281 `MUL.S`, 2,674 `DIV.S`, 2,519 `MADD.S`, 7,763 `CVT.S.W` and 2,372 `CVT.W.S` instructions. Errors here need not be confined to drawing.

| Rule | Review and evidence |
|---|---|
| Zero and range | [Unpacking and finishing](../src/cpu/ps2float.cpp#L10-L41) interpret exponent zero as signed zero for arithmetic and exponent 255 as finite. Out-of-range magnitudes saturate to `0x7FFFFFFF` with sign. [Sony's float instructions](https://docs.alexrp.com/mips/ee_insns.pdf#page=349) and [console measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L196-L218) support this. IEEE NaN labels printed beside raw fixture words can be misleading. |
| Addition and subtraction | [The reference](../src/cpu/ps2float.cpp#L106-L129) and [optimized version](../src/cpu/fpfast.h#L30-L58) align the smaller input with one extra bit. At an exponent gap of 25 it drops out. Exact cancellation gives positive zero. Two negative zeros keep the negative sign. An underflowing sum retains fraction bits that arithmetic later treats as zero. [Hardware examples](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L220-L233) distinguish that behavior from clearing every bit. |
| Multiplication | [The integer multiplier](../src/cpu/ps2float.cpp#L43-L88) models a carry that can be lost in the partial products. [The fast path](../src/cpu/fpfast.h#L60-L82) uses the ordinary product where that loss cannot affect the retained bits, a table for a short first operand and the full calculation for the remaining candidates. `1 × 129.5` gives `0x43017FFF`, while reversing the operands gives `0x43018000`. See [the independent VU measurement](https://fobes.dev/ps2/detecting-emu-vu-floats), [circuit analysis](https://github.com/PCSX2/pcsx2/pull/12001) and [measured product cases](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L234-L268). |
| Divide and root | [The remainder calculation](../src/cpu/ps2float.cpp#L89-L104) and [25-step operations](../src/cpu/ps2float.cpp#L147-L185) decide one digit at a time. Division uses both signs. Square root takes the magnitude, marking a negative input invalid. Reciprocal root first rounds the root, then divides. The [256-entry cache](../src/cpu/ps2float.cpp#L220-L242) compares both raw operands and restores flags. An all-zero key is recomputed to avoid a false hit on an empty entry. |
| Multiply and add | [Product and accumulation](../src/cpu/ps2float.cpp#L187-L216) are separate. A product overflow can dominate the result and product underflow can leave a sticky indication. A prior overflow in the accumulator affects later values. Compare [Sony's MADD.S definition](https://docs.alexrp.com/mips/ee_insns.pdf#page=359) with [physical observations of special operands](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L202-L213). The probe results below support the game's current two-stage implementation on those cases. |
| Accumulator state | The short [`madd_s` and `msub_s` wrappers](../src/cpu/fpfast.h#L172-L185) assume no incoming accumulator overflow. The actual [instruction emitter](../src/recompiler/emit_insn.cpp#L866-L878) uses [`acc_op`](../src/cpu/fpfast.h#L123-L134), which takes the saved overflow bit, changes it on accumulator writes and keeps it when arithmetic flags are unused. Calling the shorter wrappers in place of that route would lose information. I found no such substitution. |
| Conversion and order | [Float-to-integer conversion](../src/cpu/ps2float.h#L57-L79) truncates and saturates. Signed minimum is handled without signed negation overflow. [Numeric comparisons](../src/cpu/ps2float.h#L80-L95) merge the zeros and flush exponent-zero inputs. Maximum and minimum select an original bit pattern using a separate ordering. Compare Sony [page 349](https://docs.alexrp.com/mips/ee_insns.pdf#page=349), [page 356](https://docs.alexrp.com/mips/ee_insns.pdf#page=356) and the [capture of conversions](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/convert.expected). |
| Condition and exception flags | [FCR31](../src/cpu/ps2float.h#L99-L126) uses writable mask `0x0083C078` and fixed read bits `0x01000001`. [Updates](../src/cpu/ps2float.cpp#L246-L339) keep current faults separate from sticky history. Division and root handle invalid and divide-by-zero separately from product and sum overflow. [The fast version](../src/cpu/fpfast.h#L108-L203) follows the same division of responsibility. |

**What the game reads.** The only `CTC1` at `0x00100118` clears register 31 from the zero register. There is no `CFC1` in the reached list. The generation report counts 2,743 comparisons and 2,743 condition branches. The [mnemonic counts](instruction_mnemonics.tsv) independently add to the same totals, with 1,485 less-or-equal, 1,088 less-than and 170 equality comparisons, then 1,658 true, 1,074 false, eight false-likely and three true-likely branches. The totals alone do not prove pairing. The [reported console behavior](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L116-L118) also supports reading the new condition immediately after a compare. Omitting other unread flag updates is reasonable for this build if accumulator history remains intact.

**Two limits should remain explicit.**

- [The revision constant](../src/cpu/ps2float.h#L109-L117) is `0x2E30`, matching [ps2autotests](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/fcr.expected). A [SCPH-30001](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L32-L39) reads `0x2E20`. It also confirms the read aliases and that only register 31 writes change FCR31 on that machine. This narrows the [project's open question](fp_semantics.md#L23-L32). There is no evidence that one revision is correct for every PS2 or that FES queries it.
- For a zero-like reciprocal-root denominator, [ps2autotests](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/sqrt.expected) and [other measurements](https://github.com/PCSX2/pcsx2/pull/12001#issuecomment-5074203305) support the larger saturated magnitude used here. A [separate SCPH-75001 report](https://github.com/PCSX2/pcsx2/pull/15228) shows `0x7F7FFFFF` for some such cases. I could not establish whether this reflects hardware revision, capture procedure or reporting. No reached scalar `RSQRT.S` appears in this executable. The 39 vector reciprocal roots make the distinction worth keeping open. There is no claim they actually received such a denominator.

The [design's implementation description](../DESIGN.txt#L184-L205) still suggests a blanket double-precision method for quotients and roots. The current source uses an integer recurrence. The design also compresses underflow behavior into a simpler flush rule. The [more detailed arithmetic notes](fp_semantics.md#L1-L19) track the current behavior more closely. Replacing the current calculations with ordinary desktop division, square root or a fused multiply-add would discard measured PS2 behavior.

### Independent arithmetic comparisons

I transcribed the relevant arithmetic expressions into an in-memory calculation independent of the compiled fast paths. For the small [ps2autotests input definitions](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/shared.h), I compared raw result words or booleans, including the [accumulator setup](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/muldiv.cpp) that adds negative zero. This avoids interpreting a PS2 result as a PC floating-point value.

| Published scalar fixture | Main results checked | Differences |
|---|---:|---:|
| [Square root and reciprocal root](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/sqrt.expected) | 21 + 39 | 0 |
| [Division, products and accumulations](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/muldiv.expected) | 36 + 72 + 236 | 0 |
| [False, equal, less-than and less-or-equal](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/compare.expected) | 160 | 0 |
| [Conversions in both directions](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/convert.expected) | 64 | 0 |
| **Total** | **628** | **0** |

For broader coverage I reproduced the input order and generator in the [Project Emotion FPU probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/fpu-probe#L143-L260), seed 20261202. I read the published [`fpu-arithmetic.out.gz`](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) in the documented result order, accounting for the additional readout when the operation writes the accumulator. The uncompressed file contained 871,988 bytes, SHA-256 prefix `8a46a7b9dc08b686`. I consumed the complete record layout and compared the result field **and** its FCR31 field, including fixed read bits. The recorded answers came from [physical hardware](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/README.md#L19-L44). I used the recorded outputs directly, independent of that project's own approximations.

| Group | Cases | Value differences | Flag differences |
|---|---:|---:|---:|
| Multiply-add or subtract, 25 edge values in each of three positions and two operations | 31,250 | 0 | 0 |
| Accumulation, random and high or low range | 4,000 + 3,000 | 0 | 0 |
| Add and subtract, exponent alignment, range limits and cancellation | 4,500 + 3,000 + 1,500 | 0 | 0 |
| Products, one in either operand, random inputs and carry boundaries | 4,000 + 4,000 + 4,000 | 0 | 0 |
| **Total** | **59,250** | **0** | **0** |

This evidence is stronger than two local implementations agreeing. It still covers a finite set of inputs and the probe's initial conditions. It does not settle all combinations of prior flags, latched overflow, division digits or console revisions.

### Vector results and waiting

**Waiting for Q.** Q holds a division or root result. The [emitter](../src/recompiler/emit_insn.cpp#L205-L223) makes the value available immediately and treats `VWAITQ` as already satisfied. Real hardware takes time. See [Sony on VRSQRT](https://docs.alexrp.com/mips/ee_vu.pdf#page=310), [VWAITQ](https://docs.alexrp.com/mips/ee_vu.pdf#page=323) and [measured result timing](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/vu-hardware.md#L84-L129). I checked the instructions immediately following each of the 47 vector root operations on disc.

| Producer | First following instruction | Second following instruction | Checked sites |
|---|---|---|---:|
| `VRSQRT` | `VWAITQ` | `VMULq` | 39 of 39 |
| `VSQRT` | `VWAITQ` | `CFC2` of Q | 8 of 8 |

For example, [`0x002B98B4`](functions.tsv#L3818) produces Q, `0x002B98B8` waits and `0x002B98BC` uses it. The 48th wait in the index is accounted for separately. [`0x0052B380`](functions.tsv#L10476) contains Q writes at `0x0052B43C` and `0x0052B450`, a wait at `0x0052B458` and a read at `0x0052B45C`. I found no reached `VDIV` or launch of a VU0 microprogram through `VCALLMS`. This supports **the value used at these sites**. It says nothing about cycles consumed by waiting.

**Vector products and lanes.** The [mask conventions](../src/cpu/vu0.h#L1-L33) give X the high bit of a four-bit field. [The inline fast path](../src/cpu/vu0_fast.h#L21-L81) reverses this for desktop lane numbering. Disabled destinations retain their old data. [The flag-producing path](../src/cpu/vu0.cpp#L15-L81) combines the selected lane results and preserves sticky history. A discarded write to the constant register can still set flags. [The accumulator fallback](../src/cpu/vu0.cpp#L229-L256) handles prior overflow and exceptional products. I found no case where a selected destination overwrites an input before it is read in these arithmetic paths.

An outer product uses the same rotated multiplication twice with the inputs swapped on the second instruction. The [implementation](../src/cpu/vu0.cpp#L407-L432), [Sony definition](https://docs.alexrp.com/mips/ee_vu.pdf#page=305) and [hardware description](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/vu-hardware.md#L70-L82) agree. All 13 pairs across eight indexed functions use the swapped order. At `0x0032F048` and `0x0032F04C` the X, Y and Z mask stays the same while registers 10 and 11 trade places. Keeping the operands in the same order would cancel the two products.

[Vector conversion and movement](../src/cpu/vu0.cpp#L433-L505) use the selected components and preserve other destination values. The disc includes 131 `VITOF0` and 73 `VFTOI0` locations. The other supported scales, rotation, random-register operations and [six-bit clip history](https://docs.alexrp.com/mips/ee_vu.pdf#page=251) have less direct support from this game. There are no reached `VCLIP` instructions or reads of the vector arithmetic and clipping flags. Flag timing in the general case remains open.

**Cross-check of the shared divider.** I used the [VU probe's operand layout](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/vu-probe#L273-L296) and the paired [`vu-values-div`, `vu-values-sqrt` and `vu-values-rsqrt` command and output files](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results). Each operation has four programs with 120 cases. I read the supplied operand lanes from each program's data area, checked the input arrangement and compared the calculated result with the X word of output quadword `512 + case`.

| Operation | Matching result words |
|---|---:|
| Divide | 480 / 480 |
| Square root | 480 / 480 |
| Reciprocal root | 480 / 480 |

These are **VU1** results, useful evidence for common arithmetic. They cannot establish VU0 macro-mode flag timing, transfers, or the CPU's entire floating-point unit. The small scalar fixture comparison above directly tests EE results. I assigned lower confidence to any conclusion that depends on transferring VU1 evidence to VU0.

## File by file review

The ledger identifies the complete file ranges read and the question each part answers. Line numbers refer to the revision above. Links in the evidence column point to the disc and documentation checks that apply. For a quick review, follow the finding links in the right-hand column. The line ranges in the middle are for checking the implementation.

### Memory, state and failure reporting

| File and lines | Review by line range | Result and relevant evidence |
|---|---|---|
| [`src/cpu/layout.h`](../src/cpu/layout.h#L1-L60) · 60 | 1–23 host base, window and alignment. 24–47 mirrors, scratchpad, vector memories and holes. 48–60 address and RAM-offset helpers. | The unsigned subtraction range test works at mirror edges. All five views fit the original image. [C4](#c4-where-the-native-runtime-draws-the-line) covers the incorrect physical implication of the VU1 comment. |
| [`src/cpu/arena.h`](../src/cpu/arena.h#L1-L36) · 36 | 1–19 ownership and copy restrictions. 20–36 raw address, access query, writes, load contract and section handle. | One owner matches the single fixed window. `host` only forms an address. Callers needing a safe diagnostic read must check the range, as [the unresolved-target path](../src/system/program.cpp#L51-L57) does. |
| [`src/cpu/arena.cpp`](../src/cpu/arena.cpp#L1-L159) · 159 | 1–39 reservation diagnostics and splitting. 40–80 private commits, protection and release. 81–123 mapping, failure cleanup and destruction. 124–159 range checks, copy and zero-fill. | [C4](#c4-where-the-native-runtime-draws-the-line) and [the ELF check](#disc-and-build-evidence) support this layout. Zero-length spans and end-of-window checks avoid wrap. The existing test loads the extracted image and checks it through another mirror. |
| [`src/cpu/context.h`](../src/cpu/context.h#L1-L120) · 120 | 1–35 register layout and system bits. 36–72 per-thread vector, floating and integer state, overflow and budget. 73–95 offset assertions. 96–120 initialization and interrupt permissions. | The constant vector is (0, 0, 0, 1). Zero integer registers rely on write suppression. The saved `pc` field is unused. [C3](#c3-a-fault-report-can-point-at-the-wrong-instruction) and [C4](#c4-where-the-native-runtime-draws-the-line) explain the consequences. |
| [`src/cpu/fault.h`](../src/cpu/fault.h#L1-L34) · 34 | 1–22 boundary on the active stack. 23–34 result-returning wrapper and stack classifier. | Correctly limits address attribution to a function or zero. The [thread boundary](../src/system/fiber.cpp) motivates returning a captured stop on the same stack. |
| [`src/cpu/fault.cpp`](../src/cpu/fault.cpp#L1-L125) · 125 | 1–30 saved host fault. 31–65 filter and guarded call. 66–110 unwind lookup, stack, register and memory classifications. 111–125 conversion of exceptions to results. | [Nine live fault checks](../src/diagnostics/run.cpp#L40-L115) passed. A discarded load and a partial store fault in the intended direction. [C3](#c3-a-fault-report-can-point-at-the-wrong-instruction) limits precision. |
| [`src/cpu/stop.h`](../src/cpu/stop.h#L1-L120) · 120 | 1–47 reason codes and names. 48–82 execution context and payload contract. 83–120 exception object, helpers and serializer. | The 96-byte name buffer and four optional target bytes are sensible bounded storage. The address-size description should allow unknown width for host faults. See [C3](#c3-a-fault-report-can-point-at-the-wrong-instruction). |
| [`src/cpu/stop.cpp`](../src/cpu/stop.cpp#L1-L190) · 190 | 1–69 reason strings. 70–97 point capture, bounded text and throws. 98–120 formatting. 121–190 per-reason fields and register output. | Named reasons distinguish a requested frame limit from a crash. Names truncate after 95 bytes. Fault addresses, message text and a partial context cannot replace a full machine snapshot. [C3](#c3-a-fault-report-can-point-at-the-wrong-instruction). |

### Instruction helpers, dispatch and verification

| File and lines | Review by line range | Result and relevant evidence |
|---|---|---|
| [`src/cpu/guest.h`](../src/cpu/guest.h#L1-L725) · 725 | 1–55 register conventions, return-address guard and bit casts. 56–104 memory observers and fractional display helpers. 105–168 natural alignment and full transfers. 169–224 partial loads, stores and barrier. 225–338 scalar arithmetic, traps, multiply, divide and SA. 339–412 packed arithmetic, saturation and comparisons. 413–481 permutations and logic. 482–532 shifts, pixel packing, funnel and leading bits. 533–635 packed products and division. 636–676 special register transfers. 677–725 effective address, vectors and polling. | [Integer review](#integer-operations-memory-and-packed-data) and 718 raw-result comparisons support the unusual signed, lane and multiply choices. The upper-half comment has exceptions for full transfers. The return guard assumes a native return matches the guest entry link. Unexpected targets stop explicitly. |
| [`src/cpu/runtime.h`](../src/cpu/runtime.h#L1-L141) · 141 | 1–31 sorted table and trace. 32–59 partial steps, exact resolution and mismatched returns. 60–85 budget and asynchronous stop. 86–120 system calls and timed or hardware access. 121–141 coprocessor services and unsupported forms. | Consistent with one active EE thread and [the kernel contract](kernel_semantics.md). HOLD wording and partial-step exceptions need qualification in [C4](#c4-where-the-native-runtime-draws-the-line). |
| [`src/cpu/runtime.cpp`](../src/cpu/runtime.cpp#L1-L195) · 195 | 1–34 registered handlers and hooks. 35–69 table, cache, predecessor and returns. 70–109 safe points, stop requests, kernel and hardware failures. 110–154 timer, register and function bindings. 155–195 COP0 reads, writes and condition. | The 512-slot cache is cleared on table changes and checks the address. [C1](#c1-the-original-exit-path-can-stop-early) finds an uncovered real register write. [C3](#c3-a-fault-report-can-point-at-the-wrong-instruction) distinguishes execution from attribution. |
| [`src/cpu/selftest.h`](../src/cpu/selftest.h#L1-L17) · 17 | 1–11 callback and scope. 12–17 optional image path and success contract. | [The tool](../src/tool.cpp#L380-L392) passes the extracted executable when present. The local run included the image. Without it, this interface allows a successful run with the real-image comparison omitted. |
| [`src/cpu/selftest.cpp`](../src/cpu/selftest.cpp#L1-L723) · 723 | 1–51 helpers. 52–177 mapping, memory and loader. 178–234 integer. 235–349 multimedia. 350–503 floats. 504–636 VU0. 637–690 runtime callbacks. 691–723 context, JSON and suite order. | 282 checks from this file passed, including the image comparison. Good coverage of rare arithmetic and loader failures. The reset expectation is an idle-unit convention in [C2](#c2-vector-control-registers-differ-in-isolated-cases). It cannot settle pipeline latency or detect the movie color issue. |
| [`src/cpu/unicorn_api.h`](../src/cpu/unicorn_api.h#L1-L69) · 69 | 1–21 model selection and tool-only interface. 22–43 architecture, modes, permissions, errors, CPU control and register numbers. 44–69 dynamic function signatures and load contract. | Cross-checked [2.1.4 API constants and signatures](https://github.com/unicorn-engine/unicorn/blob/2.1.4/include/unicorn/unicorn.h) and [MIPS CPU and register IDs](https://github.com/unicorn-engine/unicorn/blob/2.1.4/include/unicorn/mips.h). The [loader](../src/diagnostics/unicorn_oracle.cpp#L26-L56) verifies release `0x020104FF`. The header's reference to `unicorn_api.cpp` is stale. The implementation is in `unicorn_oracle.cpp`. Only the tool uses it. |

### Fractional and vector arithmetic

| File and lines | Review by line range | Result and relevant evidence |
|---|---|---|
| [`src/cpu/ps2float.h`](../src/cpu/ps2float.h#L1-L148) · 148 | 1–56 raw flags, finite range, multiplier table and arithmetic declarations. 57–98 conversion, numerical and bit-pattern order. 99–132 FCR31, reads, comparisons and conversion. 133–148 reference entry points. | [Conversion, comparison and revision evidence](#floating-point-results-and-flags) supports the rules for this disc. A single revision number cannot represent all hardware. |
| [`src/cpu/ps2float.cpp`](../src/cpu/ps2float.cpp#L1-L339) · 339 | 1–55 unpacking, range limits and carry representation. 56–88 multiplier and table. 89–146 remainder, add, subtract and multiply. 147–219 division, root and accumulation. 220–243 quotient cache. 244–339 exact status updates and operations. | Strong support from the [independent scalar comparisons](#independent-arithmetic-comparisons). The quotient cache reuses flags as well as values. Remaining questions concern unsampled inputs and prior state. |
| [`src/cpu/fpfast.h`](../src/cpu/fpfast.h#L1-L241) · 241 | 1–29 narrowing. 30–82 fast addition and product. 83–105 accumulation and divider handoff. 106–135 status and overflow history. 136–203 flag-producing entry points. 204–241 value-only operations. | The normal path preserves operand order, the one extra alignment bit and two-stage multiply-add. The [emitter's choice of wrapper](../src/recompiler/emit_insn.cpp#L580-L586) matters when accumulator overflow survives. [The model checks](#checks-and-game-runs) support the fast cases. |
| [`src/cpu/vu0.h`](../src/cpu/vu0.h#L1-L102) · 102 | 1–26 masks and operation types. 27–64 flag and reference interfaces, broadcasts and outer product. 65–80 conversion, movement and clipping. 81–102 Q and control transfers. | Reads before masked writes allow source overlap. Null output represents the constant vector. [Vector evidence](#vector-results-and-waiting) supports ordinary paths. [C2](#c2-vector-control-registers-differ-in-isolated-cases) covers idle control behavior. |
| [`src/cpu/vu0.cpp`](../src/cpu/vu0.cpp#L1-L596) · 596 | 1–51 control state and flags. 52–106 scalar vector operations. 107–228 packing, exact alignment and masks. 229–267 arithmetic selection and fallback. 268–398 four-lane product and reference fallback. 399–432 public arithmetic and rotated products. 433–505 selection, conversion, movement and clip history. 506–545 division and Q. 546–596 control transfers. | All reached Q consumers wait. All 13 outer-product pairs use the expected order. [C2](#c2-vector-control-registers-differ-in-isolated-cases) is a concrete exception to blanket VU0 parity. Unobserved flag timing remains open. |
| [`src/cpu/vu0_fast.h`](../src/cpu/vu0_fast.h#L1-L181) · 181 | 1–42 vector contract, bit reversal and slow paths. 43–84 lane loads, exact intermediate products and carry correction. 85–122 aligned integer sums. 123–165 masked store and accumulator handling. 166–181 inline and broadcast entry points. | Two 24-bit significant parts fit exactly in a double's precision for multiplication. The implementation still handles the PS2's lost carry. It truncates the integer sum before using a desktop float to locate the leading bit. [The model comparison](#checks-and-game-runs) exercises these choices. |

### Movie files

| File and lines | Review by line range | Result and relevant evidence |
|---|---|---|
| [`src/media/movie.h`](../src/media/movie.h#L1-L120) · 120 | 1–26 input and ownership. 27–43 picture and sound contracts. 44–55 rate, size and sample metadata. 56–85 open, consume, progress, completion and diagnostics. 86–113 synchronization and queue policy. 114–120 conversion contract. | The single sound stream and constant-rate model fit the [disc inventory](movies.tsv). The claims about converted colors, finished state and samples sent require [M2](#movie-color) and [M4](#m4-what-a-successful-decode-guarantees). |
| [`src/media/movie.cpp`](../src/media/movie.cpp#L1-L453) · 453 | 1–28 timing. 29–66 input and seek. 67–112 conversion. 113–151 resource cleanup and worker join. 152–215 open and select. 216–275 codecs, parser and first-frame synchronization. 276–315 picture conversion and queue. 316–333 video submission. 334–367 audio interleaving and trim. 368–415 demultiplex, flush and length. 416–453 delivery and sound progress. | All [42 native decodes](#movie-by-movie-results) finished. [M1](#movie-sound) identifies sample errors at the decoder boundary. [M2](#movie-color) identifies two conversion errors. [M3 and M4](#movie-playback) distinguish timing and reporting limits from the successful counts. |

## Checks and game runs

I used `D:\fes-recompilation\build\release\p3fes-tool.exe` from the project root, headless and muted. The existing binary was timestamped 31 December 2026 at 02:51 UTC, later than the 22 source files. Its exact source identity was not independently established by a clean rebuild. The existing guest and check-library headers both reported promoted registers with exact flag generation off. I kept those settings and used no enhancements. Heavy commands ran one at a time. I retained only the findings in this document and restored the prior contents of the tool's existing JSON reports.

### What the checks actually cover

| Tool arguments | Outcome | Main limitation |
|---|---|---|
| `selftest` | 328 successful checks overall. The [CPU suite](../src/cpu/selftest.cpp#L711-L723) accounts for 282, comprising four context, one stop, 29 integer, 60 packed, 111 float, 31 VU0, 13 runtime, 15 arena and 18 memory checks. | The remaining 46 are outside the reviewed suite. The [optional loader case](../src/cpu/selftest.cpp#L161-L174) checks the local executable through a different RAM mirror. |
| `run --selftest fault` | Nine passed. Includes named hardware faults, discarded loads, a partial write, a guest stop and a host exception. | The [checks](../src/diagnostics/run.cpp#L78-L115) do not recover an exact guest address for an arbitrary compiled fault. |
| `run --selftest threads` | 28 passed. | Supports context switching and interrupt service behavior within the native scheduler. Cannot establish exact console cycle timing. |
| `run --selftest graphics` | 113 passed. | Includes [the two-pixel conversion expectation](../src/diagnostics/run_selftest_graphics.cpp#L1081-L1087) contradicted by M2. |
| `cpu --model --unicorn --unicorn-functions --sample 2317 --seed 31` | Exit 0, zero unexplained differences reported in every group below. | Coverage and reference independence vary significantly by group. |
| `movie --file <full member path> --frames none --dir data/local/reports` | Each of the 42 names in the table passed separately. 107,893 pictures and 171,599,441 stereo sample frames. No pictures written. | In this build [the numeric-list parser](../src/diagnostics/movie_command.cpp#L29-L42) reads no indices from `none` and [the final loop](../src/diagnostics/movie_command.cpp#L79-L93) still consumes the entire file. This is an observed parser behavior. The command has no mixer sink or final screen output. |

**The CPU command in detail.** A form is an instruction with a particular operand or control-flow arrangement. A site is a location on disc. A case is one check with particular inputs. These totals measure different things and should not be added together to make a coverage percentage.

| Group | Result from the current build | What served as the comparison |
|---|---|---|
| [Shared integer forms](../src/diagnostics/cpu_unicorn.cpp) | 356 forms, 35,619 cases. Both sides stopped in 887 cases. 796,690 reached sites had an oracle in this category, 177,757 did not. The tool explains 86 partial `LWR` differences. | Unicorn 2.1.4, mainly its MIPS III R4000 model. The generic MIPS64R2 model covers selected additional operations such as conditional moves, multiply-adds and prefetch. The [exclusion list](../src/diagnostics/cpu_unicorn.cpp#L686-L706) separates cases with different rules, partial comparisons and missing processor features. |
| [Branch groups](../src/diagnostics/cpu_unicorn.cpp) | 58 groups, 3,618 cases. No reached branch form listed as missing. | Definition checks for all groups. The R4000 additionally checks ordinary branches. Coprocessor branches `BC0` and `BC1` use their definitions. |
| [Whole eligible leaf functions](../src/diagnostics/cpu_unicorn.cpp) | All 2,317 eligible functions compared. 9,214 cases reported, 2,126 with both sides stopping. 54 looping cases skipped. The tool identified 18 address-width differences and stopped comparing those cases further. | Original guest routines with controlled test inputs. The R5900 uses the low 32 address bits where the 64-bit reference can reject the address. Rejected functions include callers, indirect jumps, hardware, native replacements, division and operations outside the shared subset. The count does not extend to every function on the disc. |
| [Float and vector model](../src/diagnostics/cpu_model.cpp) | 27 groups, 64,926,996 cases, zero differences reported. 78 reached float and VU0 forms spanning 76,222 sites are listed. | Mostly comparisons within this project. [Generated-case comparisons](../src/diagnostics/cpu_model.cpp#L1046-L1057) preserve the accumulator overflow check but mask unused flags in this configuration. Shared assumptions can pass on both sides. |
| [Packed integer model](../src/diagnostics/mmi_reference.cpp) | 180 forms, 18,000 cases. No reached packed form listed without a reference. | Separate per-lane definitions against generated code. Some rules have the additional [independent comparison](#integer-operations-memory-and-packed-data). |
| [R5900-specific cases](../src/diagnostics/cpu_r5900_reference.cpp) | 52 forms, 5,200 cases, 1,053 stops as defined and 400 shift-setup plus funnel cases. | Project definitions for PS2 behavior and intended stops. Success here can include refusing an instruction such as exception return. |

Of 146,537 in-range division examples, **46,482 differ from simple mathematical truncation**. This compares the stepwise implementation with an idealized division rule. Counting console errors would require a recorded PS2 answer for every case. The [independent results](#independent-arithmetic-comparisons) and [vector samples](#vector-results-and-waiting) give direct checks on smaller sets of inputs. More combinations are possible than either set contains.

Among the 9,214 counted leaf cases, 7,070 reached the [ordinary state and RAM comparison](../src/diagnostics/cpu_unicorn.cpp#L956-L999) after accounting for 2,126 matching stops and 18 address-width exceptions. A matching stop establishes the reason for ending that case. It gives less information than a matching return with identical registers and memory.

The existing generation report at `data/local/reports/recompile.json` lists 12,408 guarded returns, 10,976 loop safe points, 550 generated jump-table switches, 16 indirect dispatches, 5,037 indirect calls and 64 extra entries. The last count reconciles 13,014 function starts with 13,078 table entries. These are after native replacement. The original [census](census.json#L41-L54) has 552 tables and 5,048 indirect calls. A known translation for an instruction can still stop on an unsupported register or an absent service, as C1 illustrates.

### Headless routes

From the project root I used `run --headless --frames N --seconds 420`. The two scripted runs appended `--input data/local/input/answer_text.txt` or `--input data/local/input/journey_to_lobby.txt`. The extended title route had no input. **Each of the three runs below was repeated** and reached its requested presentation limit. The virtual times and the per-movie counts shown below repeated. The campaigns also repeated the listed kernel counts. These are simulated seconds, independent of the host timeout. Both campaign scripts cover only the opening part of the game.

| Route | Requested presents | Virtual seconds | Vertical blanks | Kernel calls | Thread switches | Interrupts | Movie frames given |
|---|---:|---:|---:|---:|---:|---:|---:|
| Opening and title, no input | 14,500 | 491.2560 | 29,446 | 2,973,233 | 58,675 | 44,745 | 8,710 |
| The Answer | 37,000 | 1,241.3053 | 74,404 | 10,056,870 | 148,973 | 112,203 | 7,772 |
| The Journey | 37,000 | 1,241.2052 | 74,398 | 8,569,263 | 148,729 | 112,197 | 10,722 |

All three repeated runs reported **zero** oversized pictures, no movie error and zero counted skips. The mixer reported zero unavailable frames, stale frames, skipped stream samples, stream underruns, stream overruns, late commands and dropped commands. Its total output counts were 23,580,288, 59,582,654 and 59,577,849 sample frames respectively. These counters concern the whole mixer. They cannot detect a wrong sample value, prove audio alignment with a physical PS2 or verify live audio-device timing.

| Route, in observed order | Movie in `SFD/` | Delivered to game | Decoded by worker | Audio sample frames decoded |
|---|---|---:|---:|---:|
| Title 1 | P3CTOP2 | 2,670 | 2,670 | 4,276,272 |
| Title 2 | P3CTOP | 2,790 | 2,800 | 4,484,485 |
| Title 3 | P3CTOP2 | 2,670 | 2,670 | 4,276,272 |
| Title 4 | P3CTOP | 580 | 592 | 951,296 |
| Answer 1 | P3CTOP2 | 82 | 89 | 144,896 |
| Answer 2 | P3FCT001 | 3,170 | 3,170 | 5,077,072 |
| Answer 3 | P3FCT002 | 4,270 | 4,270 | 6,838,832 |
| Answer 4 | P3CT002_00 | 250 | 257 | 413,696 |
| Journey 1 | P3CTOP2 | 82 | 89 | 144,896 |
| Journey 2 | GAME_START | 780 | 780 | 1,249,249 |
| Journey 3 | P3CT001_01 | 6,950 | 6,950 | 11,131,131 |
| Journey 4 | P3CT001_02 | 1,730 | 1,738 | 2,784,512 |
| Journey 5 | P3CT003 | 1,180 | 1,192 | 1,910,016 |

Two shorter no-input checks reached 7,500 and 9,100 presents. They delivered the complete opening and 2,688 and 2,790 pictures of the title movie respectively. In the 14,500-present run there were four starts and three destroys. The two scripted routes each destroyed as many players as they started. The worker routinely decodes ahead, and a game transition or a run ending can leave a tail in the queue. The [recording code](../src/system/movie.cpp#L53-L62) reports cumulative progress, explaining why **decoded**, **delivered** and **seen on screen** must be kept separate.

## Movie by movie results

Each name links to its row in the [disc movie inventory](movies.tsv). Add `.SFD` to the displayed path. All 42 full decodes succeeded. The last two columns are bounded arithmetic comparisons. A zero in those columns applies only to the sampled picture or packet.

- **MPEG · size** gives the video version and stored dimensions. **Pictures** and **audio frames** are complete native decode counts. Each nonzero audio count matches the original ADX header.
- **End difference** is signed in stereo sample frames. Positive means audio extends beyond the nominal last picture. For these 41 files the calculation is `(5 × audio frames − 8,008 × pictures) / 5`. A dash means no audio.
- **History** indicates nonzero initial ADX state. **Sound** gives the number of individual channel values changed out of 3,072, then the largest absolute change in 16-bit units, under [M1](#first-packet-comparison).
- **Color** gives the number of changed pixels in the first picture, then the largest change in a single 8-bit channel, under [M2](#how-much-changes-in-game-pictures). The denominators are 235,520 for 640 × 368, 286,720 for 640 × 448 and 229,376 for 512 × 448.

| Member | MPEG · size | Pictures | Audio frames | End difference | History | Sound, count / peak | Color, count / peak |
|---|---|---:|---:|---:|---|---:|---:|
| [`SOUND/P3CT003`](movies.tsv#L2) | 1 · 512×448 | 749 | 0 | — | — | — | 87,674 / 2 |
| [`SFD/GAME_START`](movies.tsv#L3) | 1 · 640×448 | 780 | 1,249,249 | +1 | No | 0 / 0 | 0 / 0 |
| [`SFD/P3CT001_01`](movies.tsv#L4) | 1 · 640×368 | 6,950 | 11,131,131 | +11 | No | 2,977 / 92 | 7,791 / 1 |
| [`SFD/P3CT001_02`](movies.tsv#L5) | 1 · 640×368 | 1,812 | 2,902,102 | +2.8 | No | 3,017 / 95 | 76,654 / 1 |
| [`SFD/P3CT002`](movies.tsv#L6) | 1 · 640×368 | 780 | 1,249,249 | +1 | No | 2,806 / 132 | 98,968 / 1 |
| [`SFD/P3CT002_00`](movies.tsv#L7) | 1 · 640×448 | 260 | 416,417 | +1 | No | 0 / 0 | 98,173 / 1 |
| [`SFD/P3CT003`](movies.tsv#L8) | 1 · 640×368 | 1,200 | 1,921,921 | +1 | No | 2,846 / 476 | 126,184 / 2 |
| [`SFD/P3CT004`](movies.tsv#L9) | 1 · 640×368 | 1,920 | 3,075,075 | +3 | No | 2,808 / 201 | 103,526 / 2 |
| [`SFD/P3CT005`](movies.tsv#L10) | 1 · 640×368 | 6,200 | 9,929,929 | +9 | No | 2,757 / 177 | 206,544 / 1 |
| [`SFD/P3CT006`](movies.tsv#L11) | 1 · 640×368 | 1,239 | 1,984,384 | +1.6 | No | 2,998 / 682 | 152,921 / 1 |
| [`SFD/P3CT007`](movies.tsv#L12) | 1 · 640×368 | 871 | 1,394,994 | +0.4 | Yes | 2,757 / 91 | 183,148 / 1 |
| [`SFD/P3CT008`](movies.tsv#L13) | 1 · 640×448 | 594 | 951,351 | +0.6 | No | 3,035 / 90 | 24,335 / 1 |
| [`SFD/P3CT009`](movies.tsv#L14) | 1 · 640×368 | 1,984 | 3,177,577 | +2.6 | No | 2,878 / 54 | 9,564 / 1 |
| [`SFD/P3CT010`](movies.tsv#L15) | 1 · 640×368 | 704 | 1,127,527 | +0.6 | No | 2,747 / 91 | 151,942 / 1 |
| [`SFD/P3CT013`](movies.tsv#L16) | 1 · 640×368 | 449 | 719,120 | +1.6 | No | 1,363 / 101 | 161,768 / 1 |
| [`SFD/P3CT015`](movies.tsv#L17) | 1 · 640×368 | 3,250 | 5,205,205 | +5 | No | 2,384 / 88 | 190,589 / 1 |
| [`SFD/P3CT017`](movies.tsv#L18) | 1 · 640×368 | 240 | 384,384 | 0 | No | 2,867 / 92 | 175,004 / 1 |
| [`SFD/P3CT019_01`](movies.tsv#L19) | 1 · 640×448 | 750 | 1,200,000 | −1200 | No | 2,992 / 206 | 204,541 / 1 |
| [`SFD/P3CT019_02`](movies.tsv#L20) | 1 · 640×368 | 3,715 | 5,949,949 | +5 | Yes | 2,936 / 143 | 191,349 / 1 |
| [`SFD/P3CT021`](movies.tsv#L21) | 1 · 640×368 | 973 | 1,558,358 | +1.2 | No | 2,758 / 93 | 160,229 / 1 |
| [`SFD/P3CT022_01`](movies.tsv#L22) | 1 · 640×448 | 200 | 320,321 | +1 | No | 0 / 0 | 181,380 / 1 |
| [`SFD/P3CT022_02`](movies.tsv#L23) | 1 · 640×448 | 200 | 320,321 | +1 | No | 0 / 0 | 172,066 / 1 |
| [`SFD/P3CT023`](movies.tsv#L24) | 1 · 640×368 | 5,113 | 8,188,988 | +7.2 | No | 3,065 / 93 | 149,816 / 1 |
| [`SFD/P3CT026`](movies.tsv#L25) | 1 · 640×368 | 614 | 983,384 | +1.6 | No | 2,915 / 104 | 168,231 / 1 |
| [`SFD/P3CT027_01`](movies.tsv#L26) | 1 · 640×368 | 2,650 | 4,244,244 | +4 | No | 2,859 / 91 | 46,370 / 1 |
| [`SFD/P3CT027_02`](movies.tsv#L27) | 1 · 640×368 | 2,558 | 4,096,896 | +3.2 | No | 2,507 / 418 | 84,881 / 4 |
| [`SFD/P3CT028`](movies.tsv#L28) | 1 · 640×368 | 3,526 | 5,647,247 | +5.4 | No | 2,315 / 94 | 168,708 / 1 |
| [`SFD/P3CT029`](movies.tsv#L29) | 1 · 640×448 | 2,379 | 3,810,211 | +4.6 | No | 2,842 / 116 | 3,200 / 1 |
| [`SFD/P3CT030_01`](movies.tsv#L30) | 1 · 640×448 | 2,410 | 3,859,859 | +3 | No | 3,017 / 91 | 146,742 / 1 |
| [`SFD/P3CT030_02`](movies.tsv#L31) | 1 · 640×448 | 750 | 1,201,201 | +1 | Yes | 2,687 / 524 | 9,008 / 1 |
| [`SFD/P3CTOP`](movies.tsv#L32) | 2 · 640×368 | 2,800 | 4,484,485 | +5 | No | 1,574 / 90 | 4,370 / 3 |
| [`SFD/P3CTOP2`](movies.tsv#L33) | 1 · 640×448 | 2,670 | 4,276,272 | 0 | No | 0 / 0 | 166,229 / 4 |
| [`SFD/P3FCT001`](movies.tsv#L34) | 1 · 640×368 | 3,170 | 5,077,072 | 0 | No | 2,736 / 88 | 225,956 / 1 |
| [`SFD/P3FCT002`](movies.tsv#L35) | 1 · 640×368 | 4,270 | 6,838,832 | 0 | No | 2,744 / 90 | 8,396 / 1 |
| [`SFD/P3FCT003`](movies.tsv#L36) | 2 · 640×368 | 1,310 | 2,098,099 | +3 | No | 0 / 0 | 3,078 / 1 |
| [`SFD/P3FCT004`](movies.tsv#L37) | 1 · 640×368 | 1,148 | 1,838,636 | −0.8 | No | 0 / 0 | 6,057 / 1 |
| [`SFD/P3FCT005`](movies.tsv#L38) | 1 · 640×368 | 3,416 | 5,471,065 | −0.6 | No | 2,786 / 292 | 175,275 / 1 |
| [`SFD/P3FCT006`](movies.tsv#L39) | 1 · 640×448 | 593 | 949,748 | −0.8 | Yes | 2,869 / 48 | 182,943 / 1 |
| [`SFD/P3FCT007`](movies.tsv#L40) | 1 · 640×368 | 270 | 432,000 | −432 | No | 0 / 0 | 0 / 0 |
| [`SFD/STAFF_ROLL_A`](movies.tsv#L41) | 1 · 640×448 | 10,938 | 17,518,319 | +18.2 | Yes | 3,036 / 109 | 0 / 0 |
| [`SFD/STAFF_ROLL_B`](movies.tsv#L42) | 1 · 640×448 | 10,938 | 17,518,319 | +18.2 | Yes | 3,036 / 109 | 0 / 0 |
| [`SFD/STAFF_ROLL_F`](movies.tsv#L43) | 2 · 640×448 | 10,550 | 16,896,000 | −880 | No | 0 / 0 | 0 / 0 |
| **Total** | **42 movies** | **107,893** | **171,599,441** | — | **6** | **87,914 / 682** | **4,313,610 / 4** |

## Limits and next evidence

This audit covered every file in the two directories at the named revision. It used Sony's [EE Core User's Manual](https://docs.alexrp.com/mips/ee.pdf), [EE Core Instruction Set Manual](https://docs.alexrp.com/mips/ee_insns.pdf), [VU User's Manual](https://docs.alexrp.com/mips/ee_vu.pdf) and [EE system manual](https://studylib.net/doc/25813272/emotion-engine-user-s-manual), along with the linked PS2SDK sources, dedicated console tests, original game instructions and implementation documentation. It cannot certify that every relevant publication on the internet was found. Where references disagree I have given the specific input, source and remaining uncertainty. I used emulator research for explanations and reported hardware measurements, never emulator footage as a visual reference.

The [project's real-hardware reference catalog](references.json) is relevant for visible transitions, cropping and pacing. A compressed video of a game cannot settle individual decoded channel values or raw CPU registers. No synchronized recording of this game's original picture and sound was compared in this audit. These are the most useful outstanding checks, in order.

1. **Movie audio.** Establish a short sample-by-sample comparison at the original decoder's output. Use one of the six nonzero histories and a zero-scale block with nonzero changes. Confirm the integer weights actually stored by the game. Check final trim separately.
2. **Movie picture.** Require both conversion paths to agree with the available captured PS2 case. Then isolate the earlier MPEG reconstruction stage with matched original input and output. Compare ordinary, dark and predicted pictures before judging scaling or display color.
3. **Guest exit.** Exercise the normal return from the game through the SDK teardown. Record the last completed helper and final guest status. A window close, a frame-limit stop and a guest `KExit` are distinct outcomes.
4. **Timing.** Use physical footage or a trace of the same NTSC-U release to measure start delay and the ten-picture title tail. Check the short soundtracks and a genuine loop. Keep the original presentation rate and enhancements off.
5. **CPU edges.** Prioritize additional console measurements when they can change an observed game result. Record console revision and raw inputs and outputs for reciprocal roots, overflow carried across instructions, control-register timing and exceptional paths. Preserve the distinction between the EE, VU0 and VU1.

The initial audit above was read-only. The following changes were made in the subsequent implementation pass.

## Results after the fixes

**31 December 2026 UTC** · These results supersede the original priorities above. The earlier measurements remain useful as the baseline. All disc access used the same read-only US image. The production code contains no test captures, extracted data or guest instructions to interpret.

| Finding | What changed | Strongest check |
|---|---|---|
| M1 · Movie sound | Use the game's stereo ADX arithmetic, including the two prior samples that can be stored for each channel. | **Zero differences across 343,198,882 individual values** from all 41 soundtracks, before mixing. |
| M2 · Movie picture | Correct signed color conversion and the earlier calculation that turns compressed blocks back into pixels. | Matched **768 color pixels** through each conversion path, **4,608 compressed picture pixels** and **239,616 block values** from published PS2 tests. |
| M3 · Playback | Put sound and pictures on the same start and repeat clock. Move file opening and probing to the worker. Report why a movie ended. | Three loop tests matched at the mixer. The game’s fade table predicted all seven measured fade endings, including the title. Physical start latency is still open. |
| M4 · Decoder status | A ready decoder has a converted picture. Check failures separately from end of file. | 42 files completed with 107,893 pictures. See [failure checks](#playback-and-decoder-status). |
| C1 · Exit | Accept the SDK's two writes to Wired while keeping the fixed native memory map. | A call through the translated exit routine completed all 48 table calls and returned status 37 to the kernel. |
| C2 · Vector control | Handle alternate register numbers, separate forced breaks and the measured reset behavior. | Checked the control cases and the two bound reset routines against the executable and console documentation. Precise stalls and the post-reset program counter remain uncertain. |
| C3 · Errors | Report exact instructions, known functions and missing information separately. Retain the upper register halves and the saved floating-point and vector state. | The last instruction belongs to `0x005A1CE0`. The next address now has no owner. Nine fault checks passed. |
| C4 · Native limits | Corrected descriptions of the address map, timers, registers and arithmetic. | Rechecked the exposed instructions, scheduler and arithmetic. No observed route required emulating caches or resuming a guest exception. |

### Sound compared with the original decoder

The [movie worker](../src/media/movie.cpp) uses a small stereo decoder for the version 4, type 3 ADX on the disc. Other game music and voices still use the translated CRI library. The [audio self-check](../src/diagnostics/run_selftest_audio.cpp) now uses that same stereo calculation for its input. This avoids a second definition with different rounding.

I ran a separate, temporary comparison against the **translated code on the disc**. Each movie went through the normal player decoder with a receiver in place of the mixer. A second reader supplied the same compressed groups to the original functions identified [under M1](#m1-correct-lengths-hide-different-sample-values). Both readers used FFmpeg to separate the streams. The arithmetic on the two sides was independent.

1. The coefficient function at `0x00539858` returned **7,400 and −3,342**. I also checked the weights actually stored by `0x0054CC98` for every header. [Sony's conversion instruction](https://docs.alexrp.com/mips/ee_insns.pdf#page=356) explains truncation toward zero.
2. I passed each header through `0x00539CD8` and `0x0054CCC0`, then passed both channels through `0x0053AD00` with the disc's initial selector. The [native implementation](movies.md) masks the scale, adds one, combines both predictor products before the shift and clips each result. See also [vgmstream's ADX format handling](https://github.com/vgmstream/vgmstream/blob/cd98dc3337de202a7bf641a3e6e718546f1ecb99/src/meta/adx.c#L189-L215).
3. I compared the native interleaved values with the two translated channel outputs, group by group. The run covered **5,362,502 stereo groups**, six nonzero initial histories, **161,043 channel blocks** with zero scale and nonzero changes, and 35 shortened final groups. All 171,599,441 stereo sample frames agreed, with no gap in the times supplied to the receiver.

This establishes the sound at the decoder output for these files. A PS2 recording would also include the original mix, volume and output hardware.

### Picture reconstruction and color

A compressed picture stores whole blocks as numbers describing patterns of light and color. The inverse discrete cosine transform (IDCT) turns each block back into individual values. Rounding during reconstruction matters even if the later conversion to red, green and blue is exact.

- **Color conversion.** The signed brightness difference survives below 16. Both the scalar and eight-pixel paths truncate each signed product toward zero. I ran the [three RGB32 cases](#repeating-the-console-measurement) through the compiled converter in two-pixel strips and full 16-pixel rows. Both matched every channel, including alpha, on all 768 pixels. The baseline missed 262.
- **Compressed pictures.** I used the first five unsigned RGB32 cases in [the console's IDEC data](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) (`ipu-idec.in` and `.out`, decompressed SHA-256 prefixes `39d63c8465006c85` and `292dc1e905fcdebd`). I kept the matrices and coded picture data, supplying MPEG-2 framing and the initial address bit the [PS2 probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/ipu-probe) omits. With the corrected color step held constant, FFmpeg's default missed 2,127 of 4,608 pixels. The rebuilt library missed **zero**. These are deliberately demanding test slices.
- **Earlier block values.** I also ran the compressed blocks from [six console suites](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/ipu-probe#L207-L264) directly through the patched MPEG routines and the library's IDCT, comparing signed samples before color conversion. This covers both self-contained blocks and differences to be added to a predicted picture. It revealed a second MPEG-1 error. When scaling reduced a magnitude to zero, the ordinary odd-number adjustment produced −1 before restoring the sign. Preserving zero corrected 50 self-contained and 27 difference samples. The [hardware results](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) and final counts are below.

| Console suite names after `ipu-` | Macroblocks | Signed values compared | Differences |
|---|---:|---:|---:|
| `bdec-mpeg1`, `bdec-mpeg1-non-intra` | 24 | 9,216 | 0 |
| `bdec-intra`, `bdec-intra-big` | 480 | 184,320 | 0 |
| `bdec-non-intra`, `bdec-non-intra-big` | 120 | 46,080 | 0 |

**Impact on game images.** I compared the first picture of every movie with only the MPEG reconstruction setting changed. The new path changed 285,808 of 10,602,496 pixels across 39 pictures. The largest channel difference was four levels out of 255. Only 230 pixels changed by more than three. These counts isolate a different step from the [original color comparison](#how-much-changes-in-game-pictures), so adding them together would double-count changes.

The [rebuild recipe](../third_party/ffmpeg/VERSION.txt), [selectable FFmpeg patch](../third_party/ffmpeg/ps2.patch) and [integer transform](../third_party/ffmpeg/ps2_idct.h) implement the [measured PS2 rounding stages](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ipu-hardware.md#L129-L195) in the pinned decoder. The source of the default behavior is [FFmpeg's MPEG decoder](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/mpeg12dec.c#L141-L390) and [transform selection](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/idctdsp.c#L211-L314). Reconstructing the reference picture for motion prediction and displaying a complete FES scene still need a matched hardware comparison.

### Playback and decoder status

**The clock.** The disc sets the frame synchronization mode to zero at `0x0010ACA8` before calling `0x0057E378`. The game asks for a picture at `0x0010B1D4`, releases it at `0x0010B5B8` and checks status at `0x0010B5C4`. I rechecked those sites and the start and teardown calls in the ISO. The [native player](../src/system/movie.cpp) schedules pictures using the sequence rate and counts actual sound samples.

I tested the alternative of passing packet timestamps through [FFmpeg's parser](https://ffmpeg.org/doxygen/8.0/group__lavc__parsing.html) in a separate build of the worker. The test forwarded packet time and position, copied the parser times into decoder packets and compared the returned presentation times with the picture index at the sequence rate. The parser can assign a packet's time to a different picture than the author intended.

- All **107,893** pictures had a zero repeat-field count. There were 7,701 self-contained pictures, 29,612 predicted pictures and 70,580 bidirectionally predicted pictures.
- The parser supplied a presentation timestamp for 105,428 pictures and left 2,465 without one. The first was zero in all 42 movies. All 749 times for the silent 30 fps file matched the picture clock exactly.
- The other files often carry a small difference. For example, the first ten pictures of `GAME_START` ran from 0 to 27 ticks beyond the sequence clock in steps of three, on a clock with 90,000 ticks per second. The largest discrepancy across all files was 12,082 ticks in `STAFF_ROLL_B`. These measurements and the [first audio packet's header](#m3-lengths-agree-presentation-timing-has-limits) give no reliable rule for replacing the clock with packet times. The original player's correction policy remains open.

**How CRI calculates the picture number.** The frame builder at `0x0057E730` calls a time conversion at `0x0057E7F0` and writes the result to `+0x24` at `0x0057E854`. The table contains 29,970 at `0x007CA2D0`, a rate in thousandths. I called the translated conversion at `0x0057E9A8` directly. All 22,625 controlled inputs agreed with multiplying time by the rate, dividing by 1,000 times the clock frequency and truncating.

This does **not** tell us which time the original decoder supplies. On a 90,000 Hz clock, steps of 3,000 at 30 fps reproduced all 749 indices. At 29.970 fps, 3,003 ticks per picture produced an index one earlier after picture zero. Using 3,006 ticks per picture instead could run ten ahead over 10,938 pictures. Those are constructed sequences to test sensitivity, not a claim that a file follows either sequence throughout. I retained the continuous display index. The measured fade counts below support that choice for the played scenes. The physical timing and any corrections by CRI still need a matching trace.

**First sound and picture.** I retained the project's **100 ms** preparation allowance. I found no reliable measurement of that delay on original hardware. A live player that is still opening at that point stays in preparation and moves both starts together. In the [three scripted and unscripted runs](#headless-routes) the first picture was handed to the game about 131.5 ms after each request. Starting the sound at that later query could discard about 1,511 stereo sample frames. The player now primes the mixer before it advances past the scheduled start. All 13 first audio positions matched the scheduled sample. Those counts measure delivery to software, before a physical screen or speaker.

**End and repeat.** In the long title run the game requested ordinary playback of `P3CTOP`, took 2,790 consecutive pictures and called the destroy routine at `0x0010BB34`. The start and destruction calls were 93.291 seconds apart. The source has 2,800 pictures. The player had received no request for the final ten. The next opening was a separate start. The tool now reports the end reason, the inferred caller, loop requests, first and last picture times, first audio position and whether decoding reached the end. It reports a complete tail count only when the worker reached a clean end. An interrupted worker's progress can vary with host speed. I then traced that transition to the disc. The precise timing on physical hardware is still open.

**Why the game stops early.** The movie manager has its own table at EE address `0x005D4B70`. I checked the 40-byte entries directly against the ISO and resolved the paths to all 41 sound movies. Offset `+0x1C` enables an ending fade, `+0x20` is the first picture index of the fade and `+0x22` is its length. At `0x0010B220` the game reads the picture number at `+0x24` of the returned frame. It compares that number with the threshold, enters state 5 and starts a counter at zero. It increments that counter on the same picture. When the counter reaches the duration, `0x0010B52C` selects state 6. This is separate from the end-of-stream check at `0x0010B5C4`.

This explains all seven observed early or end-aligned fades. With consecutive picture numbers starting at zero, **start plus length predicts the delivered count**. The game reaches its own transition while the decoder may still be working. I left the decision with the game.

| Movie | Fade start + length | Predicted | Delivered | Pictures left in file |
|---|---:|---:|---:|---:|
| `P3CTOP` | 2,760 + 30 | 2,790 | 2,790 | 10 |
| `P3FCT001` | 3,130 + 40 | 3,170 | 3,170 | 0 |
| `P3FCT002` | 4,240 + 30 | 4,270 | 4,270 | 0 |
| `P3CT002_00` | 220 + 30 | 250 | 250 | 10 |
| `P3CT001_01` | 6,920 + 30 | 6,950 | 6,950 | 0 |
| `P3CT001_02` | 1,680 + 50 | 1,730 | 1,730 | 82 |
| `P3CT003` | 1,150 + 30 | 1,180 | 1,180 | 20 |

Of all 41 entries, six disable this fade, 27 would finish before the file ends and seven finish exactly at the end. The remaining one, `P3FCT007`, would start its fade at index 270 in a file of 270 pictures. The ordinary end check can finish first. The table predicts behavior for the other scenes. I did not play through every scene in its story context.

I decoded the four unrequested endings separately and compared each picture with the last one supplied to the game, before any game fade. In `P3CTOP`, eight of the ten differ. All ten differ in `P3CT002_00`, all 82 in `P3CT001_02` and 19 of 20 in `P3CT003`. The largest absolute sound values from those nominal picture boundaries to the end were 6, 694, 34 and 98 respectively, on a scale up to 32,768. Those are file measurements. The mixer can continue until destruction, so they do not tell us exactly what reached a speaker.

A separate check used the actual loop binding, EE clock, mixer and three disc files. I asked for every picture through the first six after restart. For each file I compared the first **8,408 stereo sample frames** after restart with the first pass. All 16,816 channel values per movie matched, with no unavailable frames, underruns, overruns or late commands.

| File | Sound relative to picture duration | Result at the loop |
|---|---:|---|
| `P3CT002_00` | 1 sample frame longer | Restarted on the scheduled sample |
| `P3CT019_01` | 1,200 shorter | The 25 ms gap contained silence |
| `P3CTOP` | 5 longer | Restarted on the scheduled sample |

This is a deliberate policy for a repeat. Ordinary decoding preserves the length in the original header. No sound is stretched.

**Reading and errors.** The [worker](../src/media/movie.h) opens, probes and converts the first picture before declaring itself ready. Live requests can return while data is unavailable. Offline checks wait without advancing game time. Cancellation keeps the worker's source and receiver alive while it finishes. A later read error cannot be hidden by a seek. The decoder rejects reported corruption, a missing selected track, invalid ADX, unexpected rate or dimension changes and incomplete audio. It can still miss a defect that the underlying decoder conceals without reporting. The live interface still uses short queue locks and creates a worker at startup. No claim of zero wall-clock stalls follows from a headless test.

To check the failure paths I placed a temporary read adapter in front of `SFD/GAME_START.SFD`. I left the disc unchanged. An early zero-byte read, an exception and a claim to have returned more bytes than requested each failed during probing. Selecting a missing second track also failed. A read fault after playback began surfaced after four pictures. Limiting the input to half its length produced 362 pictures and a corrupt-packet error. When I held the worker inside a read, the live picture and sound requests and cancellation all returned without waiting for the read.

### CPU behavior and diagnostics

**C1.** I regenerated the translation and exercised the original exit routine at `0x0051F6A0` with a return value of 37. It wrote Wired at `0x0050CE90` and `0x0050CF68`, completed 48 table calls, left Wired at 31 and reached `KExit` at `0x00502D84` with 37. This tests the actual cleanup code independently of whether a player can finish the game and return through it. The [runtime](../src/cpu/runtime.cpp) stores the six-bit boundary for defined indexes and resets Random to 47. Other unsupported register changes still stop. The memory map stays fixed. See [Sony on Wired](https://docs.alexrp.com/mips/ee.pdf#page=68) and the [SDK table setup](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/ee/kernel/src/tlbfunc.c#L135-L177).

**C2.** The [VU control code](../src/cpu/vu0.cpp) now follows the [SCPH-30001 alias and reset tests](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/vu-hardware.md#L177-L212). Register 19 follows the configured CPU revision, 23 reads zero, and reads of 24–27 mirror 28–31. A forced break sets the corresponding status bit until that unit resets. Both native graphics resets apply the effects visible to the EE. For straight-line code the enables written with a reset remain visible through the next two aligned instruction pairs. A thread or loop-budget change ends that short window. This models the measured warm case. Cache and stall timing remain unknown. [Sony lists the initial TPC as indeterminate](https://docs.alexrp.com/mips/ee_vu.pdf#page=201). The idle model retains zero. A request to start a VU1 program still stops.

**Arithmetic uncertainty.** The [reported reciprocal-root disagreement](#floating-point-results-and-flags) concerns an input with a zero exponent. In a temporary instrumented copy I counted every call to both VU0 reciprocal-root paths, including the version that omits unused flags. I saw 0 in the title route, 29,173 in The Answer and 5 in The Journey. **None of the 29,178 denominators had a zero exponent.** The delivered pictures, kernel counts and mixer counters agreed with the uninstrumented runs. This leaves no evidence for changing saturation on these routes. The revision question remains open for other inputs. The [measured register writes](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ee-hardware.md#L32-L39) also support accepting only index 31 for a floating-point status write on that unit.

**C3.** The [generated function table](../src/recompiler/emit_program.cpp) now includes exclusive end addresses. An extra entry point still calls its own target while the report identifies its owning function. A protected-page fault supplies no exact guest instruction or access width. [Reports](../src/cpu/stop.cpp) use null for these and distinguish a known function from an unknown location. A saved return address gives only a possible call site. Reports include the upper halves of general registers, both accumulators and their overflow history, the floating-point and vector registers, stored control flags and the guest-readable FCR31 value. They identify an unreadable indirect target explicitly. These values are still the last saved state. Recovering promoted locals and omitted flags at an arbitrary Windows exception would need additional compiler support.

I checked exact lookup and attribution for **13,014 functions** and **64 additional entry points**. I also checked each function's last instruction, both ends of **9,070 gaps** and the first address past the final function. All checks agreed with the recorded ranges. Separate checks confirmed the report for an unknown instruction, unreadable target, upper register values, accumulator history and fixed FCR31 bits.

**C4.** The [design](../DESIGN.txt), [memory map](../src/cpu/layout.h), [timer description](../src/cpu/runtime.h) and [arithmetic notes](fp_semantics.md) now distinguish the documented hardware from the port's exposed facilities. VU1 addresses exist on the PS2. The port leaves them protected. Only timers 0 and 1 support HOLD. The clock accounts for work at selected points and the fixed map remains coherent. I found no recovery path requiring a full exception frame on these routes. During partial display steps the [kernel](../src/system/kernel.cpp#L812-L825) accepts only calls 100, −104 and 124, without advancing its clock. [Scratchpad copies](../src/system/graphics.cpp#L590-L600) can run because the port saves both endpoints and the channel state. The [binding generator](../src/recompiler/emit_function.cpp#L740-L750) requires a complete tick for the reset and movie operations. No runtime hardware interpreter was introduced.

### Final verification

I regenerated the guest translation, rebuilt the instrumented Windows target, trained on all five benchmark scenes and merged the profile with three workers. I rebuilt both release executables with that profile. The [decoder patch](../third_party/ffmpeg/ps2.patch) applied cleanly to the original pinned source and reversed cleanly against the rebuilt tree. The installed decoder library and headers matched the files used by the release.

| Check | Release result |
|---|---|
| `selftest` | 332 passed |
| `run --selftest` for fault, threads, services, graphics and audio | 9, 28, 75, 113 and 80 passed respectively |
| `cpu --model --unicorn --unicorn-functions --sample 2317 --seed 31` | Zero unexplained differences. 64,926,996 arithmetic model cases, 18,000 packed and 5,200 R5900 reference cases, 35,619 shared instruction cases and 3,618 branch cases. |
| Whole functions in that CPU run | 2,317 of 2,317 eligible functions, 9,214 compared cases, including 2,126 where both stopped. The tool excluded 54 looping cases. The [reference limits above](#what-the-checks-actually-cover) still apply. |
| All 42 movies from the ISO | 107,893 pictures. The 41 sound movies ran with a comparison receiver. I checked the separate silent `SOUND/P3CT003.SFD` through the movie command, including its 749 pictures at 30 fps. |
| Title, The Answer and The Journey | **88,500 presents** and **27,204 movie pictures delivered** across the [three routes](#headless-routes). They repeated the listed times, kernel counts and deliveries. No movie errors, oversized pictures, gaps in delivered indices, mixer underruns, overruns, late commands or dropped commands. |

I compared one unprofiled release pass of `bench --repeat 1 --no-profile` at 1×, 4:3 against the new training run. All five scenarios matched the training run's image and audio fingerprints. Compared with the earlier local training report, only the movie window changed, in both image and sound. The median time per present in this run was 0.807 ms at the title, 1.106 ms at the station, 0.472 ms in the movie, 1.972 ms in the lobby and 1.674 ms in Tartarus. This is a single run, so the figures do not establish a speed change.

**What remains open.** The disc identifies the fade decisions. The physical preparation delay, presentation and sound output still need a synchronized console trace. The image checks exercise measured blocks and compressed slices. They do not certify every motion-predicted picture, the final display or a complete playthrough. The CPU checks do not establish instruction-by-instruction timing, every hardware revision or the exact state of unsaved registers at a host fault.
