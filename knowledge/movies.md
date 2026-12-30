# Sofdec movies: the player binding and the game's movie draw

DESIGN.txt section 3 ("CRI") binds Sofdec's player API and decodes the movies
natively with FFmpeg; section 4 has the game's own movie draw show each frame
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
- No emulator source was read.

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
  loop is `VOL:P3CTOP.SFD`. A name nothing holds puts the player in the error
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
- **M-CLOCK** Frame k is the current frame from `start + 100 ms + k / fps` on
  the virtual clock (fps from the stream, 30000/1001 where the sequence header
  gives none). The 100 ms preparation is own choice, UNVERIFIED. A frame is given
  once; a game that asks late skips the frames in between (counted). The worker
  thread decodes 12 frames ahead and the call waits for it where it is behind,
  so a run's frames do not depend on the host's speed. The movie ends (state 3)
  when the last frame's time has passed; a looping movie starts again.
- **M-FRAME** The 0x90-byte frame object: [0] the picture (0: no new one),
  [0x0C] and [0x10] width and height in pixels, [0x14] and [0x18] the same in
  16-pixel macroblocks (the game's upload function 0x00191d70 multiplies them by
  16: pixel sizes there overran the heap, found by the audio work), [0x24] and
  [4] the frame number. Other fields are zero. The game copies width x height x 4
  bytes from [0] into its own buffer.
- **M-PIXELS** RGBA, byte order R G B A, alpha 0x80, converted from FFmpeg's
  4:2:0 with shared 2-by-2 chroma. The EE User's Manual specifies the
  coefficients, six-bit truncation of each product, a final one-bit rounding
  step and clipping. Green subtracts the two chroma products after their
  truncation (Y 235, Cb 90, Cr 240 gives 179). PCSX2 truncates negative products
  instead, which is 1 lower for most colours. The game uses opaque GS alpha.
  Physical picture parity
  remains unverified. [EE User's Manual, section 8.6.1](https://studylib.net/doc/25813272/emotion-engine-user-s-manual)
- **M-DEMUX** FFmpeg's `mpeg` demuxer gives Sofdec's video stream no codec id:
  the stream is parsed with the MPEG video parser and decoded with the
  mpeg2video decoder, which also decodes MPEG-1. Audio is the first ADX stream
  (adpcm_adx, 48 kHz stereo), decoded on the same worker and handed to
  `media::AudioSink`, in step with the video (movie time of the first sample
  attached). With no sink the samples are dropped and counted. The stream probe
  is capped at 256 KiB and 0.5 s of movie (the default 5 MB and 5 s, spent
  looking for the missing codec id, took 0.58 s on the EE thread at every movie
  start in play); every movie on the disc gives the same streams, sizes, frame
  counts, audio counts and pictures as with the default.
- **M-AUDIO** Each player owns its decoder, sample queue and mixer slot. The queue is in `src/system/movie.cpp`. When a status or frame request advances the movie clock to frame k, the blocks that start before `k / fps + 0.25 s` move into the
  mixer's movie slot, but never further than the point the decoder reaches by
  itself: the audio reaching that time, the movie's end, or the worker waiting
  with twelve pictures queued. Each of those is fixed by the file and the frames
  taken, never by thread timing, so two runs feed the mixer the same samples at
  the same virtual times (a drain to wherever the worker happened to be made the
  capture of the opening differ by 12 ms between runs). A late picture skips
  audio that has already elapsed. The ADX header sets the exact sample count
  including the partial final block. The first audio and video presentation
  timestamps agree in all 41 movies with audio. The other movie is silent.
  The inventory follows MPEG packet lengths to count audio stream IDs.
  While the audio is short of the time asked for, the worker queues up to 90
  pictures instead of 12 (`MovieDecoder::kMaxAhead`): P3CT002_00, the last movie of The Answer's
  script, muxes its audio behind its pictures (inferred: queuing further removes
  the starvation; the packet order was not dumped), so with 12 the drain stopped
  short and the movie slot starved every half second (6 times in 4 s). When
  the decoder has finished and every block has moved, or the movie ends, the
  player tells the mixer (`Mixer::end_pcm`): a track that ends a little before
  the last picture runs dry without counting as an underrun. Both campaigns'
  37,000-present scripts now report 0 underruns in slot 16 (6 and 18 before).
  [FFmpeg decoder API](https://ffmpeg.org/doxygen/trunk/group__lavc__decoding.html)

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
0,100` decodes straight from FFmpeg and writes PNGs to
`data/local/screenshots/movies/`, with the frame and audio counts (P3CTOP2:
2,670 frames, 4,276,272 audio sample frames), to compare with what the game
presents (`run --screenshots`).

## Not done

- mwPlyGetTime and the volume, pause and seamless calls: the game calls none of
  them.
- Seeking and the PAL/other-aspect cases.
