# Audio rules

The native mixer, the sound kit's synthesizer and CRI's PS2RNA output
(DESIGN.txt section 5; `src/audio/`, `src/system/sound.cpp`,
`src/system/cri.cpp`). Hand-written; the generators never touch it. Each rule
names its source. Nothing here comes from an emulator's code: the formats were
read from the game's own files (`p3fes-tool extract --file`), the algorithms
from public documentation of the PlayStation and PlayStation 2 sound chips
(psx-spx's SPU pages, ps2tek, PS2SDK's libsd headers, CRI's public ADX
description), from the game's code and from the IOP modules on the disc
(`data/local/disc/LIB31/`: MODHSYN, MODSESQ, SKHSYNTH, SKSESQ, SKSOUND and
CRI_ADXI, read as data; an address after a module's name is an offset in its
code). Rules marked **UNVERIFIED** were
chosen where nothing available settles them, or were recalled from
documentation that could not be consulted again; check them first when a
difference from the console appears. `run --selftest audio` is the check for
every rule it can check (the case names say which).

## The mixer

- **A-RATE** One mixer, 48 kHz, stereo, 32-bit float. The EE clock
  (294,912,000 Hz) is exactly 6,144 cycles for each output sample, so the
  virtual clock maps to sample positions without rounding. Source: DESIGN.txt
  section 5; arithmetic.
- **A-DRIVE** The control side (the EE thread) posts commands stamped with the
  sample position they apply at and pushes PCM into per-channel rings of
  65,536 samples; the render side applies a command at its sample. Headless
  runs render from the virtual clock (`Mixer::advance_to`, called with the
  sequencer first so that every event up to the time is already posted), so
  two runs give identical samples. In play the audio thread calls
  `Mixer::render` (also `pull`) under A-LIVE. `render` and the code below it
  never allocate, block or log. Own choice.
- **A-LIVE** Play's clock (`Mixer::go_live`; headless runs never use it). The
  EE publishes its time once a blank, after posting every event up to it, and
  the voices' time line never passes that point: it waits instead. So events
  keep the spacing they have in the sequence, and the sound kit is late by a
  constant lead, the smallest one that allows it: one blank plus the device's
  period (27 ms with a 10 ms period, 38 ms with 1,024 frames), more after a
  late blank and given back within 20 s when more than 10 ms was not needed.
  - Stream commands (PS2RNA's and the movie slot's) do not wait for the time
    line: they apply at the next pull. The lead therefore delays neither
    music, voices nor a movie's sound against the picture.
  - A device that lost more than 100 ms (closed, changed, stalled) is noticed
    at its next pull: the time line goes on where the EE is and every playing
    stream skips what was not heard. While nothing pulls for half a second the
    EE thread mixes unheard (`pull_unheard`), so commands never pile up.
  - A device clock slower or faster than the host's: each PS2RNA stream's
    position is compared with the consumption counter over 4 s, and a
    difference over 2 ms is made up one sample at a time, each spread over 64
    frames in a straight line, at most 47 a second (0.1%). Nothing is done
    while the clocks agree. A movie is too short to need it.
  Own choice. Checked by simulated devices (closed, 500 ppm slow and fast).
- **A-CAPTURE** `run --audio-capture <file.wav>` keeps what the mixer produced
  (16-bit PCM, clipped at full scale) and writes it when the run ends. The
  samples are rendered on the EE thread in headless runs (that is what makes
  them reproducible), appended to a vector reserved for two minutes. Own
  choice.
- **A-RESAMPLE** CRI_ADXI converts and mixes in software and sends 48 kHz PCM
  to the chip by block transfer, so the chip's own filter never touches ADX.
  Its converter (chosen at 0x9650) copies 48 kHz and doubles 24 kHz (0xa3bc):
  each sample is preceded by the mean of it and the one before, rounded down.
  The disc has no other rate (`audio_streams.tsv`, `movies.tsv`). The mixer
  does the same in whole numbers, a straight line between two samples; another
  rate below 48 kHz would take the same line, as the driver's general case
  does (0xad58). Checked to the sample, and on a tone: 3 kHz keeps 96%, its
  image at 21 kHz is at 4%.
- **A-PAN** A channel's pan runs from -15 (left) to +15 (right) and the gains
  are cos and sin of (pan + 15) / 30 * 90 degrees (constant power; the centre
  is 0.7071 on each side). Source: the setter at 0x00561310 clamps to -15..15;
  CRI_ADXI's table at 0xd310 is 255 times that cosine in whole numbers (180 at
  the centre, 0x27e4).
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
  together, even when one side arrives late. A flush drops what the mixer holds. A stream that runs dry is
  silent until it has samples again; the mixer counts each starvation once.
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
- **A-RNA-VOLUME** The handle's volume (+0x38) is clamped to -999..0 by the
  setter at 0x005612d0; the gain is 10 to the power volume / 200 (tenths of a
  decibel, 0 loudest). Source: observed; the EE sends the driver
  `0x007a8450[-volume]`, a table of 256 times that power in whole numbers.
- **A-RNA-PANS** Each channel has its own pan (+0x40 and +0x44); the mixer
  config (rate, channel count, gains, pans) is posted when one of them
  changes, at the next ExecServer. Observed.

## Voices, PS-ADPCM and envelopes

- **A-VAG** A VAG is 16-byte blocks of 28 samples: the first byte holds the
  shift (low nibble) and the predictor (high nibble 0 to 4), the second the
  flags, then 14 bytes of nibbles, the low nibble first, sign-extended and
  shifted right by the shift (a shift above 12 acts as 9). The filters take
  the two previous samples with the coefficients {0, 0}, {60, 0}, {115, -52},
  {98, -55} and {122, -60} over 64, rounded, and the result saturates at 16
  bits. Flags: bit 0 end of the sample, bit 1 repeat (with bit 0: continue at
  the loop address, else the voice is over after the block), bit 2 loop start
  (the loop address is that block; before one it is the first block). Source:
  psx-spx "SPU ADPCM" (the PS2's chip uses the same format); checked on hand
  computed blocks and on every VAG of the game's TEST bank.
- **A-ADSR** The envelope is the chip's: a level of 0 to 0x7FFF; rate = shift *
  4 + step; a step every 1 << max(0, shift - 11) samples of 7 - step (increase)
  or -8 + step (decrease), shifted left by max(0, 11 - shift); an exponential
  decrease multiplies the step by the level and divides by 0x8000 (rounded
  down, so it always makes progress); an exponential increase waits four times
  as long above 0x6000. The 16-bit words are the tone's: ADSR1 bit 15 attack
  mode (1 exponential), bits 10-14 attack shift, 8-9 attack step, 4-7 decay
  shift (decay is always exponential, step -8), 0-3 sustain level (+1) * 0x800;
  ADSR2 bit 15 sustain mode, bit 14 direction (1 decrease), 8-12 shift, 6-7
  step, bit 5 release mode, 0-4 release shift (step -8). A key off starts the
  release from the current level; a voice whose release or sustain reaches 0
  is over. Source: psx-spx "SPU ADSR"; the PS2's chip is documented (ps2tek)
  as the same generator. Checked: attack, decay, release lengths. UNVERIFIED
  for the PS2's chip where it might differ.
- **A-INTERP** Four taps of the Gaussian table are selected by the upper eight
  fractional pitch bits. Each signed product is shifted down by 15 before
  summation. The measured table and arithmetic come from the PS1 SPU reference.
  The corresponding PS2 silicon has not been measured here. [SPU interpolation](https://psx-spx.consoledev.net/soundprocessingunitspu/)

- **A-VOICES** 48 voices. A new voice takes a free one. With none free it takes,
  of the voices whose priority is not above its own, a released one before a
  held one, then the lowest priority, then the lowest envelope (a voice just
  started counts as loud); with no such voice it is not played. Source:
  MODHSYN 0x8cf8. Every sample and tone on the disc has priority 10. Left out:
  the kit keeps tones with bit 4 or 5 of the routing byte to one core's 24
  voices.
- **A-VOLUME** A voice's gain is the product of the sequence's volume, the
  trigger's velocity and the tone's volume, each over 127, times 0x3F01 /
  0x4000: the kit multiplies the 7-bit volumes and ends at 0x3FFF (MODHSYN
  0x59f0, 0x4e5c, 0x4c80), which is full scale in a volume register (0x4001 to
  0x7FFF are the inverted phase; the kit writes them for it). The port's volume
  (0x100) and the channel's (0x80) are neutral. The pan (0x40 the centre) gives
  the left gain min(1, 2 (1 - p)) and the right min(1, 2 p), so a centred voice
  is full on both sides (MODHSYN 0x5134, within 1/63). The master volume of
  core 1 (the kit's SKSOUND operation 0x80, 7 bits each side) is a multiplier
  that is 1 at 127, where the register holds 0x3FFF; the game sets 127. A
  stream of volume 0 passes the driver and its block transfer unchanged
  (CRI_ADXI 0x0, 0x27e4), so voices and streams share one full scale.
- **A-LFO** A tone can carry two modulations, for its pitch and its volume
  (F-SETB has the fields; MODHSYN 0xa068, 0x9a4c, 0x4a24, 0x4c80). Each steps
  with the kit's timer, 240 times a second (SKSOUND's default of 4,167 us, here
  every 200 samples from the key on), through a wave between -0x4000 and
  0x4000: 1 rising saw, 2 falling saw, 3 triangle, 4 square, 6 sine. A period
  or fade of n ms is (256 n + 533) / 1066 steps. The pitch moves by depth *
  wave / 0x4000 in 1/128 semitones; the volume is multiplied by 1 + depth *
  wave / (128 * 0x4000) and ends at the register's top. The positive and the
  negative half have their own depth. 110 tones in 28 of the 465 packed sound
  effect files use it (`SKILL/*.SE` and BSE), all from the key on. Left out,
  because none of them uses it: wave 5 (random), a start delay, a start phase,
  depth by velocity, and modulation from the key off.
- **A-REVERB** The game selects hall with clear (0x105). The native effect uses
  libsd's hall coefficients, stereo reflection delays, four comb taps and two
  all-pass stages, with a half-rate delay line and a 39-tap input and output filter.
  Left and right return levels are independent. Tone routing bits 0 and 1 feed
  the dry outputs, 2 and 3 feed the effect. Route assignments and exact SPU2
  rounding remain unverified against a physical recording.
  [PS2SDK effect parameters](https://github.com/ps2dev/ps2sdk/blob/master/iop/sound/libsd/src/effect.c),
  [SPU reverb equations](https://psx-spx.consoledev.net/soundprocessingunitspu/#spu-reverb-formula)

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
  BD (u32), its sample rate (u16, 44,100 in the game's banks), a flags byte and
  0xFF.
- **F-SETB** The sound-effect tones. Chunk id, size, 0, the offset of the set
  table (0x14), where the highest set number is followed by the sets' offsets.
  A set is its header's size (8), a record's size (50), the lowest and the
  highest tone (0 and up to 127) and 0xFF, then the records (128 of them, fewer
  in a last set: the game's banks have 2, 7 and 1 sets). A record: +0 u16 VAG
  index, +2 velocity curve (0, none), +3 volume (0x7F), +4 pan (0x40 centre),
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
  parse, and the fields given a value here have no other in a tone they play.
- **F-PROG-SMPL-SSET** SOUND/BSE has one program, 29 splits, 29 sample sets,
  29 samples and 16 VAGs. Every shipped sample set has one layer. A sample-set
  header stores the velocity limits at +1/+2 and the layer count at +3, followed
  by 16-bit sample indices. Each sample stores its VAG index at +0, velocity
  limits at +2/+4, root and detune at +11/+12, pan at +13, priority at +15,
  volume at +16 and ADSR at +18/+20. Every sample on the disc has volume 100
  and priority 10. The split, program, sample and channel contribute to the
  final pitch, volume and pan. [Sony PS2 bank structure](https://github.com/vgmtrans/vgmtrans/blob/master/src/main/formats/SonyPS2/SonyPS2InstrSet.h)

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
  direction for 0x0F. The native slide uses the given milliseconds and a
  continuous change in cents. The IOP's update granularity remains unverified.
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
  that ends frees its handle. Left out: operation 7, which the game never uses,
  keeps the handle after the end. The meaning of the two numbers is inferred:
  the game's table at 0x005D53E0 holds 6-byte entries whose last two bytes it
  passes as the arguments (values 0 to 6 and 0 to 3, inside the sets and
  sequence numbers the files hold).
- **A-KIT-STOP** `sesq_ctl(player, 2, 10, handle)` releases the sequence's
  voices and frees its handle. The kit then tries to free it once more, so a
  stop that worked answers -302; -304 when no sequence plays under the handle,
  -102 before the player's first start (SKSESQ 0xcfc, MODSESQ 0x1e20, 0x24a4).
  The start command requires a loaded bank and sequence data (-201).
  `sesq_query(player, selector, 10, handle)` answers -1 for a free handle; else
  0 asks whether it plays (1), 1 whether its data has ended (0) and 3 for the
  status word (0x103) (SKSESQ 0xfe0). The game ignores every result
  (0x0010DA70, 0x0010DB60).
- **A-KIT-MISSING** A sequence the data does not hold answers -102. Its handle is
  passed over by the counter but not taken (MODSESQ 0x21f8).
- **A-KIT-END** A sequence that reaches its end event ends; the voices it
  started keep playing until their samples end or an `A0` releases them
  (MODSESQ 0x1aec sends no key off after an end event).
- **A-KIT-TIME** Sequences run on the virtual clock: an event is posted to the
  mixer with the sample it is due at when the sequencer is next brought up to
  date (at every kit call and every PS2RNA ExecServer), so the sound is
  sample-accurate (in play after A-LIVE's lead) and the status the game reads is
  the sequencer's state at the virtual time of its call. The kit itself works
  240 times a second (SKSOUND's default), so its events fall up to 4.2 ms late.
- **A-KIT-MEMORY** The BD is read where the game's VoiceTrans put it (2 MiB of
  sound memory, S-SOUND-TRANSFER); the voices read it without a lock. Deleting a
  player, its data or its bank ends its sequences and sends no key off: a voice
  already sounding plays on (SKSESQ 0xb44, SKHSYNTH 0xc5c, MODHSYN 0x6a8). On
  the console it would go on into whatever is loaded over its sample; here a
  transfer first ends the voices whose samples it overwrites (own choice). The
  HD and the sequence data are copied when they are created, so freeing
  their IOP memory afterwards (the game does) changes nothing.
