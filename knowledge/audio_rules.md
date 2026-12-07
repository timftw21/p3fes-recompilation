# Audio rules

The native mixer, the sound kit's synthesizer and CRI's PS2RNA output
(DESIGN.txt section 5; `src/audio/`, `src/system/sound.cpp`,
`src/system/cri.cpp`). Hand-written; the generators never touch it. Each rule
names its source. Nothing here comes from an emulator's code: the formats were
read from the game's own files (`p3fes-tool extract --file`), the algorithms
from public documentation of the PlayStation and PlayStation 2 sound chips
(psx-spx's SPU pages, ps2tek, PS2SDK's libsd headers, CRI's public ADX
description) and from the game's code. Rules marked **UNVERIFIED** were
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
  `Mixer::render` (also `pull`); a command stamped before the render position
  is applied at once and counted (`commands_late`), one stamped later waits
  for its sample, so the integration sets the position
  (`Mixer::set_position`) to the EE's virtual time when it starts the thread.
  `render` and the code below it never allocate, block or log. Own choice.
- **A-CAPTURE** `run --audio-capture <file.wav>` keeps what the mixer produced
  (16-bit PCM, clipped at full scale) and writes it when the run ends. The
  samples are rendered on the EE thread in headless runs (that is what makes
  them reproducible), appended to a vector reserved for two minutes. Own
  choice.
- **A-RESAMPLE** A stream whose rate is not 48 kHz goes through a windowed
  sinc: 16 taps (8 each side), a Kaiser window with beta 8, a cutoff of 0.97
  of the input's Nyquist frequency, 512 phases with linear interpolation
  between them, each phase normalised to 1. The centre is 8 samples behind the
  newest, so every tap is already in the ring (a delay of 8 input samples,
  0.33 ms at 24 kHz). A 48 kHz stream is copied. Checked: an image above the
  input's Nyquist frequency is at least 68 dB down and a 3 kHz tone keeps its
  level. Own choice; the console's chip interpolates its 24 kHz ADX voices
  with its own (Gaussian) filter, so the high frequencies differ. UNVERIFIED
  against the console's output.
- **A-PAN** A channel's pan runs from -15 (left) to +15 (right) and the gains
  are cos and sin of (pan + 15) / 30 * 90 degrees (constant power; the centre
  is 0.7071 on each side). Source for the range: the setter at 0x00561310
  clamps to -15..15. The law is own choice. UNVERIFIED.
- **A-STREAM-PCM** `Mixer::queue_pcm(slot, channels, rate, samples, frames)`
  and `Mixer::pull(out, frames)` are the whole interface the other programs
  need; a mono stream is centred, a stereo one has channel 0 left and channel
  1 right.

## ADX through PS2RNA

- **A-RNA-PCM** `PS2RNA_ExecServer` (S-RNA-EXEC in `iop_services.md`) still
  moves the decoder's PCM from the source ring to the output ring and
  advances the consumption on the virtual clock; the samples it consumes are
  now also pushed to the mixer, so the mixer plays exactly what the counter
  says was consumed, at the stream's sample rate (`sfreq`), and
  `PS2RNA_GetNumData` and `GetNumRoom` are unchanged. A flush drops what the
  mixer holds. A stream that runs dry is silent until it has samples again;
  the mixer counts each starvation once. Source: observed (0x00560f78,
  0x00558dd0, 0x0054c100, 0x0054c370).
- **A-RNA-VOLUME** The handle's volume (+0x38) is clamped to -999..0 by the
  setter at 0x005612d0; the gain is 10 to the power volume / 200 (tenths of a
  decibel, 0 loudest). The clamp is observed; the unit is from CRI's ADX
  documentation as remembered. UNVERIFIED.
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
- **A-INTERP** A voice steps through its samples by `pitch` / 4096 (0x1000 is
  one output sample per sample, i.e. a sample rate of 48 kHz) and interpolates
  with a Catmull-Rom cubic over four samples, one sample behind the newest. The
  chip's own Gaussian table is not reproduced (it could not be consulted):
  UNVERIFIED, audible only as a slightly different high-frequency roll-off.
- **A-VOICES** 48 voices. A new voice takes a free one; with none free, the
  one in its release with the lowest level, else the oldest of the lowest
  priority (all priorities are 0 today). The kit's real allocation is not
  documented. Own choice. UNVERIFIED.
- **A-VOLUME** A voice's gain is the product of the sequence's volume, the
  trigger's velocity and the tone's volume (each over 127), times 0.5: the kit
  turns a 7-bit volume into 15 bits by x * 129, so 127 is 0x3FFF, half of the
  chip's 0x7FFF (S-SOUND-PARAMS in `iop_services.md`). The pan (0x40 the
  centre) gives the left gain min(1, 2 (1 - p)) and the right min(1, 2 p), so a
  centred voice is full on both sides. The master volume of core 1 (the kit's
  SKSOUND operation 0x80, 7 bits each side) is a plain multiplier that is 1 at
  127; the game sets 127. Own choices (the reference is how loud the stream
  path is, which is not known). UNVERIFIED.
- **A-REVERB** The kit's effect mode (SKSOUND 0x83: 0x105 is the hall preset
  with the clear-work-area bit), enable (0x82) and volume (0x84, 60 of 127 as
  15,480) switch a small Freeverb-style reverb (four comb and two all-pass
  filters on each side) on with the volume 15,480 / 32,767 on its return. A
  voice sends to it with the tone's routing bits 2 (left) and 3 (right), at
  the voice's gain. The chip's preset tables are not reproduced and which bits
  route to the effect is inferred from the values the game's tones hold (0x03,
  0x0F, 0x1C, 0x1F, 0x2F). UNVERIFIED.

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
  A set is a 4-byte word (8), then 50-byte tone records up to the next set (128
  of them, fewer in a last set: the game's banks have 2, 7 and 1 sets). A
  record: +4 u16 VAG index, +7 volume (0x7F), +8 pan (0x40 centre), +9 signed
  transposition in semitones, +10 signed fine tune in 1/128 semitone (the
  values seen are 13, 26, 38 and 64, i.e. 10, 20, 30 and 50 cents), +17 the
  routing bits, +18 ADSR1, +20 ADSR2. The tone plays its VAG at the VAG's rate
  shifted by the transposition and fine tune. The fields at +0 to +3, +11 to
  +16 and +22 onwards (constants such as 0x0A, 0xFF 0xFF, 0x64 and 0x80) are
  not used: UNVERIFIED what they hold. The meaning of +9 and +10 as pitch is
  inferred from their values. UNVERIFIED.
- **F-PROG-SMPL-SSET** The MIDI bank (`SOUND/BSE`). Prog: the offset table,
  each program a word (the offset of its splits from its start, 0x24), the
  number of splits, the splits' size (20), volume, pan, transposition and
  detune, then the splits: u16 sample set, +2 lowest key, +4 highest key,
  +16 volume, +17 pan, +18 transposition, +19 detune. Sset: each set 6 bytes
  whose u16 at +4 is its first sample. Smpl: 42-byte samples: +0 u16 VAG,
  +3 pan, +4 volume, +11 root key, +12 fine tune, +18 ADSR1, +20 ADSR2. The
  game's `BSE` holds one program of 29 splits (keys 0x24 to 0x5C, every second
  key), 29 sets and samples and 16 VAGs. UNVERIFIED for every field the
  program and sample do not show a use of.
- **F-SQ** `Vers`, `Sequ` at 0x10 (size 0x20) whose slots at 0x24 and 0x28
  hold the absolute offsets of a `Midi` and a `Sesq` chunk.
- **F-SESQ** The sound-effect sequences. Chunk id, size, the highest set
  number, a 16-byte default header, then the sets' offsets from 0x20 (from the
  chunk's start). A set: the highest sequence number, 0x0C, volume, pan, the
  resolution (u16), 0xFFFFFFFF, then the sequences' offsets (from the
  *chunk's* start). A sequence: header size (0x10), volume, pan, resolution
  (1,000 ticks a second in every file), the events' size, 0, then the events.
  The game's `COMSE` holds 7 sets and 105 sequences, `BSE` 9 sets and 264,
  `TEST` 1 and 3.
- **F-SE-EVENTS** Each event is a quantity (7 bits a byte, a set top bit
  continues) of ticks, then a status byte: `90 hi lo velocity` triggers tone
  hi * 128 + lo (the Setb set hi, the record lo; the hi bytes seen run 0 to
  6, the number of Setb sets of the bank each file belongs to), `A0 hi lo 00`
  releases the voice that tone's trigger started, `B0 hi lo p q r` (p a
  parameter 0x0E or 0x0F, q a quantity, r 16 bits) and `C0` (1 byte after
  0x7F, else 5) are not played, `FF` ends the sequence. All 372 sequences of
  the three banks parse to their end under this grammar and every tone they
  trigger is in the bank. What `B0` and `C0` do is UNVERIFIED (they look like
  fades and a set-up); a sequence ends where its `FF` is and its voices keep
  playing (A-KIT-END).
- **F-MIDI** The `Midi` chunk: id, size, the highest number (16), the offsets
  (from the chunk's start), each sequence a word (6: the header's size), the
  division (u16: 480) and a standard MIDI event stream with running status and
  meta events (tempo 0x51, end 0x2F), without the file header. Note on and
  off, program change (0xC), controllers 7 and 10 and pitch bend are played
  (a bend only changes notes started after it; +-2 semitones); the rest is
  skipped. UNVERIFIED: the game's boot never starts one, so nothing the game
  does with them is known.

## The kit's calls

- **A-KIT-START** `sesq_ctl(player, 0 or 7, 10, set, number)` starts the
  sequence `number` of the set `set` of the player's sequence data, plays
  its tones from the bank the player's entry was created on, and returns a
  handle from a counter that wraps at 32. The meaning of the two numbers is
  inferred: the game's table at 0x005D53E0 holds 6-byte entries whose last two
  bytes it passes as the arguments (values 0 to 6 and 0 to 3, inside the sets
  and sequence numbers the files hold). A handle that comes round while its
  sequence still plays takes it over (its voices are released). UNVERIFIED.
- **A-KIT-STOP** `sesq_ctl(player, 2, 10, handle)` releases the sequence's
  voices and answers 0; for a handle that is not playing it answers -102.
  The query `sesq_query(player, 1, 10, handle)` answers 1 while the sequence
  plays and 0 when it has ended or was stopped; selector 0 answers how many
  sequences play on the track, 3 answers 0. The game ignores every result
  (0x0010DB60), so the numbers of the selectors are UNVERIFIED.
- **A-KIT-MISSING** A sequence the data does not hold (an unparsable file, a
  number past the end) is started and stays until it is stopped, making no
  sound. This keeps the game's ids and stops as they were before the kit had
  data. UNVERIFIED.
- **A-KIT-END** A sequence that reaches its end event ends; the voices it
  started keep playing until their samples end or an `A0` releases them.
  UNVERIFIED.
- **A-KIT-TIME** Sequences run on the virtual clock: an event is posted to the
  mixer with the sample it is due at when the sequencer is next brought up to
  date (at every kit call and every PS2RNA ExecServer), so the sound is
  sample-accurate and the status the game reads is the sequencer's state at
  the virtual time of its call.
- **A-KIT-MEMORY** The BD is read where the game's VoiceTrans put it (2 MiB of
  sound memory, S-SOUND-TRANSFER); the voices read it without a lock. The game
  loads a bank before it plays it, so no voice reads a region while it is
  written; a bank deleted while its voices play is the game's own business.
  The HD and the sequence data are copied when they are created, so freeing
  their IOP memory afterwards (the game does) changes nothing.
