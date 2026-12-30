# Audio rules

The native mixer, the sound kit's synthesizer and CRI's PS2RNA output
(DESIGN.txt section 5; `src/audio/`, `src/system/sound.cpp`,
`src/system/cri.cpp`). The [audio accuracy audit](audio_accuracy_audit.md)
records the disc ranges, physical reports, limits of each check and game runs.
The IOP references below are offsets in this build's LIB31 modules, read
offline. Playback uses native functions. **UNVERIFIED** marks a choice still
needing physical evidence. The numerical voice reference is the US SCPH-30001
in [Project Emotion's hardware suite](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md).
The SCPH-70011 gives slightly different results.

## The mixer

- **A-RATE** The EE runs at 294,912,000 Hz. Dividing its absolute cycle count
  by 6,144 gives a 48 kHz stereo frame index. The mixer works in signed
  integers with wider sums and returns the finished 16-bit levels divided by
  32,768 as floats. See [DESIGN section 5](../DESIGN.txt).
- **A-DRIVE** The EE posts timestamped commands into a single-producer ring
  and pushes PCM into 65,536-sample channel rings. Commands execute in time
  order with submission order breaking ties. Headless rendering can grow
  its pending queue. Live playback reserves 8,192 events and reports capacity
  exhaustion as an error so a lost stop cannot leave a voice running.
- **A-LIVE** The device reads the published time before collecting commands.
  A pull that reaches this time holds the voices and Hall while streams
  continue at the device rate. The next pull resumes at the saved source
  position. Normal lead is about a blank plus the device period. As the mixer
  recovers excess lead or a gap over 100 ms, it advances voices and Hall
  through missed samples and applies intervening commands at their timestamps.
  Across a device gap, streams also advance through the missed time, obeying
  pauses, flushes and stops. Both channels wait for available data. Drift
  measurement starts over. Small lead adjustments leave streams on device time.
  - PS2RNA consumption is compared over four-second windows. Beyond 2 ms,
    one source sample is spread across 64 frames with 960 frames between
    adjustments. The ceiling is 46.875 samples per second, about 0.098% at
    48 kHz and 0.195% at 24 kHz. Movie slots have no such counter.
  - The callback uses preallocated storage. Headless capture and the virtual
    queue can grow. Device behavior is checked by simulated pulls at normal
    speed, ±500 ppm, with a stalled publisher and with a 300 ms device gap.
- **A-CAPTURE** WAV output and benchmark fingerprints use the same bounded
  samples the live player receives before user volume. The run report gives
  pre-limit peaks in integer codes and a count at each limit. Dry and core
  counts sum both cores. Unavailable stream frames count once per unfinished
  stream per frame, including a missing first sample. Stale tags and skipped
  positions have their own counters. See [the mixer](../src/audio/mixer.cpp).
- **A-RESAMPLE** CRI_ADXI converts and mixes in software and sends 48 kHz PCM
  to the chip by block transfer, so the chip's own filter never touches ADX.
  Its converter (chosen at 0x9650) copies 48 kHz and doubles 24 kHz (0xa3bc):
  each sample is preceded by the mean of it and the one before, rounded down.
  The disc has no other rate (`audio_streams.tsv`, `movies.tsv`). The mixer
  does the same in whole numbers, a straight line between two samples; another
  rate below 48 kHz would take the same line, as the driver's general case
  does (0xad58). Checked to the sample, and on a tone: 3 kHz keeps 96%, its
  image at 21 kHz is at 4%.
- **A-PAN** The EE limits pan to −15 through +15. CRI_ADXI 0xD310 gives
  the integer part of 255 times the cosine at 3° per step from hard left.
  The right channel uses the opposite index. With the game's neutral balance,
  0x27E4–0x2980 and 0x5274 combine the volume code and pan as
  `min(255, (volume * pan + 127) / 255)` with integer division. The center
  pan entry is 180 and the full-volume center gain is 181/256. Gain 255
  passes the sample unchanged. Lower gains multiply then shift down by eight.
- **A-MIX** CRI_ADXI 0x3354, 0x3D1C and 0x4A5C limit the stream sum to
  −32,767 through 32,767. It enters core 1 directly. Core 0's result also
  goes directly into core 1. Both input gains are 0x7FFF and round down
  separately after a 15-bit shift (LIBSD 0x1814–0x1870, CRI_ADXI 0x5BB4–0x5BE8).
  The core 0 and 1 mixer settings are 0x0FC0 and 0x0FCC. The mute control
  gates the voices. See [measured routing and multiplication](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#mixing)
  and [Sony's block diagram](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=32).
  **UNVERIFIED** under overload, the native path limits the dry and wet
  voice buses and the sum before each master to signed 16-bit range. This
  ordering also appears in [PCSX2's mixer](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/SPU2/Mixer.cpp#L409-L534).
  The physical tests cover moderate levels.
- **A-STREAM-PCM** `Mixer::queue_pcm(slot, channels, rate, samples, frames)`
  and `Mixer::pull(out, frames)` are the whole interface the other programs
  need; a mono stream is centred, a stereo one has channel 0 left and channel
  1 right.

## ADX through PS2RNA

- **A-RNA-PCM** `PS2RNA_ExecServer` (S-RNA-EXEC in `iop_services.md`) still
  moves the decoder's PCM from the source ring to the output ring and
  advances the consumption on the virtual clock. Each chunk goes to the mixer
  when it is transferred, as it reaches the IOP's ring, and the mixer plays
  the stream from the play switch on (a `StreamPlay` command at the virtual
  time the switch is seen; a new handle is held until then) at the stream's
  sample rate (`sfreq`). Counter and mixer start at the same time and run at
  the same rate, so the mixer plays what the counter says was consumed, with
  the ring's content (up to 8,192 samples) queued ahead of it; it starves only
  when the IOP ring itself runs dry. `PS2RNA_GetNumData` and `GetNumRoom` are
  unchanged. At each exchange, the mixer advances to the current time before
  receiving more PCM. The counter uses only samples available during the
  elapsed interval. In stereo it consumes one sample from each channel
  together, even when one side arrives late. A flush drops what the mixer
  holds. A stream that runs dry is silent until it has samples again. The
  older underrun counter records each previously supplied channel once per
  interruption. A-CAPTURE also measures the duration for the stereo pair.
  Until 2026-12-09 the samples went to the mixer only as ExecServer counted
  them consumed, so the mixer had no lead: every time it rendered past the
  last ExecServer (the sound kit's calls advance it between them) the stream
  starved, 154 times on the Journey script while the IOP side never ran dry
  (`samples_underrun` 0). That was the short drop heard as a stream started.
  With the rule: 0 starvations of PS2RNA's streams on either campaign's
  37,000-present script (`stream_underruns_by_slot` in the run report; slot 16
  is the movie's audio, M-AUDIO in `movies.md`), and the game's counters
  (`samples_consumed` 28,333,852 on the Journey) are unchanged.
  Source: observed (0x00560f78, 0x00558dd0, 0x0054c100, 0x0054c370).
- **A-RNA-VOLUME** The setter at 0x005612D0 limits the handle's volume at
  +0x38 to −999 through 0 tenths of a decibel. All 1,000 entries at EE
  0x007A8450 match `floor(256 * 10^(volume/200))`. At −20 dB the code is 25.
- **A-RNA-PANS** Each channel has its own pan (+0x40 and +0x44); the mixer
  config (rate, channel count, gains, pans) is posted when one of them
  changes, at the next ExecServer. Observed.

## Voices, PS-ADPCM and envelopes

- **A-VAG** Each 16-byte block gives 28 signed samples, low nibble first.
  The shift is the first byte's low nibble. Its upper nibble indexes
  (0, 0), (60, 0), (115, −52), (98, −55) or (122, −60). Add both predictor
  products, shift right by six, then add the shifted residual and clamp to
  signed 16 bits. See [measured decoding](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#decoding).
  **UNVERIFIED** for reserved shifts above 12 and filters above 4. None
  occurred in [1,404,130 header visits through the first end or repeat](audio_accuracy_audit.md#recordings-loops-and-slow-fades).
  - In byte two, bit 2 marks a loop start. An end with repeat (bits 0 and 1)
    resumes there with intact history. The first block is the initial loop
    point. The physical tests confirm the jump. Predictor history across
    the jump remains **UNVERIFIED** for the two distinct looping recordings.
    With end alone, the last audible step follows the source position
    16 samples before the end. The seven measured spans fit
    `ceil((source_samples - 16) * 4096 / pitch) + 1` at constant pitch.
    The code uses the running position so pitch can change.
- **A-ADSR** The envelope is the chip's: a level of 0 to 0x7FFF; rate = shift *
  4 + step; a step every 1 << max(0, shift - 11) samples of 7 - step (increase)
  or -8 + step (decrease), shifted left by max(0, 11 - shift); an exponential
  decrease multiplies the step by the level and divides by 0x8000 (rounded
  down, so it always makes progress); an exponential increase slows by two shift positions
  above 0x6000, affecting step size or interval according to the rate. The 16-bit words are the tone's: ADSR1 bit 15 attack
  mode (1 exponential), bits 10-14 attack shift, 8-9 attack step, 4-7 decay
  shift (decay is always exponential, step -8), 0-3 sustain level (+1) * 0x800;
  ADSR2 bit 15 sustain mode, bit 14 direction (1 decrease), 8-12 shift, 6-7
  step, bit 5 release mode, 0-4 release shift (step -8). A key off starts the
  release from the current level. A linear release can show one negative
  level before zero. The mixer treats this as silence. A stopped counter
  at the slowest encodings remains **UNVERIFIED** beyond the probe window.
  All 2,791 effect tones and 29 MIDI samples request sustain rate 127.
  [The disc duration bounds](audio_accuracy_audit.md#recordings-loops-and-slow-fades) explain why a very slow step could go undetected.
  [Physical envelope results](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#the-envelope)
- **A-INTERP** The next even output frame latches a start or release.
  A start also waits six frames. Advance the envelope and source before the
  first output, starting the source three samples in. Select four weights
  from the [Gaussian table](https://psx-spx.consoledev.net/soundprocessingunitspu/)
  using the high eight fraction bits. Shift each signed product down by
  eight bits, add the four results and shift down by seven. Multiply by
  the envelope and shift down by 15. This matches all 971 positions in the
  SCPH-30001 probe. See [the rounding comparison](audio_accuracy_audit.md#what-the-additional-investigation-settled).
- **A-PITCH** MODHSYN 0x4B10 and 0x5BC0 and LIBSD 0x3BD0 use integer note
  units of 1/128 semitone. The 12 coarse and 128 fine ratios are powers of
  two scaled by 32,768 and truncated. Drop the low 16 bits of their product,
  round the octave shift, then multiply by `floor(rate * 65536 / 48000)`,
  shift right 16 and cap at 0x3FFF. At 32 kHz with no tuning the pitch is 2,730.
- **A-VOICES** Two groups of 24. Routing bits 4 and 5 select core 0 or 1.
  With no restriction use the core with more free voices, choosing 0 on a
  tie. A replacement stays inside the permitted cores, protects higher
  priorities and prefers a released voice, lower priority and lower envelope.
  The active list precedes pending starts. Equal candidates favor core 1
  then age. MODHSYN 0x3D24, 0x548C, 0x57BC, 0x725C, 0x8AC8 and 0x8CF8–0x9018.
  MODHSYN 0x49B0 and 0x6018 arm a three-check counter. While positive,
  the kit rates a keyed voice as loud for the check. A stale end bit
  decrements the counter. A cleared bit resets it to zero. A pending start
  waits for the old envelope to fall below 1,000 (0x3EA8–0x3EBC). The
  [port's first-period rule](audio_accuracy_audit.md#which-voice-gets-replaced) is an approximation.
  The instant of the first hardware poll remains **UNVERIFIED**.
- **A-VOLUME** Under neutral controls, divide the product of sequence volume
  and velocity by 127, dropping the remainder before multiplying by the tone
  volume. Apply tremolo and then pan. The louder side takes 128/128, the
  other takes `max(0,63-abs(pan-64))*128/63` whole steps out of 128.
  Cap each gain at 0x3FFF. Voice and master multiplications shift down by
  14. The master setting 127 gives 16,383/16,384. MODSESQ 0xBB0, MODHSYN
  0x4C80 and 0x5134 and SKSOUND 0xA64.
- **A-LFO** A tone can carry two modulations, for its pitch and its volume
  (F-SETB has the fields; MODHSYN 0xa068, 0x9a4c, 0x4a24, 0x4c80). Each steps
  with the kit's timer (A-KIT-TIME) through a wave between -0x4000 and
  0x4000: 1 rising saw, 2 falling saw, 3 triangle, 4 square, 6 sine. A period
  or fade of n ms is (256 n + 533) / 1066 steps. The pitch moves by depth *
  wave / 0x4000 in 1/128 semitones; the volume is multiplied by 1 + depth *
  wave / (128 * 0x4000) and ends at the register's top. The positive and the
  negative half have their own depth. 110 tones in 28 of the 465 packed sound
  effect files use it (`SKILL/*.SE` and BSE). The sine interpolates a
  200-entry table before halving (MODHSYN 0x99A4). No shipped effect asks
  for random phase, random wave, key-off start or velocity-dependent depth.
  MODHSYN 0x19F8–0x1A0C starts eligible notes before updating the active
  voices. The first step includes any slide due with the note. It runs
  after the commands for that time and before the first audio frame.
  Later steps follow the timer, including its extra frame every 64 periods.
  [The first-update trace](audio_accuracy_audit.md#the-first-pitch-and-volume-update)
  covers the 142 effect starts that use modulation or slides.
- **A-REVERB** Each core has its own Hall history and depth. 0x105 selects
  Hall and clears the store. Bits 0 and 1 route dry audio and bits 2 and 3
  route sends. The right side runs on even frames. The cursor advances
  before the left side runs on odd frames. Both sides use the current input
  in the 39-tap filters. For each weighted sample, shift the signed product
  right by eight, leaving seven fractional bits. Double the output filter's
  products before this shift. Add the four comb products with that precision
  and carry it through both all-pass filters. Shift right by seven at
  the filter outputs, wall and reflection sums, delay writes and final return.
  Disabling writes still lets old echoes through. Return gains shift by 15. The preset
  agrees with LIBSD 0x4F38 and [PS2SDK](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/libsd/src/effect.c#L25-L99).
  See [measured filter phases and feedback](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#reverb).
  [All eight short responses](audio_accuracy_audit.md#echo-arithmetic-on-two-consoles)
  match the SCPH-30001 across 3,423 channel values. The SCPH-70011 differs.
  A complete Hall decay and feedback after a saturated delay write remain **UNVERIFIED**.

## The bank and sequence files

All offsets are little-endian. A chunk starts with an 8-byte id that the
files hold as two reversed 4-byte words: the bytes `IECSsreV` are "SCEI" and
"Vers". Chunk ids used: Vers, Head, Vagi, Prog, Smpl, Sset, Setb (banks),
Sequ, Midi, Sesq (sequence data). Source: the game's `SOUND/SPU/COMSE`,
`SOUND/SPU/BSE`, `SOUND/SPU/TEST` and `SOUND/BSE` files. The numbers each file
holds are asserted by `run --selftest audio`.

- **F-HD** `Vers` (16 bytes), then `Head` at 0x10 (size 0x40) with the BD's
  size at 0x20 and the absolute offsets of the Prog (0x24), Sset (0x28), Smpl
  (0x2C), Vagi (0x30) and Setb (0x34) chunks (0xFFFFFFFF when absent).
- **F-VAGI** Chunk id, size, the highest index, then that many plus one
  offsets (from the chunk's start) of 8-byte entries: the VAG's offset in the
  BD (u32), its sample rate (u16), a flags byte and 0xFF. The five rates are
  22,050, 22,056, 32,000, 33,075 and 44,100 Hz.
- **F-SETB** The sound-effect tones. Chunk id, size, 0, the offset of the set
  table (0x14), where the highest set number is followed by the sets' offsets.
  A set is its header's size (8), a record's size (50), the lowest and the
  highest tone (0 and up to 127) and 0xFF, then the records (128 of them, fewer
  in a last set: the game's banks have 2, 7 and 1 sets). A record: +0 u16 VAG
  index, +2 velocity curve (0, none), +3 volume (0–127), +4 pan (0x40 centre),
  +5 signed transposition in semitones, +6 signed fine tune in 1/128 semitone,
  +7 a group whose voices cut each other and +8 its limit (0, none), +9
  priority (10), +12 bit 0 a pan that may invert the phase, +13 the routing
  bits, +14 ADSR1, +16 ADSR2. The modulations (A-LFO), pitch then volume: +18
  and +19 the waves, +20 to +23 start phase and its random part, +24 and +26
  u16 periods in ms, +28 and +30 s16 pitch depths up and down in 1/128
  semitones, +32 and +33 s8 volume depths up and down in 1/128, +34 and +36
  delays, +38 and +40 fade-ins in ms, +42 to +47 depth by velocity, +49 the
  switches (bits 0 to 2 pitch, 4 to 6 volume: at the key on, at the key off,
  both). The tone plays its VAG at the VAG's rate shifted by the transposition
  and fine tune. Source: MODHSYN 0x86f4, 0x59f0, 0x4a24, 0xa068. The 464
  `BTL.CVM:SKILL/*.SE` files each pack a HD, a BD and a SQ (a name in 252
  bytes, a size, the bytes, up to a multiple of 64) for one battle skill; all
  parse. Of 2,791 effect tones, 1,458 have volume 127. Twelve values occur.
- **F-PROG-SMPL-SSET** SOUND/BSE has one program, 29 splits, 29 sample sets,
  29 samples and 16 VAGs. Every shipped sample set has one layer. A sample-set
  header stores the velocity limits at +1/+2 and the layer count at +3, followed
  by 16-bit sample indices. Each sample stores its VAG index at +0, velocity
  limits at +2/+4, root and detune at +11/+12, pan at +13, priority at +15,
  volume at +16, ADSR at +18/+20, modulation delays and fades at +32
  through +38, modulation flags at +40 and output routing at +41. MODHSYN
  0x420C–0x4380 combines program and sample modulation. 0x46F4–0x4850
  reads the routing. Fourteen samples are direct, fifteen also send to Hall
  on core 0 and two request delayed square tremolo. All priorities are 10
  and all sample volumes are 100.
  [Sony PS2 bank structure](https://github.com/vgmtrans/vgmtrans/blob/8978a6014976504c3e83f4497fafbe38a4052c43/src/main/formats/SonyPS2/SonyPS2InstrSet.h#L159-L195)

- **F-SQ** `Vers`, `Sequ` at 0x10 (size 0x20) whose slots at 0x24 and 0x28
  hold the absolute offsets of a `Midi` and a `Sesq` chunk.
- **F-SESQ** The sound-effect sequences. Chunk id, size, the highest set
  number, a 16-byte default header (volume, pan and resolution at +4, +5 and
  +6), then the sets' offsets from 0x20 (from the chunk's start). A set: the
  highest sequence number, 0x0C, volume, pan, the resolution (u16),
  0xFFFFFFFF, then the sequences' offsets (from the
  *chunk's* start). A sequence: header size (0x10), volume, pan, resolution
  (1,000 ticks a second in every file), the events' size, 0, then the events.
  The game's `COMSE` holds 7 sets and 105 sequences, `BSE` 9 sets and 264,
  `TEST` 1 and 3. The kit multiplies the chunk's, the set's and the sequence's
  volumes and resolutions and adds the pans (MODSESQ 0xbb0, 0xc44, 0x7f4);
  those of the chunks and sets are 127, 64 and 1,000 in all 465 packed files,
  so only the sequence's are read.
- **F-SE-EVENTS** Each event is a quantity (7 bits a byte, a set top bit
  continues) of ticks, then a status byte: `90 hi lo velocity` triggers tone
  hi * 128 + lo (the Setb set hi, the record lo; the hi bytes seen run 0 to
  6, the number of Setb sets of the bank each file belongs to), `A0 hi lo 00`
  releases the voice that tone's trigger started, `B0 hi lo p q r` (p a
  parameter 0x0E or 0x0F, q a quantity, r little-endian cents) slides the
  current pitch up or down. MODSESQ 0x1168 reads the command, MODHSYN 0x25a4
  matches sounding voices and 0xaf78 scales cents by 128/100 and reverses
  direction for 0x0F. The number of timer updates is
  `max(1, floor(duration_ms * 256 / 1066) - 1)`. MODHSYN 0xAED8–0xAF48
  multiplies the signed step by the update number starting at one, shifts
  down by eight, then sets the exact target on the last update.
  COMSE 0/10 uses C0 7F as a marker and C0 01 as a counted jump. MODSESQ
  0x13ec reads a loop id, a 16-bit offset relative to the sequence header and
  a repeat count. Form 1 resumes at the opcode, form 0 at the delta. The
  shipped sequence plays its two triggers 23 times. FF ends a sequence.
- **F-MIDI** All 17 SOUND/BSE sequences use the Sony event stream. Note-off
  has a single key byte. Bit 7 of the last channel data byte suppresses the
  next delta. Running status survives metadata, and FF 2F ends playback.
  The shipped sequences contain 59 note-ons. Tempo changes retain fractional
  sample time. Channel volume, pan and bend also reach active voices. The game
  never plays them: SKSESQ refuses a player on data without sound-effect
  sequences (-402) and SKMIDI is not loaded.
  [Sony PS2 event reader](https://github.com/vgmtrans/vgmtrans/blob/master/src/main/formats/SonyPS2/SonyPS2Seq.cpp)

## The kit's calls

- **A-KIT-START** `sesq_ctl(player, 0 or 7, 10, set, number)` starts the
  sequence `number` of the set `set` of the player's sequence data, plays
  its tones from the bank the player's entry was created on, and returns a
  handle. Each player has 32; one counter serves all players, and a start takes
  the player's next free handle after the last one given out, never one a
  sequence plays under (MODSESQ 0x21f8). -102 when all 32 are taken. A sequence
  started with operation 0 frees its handle at the end. Operation 7 keeps it
  allocated until explicitly freed (SKSESQ 0xE94, MODSESQ 0x1C38).
  The game passes the last two bytes of each six-byte entry at 0x005D53E0
  as the set and sequence numbers. The observed values are 0 to 6 and 0 to 3,
  within the ranges of the loaded files.
- **A-KIT-STOP** `sesq_ctl(player, 2, 10, handle)` releases a running
  sequence's voices and frees its handle. The second free returns −302 for
  an ordinary start or 0 for a retained one. An absent handle gives −304,
  a stop before the first start −102 and missing start data −201.
  - The EE query at 0x0051E028 clears the packet and fills only player,
    selector and kind. The fourth word stays zero, so this wrapper queries
    handle zero. SKSESQ 0x11A0–0x11B0 reads that word and 0x10DC–0x10E8
    maps a negative result to −299. Selectors 0 and 1 give the playing and
    data-ended bits. Selector 3 gives 0x103 for ordinary playback, 3 for
    retained playback and 5 for retained completion. MODSESQ 0x2690–0x27D8.
- **A-KIT-MISSING** A sequence the data does not hold answers -102. Its handle is
  passed over by the counter but not taken (MODSESQ 0x21f8).
- **A-KIT-END** A sequence that reaches its end event ends; the voices it
  started keep playing until their samples end or an `A0` releases them
  (MODSESQ 0x1aec sends no key off after an end event).
- **A-KIT-TIME** SKSOUND starts its timer at 0x10BC–0x10F4. This disc
  passes no override, leaving the 4,167 µs default at 0x14. The system clock
  conversion and timer setup at 0x1170–0x1208 request a 32-bit, unscaled
  [36.864 MHz timer](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/system/timrman/include/timrman.h#L45-L63).
  The native schedule uses 153,612 clock ticks or 200 + 1/64 audio frames.
  THREADMAN 0x5D44–0x5DB8 in IOPRP310.IMG confirms the conversion by
  4,608/125 with the remainder discarded. SKSOUND 0xF04–0xF84 runs the
  sequencer in slot 3 before the synthesizer in slot 9.
  The absolute phase is **UNVERIFIED**. It is anchored to the module load
  because the native service has no IOP startup latency.
  MODSESQ 0x150 and 0x7F4 count units of 1/128 µs. At 0x1B74–0x1D2C each
  service credits the interval and dispatches through the last due tick.
  An immediate trigger and a 1 ms trigger can therefore share one service.
- **A-KIT-MEMORY** A bank's uploaded BD size is the hard reading bound.
  The voice follows its own block flags. A later recording's start and the
  HD declaration do not truncate playback. The two starts in `SKILL/19D.SE`
  demonstrate why. HD and SQ are copied when registered.
  Removing a player or bank ends its sequences, leaving sounding voices
  alone (SKSESQ 0xB44, SKHSYNTH 0xC5C and MODHSYN 0x6A8). Live transfers
  stage their bytes in a bounded ring. The render side copies each one at
  its timestamp. A decoded block finishes with its original samples, and
  the next block sees the replacement. A PS2 fetches a block in stages.
  [The interrupt readings](audio_accuracy_audit.md#when-new-bank-data-becomes-visible) put its first and last data words
  about 24 frames apart at normal speed. The waveform during a competing
  write remains **UNVERIFIED**. See [Sony's overwrite warning](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=12).
