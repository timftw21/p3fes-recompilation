# Sofdec movies: the player binding and the game's movie draw

DESIGN.txt section 3 ("CRI") binds Sofdec's player API and decodes the movies
natively with FFmpeg video and CRI-compatible ADX. Section 4 has the game's own movie draw show each frame
through the renderer. Hand-written; the generators never touch it.
`platform-bindings.tsv` has the bound functions with their evidence,
`movies.tsv` the 42 files.

## What was read

- **The game's code**, in the disassembly (`p3fes-tool inspect`): the movie
  manager 0x0010a860 (a twelve-state machine), the start wrapper 0x001023f0,
  CRI's mwPly functions (0x0057c4e8 to 0x00586130, named by their error
  strings) and the call sites into them. Marked **observed**.
- **FFmpeg 8.1.3's API documentation** for the demuxer and decoder calls, and
  its header files in `third_party/ffmpeg/include`.
- [EE User's Manual, section 8.6.1](https://studylib.net/doc/25813272/emotion-engine-user-s-manual) for the RAW8 to RGB32 conversion.
- [Published PS2 image tests](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) and the [CPU and movie audit](cpu_media_accuracy_audit.md#results-after-the-fixes).

## The player API

The game calls ten functions of the library, all from its movie manager and
start wrapper (found by listing every direct call from outside CRI's range):

| Function | Role | Binding |
|---|---|---|
| 0x0057f768 mwPlyInitSfdFx | library set-up | translated; the IPU is never reached by it |
| 0x0057c680 mwPlyCalcWorkCprmSfd | work area size from the parameter block | translated (pure computation) |
| 0x0057d5d8 create | player from MWS_PLY_CPRM_SFD | native `mwply_create` |
| 0x0057db58 destroy | | native `mwply_destroy` |
| 0x0057e378 SetFrmSync | | native `mwply_set_frm_sync` |
| 0x00580378 StartFname, 0x00584290 StartFnameLp | start a file | native `mwply_start`, `mwply_start_loop` |
| 0x00584338 | clear the loop flag, unlink the stream | native `mwply_stop_loop` |
| 0x00581840 GetStat | state | native `mwply_get_stat` |
| 0x0057e530 GetCurFrm, 0x0057ee50 RelCurFrm | the current picture | native `mwply_get_cur_frm`, `mwply_rel_cur_frm` |

CRI's SFD library below them (the MPV and M2V decoders, which drive the IPU,
the stream and the demultiplexer) is never run for a movie: the IPU
(IPU_CTRL at 0x004ffdb8, DMA channels 3 and 4) is not reached. The vertical
blank server that mwPlyInitSfdFx registers still runs and finds no player in
its table.

- **M-HANDLE** The handle is the work area's address (`cprm[0x18]`): the game
  stores it and passes it back, nothing reads it. The work area (its size,
  `cprm[0x1C]`, comes from mwPlyCalcWorkCprmSfd) holds two pictures of the
  maximum size in RGBA8. The create fails (returns 0 and says so on stderr) when
  two pictures do not fit. **observed**.
- **M-PATH** The game's movie start wrapper 0x001023f0 (ply, path, loop) is
  given a path with its directory ("sfd/P3CT003.sfd"): it normalises it
  (0x00101010), splits it into a name and a directory (0x00101100), makes the
  directory current through 0x00101520 (which loads CRI's directory record with
  0x00566b08 for the `VOL:` device, DATA.CVM, or `BTL:`) and starts the player
  with the name alone on the device ("VOL:P3CT003.SFD"). The wrapper is observed
  (`movie_start_observe`, `platform-bindings.tsv`) and the native opens the
  wrapper's path on the selected device. A bare name must identify one file
  on that device. An ambiguous name puts the player in the error state. The directory
  matters: DATA.CVM holds two P3CT003.SFD, `SFD/` (640 x 368, [one stereo ADX stream](movies.tsv),
  the walk to school on 4/7) and `SOUND/` (512 x 448, no audio). The name alone
  opened the second, whose pictures did not fit the 640 x 368 player the game
  made, so the movie never showed and the console printed the misfit at every
  frame (the user's report, `data/local/references/user-2026-12-07/3-movie-terminal.jpg`).
  The first movie of the boot is `VOL:P3CTOP2.SFD` (sfd/P3CTOP2.sfd), the title's
  idle movie is `VOL:P3CTOP.SFD`. The game requests a single play for it. A name nothing holds puts the player in the error
  state. **observed**.
- **M-FIT** A picture fits a player when its RGBA pixels fit one of the two
  frame slots of the work area (`width * height * 4` against `max_width *
  max_height * 4`, rounded to 256 bytes), not when its width and height are each
  within the maximum: the work area is bytes. A picture that does not fit is not
  given (no new frame) and is counted in the report's `frames_too_large`; it is
  said once per movie on stderr. UNVERIFIED: what CRI's player does with a
  stream larger than its creation parameters (no movie of the game needs it now).
- **M-STATUS** 0 stopped, 1 preparing, 2 playing, 3 play ended, 4 error
  (0x00581840 maps SFD's states to them; the game ends the movie at 3 or 4). A
  destroyed or unknown handle reads 4. Polling status advances decoding past expired pictures
  while keeping the current picture available. This lets playback reach its end with status polling alone.
- **M-CLOCK** Use the sequence rate, 30000/1001 for the 41 sound movies
  and 30 for the silent file. Round the picture index down and the total
  duration up on the virtual EE clock. Count repeats from the original start
  to avoid adding a rounding error per repeat. The decoder returns display
  order. No decoded picture on this disc requested a repeated field. Packet
  timestamps do not consistently identify individual pictures. See the
  [timing measurements](cpu_media_accuracy_audit.md#playback-and-decoder-status).
  The 100 ms preparation allowance is **unverified**. In live play a slow open
  postpones both streams until the first converted picture is available.
- **M-FRAME** The 0x90-byte object contains the picture address at 0 (zero
  for no new picture), the zero-based index at 4 and 0x24, 1 at 8, and
  index + 1 at 0x20. Width and height are pixels at 0x0C and 0x10, and
  16-pixel macroblocks at 0x14 and 0x18. The upload at 0x00191d70 multiplies
  the latter pair by 16. Other fields are zero. A frame can be taken once
  and must be released. CRI derives the number at 0x24 from an internal time.
  [Tests of its conversion](cpu_media_accuracy_audit.md#playback-and-decoder-status)
  explain the sensitivity to the time supplied. The original time source
  and fields outside the game's observed use are **unverified**.
- **M-FADE** The game chooses when to stop requesting pictures. Its movie
  table at 0x005D4B70 includes an ending fade flag, start index and count.
  The movie manager reads the picture number at 0x0010B220 and advances to
  state 6 at 0x0010B52C when the fade is complete. For P3CTOP this accounts
  for 2,790 pictures delivered from a 2,800-picture file. The native player
  leaves the choice with the manager. See [seven observed endings](cpu_media_accuracy_audit.md#playback-and-decoder-status).
- **M-DEMUX** Index the CVM directories before the guest starts. A worker
  opens the selected file, probes up to 256 KiB and 0.5 s, parses MPEG-1/2
  video and decodes pictures and ADX. An unidentified video stream uses the
  MPEG-2 decoder, which accepts both standards. The sequence determines the
  actual version. The decoder must establish a rate and queue a picture
  before reporting ready. The live player polls progress. Headless checks
  wait at a fixed virtual instant. A cancelled worker retains its source and
  sink until it completes. The synchronous movie command uses the same worker.
  A read failure survives later seeks. Flagged corruption, changing picture
  size or rate, missing selected audio, invalid ADX and short soundtracks
  relative to the ADX declaration are errors. Check the error before using
  a finished worker's totals. Unflagged damage can still escape detection.
  [FFmpeg parsing](https://ffmpeg.org/doxygen/8.0/group__lavc__parsing.html) ·
  [Decoder drain](https://ffmpeg.org/doxygen/8.0/group__lavc__encdec.html)
- **M-IDCT** FFmpeg's optional `FF_IDCT_PS2` path reconstructs each 8 × 8
  block before color conversion. The DC predictor wraps at 12 bits and the
  dequantized coefficients saturate to signed 12 bits before MPEG-2 mismatch
  control. In MPEG-1 a magnitude reduced to zero stays zero when the decoder
  adjusts nonzero magnitudes to odd numbers. Round the sum of each selected set of cosine weights to 14
  fractional bits. The [integer implementation](../third_party/ffmpeg/ps2_idct.h)
  uses bit masks for the one-unit corrections. Keep six fractional bits in
  each even and odd contribution before combining them. Columns round to
  four fractional bits, wrap to 17 bits and clamp to 16. Rows halve and round
  to integers, wrap to 10 bits and clamp to −256 through 255. Use the result
  directly for intra blocks or add it to the motion prediction. The
  [patch](../third_party/ffmpeg/ps2.patch) leaves other codec choices unchanged.
  [SCPH-30001 measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ipu-hardware.md#L129-L195) ·
  [FFmpeg MPEG decoder](https://github.com/FFmpeg/FFmpeg/blob/n8.1.3/libavcodec/mpeg12dec.c#L226-L388)
- **M-PIXELS** Each 2 × 2 group shares Cb and Cr. Keep signed Y − 16, Cb − 128
  and Cr − 128. Multiply brightness by 149 and the color terms by 204 (red),
  50 and 104 (green), or 258 (blue). Divide each product by 64 toward zero.
  Add the red or blue term to brightness and subtract both terms for green.
  Add one, shift right once, clip to 0–255 and output RGBA with alpha 128.
  The input (235, 90, 240) gives (255, 178, 178, 128). The game's conversion
  commands at 0x0050237C and 0x00502404 and zero thresholds at 0x00502CA4
  support this mode. The scalar and eight-pixel paths match the published
  RGB32 tests. Motion prediction, the game draw and the final display still
  need matched FES footage or direct output.
  [Sony, section 8.6.1](https://studylib.net/doc/25813272/emotion-engine-user-s-manual) ·
  [Hardware conversion](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/ipu-hardware.md#L65-L87)
- **M-ADX** The 41 movie soundtracks use type 3, version 4 stereo ADX with
  a 500 Hz cutoff and 48 kHz sample rate. Read the two signed prior samples
  per channel at header offsets 24 through 31. Truncate the calculated weights
  toward zero (7400 and −3342). Add both prediction products before one signed
  shift by 12. Multiply the signed nibble by (low 13 scale bits + 1) and add
  it. Clip the result to signed 16 bits and retain it for the next prediction.
  Stop after the number of samples declared in the header. All 343,198,882
  channel values matched the translated EE stereo routine before mixing.
  [Disc functions and addresses](cpu_media_accuracy_audit.md#m1-correct-lengths-hide-different-sample-values) ·
  [Sony CVT.W.S](https://docs.alexrp.com/mips/ee_insns.pdf#page=356)
- **M-AUDIO** Each player has its own mixer slot. Prime it before the mixer
  crosses the scheduled start, even when the game asks for the first picture
  later. Queue up to 0.25 s ahead, using the number of samples actually decoded.
  The worker normally holds 12 pictures. It can go to 90 while audio lags
  behind interleaved video, as in P3CT002_00. When a single play's last block
  is queued, mark it ended so a shorter soundtrack runs out cleanly.
  A loop prepares the next decoder in advance. Truncate surplus samples or
  pad a gap with silence to reach the next picture origin. Transfer the new
  samples at that boundary. Clearing the loop before the boundary cancels
  the prepared stream. A request to destroy the player stops sound at the
  current mixer time. This loop policy is tested in the native player and
  **unverified on a physical console**.

## The game's movie draw

Per frame the movie manager (0x0010a860, state 4 and 5) calls GetCurFrm; with a
picture it copies it to its own buffer (gp - 0x4de0), locks the movie raster
(0x004f1780), uploads the picture with 0x00191d70 (raster, data, width / 16,
height / 16) and then, every frame whether or not there is a new picture,
sets render states through the device (texture raster, clamp, no depth test,
Gouraud, source alpha blending, nearest filter) and draws four Im2D vertices as
a strip (0x960xa0, RwIm2DRenderPrimitive 0x004edba0).

- **M-DRAW** `game_upload_image` (0x00191d70) records an Upload of those
  pixels to the raster's texture; the packet the original builds
  (0x00191ec0) never is. `rw_im2d_render_primitive` records the strip. Both
  are in `graphics_bindings.md` (G-IM2D, G-GAME-UPLOAD). The raster is created
  640 x 448 with flags 0x584; a texture raster is kept at the next powers of two
  (1024 x 512) because the game's coordinates (641 / 1024) assume them
  (G-RW-POW2).
- The 640 x 368 movies are drawn 40 pixels down by the manager (`y = 40` to
  `height - 40`), the picture's own black bars included.

## Checks

`run --selftest graphics` calls the natives on a real movie of the disc (a
frame is given at the right time, once, with the macroblock sizes and alpha
0x80; the error states). `p3fes-tool movie --file SFD/P3CTOP2.SFD --frames
0,100` decodes through the same movie worker and writes PNGs to
`data/local/screenshots/movies/`, with the frame and audio counts (P3CTOP2:
2,670 frames, 4,276,272 audio sample frames), to compare with what the game
presents (`run --screenshots`).

## Not done

- mwPlyGetTime and the volume, pause and seamless calls: the game calls none of
  them.
- Seeking and the PAL/other-aspect cases.
