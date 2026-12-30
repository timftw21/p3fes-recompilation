# Persona 3 FES audio accuracy audit

**USA · SLUS-21621 v1.00 · Windows x64 · 30 December 2026 UTC**

The [original audit](#original-audit-before-the-fixes) and its [glossary](#reading-the-results) cover all **seven files and 2,591 lines** under [src/audio](../src/audio) at the audited revision. The [follow-up](#follow-up-on-the-open-questions) traced two more differences to the first pitch and volume update and the way the echo is rounded. **Both are fixed.**

## Results after the fixes

**Pitch and volume now start changing with the note.** The previous player waited about 4.17 milliseconds. The disc's driver applies the first change in the same update that starts the sound. I checked all **142 affected starts** using their settings from the ISO. For 139, the new timing changes the first pitch or volume value. See [the timing check](#the-first-pitch-and-volume-update).

**The echo now matches all 3,423 measured values** in eight short tests on the US SCPH-30001. The previous calculation differed on 823. The actual game uses longer delays. All 32 Hall settings match the disc, and the player agrees with an independent calculation for one second. A recording of the full Hall effect on that console is still missing. See [the console comparison](#echo-arithmetic-on-two-consoles).

**The loud passage in The Answer now stays within the output range.** The original peak was 2.036 times full scale. With the same inputs it is now 0.999939. Live play and recording receive the same signal before the user's volume control. The mixer also reports how loud each stage got before it reached its limit, so a clean recording cannot hide an overload upstream.

**Both sounds in `SKILL/19D.SE` now reach the end marked in the uploaded recording.** The player checks the actual bank size for safety and follows the recording's own end and loop flags. Neither the conflicting header nor the next recording's address stops a sound. The automated disc check verified the last active frame for each start, **86,815 and 49,114 frames** respectively, after startup. That is about 1.81 and 1.02 seconds. This checks playback directly. The three game routes did not identify a fight that calls these effects. See [the original disc trace](#2-a-conflicting-battle-package) and [the bank check](../src/diagnostics/run_selftest_audio.cpp#L1120-L1189).

### What changed and how it was checked

| Original finding | Current behavior and evidence |
|---|---|
| [1](#1-loud-peaks-and-the-final-mix) and [6](#6-volume-and-placement) · Loudness | The [stream mixer](../src/audio/mixer.cpp) now combines the game's integer volume and balance controls. CRI_ADXI `0x3354`, `0x3D1C` and `0x4A5C` bound the combined streams to ±32,767. The game's boot arguments select core 1 for this input. LIBSD `0x1814–0x1870` brings core 0 into core 1. Both input gains are `0x7FFF`. [Sony's diagram](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=32) and [measured multiplications](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#mixing) support separate stages. The exact overload order remains an inference, detailed below. |
| [3](#3-voice-timing) and [4](#4-sample-arithmetic) · Attacks and tails | The [voice player](../src/audio/spu.cpp) latches starts and releases on the next even frame, allows six preparation frames, advances the source and envelope before output and uses the measured read-ahead for ending a sound. It rounds the predictor down and retains seven fractional bits per weighted sample during interpolation. The [seven-pitch check](../src/diagnostics/run_selftest_audio.cpp#L935-L980) verifies the active lengths and a fingerprint of every output value against the [physical probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L796-L825). A negative release reading lasts one step and produces silence. |
| [5](#5-pitch) and [6](#6-volume-and-placement) · Pitch, volume and balance | The [kit](../src/audio/sound_kit.cpp) and [CRI bridge](../src/system/cri.cpp) use the original order of integer operations. The generated values matched all 140 disc pitch ratios, 1,000 stream volumes and 31 pan positions. The pitch is 2,730 at an untuned 32 kHz. Full-volume centered streams use 181/256 per side. The checks include quiet tones, off-center effects, timed volume changes and separate left and right gains. See [the calculations](audio_rules.md#the-mixer) and [PS2SDK note conversion](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/libsd/src/freesd.c#L621-L669). |
| [7](#7-voice-choice-and-hall) · Which sounds and echoes survive | The kit assigns voices to two groups of 24 according to the routing bits. The [sound bindings](../src/system/sound.cpp) control each group's master and Hall history. The Hall channels alternate. The echo calculation keeps seven fractional bits per multiplication so small contributions can add up. Turning off writes lets existing echoes play. A clear erases them. The checks fill one group and then both, exercise replacement priorities and verify separate clears. In the Hall test the two channels cross the test threshold at frames 2,023 and 2,074. See [the physical reverb measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#reverb). |
| [8](#8-timing-and-expression) · Event spacing | The [sequence scheduler](../src/audio/sound_kit.cpp) and [pitch and loudness changes](../src/audio/spu.cpp) follow the same periodic kit timer. Slides move in whole units of 1/128 semitone. The sine calculation interpolates between 200 values checked against MODHSYN. The [timing checks](../src/diagnostics/run_selftest_audio.cpp#L825-L868) cover both slide directions, both halves of a wave, a fade and a volume change 38,002 frames after the note starts. |
| [9](#9-bank-and-sequence-handling) · What stays allocated | Operation 7 retains a finished sequence until explicitly freed. The status changes from 3 to 5. Ordinary playback still frees its handle. At EE `0x0051E028` the game clears the query packet and supplies only three words. SKSESQ `0x11A0–0x11B0` reads the zero fourth word as handle 0 and `0x10DC–0x10E8` maps a failed query to −299. The checks exercise retained handles and invoke the translated game wrappers. See [the call rules](audio_rules.md#the-kits-calls). |
| [9](#the-separate-midi-bank) · Separate MIDI bank | MODHSYN `0x420C–0x4380` and `0x46F4–0x4850` connect program modulation and sample fields at +40 and +41 to the voice. Of 29 samples, 14 are direct and 15 also feed Hall on core 0. Two use delayed tremolo. The kit check ran all 17 sequences and 59 notes with the effect return enabled. Normal game runs never requested this player. See [the sample layout](https://github.com/vgmtrans/vgmtrans/blob/8978a6014976504c3e83f4497fafbe38a4052c43/src/main/formats/SonyPS2/SonyPS2InstrSet.h#L159-L195). |
| [11](#11-live-playback) and [12](#12-diagnostics) · Live timing and reporting | The [mixer](../src/audio/mixer.cpp) reads the published clock before collecting commands. At that boundary voices and echoes hold their position. After a device gap it advances through the missed commands in order and restarts the clock comparison. The render thread applies bank replacements at their timestamps. A decoded block finishes before the next block reads the replacement. Checks simulate an old start followed by a replacement across a stall, device drift in both directions, a 300 ms gap and a full queue of future commands. Reports now distinguish time without data, stale reads and overwritten samples. |

The virtual queue grows when it fills. Live playback reserves space for 8,192 outstanding commands and 2 MiB of pending bank data. Exhaustion raises an explicit error before accepting a command. This avoids losing a stop or changing the bank early. None of the routes reached either limit. See [A-DRIVE and A-LIVE](audio_rules.md#the-mixer).

### Verification on the rebuilt release

I rebuilt the Windows release with `cmd /c D:\fes-recompilation\Build.cmd` and repeated [the original scripts and frame limits](#repeat-the-measurements). The checks passed with **80 audio, 74 service and 47 play checks** using `run --selftest audio`, `run --selftest services` and `run --selftest play`.

| New measurement | The Journey | The Answer | Tartarus walk |
|---|---:|---:|---:|
| Presents | 37,100 | 37,100 | 4,600 |
| Stereo frames | 59,738,009 | 59,742,814 | 7,679,603 |
| Peak delivered by the mixer | 0.984772 | 0.999939 | 0.707062 |
| RMS across the run | 0.106727 | 0.125202 | 0.063103 |
| Sequences started / ended naturally / stopped | 191 / 187 / 4 | 143 / 143 / 0 | 32 / 32 / 0 |
| Voices started / released | 343 / 12 | 273 / 28 | 51 / 0 |
| Largest simultaneous voice count | 4 | 9 | 4 |
| Stream frames limited | 0 | 460 | 0 |
| Direct voice frames limited across both cores | 0 | 521 | 0 |
| Combined frames limited across both cores | 0 | 3,345 | 0 |

All three runs returned success. The number of audio frames was unchanged. There were **zero** missing tones, unknown events, late or dropped commands, stolen voices, stream underruns or overruns, unavailable frames, stale reads, skipped stream samples and PS2RNA shortages. Compared with the [original audit](#original-audit-before-the-fixes), The Journey started four fewer voices. The `stopped_before_first_event` counter shows that the game stopped four sequences before the first kit update could play them. The other two routes recorded no such stops.

**Where the loud passage overloads.** Over The Answer the largest magnitudes before the respective limits were 34,913 for streams, 54,826 for direct voices and 57,440 for a combined core. The largest Hall return was 2,594. These peaks can occur at different times. Comparing `--frames 26040` with `--frames 26041` using `--no-render` isolates 1,602 stereo frames. The stream count stayed at 458. The direct count rose from 459 to 484 and the combined count rose from 2,086 to 2,259. That gives **25 direct and 173 combined** instances in that interval. Each core counts once per stereo frame if either side exceeds its range. A single frame can be counted at multiple stages. The totals cannot be added to estimate the duration of distortion.

**Why The Answer reached the internal limit more often.** To separate the two changes, I replayed the 37,100 presents with each combination in temporary diagnostic builds using `--no-render`. Each row covers the same 59,742,814 stereo frames. The last three columns group the counts by how far the left or right channel exceeded its limit. When both exceeded it, I used the larger excess. One step is the smallest change in a signed 16-bit sample.

| First pitch and volume update | Echo rounding | Total combined limits | 1 step over | 2 or 3 steps over | More than 3 steps over |
|---|---|---:|---:|---:|---:|
| One period late | Previous | 2,954 | 3 | 12 | 2,939 |
| With the note | Previous | 2,953 | 3 | 12 | 2,938 |
| One period late | Corrected | 3,346 | 396 | 9 | 2,941 |
| **With the note** | **Corrected** | **3,345** | **396** | **9** | **2,940** |

Changing only the echo added 392 counts at either timing. Correcting the timing removed one at either precision. Almost all the increase was at the smallest possible excess. The return from Hall peaked at 2,593 with the previous calculation and 2,594 with the corrected one. None of the reflection or all-pass delay writes exceeded the storage range. In all four runs the peak before the combined limit was 57,440, and the delivered peak was 0.999939. This explains the counts in the port. The [physical overload order](#what-still-needs-a-recording) remains unmeasured.

**Coverage outside the scripted routes.** The [expanded audio check](../src/diagnostics/run_selftest_audio.cpp#L1120-L1306) processes one skill package at a time. It runs all 927 sequences from 464 packages plus 372 loose sound effects, **1,299 sequences** in total. Expanding the COMSE loop gives 2,832 starts, 289 releases and 34 slides from the disc instructions. Each sequence runs to its end instruction with additional time for the sound to continue. The two disputed endings receive separate frame-by-frame boundary checks. These checks establish event coverage. They cannot assess every waveform against the console.

### What the additional investigation settled

**Which console to match.** I used the US SCPH-30001 as the numerical reference because its [published measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#decoding) closely match the disc player's simple integer calculation. Keeping seven fractional bits per weighted sample explains the last five differences in [the original comparison](#what-the-two-consoles-actually-returned). It reproduces **all 971 measured positions** on that unit. The SCPH-70011 still differs in 761 positions. This is a result for the test signal on a named console.

**Why seven bits.** The five mismatches all occurred near a rounding boundary. Three came from the same input position and interpolation phase at three different playback speeds. I kept the same 512 weights, source position, prediction and volume curve, then tried discarding 0 through 15 low bits of each product before adding the four results. Only one split of the 15 bits reproduced the entire [SCPH-30001 readback](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results).

| Bits dropped from each product | Bits dropped from the sum | Unequal voice samples out of 971 |
|---:|---:|---:|
| 0 | 15 | 5 |
| 7 | 8 | 2 |
| **8** | **7** | **0** |
| 9 | 6 | 3 |
| 15 | 0 | 739 |

The [player](../src/audio/spu.cpp) uses `sum((weight * sample) >> 8) >> 7` for every voice. The independent comparison looked at the voice signal before left and right volume. The automated check applies the measured maximum fixed gain to each archived value, then compares each pitch's complete output fingerprint and duration. The probe uses [five synthetic blocks](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L1015-L1032). The result supports this rounding model without establishing the chip's internal circuit or every possible input.

**How often the last rounding step matters on the disc.** I compared seven fractional bits per product against retaining all fifteen on the first 16 blocks of each of the 1,258 recordings, using the revised decoder, neutral pitch from the kit and a source position starting three samples in plus one pitch step. The seven-bit calculation lowered **5,538 of 628,248** interpolated values by one step before volume was applied. It left the rest unchanged. The change reached 956 recordings. The original section 4 comparison used different pitch and prediction rules, so the two totals measure different changes.

## Follow-up on the open questions

**The first update and the echo calculation have been corrected.** The timing evidence comes from the game's own driver. The rounding evidence comes from archived console readings. The [release results](#verification-on-the-rebuilt-release) include both changes. The remaining questions below still need separate evidence.

| Question | What the evidence supports |
|---|---|
| [Timing and expression](#the-first-pitch-and-volume-update) | The kit runs the sequence before the synthesizer and updates newly started voices in that pass. Two starts in The Answer use this behavior. |
| [Hall](#echo-arithmetic-on-two-consoles) | A calculation retaining seven fractional bits matches all 3,423 usable channel values on the SCPH-30001. The second console differs. Neither archive measures a full-length Hall tail. |
| [Recordings and loops](#recordings-loops-and-slow-fades) | No reserved headers occur before playback ends or repeats. Six loops reduce to two distinct recordings. Resetting the decoder can change a sample by as much as 6,788 steps at a join. |
| [Voice choice and uploads](#which-voice-gets-replaced) | The driver protects a new voice according to the chip's end flag. Across 940 uploads no write overlapped a playing voice's bank. A chip reads a block in stages. |
| [Battle package](#what-requests-19dse) | The number 0x19D indexes Rancid Gravy. A different skill confirmed the filename and loading path in play. The disputed sound still needs a matching in-game trace. |
| [Movies](#every-movie-audio-timestamp) | All 95,745 consecutive timestamp pairs agree. All 41 soundtracks begin at timestamp zero. |
| [Surround](#when-the-game-requests-surround-encoding) | The encoder exists. The ordinary decoder handled all 287 traced starts. Both title menus and the in-game settings offered the same eight rows, with no surround switch. |
| [Overload and live playback](#what-still-needs-a-recording) | The software stream limit is established. The available console tests do not drive the final mix into overload. |

The checks used the [same US disc](#disc-evidence-and-addressing) read-only, with file addresses from the [disc index](disc_index.tsv). EE addresses are executable virtual addresses. Module addresses start at each module's own base. I followed call targets, the instructions in branch delay slots and the linked module exports. Game observations came from the local release, with no changes to the executable on disk, saved games or game inputs already on file. Physical results below come from the [archived console reads](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) and [second unit](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results/scph-70011). I did not run a new experiment on a physical PS2.

### The first pitch and volume update

**The voices are updated in the same pass in which they start.** The kit's clock is a little slower than 240 updates a second. Its software order is recoverable even though the time a physical console spends doing the work is unknown.

1. SKSOUND writes 4,167 microseconds at `0x14–0x1C`. The boot arguments leave that setting in place. The setup at `0x10BC–0x10F4` passes the interval to `0x1170`, which calls import `0x1554` at `0x1190`, thread service 39. In `LIB31/IOPRP310.IMG`, THREADMAN starts at image offset `0x8580`. Its normal clock setup at `0x5840–0x58A8` and conversion at `0x5D44–0x5DB8` multiply by 4,608 and divide by 125, discarding the remainder. That gives **153,612 ticks** with remainder 36. At [36.864 MHz](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/iop-hardware.md) the result is **200 + 1/64 stereo frames**. See also [PS2SDK clock conversion](https://ps2dev.github.io/ps2sdk/thcommon_8c_source.html#l00543).
2. SKSOUND `0x1140–0x1208` selects a 32-bit unscaled system timer and returns the same target for the next period. TIMEMANI at image offset `0x3DDD0` handles the target, repeat and start at `0x6F0`, `0x904–0x94C`, `0x990` and `0xBAC–0xC70`. This verifies the programmed interval. The [timer modes](https://israpps.github.io/ps2tek/PS2/IOP/Timers.html) alone cannot determine boot latency or the precise audio sample that hears a register change.
3. SKSOUND `0x6E0–0x748` installs callbacks. Its worker `0xF04–0xF84` visits slots 0 through 10 in order. SKSESQ `0x678–0x67C` selects slot **3** and calls MODSESQ `0x730` via `0x240`. SKHSYNTH `0x510–0x514` selects slot **9** and calls MODHSYN `0x1890` via `0x1C0`. This puts newly due notes in front of the synthesizer during the same wake-up.
4. MODHSYN `0x19F8–0x1A0C` processes commands, starts eligible pending voices and then visits the active voices. At `0x3EAC–0x3F50` it waits for the previous level to fall below 1,000, appends the new voice to the active list and sends key-on. At `0x5458–0x548C` it walks that same list. The initial pitch and gain have already been set at `0x5C40` and `0x5C84`. The calls at `0x5650–0x56CC` advance the waves and slide, then update pitch and volume. There is no one-period wait here.
5. The previous player waited 200 or 201 frames before its first step. Now the [mixer](../src/audio/mixer.cpp#L438-L455) applies commands in time order, preserving the game's order for ties. A [new voice](../src/audio/spu.cpp#L467-L495) has no wait left. On its [first advancing frame](../src/audio/spu.cpp#L531-L545), the player takes [one step](../src/audio/spu.cpp#L395-L413) including any slide already queued for that instant. It then waits for the next timer boundary. The voice's preparation time and its protection from replacement are counted separately.

**Disc impact.** Across the 2,832 starts, 67 have periodic pitch changes and 50 have periodic volume changes, including seven with both. All 34 slides occur at the same time as their starts. Two overlap with those 110 modulated starts, leaving **142 distinct starts**. I compared the initial register values with one update, using the file's speed, tuning, velocity, volume, pan, depth and fade under neutral controls. The pitch changed for 96 starts and at least one side's gain changed for 50. Seven changed both, so **139** differ immediately. The other three initially round to the same values. These counts describe changes to commands. They cannot tell us which changes a listener would hear.

The slide calculation matters here. MODHSYN `0x25FC–0x2698` finds the voice, `0xAF78–0xB030` initializes the update counter to **one**, and `0xAED0–0xAF48` uses that value before increasing it. The wave setup at `0xA068–0xA38C` and `0x9C24–0x9C68` arms the selected shape. At `0x9A8C–0x9AD8` the phase advances before evaluation. During a fade, `0x9B40–0x9B80` uses the old fade level before increasing it.

**A repeatable case in The Answer.** A read-only trace of [the three scripts](#repeat-the-measurements) with `--no-render` counted 343, 273 and 51 starts. Two starts in The Answer used the triangle wave of tone 199 in `SOUND/SPU/BSE`, set 2, sequence 0. The source address was `0x1189D0`. This tone has a 100 ms period and a 1,000 ms fade. With no other control change, its first three wave updates give pitch codes **1,930, 1,930, 1,932**. The old player reached the third value on update four. The corrected player reaches it on update three. The first two values alone would hide the delay. No measurement here places the individual hardware writes within the service period.

**Check against the ISO.** I read the tone and sequence settings for all 142 starts, including the 34 same-time slides, and the 140 pitch ratios from LIBSD at `0x54C0` and `0x54D8`. I calculated the pitch and left and right gains for the first three updates under neutral controls. To make a change in speed or loudness easy to spot, I played a varying synthetic loop with those settings through the compiled [voice player](../src/audio/spu.cpp#L531-L579). I compared its two output channels with the same loop played at the independently calculated speeds and gains.

I started each case twice. Starting at timer update 1 gives three periods of 200 frames. Starting at update 63 gives periods of 201, 200 and 200 frames. The input was a repeating 28-sample block with no predictor or shift, envelope settings `0x000F` and `0x1FC0`, direct output on core 1 and no echo. For byte number `j` from 0 through 13, the two packed samples came from the low eight bits of `71 × j + 19`. The comparison included startup silence. **All 341,084 channel values matched** across the two runs of each case. This isolates the controls from differences between recordings.

**Check through the game's sequences.** I also traced the first three updates in a temporary diagnostic build while the [disc check](../src/diagnostics/run_selftest_audio.cpp#L1120-L1265) played all 1,299 effect sequences. The player received 142 affected starts. I grouped the observations by tone, sample rate, starting volume and pan, then compared each three-step sequence of pitch and both channel gains with the ISO predictions. All 142 matched, including the 34 slides. All 426 updates occurred at the expected frame offsets. Four of the periods scheduled by those updates lasted 201 frames.

The [release checks](../src/diagnostics/run_selftest_audio.cpp#L825-L868) also exercise the sequence player. Its square tremolo starts low, rises at frame 1,800 and returns low at frame 38,002 after 190 periods with two extra frames. The one-octave pitch test starts low and switches high at frame 2,400.

### Echo arithmetic on two consoles

**The archived US SCPH-30001 results can be reproduced exactly for these eight short tests.** Decimals that look too small to matter can add up before the sound reaches the next stage. The previous calculation rounded each delayed contribution down to a whole number and lost more fractions in the following two filters. The [corrected calculation](../src/audio/spu.cpp#L213-L288) carries those fractions forward. The [published hardware write-up](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#reverb) reports small residual differences. The following comparison uses the original readings directly.

Each [test](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L853-L903) plays one short synthetic burst into the echo path alone. The input was the measured signal sent to the effect, so any difference in how a unit plays the original voice is already accounted for. I read the [test settings](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L906-L956) from the commands for each run. The output was the recorded stereo signal from core 0 after the return and master gains.

| Test on SCPH-30001 | First response, in frames | Before, unequal values out of 360 | Largest difference in steps | After, unequal values |
|---|---:|---:|---:|---:|
| Delay alone | 123 | 50 | 1 | 0 |
| First all-pass filter | 103 | 75 | 2 | 0 |
| Second all-pass filter | 99 | 81 | 2 | 0 |
| Wall feedback | 123 | 46 | 1 | 0 |
| Partial reflection | 123 | 27 | 1 | 0 |
| Crossed reflections | 123 | 53 | 1 | 0 |
| Multiple comb taps | 123 | 76 | 2 | 0 |
| All paths together | 81 | 109 | 3 | 0 |
| **Total** | | **517 / 2,880** | **3** | **0 / 2,880** |

Both calculations agree with all eight arrival times. I counted from the first nonzero input, with the first response defined as either output exceeding 50 in magnitude. Each row covers the first **180 stereo frames**, including quiet values. All channels still contain data beyond this point. This fixed window avoids counting the empty part of a recording as a hardware result.

**How to repeat the comparison.** Use the eight reads of 4,096 halfwords at address `0x800` in [the paired input and output files](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results). Inside each read, halfword offsets 0 and 512 are the left and right output. Offsets 3,072 and 3,584 are the sends to the effect. Each is a circular buffer of 512 values. Rotate all four by the same amount, starting immediately after the longest silence in the left send. The first nonzero send is on the right processing phase. Process the channels alternately. Advance the shared cursor between right and left. Use delays in halfwords as supplied by the probe. The game's preset stores them in groups of four.

For a longer comparison I used the [probe's 30-frame silence rule](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L959-L1000) after the first response, then kept each channel through its own last nonzero value before that silence. The recorder reads the two sides at slightly different times. Counting a channel until the other one stops can produce a false missing echo.

| Physical unit | Channel values compared | Unequal before | Unequal after | Largest difference after |
|---|---:|---:|---:|---:|
| [SCPH-30001](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) | 3,423 | 823 | **0** | 0 |
| [SCPH-70011](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results/scph-70011) | 3,453 | 890 | **1,040** | 4 |

**Check against the archived readings.** I fed the eight measured sends and their individual settings through the compiled [echo processor](../src/audio/spu.cpp#L213-L288). I applied the return and master gains from the probe to each result. A direct comparison found zero differences across all 3,423 channel values on the SCPH-30001. The [release self-check](../src/diagnostics/run_selftest_audio.cpp#L1013-L1064) repeats the eight runs offline. It checks a fingerprint for each complete response, with the left value before the right at each frame until that side's recording ends. The [separate Hall check](../src/diagnostics/run_selftest_audio.cpp#L1065-L1090) still verifies echo arrival and clearing.

The SHA-256 checksums below identify the [two archived files](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) after decompression.

| File | SHA-256 |
|---|---|
| `iop-spu.in` | `36481a6f6cf81798f24aef5351184a9d24f26b7ca1efb81643e37a12e06c9b6c` |
| `iop-spu.out` | `6c89cb72d36d0ea82e465c8e636b3fc9f409b95f924746e9e614a5a1ae1c9549` |

**Arithmetic that reproduces the first unit.** In the following description, a product is a signed multiplication rounded down after division by 256. This leaves seven fractional bits. To turn an accumulated result into a whole sample, divide by 128 and round down again. A negative fraction therefore rounds toward the more negative integer. Use the existing delay addresses and 39 filter weights. These steps describe the measured output. The chip's internal circuitry remains unknown.

1. Sum the input filter products, then convert the sum to a whole sample. At the output filter, double each term before dividing by 256. Insert zero on the inactive channel's processing phase to keep the two channels aligned.
2. Combine the weighted incoming signal and the weighted wall tap before converting to a whole sample. Do the same for the reflection, using weights `alpha` and `32768 − alpha` on that result and the preceding stored reflection.
3. Keep the sum of the four comb products in fractional units. For each all-pass filter, subtract the delayed sample's weighted product from that sum. Convert to a whole sample for the delay write. The next sum is **128 times the delayed sample plus the product of the whole sample and that filter's gain**. Carry this sum into the second filter without converting between filters. Convert after the second.
4. Keep the measured return gain of 32,767/32,768 and master gain of 16,383/16,384, each rounded down. No delay write in this comparison required saturation.

As a check, I varied the number of low bits discarded per product from 0 to 15, keeping the same total scale and applying one rule throughout. Only eight discarded bits produced zero differences. Discarding seven gave 60 differences and discarding nine gave 68. A second integer calculation reproduced the comparison counts for both units. Reverting just the four comb products to whole numbers gave **335** unequal channel values on the first unit. Rounding only between the two all-pass filters gave **116**. Keeping full precision only at the input filter also matched, so that location by itself is unresolved.

**Effect with the game's settings, calculated only.** I checked all 32 signed 16-bit parameters at LIBSD `0x4F38` against the [native Hall preset](../src/audio/spu.cpp#L197-L211). I then fed the measured SCPH-30001 send into an empty 22,256-position delay store and followed it with silence for a one-second comparison. The effect return was 15,480 and the master 16,383, with no other signal. The previous and corrected calculations differed on 11,249 left and 9,865 right values out of 48,000 per side. The first differences were at frames 2,051 and 2,098 from zero. **No difference exceeded two steps** on the signed 16-bit scale. The compiled player, using the game's own Hall preset, matched the independent calculation at **all 96,000 values**. This measures the effect of rounding on one quiet synthetic burst.

**Limit of the result.** These short tests exercise the component paths. They use [different delays and gains](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L906-L941) from [the game's Hall preset](../src/audio/spu.cpp#L197-L211). They do not measure how a long Hall tail dies away, how a saturated delay write feeds back or how every combination of coefficients rounds. The second unit needs its own explanation. The result gives no basis for silently changing the reference console.

### Recordings, loops and slow fades

**Reserved values have no demonstrated role on this disc.** I followed the two-byte headers at 16-byte intervals from each indexed start to its first end flag. The bound was the actual uploaded member, including the overlapping starts in [19D](#2-a-conflicting-battle-package). The duplicate packed BSE was counted once. This visited **1,404,130 headers** across 1,258 starts. Revisited material counts again. Every shift was between 0 and 12 and every predictor between 0 and 4. There were 1,252 ordinary endings, six repeating endings and zero missing endings. Values in padding after an end are outside this count. How a PS2 treats reserved values remains unknown.

**A loop can depend on the preceding audio.** The five 44,100 Hz recordings below were byte-identical through the end marker. The sixth is different. For each, I compared the [current decoder](../src/audio/spu.cpp#L17-L38) carrying the previous two decoded samples across the first repeat with two alternatives. One resets both samples to zero. The other restores the pair saved on the first visit to the loop point. All other arithmetic stayed fixed.

| Skill files | Blocks before first repeat | Restart block, from zero | First predictor | Samples changed by zeroing / largest difference | Samples changed by restoring / largest difference |
|---|---:|---:|---:|---:|---:|
| `024`, `125`, `127`, `128`, `16C` | 1,415 | 819 | 1 | 84 / 6,788 | 84 / 9,186 |
| `066` | 1,779 | 213 | 2 | 201 / 1,906 | 102 / 519 |

The counts are per recording before interpolation and volume. I continued until all three histories agreed, within 112 and 224 source samples respectively. The 11 starts using these recordings all have matching releases. The [physical loop test](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L789-L795) follows read addresses, the volume curve and the end bit. It does not capture a repeated waveform that distinguishes these alternatives. The differences establish the size of the decision, without deciding which history a console uses.

**All 2,791 effect tones and all 29 MIDI samples specify the same slow sustain rate.** Their second envelope words are `5FC9`, `5FCB`, `5FCC`, `5FCD`, `5FCE` or `5FCF`. These all request a linear decrease at rate 127. The low bits change the release speed. None requests the slowest attack or release. On both units the corresponding [sustain probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L746-L764) settled at 16,383 and stayed there through the remainder of its 200 readings. The [port](../src/audio/spu.cpp#L44-L56) holds this rate indefinitely. The trace is too short to prove that rule.

There is a practical bound. Extending the [ordinary rate formula](audio_rules.md#voices-ps-adpcm-and-envelopes) to shift 31 would put the first step at 1,048,576 frames, or 21.85 seconds. For each non-looping effect I allowed the whole stored span, including padding, at its lowest pitch after allowing full downward modulation and slide, plus ten frames for preparation and ending. For 19D I allowed the whole remaining bank. The largest resulting bound was **274,905 frames**. For the loops the longest time to a release was 5 seconds plus timer rounding. For the 29 single-layer MIDI splits, even the lowest key of each split gave at most 70,993 frames at the recorded tuning. The shipped MIDI events contain no pitch bend. The observed material therefore cannot distinguish an indefinite hold from that particular slow step. A faster counter limit would be a different question.

### Which voice gets replaced

**Protection is counted in checks of a hardware flag.** MODHSYN `0x49B0–0x49B4` and `0x6018–0x601C` set a counter at voice offset `+0x4B` to three. For a keyed voice with a positive counter, `0x54B8–0x5500` and `0x5840–0x5888` treat the volume envelope as fully loud on that check. If the old end flag is still set, the counter decreases. Otherwise it clears. Three is a cap on checks, not a promise of three timer periods.

When all eligible voices are busy, `0x88F8–0x8914` can request a fresh reading through `0x57BC`. The replacement comparison at `0x8CF8–0x9018` uses the stored level at `+0x12`. The shared flag at `0xC4E4` prevents a second ordinary poll in the same pass and is rearmed at `0x56FC`. This explains why a fixed age is insufficient. The [port](../src/audio/spu.cpp#L449-L473) treats a voice as loud through its first service. It also reuses a stolen slot immediately. The disc can leave a start pending while the outgoing level is at least 1,000.

The [quarter-frame starts](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L774-L787) on both units show the old end bit cleared by the fifth observation or earlier in all six starts per unit. That does not tell us when the kit itself makes its first check. The three routes peaked at four, nine and four voices. As a separate check I counted potentially overlapping starts within each isolated effect using the conservative spans above, one service of timing allowance and up to 65,552 frames for release on loops. The largest count was **14**, in `SKILL/094.SE` sequence 0/1. A single group has 24 voices. Multiple simultaneous effects or retained voices from an earlier effect could still fill one.

### When new bank data becomes visible

The [physical address tests](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L440-L456) and [interrupt measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#the-irq) establish that a voice fetches **parts of a block at different times**. In both units' `iop-irq` recordings I used the first observed next-read address of start + 2 halfwords as the reference. The tests poll twice per output frame. Each row below comes from a separate run at normal pitch.

| First observed interrupt, in frames from that reference | SCPH-30001 | SCPH-70011 |
|---|---:|---:|
| First block header | 0 | 0.5 |
| Second block header | 19 | 19.5 |
| Second block's first data word | 19.5 | 19.5 |
| Second block's last data word | 43.5 | 43 |
| Third block's last data word | 71 | 71 |
| First word beyond the three-block loop | None | None |

The first and last data words of the second block are read about **24 frames apart**, half a millisecond. These are first observations, not sub-frame timestamps. The [native block decoder](../src/audio/spu.cpp#L338-L354) takes all 16 bytes together. A write in the middle of a physical fetch could affect only part of a block. The tests do not overwrite a playing block, so they cannot establish which exact waveform a competing write produces.

**Actual uploads.** I recorded the destination, size and active voice bounds at the [virtual upload](../src/audio/mixer.cpp#L51-L58) after advancing to the transfer time and before copying bytes. The Journey and Tartarus each made 312 transfers before their first voice. The Answer did the same, then made four more. Its first two later writes began at `0x163010` and `0x173010` while two voices had an exclusive bound of `0x91190`. The next two both began at `0x14A010`, with three voices and then one voice bounded by `0x145CA0`. In all eight voice/write pairs the upload started beyond the voice's entire bank. This rules out overlap in these runs. It does not test a device stall or a different battle.

### What requests 19D.SE

**Skill 413 (hexadecimal 19D) is Rancid Gravy.** In `BTL.CVM/BATTLE/MSG.TBL` the second section starts at byte 688. Its length is 11,856 bytes, enough for 624 names of 19 bytes. The entry at `692 + 413 × 19 = 8,539` matches the name at EE `0x005E1AD0`. The two preceding names and the following name also match the executable's 16-byte name entries. The [independent FES skill list](https://github.com/alexankitty/Persona-3-FES-Assembly-Information/blob/main/Shin%20Megami%20Tensei%20Persona%203%20FES%20skill%20list.txt) agrees. This identifies a battle effect number. Inventory slot numbers need not be the same.

The battle action reads the skill from `+0x6E` at EE `0x00290C24`. It passes the low 16 bits via `0x0029299C–0x002929A0` and `0x00292B68–0x00292BE8` to `0x002DD4A0`. That routine saves the number at `+4`. The callbacks at `0x002DD270` and `0x002DD2F0` use the directory at `gp − 0x6378 = 0x007CC978` and the format at `0x00697BA0` to request a three-digit hexadecimal skill filename. Once ready, `0x002DD3C8–0x002DD428` retrieves members 0, 1 and 2 and registers them with `0x00109AE0` in bank slot 2.

I checked this path through present 28,650 of The Answer. Both calls carried **0x07A**, one through each caller. Both registrations returned through `0x002DD430` with sizes 544, 64,144 and 208 bytes, exactly the three members of `SKILL/07A.SE`. A separate request carrying `0xE9` through `0x0031E8D0` used slot 3. Counting that request as a skill filename would give the wrong answer. No run exercised 19D itself. Its [two tail lengths](#results-after-the-fixes) are verified by direct playback only. An in-game check would need a matching slot-2 registration of **272, 93,072 and 160 bytes**, followed by the actual sequence choice and stop or replacement time.

### Every movie audio timestamp

I followed the declared packet lengths in every [movie on the disc](movies.tsv). This check read only pack identifiers, packet headers, audio timestamps and initial ADX headers, skipping the compressed payloads. It accounted for 1,009,914 packs and a program end in each of 42 files. It supersedes the earlier 210-window sample.

- Forty-one movies had audio. All 95,786 audio packets used stream `0xC0`, with the first timestamp at zero in every file. The remaining movie had no audio packets.
- **All 95,745 consecutive pairs** advanced by 3,360 ticks of the [90 kHz clock](https://ffmpeg.org/doxygen/trunk/mpeg_8c_source.html#l00698). That is 1,792 stereo frames at 48 kHz. Every audio packet except each file's final one held 2,016 payload bytes.
- For every soundtrack the byte total equaled the [ADX header length](https://github.com/vgmstream/vgmstream/blob/cd98dc3337de202a7bf641a3e6e718546f1ecb99/src/meta/adx.c#L57-L73) plus 36 bytes per rounded-up group of 32 stereo frames and 18 trailing bytes. Together that is **193,062,618 bytes** for **171,599,441 declared frames**, consistent with the [independent decoding totals](README.md#audio-and-movies). Five last packets begin at or beyond the declared playback duration. The container overhead accounts for them.

There is no timestamp gap to fill. This establishes continuity in the files. The [movie player's clock](movies.md#L107-L119), the display and an independently paced sound device can still get out of step after a pause or interruption.

### When the game requests surround encoding

**The encoder is present, but all observed requests select ordinary decoding.** The [PL2ENC library stamp](library_stamps.tsv#L13) proves the library was linked. The [FES manual's System section](https://gamegear.net/media/canonical/console/ps2/manual/shin-megami-tensei-persona-3-fes-usa__19145.pdf#page=15) describes Config without listing a choice of sound formats. Both title Config screens and the in-game Config screen in Tartarus cycled through the same eight rows. These cover vibration, event voices, automatic messages, cursor memory, tactics memory, the battle menu, camera and confirmation. None offered a surround switch.

- EE `0x001087A4–0x001087B4` clears a 40-byte configuration starting at `0x007E42E0`. Further slots are cleared at `0x001088F0`, `0x0010899C` and `0x00108A44`. The later setup at `0x00109344–0x001098B0` fills fields through offset 32 and leaves the word at **+36** alone.
- Creation goes through `0x0054D030`, `0x00534C98` and `0x00532818`. The copy at `0x00532914–0x00532924` passes that word at **+8**. With zero, `0x005321A8–0x005321E4` selects `0x00547BC0`. The nonzero branch can reach `0x00547F30` and encoder initialization at `0x0055F390`.
- The alternate constructor at `0x005324E8–0x0053252C` also tests +8. The choices at `0x00552874` and `0x005528F4` propagate through `0x00552A0C–0x00552A18` to the later test at `0x00554274`. That test is not independent evidence of a player setting.

| Traced starts | Mono | Stereo | Nonzero encoder requests |
|---|---:|---:|---:|
| The Journey | 44 | 5 | 0 |
| The Answer | 195 | 42 | 0 |
| Tartarus | 0 | 1 | 0 |

At creation, both the option and alternate-constructor selector were zero on all 287 requests. The ordinary constructor ran 287 times. No call reached `0x00547F30` or `0x0055F390`. The traces covered four of five creation sites. They did not reach `0x001097A8`. To repeat the title check use Start at presents 400 and 700, add Down at 950 for The Answer, then Cross at 1,000, Down at 1,480 and 1,520 and Cross at 1,560. Starting at 1,710, advance one row every 40 presents until the selection wraps. Use three-frame presses through 1,000 except two for Down, then one-frame presses.

For the in-game check I loaded the Tartarus scratch save with the same eight inputs through present 2,650. I opened the field menu with Triangle at 4,300, selected System with Up at 4,430 and Cross at 4,500, then moved down four times at 4,810, 4,920, 5,030 and 5,140. Cross at 5,250 opened Config. Moving down every 50 presents from 5,460 returned to vibration by 5,843. The labels and help text were read from the rendered frames without changing a setting.

This narrows the [design's reference to a Dolby option](../DESIGN.txt#L473-L477). There is no verified user-selectable encoder in the tested menus. Stereo alone cannot exclude a pre-encoded soundtrack. The evidence gives no reason to add a second encoder in the mixer.

### What still needs a recording

- **Overload.** The [observed loud passage](#verification-on-the-rebuilt-release) and CRI_ADXI establish where the software streams run out of range. [Sony's signal diagram](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=32) establishes the stages. The [core 0 probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L826-L851) measures moderate levels. The [core 1 probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L531-L568) reads voice state and addresses, without a final output recording. Neither distinguishes clipping before or after the master gain. A discriminating measurement would combine loud voices with an opposite-sign stream and a reduced master. If an earlier stage clips, later cancellation cannot restore the lost portion.
- **Sound chip.** A long Hall decay on the reference unit, a loop recording with a nonzero predictor, a sustain held beyond the candidate first step and a timed write to part of a playing block would distinguish the outstanding alternatives. The archive does not contain those comparisons. A clocked trace of the kit's writes and end-bit reads would also settle the start phase and protection interval under load.
- **Whole game and device.** The headless runs exercise the translated game and a virtual mixer. They do not measure a physical Windows output device, recovery after its interruption or console-to-port sync. A synchronized capture of the same scene on a named PS2 is still needed for that claim.

---

## Original audit before the fixes

The sections below preserve the findings and measurements for revision `c142d0db08fa46b94982a32e10b1b5263e739bde`. Source line references in this part refer to that revision. For example, `git show c142d0d:src/audio/spu.cpp` displays the original voice player. The [results above](#results-after-the-fixes) and [audio rules](audio_rules.md) describe the current implementation.

## What matters most

**Loud scenes need attention first.** At about 14 minutes 36 seconds into the scripted run of The Answer, the mixer reached **2.036 times full scale**. A WAV recording made by this mixer cuts off the excess. Live play sends the larger values on to the volume control. That difference can change how a loud impact sounds. Lowering the PC volume cannot tell us where the PS2 would have limited the sound.

**Two effects in one battle package are likely to end early.** The disc has conflicting lengths for `SKILL/19D.SE`. I traced which length the game uploads and which length the PC player uses. The difference could cut roughly a second off one effect and three quarters of a second off the other. The runs did not establish that a battle actually requests either effect.

**Several small differences affect many sounds.** The port calculates a slightly higher starting pitch for 758 of 2,788 effect starts under neutral controls. It also rounds compressed audio and blends neighboring samples differently from a measured PS2. The pitch differences are all smaller than one hundredth of a semitone. An exact digital comparison can fail even when a listener hears no change.

**There is good evidence for keeping the basic design.** The clock conversion, main sound formats, ordinary sequence endings, stream rates and Hall preset all check out. All 76 built-in checks passed. Three muted game runs covered 78,800 displayed pictures with no reported audio starvation, missing tones or dropped commands. These checks cover a useful slice of the game. A matching recording of the same scenes from a physical PS2 is still missing.

### Reading the results

A **frame of audio** contains one value for the left speaker and one for the right. There are 48,000 pairs per second. A **present** is a picture the game submitted. A **voice** is one playing sound, including a sound effect. A **tone** tells the player which recording to use and how to play it. A **sequence** schedules one or more tones. **Dry** means direct sound. **Wet** means sound routed through an effect such as an echo. A **code** below means one step on the signed 16-bit scale from −32,768 to 32,767.

The **EE** is the PS2’s main processor. The **IOP** is its helper processor. The **SPU2** is the sound chip. It has two independent mixers called **cores**. The game uses **ADX** for streamed recordings such as speech and music. It uses short compressed recordings called **VAGs** for the sound kit. Both save space by encoding changes in a waveform. **PCM** is the sequence of sound levels after decoding. A “right shift” in the calculations below means dividing by a power of two and rounding down. Doing this before or after adding numbers can produce different results.

| Read first | Evidence | Why it matters |
|---|---|---|
| [1. Loud peaks and the final mix](#1-loud-peaks-and-the-final-mix) | Observed in The Answer | The capture and live paths preserve different levels. |
| [2. A conflicting battle package](#2-a-conflicting-battle-package) | Disc data and loader confirmed, use in a battle open | Two sounds may stop well before their recorded ends. |
| [3. Voice timing](#3-voice-timing) and [4. Sample arithmetic](#4-sample-arithmetic) | Two sets of physical PS2 measurements and direct disc samples | Changes attacks, tails and the exact waveform of effects. |
| [5. Pitch](#5-pitch) and [6. Volume and placement](#6-volume-and-placement) | Disc driver arithmetic and all effect starts | Changes speed, balance, quiet fades and the strength of echoes. |
| [7. Voice choice and Hall](#7-voice-choice-and-hall) | Disc flags, Sony manual and physical probes | Changes the stereo echo and which sounds survive a busy scene. |
| [8. Timing and expression](#8-timing-and-expression) and [9. Bank and sequence handling](#9-bank-and-sequence-handling) | Disc formats and driver paths | Changes spacing, slides, vibrato and when sounds can be stopped. |
| [10. Streams and movies](#10-streams-and-movies) and [11. Live playback](#11-live-playback) | Disc headers, game runs and code paths | Distinguishes confirmed playback behavior from possible drift, gaps and stale sounds. |
| [12. Diagnostics](#12-diagnostics) | Code review and existing checks | Explains what a clean report can establish. |

**Evidence standard.** “Observed” refers to the game runs summarized below. “Disc” refers to direct reads of this image or arithmetic derived from its own program. “Measured PS2” refers to published, nonmusical test signals read back from two consoles. “Risk” describes a path the code permits whose effect in a play session is still unmeasured. Priority reflects the likely consequence to a listener and confidence that a path matters in this game.

## Coverage and sources

| Source at the reviewed revision | Lines | What I checked | Disc and external reference points |
|---|---:|---|---|
| [audio_system.h](../src/audio/audio_system.h#L1-L28) | 28 | Ownership, order of updates, clock publication and boundaries | EE sound service cadence, [EE clock](https://psi-rockin.github.io/ps2tek/), [Sony output rate](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=11), sections 8 and 11 |
| [mixer.h](../src/audio/mixer.h#L1-L301) | 301 | Rates, stream and command storage, ownership, interfaces, counters, thread and sink | ADX and SFD headers, [Sony inputs](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=32), sections 1 and 10–12 |
| [mixer.cpp](../src/audio/mixer.cpp#L1-L656) | 656 | Every command, conversion, stereo routing, scheduling, drift, mixing, capture and file output | EE PS2RNA, CRI_ADXI, [measured mixing](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#mixing), sections 1, 6 and 10–12 |
| [sound_kit.h](../src/audio/sound_kit.h#L1-L186) | 186 | All bank, event and player fields, limits, defaults and lifetime | HD, SQ and SE tables, SKSESQ, [PS2SDK bank definitions](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/sdhd/include/sdhd.h), sections 2 and 5–9 |
| [sound_kit.cpp](../src/audio/sound_kit.cpp#L1-L707) | 707 | Parsing, timing, handles, routing, pitch, gain, ramps, loops and MIDI | EE loader, SKSOUND, MODSESQ, MODHSYN, LIBSD, [PS2SDK pitch calculation](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/libsd/src/freesd.c#L621-L669), sections 2 and 5–9 |
| [spu.h](../src/audio/spu.h#L1-L195) | 195 | Block layout, state, pitch units, envelopes, capacity, shared storage and delay history | BD flags, MODHSYN, [Sony voice registers](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=44), sections 2–8 and 11 |
| [spu.cpp](../src/audio/spu.cpp#L1-L518) | 518 | Uploads, decoding, every envelope and modulation path, filters, end conditions, selection, loops, slides and returns | BD samples, LIBSD, MODHSYN, [PS2 voice](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#voices) and [effect measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#reverb), sections 2–8 and 11 |

Readers interested in the audible differences can start with the table above and the [initial priorities](#priorities-identified-by-the-original-audit). The addresses and calculations below are for checking each result independently.

The target is the native, single-mixer design in [DESIGN section 5](../DESIGN.txt#L444-L477). The game runs the original translated ADX decoder. The PC replaces the PS2 output service and the sound kit. I followed their callers in [system/sound.cpp](../src/system/sound.cpp), [system/cri.cpp](../src/system/cri.cpp), [system/movie.cpp](../src/system/movie.cpp) and [the SDL output](../src/ui/audio_device.cpp) where the seven files depend on them. The audit concerns audible results and game-visible behavior. No finding requires running the PS2's hardware, transfer chains or I/O processor software in the game.

### How to weigh the references

- Sony Computer Entertainment's [SPU2 Overview v6.0, April 2002](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf) is the primary reference for formats, registers, rates and signal paths. [The PS2 Linux Kit Handbook](https://ps2linux.no-ip.info/playstation2-linux.com/download/p2lsd/p2lkit-handbook.html) corroborates the two groups of 24 voices. [PS2tek](https://psi-rockin.github.io/ps2tek/) is useful for clock and input details. I could not substantiate the project's full envelope algorithm from PS2tek.
- The specific kit, CRI tables and preset on this disc take precedence over generic descriptions. I found no public specification complete enough to establish the arithmetic of this version of CRI_ADXI and Sony’s modular sound kit from documentation alone. [PS2SDK](https://github.com/ps2dev/ps2sdk/tree/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound) and [VGMTrans](https://github.com/vgmtrans/vgmtrans/tree/8978a6014976504c3e83f4497fafbe38a4052c43/src/main/formats/SonyPS2) provide independent format and function cross-checks. [PSX-SPX](https://psx-spx.consoledev.net/soundprocessingunitspu/) describes the earlier PlayStation. I used it to check inherited conventions and table entries. It cannot settle PS2 rounding by itself.
- For details Sony leaves unspecified, I checked Project Emotion's [measurement method](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#the-console-and-how-its-measured), [probe definitions](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L796-L825), [archived hardware results](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) and [second-console findings](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/discoveries.md#L4819-L4832) at revision `507df8e6cfcbb328970047b2caea01a4a98786fb`. I recalculated the comparisons from the published test input and console readbacks. No emulator output served as a reference.
- The machines were one SCPH-30001 and one SCPH-70011. They differ even on identical inputs. These measurements cover specific internal stages, before a listener's amplifier and speakers. There is no basis here for declaring every PS2 revision identical, either one the project's intended reference, or any small digital difference audible. I searched for documentation on the hardware, kit, formats and drivers. The scope is the accessible evidence linked here. There is no complete public index of every PS2 document. The [project reference catalogue](references.json) did not yield matching, time-aligned game audio. No outside music or game recordings were retrieved.

### Disc evidence and addressing

The supplied `D:\fes-recompilation\Shin Megami Tensei - Persona 3 FES\Shin Megami Tensei - Persona 3 FES (USA).iso` was opened read-only. Size was 4,594,302,976 bytes. The [supported target](supported_target.json#L1-L13) records the expected SHA-256 beginning `f8b76ae4`. I used [the disc index](disc_index.tsv) for byte offsets and checked the small sound modules against their indexed digests and local copies in 16 KiB chunks. I did not rehash or sweep the full image. The 12 modules were CRI_ADXI, LIBSD, MODHSYN, MODMIDI, MODMSIN, MODSESQ, SDRDRV, SKHSYNTH, SKMIDI, SKMSIN, SKSESQ and SKSOUND. A matching digest establishes identity. The claims about behavior below come from the cited, targeted instruction and table ranges.

Addresses after an IRX module name are its own virtual addresses. For the cited sections, add the two numbers in the right column to that address to locate the bytes in the ISO. EE addresses belong to the main program, `SLUS_216.21`. Use `0x1100C3800 + 0x80 + (address − 0x100000)` for the cited EE text and data. The locations below allow independent checks without including game data in this report.

| Disc file | ISO file start plus section adjustment |
|---|---|
| `LIB31/CRI_ADXI.IRX` | `0x96000 + 0xA0` |
| `LIB31/LIBSD.IRX` | `0xF2800 + 0xB0` |
| `LIB31/MODHSYN.IRX` | `0x101000 + 0xB0` |
| `LIB31/MODSESQ.IRX` | `0x116800 + 0xB0` |
| `LIB31/SKHSYNTH.IRX` | `0x12E800 + 0xC0` |
| `LIB31/SKSESQ.IRX` | `0x137000 + 0xB0` |
| `LIB31/SKSOUND.IRX` | `0x13A000 + 0xB0` |

| Loose bank | HD instructions for playing each sound | BD compressed recordings | SQ sequence events |
|---|---|---|---|
| `SOUND/BSE`, MIDI | `0x5B798800` | `0x5B745800` | `0x5B799800` |
| `SOUND/SPU/BSE`, effects | `0x7689F800` | `0x767F4800` | `0x76962800` |
| `SOUND/SPU/COMSE` | `0x769F2000` | `0x76965800` | `0x769F5000` |
| `SOUND/SPU/TEST` | `0x76A06000` | `0x769F6000` | `0x76A06800` |

I also checked the three member headers and sizes of **all 465 packed SE files**. The three members of `SOUND/SPU/BSE.SE` at `0x768AA000` match the loose effects BSE by digest. I counted that bank once and retained all 464 skill files as separate game choices, even where some contents coincide. This gives 468 bank observations. I read the small HD/SQ tables, selected BD blocks and flags, ADX headers and packet headers, without decoding whole archives or dumping the executable. Counts below describe disc entries or measured runs as indicated, never assumed gameplay frequencies.

## 1. Loud peaks and the final mix

**High priority · Output difference confirmed in the PC paths. Console clipping point open.** Full scale is the largest magnitude a normal digital output can carry. The mixer adds streams, voices and the Hall return together as floating-point numbers, applies the master gain, then measures and returns the result. A float can carry twice full scale. A 16-bit recording cannot.

| The Answer, same input from boot | Total audio frames | Largest magnitude so far | Voices started so far |
|---|---:|---:|---:|
| Through present 26,040 | 42,027,516 | 1.97704589 | 173 |
| Through present 26,041 | 42,029,118 | 2.03587365 | 173 |
| Through present 37,100 | 59,742,814 | 2.03587365 | 273 |

I narrowed the peak by rerunning prefixes without drawing and confirmed both sides of the boundary again with drawing enabled. The maximum first appears in the **1,602 stereo frames from 875.573 to 875.607 seconds**, about **+6.18 dB** above full scale. Earlier passages also exceed full scale. The count of voice starts is unchanged across the interval. Those facts do not identify which sound caused the peak or how many samples were over the limit.

[Mix and measurement](../src/audio/mixer.cpp#L486-L524) feed [capture and fingerprint](../src/audio/mixer.cpp#L527-L563) a result that is clipped and rounded to signed 16-bit for both. Two peaks above the limit with the same sign can therefore leave the same recorded value. [Live output](../src/ui/audio_device.cpp#L111-L129) applies the user's gain to the floats before handing them to SDL. Even half of this peak would still reach 1.018. [SDL's handoff documentation](https://wiki.libsdl.org/SDL3/SDL_PutAudioStreamData) places any required format conversion later. The final device and driver were not measured.

[The Sony signal path, pp. 32–35](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=32) and [measured PS2 volume stages](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#mixing) distinguish incoming 16-bit audio, per-voice output, the two cores and the final master. CRI_ADXI already combines its stream inputs before that path. The native mixer loses those intermediate boundaries. A large positive contribution and a later negative one can cancel in the port even if an earlier stage in the original has already reached its limit. The probes below check low-level arithmetic. They do not settle overdrive in every stage.

**Best next check.** Separate stream, dry voice and Hall levels over that 33 ms interval and identify the first stage exceeding its range. Compare the same passage with a physical console at fixed level. The peak alone justifies neither a quieter global mix nor a particular limiter.

## 2. A conflicting battle package

**High priority if used · Disc discrepancy confirmed. Early ending strongly supported.** Every packed skill uses the same HD, BD, SQ order. `BTL.CVM/SKILL/19D.SE` is the sole skill package where the size of the recording area in its HD differs from the BD member length. Its HD matches `008.SE` byte for byte. Its BD matches `19C.SE`. All three share the same SQ. Whatever caused this combination on the original disc, accuracy means following the original game's handling of it.

- The HD at ISO `0x07F1B100` declares **26,320 bytes**. The BD at `0x07F1B340` contains **93,072 bytes**. The SQ at `0x07F32000` has two immediate, untransposed 44,100 Hz starts in separate sequences, each ending its instructions immediately without a release.
- [The header reader](../src/audio/sound_kit.cpp#L97-L108) sets an exclusive end at the next recording or the HD length. [The start routine](../src/audio/sound_kit.cpp#L478-L493) takes the smaller of that end and the loaded bank length. [The player](../src/audio/spu.cpp#L306-L326) stops before reading outside it. Neither permitted span has an end flag. Checking just this member's block flags places the first end-marked block at BD byte **45,568**.
- The original EE reads the packed member's length at header offset 252, advances to the next member on a 64-byte boundary and passes the second member's length as the BD size. See `0x0031EB0C–0x0031EB88`, and the equivalent file path through `0x00102100–0x00102198` and `0x0031ED38–0x0031EDA8`. That size goes through `0x00109B04–0x00109C6C`, `0x00108EF8–0x00108F18` and `0x0010D7DC–0x0010D8D4` to the bank slot at offset 40.
- The loader at `0x0010D470–0x0010D550` transfers chunks up to 65,536 bytes and rounds the last transfer up to 128 bytes. For this BD, the requests would total 93,184 bytes including padding. The four 102,400-byte allocations at EE `0x0010CC64–0x0010CCC0` can each fit this transfer. Even the largest packed skill BD (`035.SE`, 99,680 bytes) fits. The loader passes the original member size to bank creation at `0x0010D604–0x0010D620`. [The native wrappers](../src/system/sound.cpp#L140-L193) keep the transfer and the registered size separate too. MODHSYN `0x5C8C–0x5CD0` supplies a start address from the bank base and sample offset. Sony documents [start and loop addresses](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=56) and [in-band end flags](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=15). I found no corresponding next-record cutoff on that path.

| Sequence | PC byte span, end excluded | PC time to boundary | Time from start to first end block in the uploaded data |
|---|---|---:|---:|
| 0/0 | 0 to 19,792 | 785 ms | 1,808 ms |
| 0/1 | 19,792 to 26,320 | 259 ms | 1,023 ms |

Times use 28 samples per 16 bytes and pitch 3,763 at 48 kHz. The last column measures distance to a flag. Audible duration may be shorter. The envelope, a later stop, replacement or the contents themselves can shorten a sound. Confirm the actual battle call and listen to the tails. Keep hard bounds on valid uploaded data. Extending every sound across the entire bank would introduce a different error.

## 3. Voice timing

**Confirmed on the synthetic PS2 signals · Small time offsets, widespread exposure.** [Voice construction](../src/audio/spu.cpp#L381-L405) clears the three preceding samples, decodes immediately and starts with zero gain. [Rendering](../src/audio/spu.cpp#L463-L504) uses the current four values, steps the envelope and then advances the source. The first frame with a raised envelope therefore has its newest input one pitch step into the recording. The console measurements put it **three source samples farther in**. The measurements also show a start or stop taking effect on an even sample and about six samples of preparation after a start. The two effects are separate. Delaying a PC voice alone leaves it reading different data. See [key timing](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#key-on-and-key-off) and [sample alignment](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#decoding).

### End of a one-shot sound

Sony's [block flags, pp. 15–16](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=15) describe which block ends a recording. The [measured read-ahead behavior](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#where-a-voice-reads-and-its-flags) is finer grained. The console notices the flag while fetching ahead and can mute before the whole block plays. The port consumes the whole block when its envelope stays active. Both hardware readbacks contained these active spans for a five-block, 140-source-sample test ending without repeat.

| Pitch register in hexadecimal | Measured span on each PS2 | Port frames with a raised envelope before the block stop |
|---|---:|---:|
| `1000`, normal speed | 125 | 139 |
| `0800`, half speed | 249 | 279 |
| `1555` | 95 | 105 |
| `0FFF` | 126 | 140 |
| `2345` | 58 | 63 |
| `3FFF` | 33 | 35 |
| `0700` | 285 | 319 |

The port column is calculated as the ceiling of `140 × 4096 / pitch` minus the initial zero-level frame. A zero-valued waveform can shorten an apparent active span. These numbers measure this signal only. A blanket trim of 14 output frames would be wrong even for these seven cases.

On the disc, I checked the last eight blocks of each of 1,258 indexed recordings. **1,250** have an end block with flag 1 followed by a dummy block with flag 7. Of these, 598 have nonzero compressed data in the end block, including 465 with some in its last 14 sample positions. A nonzero compressed value establishes possible exposure, without showing how loud the end is. Six recordings loop and the other two belong to `19D.SE`.

### Looping and release

[Block flags and state](../src/audio/spu.h#L15-L31) agree with the basic format. The code remembers a loop start, falls back to the original address, carries predictor and interpolation history between blocks, and jumps on end plus repeat. It does not restart the volume curve on a loop. The six looping recordings are in `SKILL/024`, `066`, `125`, `127`, `128` and `16C`, all with extension `.SE`. They have start flag 6 and final flag 3. All 11 stored starts referring to them have a matching release command. The exact waveform at a loop join still needs a console comparison. A native synthesizer can retire silent voices without duplicating the chip's continuing internal reads, provided reuse and later commands behave correctly.

## 4. Sample arithmetic

### What the two consoles actually returned

I used the paired `iop-spu.in.gz` and `iop-spu.out.gz` files in [the test archive](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results) and its [SCPH-70011 directory](https://github.com/ooPo/project-emotion/tree/507df8e6cfcbb328970047b2caea01a4a98786fb/tests/hardware/results/scph-70011). Both input files specify the same synthetic pattern using all five predictors, with shifts 4, 6, 8, 2 and 10. The envelope words for this test are `000F / 1FC0`. Both decompressed input files have SHA-256 prefix `36481a6f6cf8`. The seven 512-word voice buffers start at decompressed output byte `137236 + 1028 × k` for `k = 0…6`. These are signed samples after the envelope and before left/right volume. I rotated each circular buffer past its longest silence, preserving internal zeros. See [the test signal](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L796-L825), [buffer comparison](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L1016-L1055) and [buffer meanings](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#what-the-spu2-writes-to-sound-ram).

That gives **971 sample positions per console**. The two consoles differ at **761** positions, by at most **17 codes**. A difference count describes exact equality. It says little about perceived quality without the size of the difference.

I evaluated the equations in the reviewed source independently, in memory. No patched game or test executable was used. Applying its initial cursor, predictor and four shifts, with unity voice gain and capture-style rounding, disagreed at 971 positions on the SCPH-30001 and 970 on the SCPH-70011. Moving only the initial cursor three samples forward reduced the counts to 774 and 619. The following controlled comparison separates rounding from timing.

For active sample `i` starting at zero, hold the newest source position at `3 × 4096 + (i + 1) × pitch` in 1/4096 units. Use envelope levels 14,336, 28,672, 32,767 and then 16,383 for this test. Hold the final signed envelope multiplication at a right shift by 15. Change only the predictor bias and the point where interpolation drops the fractional bits.

| Predictor before division by 64 | Four weighted samples | SCPH-30001 unequal / 971 | Largest error | SCPH-70011 unequal / 971 | Largest error |
|---|---|---:|---:|---:|---:|
| Add 32, as in the port | Shift separately, as in the port | 861 | 19 | 672 | 4 |
| Add 32 | Sum first | 712 | 19 | 632 | 5 |
| Add 0 | Shift separately | 739 | 2 | 905 | 18 |
| Add 0 | Sum first | **5** | **1** | 761 | 17 |

The last row supports the [published SCPH-30001 result](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#decoding) with five one-code residuals. The same arithmetic does poorly by exact count on the other unit. The [second-console report](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/discoveries.md#L4819-L4832) also finds repeatable differences. **Name the reference console before treating one rounding rule as the expected answer.** None of these four combinations fully explains both machines.

### How often the choice changes this game's data

[The block decoder](../src/audio/spu.cpp#L30-L53) reads the low four bits first, expands signed values, predicts each value from the previous two and limits it to 16 bits. The five coefficient pairs and 28 samples per block are consistent with the test input and [the documented block format](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=15). Adding 32 before the predictor shift rounds toward the nearest integer, with halves upward. An arithmetic shift alone rounds toward negative infinity. Each difference feeds later predictions.

I decoded **only the first 16 blocks of each entry** with both rules, beginning with zero history. The 20,128 blocks contained 13,386 using a nonzero predictor, no reserved predictor or shift and no saturation in either calculation. Of **563,584** decoded values, **356,704 differed**, spanning **973 of 1,258** recordings. The largest absolute difference was **57 codes**, about −55 dB relative to full scale before mixing. In COMSE recording 0 the first difference is one code at zero-based sample 52. This comparison isolates the choice of arithmetic on short parts of each recording. The real output level of these effects on PS2 is still open.

[The interpolation table](../src/audio/spu.cpp#L263-L296) matches all 512 values in [PSX-SPX](https://psx-spx.consoledev.net/soundprocessingunitspu/). The top eight fractional bits select the expected four weights. [The sum](../src/audio/spu.cpp#L463-L470) drops each product's fraction separately. With four identical 16,384 inputs at phase zero, this yields **16,318**. Summing first gives **16,320**. The weights themselves sum to 32,639–32,641 across phases. Normalizing them to 32,768 would change the filter.

I held the port's decoded prefixes fixed and varied only that sum. Start at source position 3, advance by `round(rate × 4096 / 48000)` without transposition, stop before leaving each prefix. **434,186 of 629,487** interpolated values changed in **1,004** recordings. The single final shift raised 224,730 values by one, 189,976 by two and 19,480 by three. These totals cannot be added to the predictor count. The measurements overlap and use different units. The decoder's fallback of treating shifts above 12 as 9 and filters above 4 as 4 remains unverified on PS2 and was never needed in the sampled blocks.

## 5. Pitch

**Confirmed difference in the disc's calculation · Frequent, small.** The pitch number answers how much of the recording to consume per output frame. [Sony's PITCH description, p. 44](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=44) uses 4,096 for normal speed at 48 kHz. [The voice state](../src/audio/spu.h#L96-L134) and [playback loop](../src/audio/spu.cpp#L481-L504) retain the twelve fractional bits and can advance multiple samples in one frame. The difference begins when [the kit calculates the number](../src/audio/sound_kit.cpp#L48-L59) at [tone start](../src/audio/sound_kit.cpp#L484-L498).

For a 32,000 Hz sound with no tuning, the port rounds `32000 × 4096 / 48000` to **2,731**. The original first rounds down the rate scale to `floor(32000 × 65536 / 48000) = 43690`. It then takes the upper part of `4096 × 43690` after division by 65,536, giving **2,730**. This is the first tone of effects BSE 0/0. At 22,050 Hz in BSE 2/5, the corresponding numbers are 1,882 and 1,881.

**Disc trail.** MODHSYN `0x5BC0–0x5BE8` makes the rate scale. `0x4B10–0x4C10` calls through `0xA860` and the LIBSD import at `0xBD64`, multiplies the result by that scale and drops the low 16 bits. LIBSD `0x3BD0–0x3CE0` uses semitone and fine tables at `0x54C0` and `0x54D8`. Compare [PS2SDK's tables](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/libsd/src/freesd.c#L74-L100) and [sceSdNote2Pitch](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/libsd/src/freesd.c#L621-L669). For the observed range I combined signed transpose and fine tuning in units of 1/128 semitone, normalized the remainder to 0–127, took the high 16 bits of the table product, rounded the octave shift, then applied the truncated rate scale. The actual disc tables supplied the values.

| Source rate | Recording entries, including MIDI | Stored effect starts | Different starting pitch |
|---:|---:|---:|---:|
| 22,050 Hz | 19 | 68 | 42 |
| 22,056 Hz | 1 | 2 | 2 |
| 32,000 Hz | 52 | 796 | 596 |
| 33,075 Hz | 1 | 2 | 0 |
| 44,100 Hz | 1,185 | 1,920 | 118 |
| **Total** | **1,258** | **2,788** | **758** |

These are initial settings at neutral controls, including the tone's tuning, before slides, vibrato or loop repetition. **757** results were one step higher in the port and **one** was two steps higher. The greatest relative difference was 0.9751 cents at BSE 7/3, tone 773, with 1,776 versus 1,775. A semitone is 100 cents. Of the 758 differences, 716 involve neither a pitch oscillator nor a slide for that tone. This makes them useful for checking a later correction independently of moving pitch.

## 6. Volume and placement

### Effect strength and stereo balance

**Confirmed intermediate rounding difference.** The port multiplies three continuous fractions for sequence volume, trigger strength and tone volume, scaled by `127 × 127 / 16384`. The neutral, full-strength result agrees with the kit's `0x3F01`. With quieter settings the order matters. MODSESQ `0x0BB0–0x0C40` and `0x1D98–0x1DD4` use integer divisions between stages. With the shipped neutral outer settings the effective strength is `floor(trigger × sequence volume / 127)`. MODHSYN `0x59F0`, `0x4E5C–0x4E90` and `0x4C80` then set voice volume. See [the port's gain and routing](../src/audio/sound_kit.cpp#L494-L503) and [per-frame scaling](../src/audio/spu.cpp#L453-L474).

For BSE 0/0, tone 0, trigger strength 30 and sequence volume 90 give **21** in the kit. The port uses **21.2598**. At tone volume 30 that is **630 versus 637.8** in register units before later controls. Across the 2,788 stored starts, 1,438 have at least one reduced factor. Sequence volume is reduced in 114 sequences covering 357 starts. **250** of those starts lose a fraction at this specific division. Tone volume and trigger strength are below 127 in 1,331 and 1,330 starts respectively. Those sets overlap.

All sequence pans are centered. Tone settings move 19 starts to the left and 17 to the right. The centered voice is full on both channels. For off-center tones MODHSYN `0x5134–0x52C8` quantizes the quieter side to steps of 1/128, using the distance from center over 63. [The port](../src/audio/sound_kit.cpp#L48-L53) uses a continuous fraction with divisor 64 on one side and 63 on the other. For pan 54 the quiet side is `floor(53 × 128 / 63) / 128 = 0.83594` versus `54/64 = 0.84375`. The module can reverse a channel's polarity. I found no need to infer reversed polarity from the observed ordinary pan range of 24–104.

### Stream fades and pan

The translated game's setters at EE `0x005612D0–0x00561358` constrain volume to −999 through 0 and pan to −15 through +15. The outgoing path at `0x0055FC24` and `0x0055FDF4–0x0055FEB4` selects whole-number controls. All 1,000 entries starting at `0x007A8450` matched `floor(256 × 10^(volume / 200))` indexed by the magnitude of the negative volume. The first zero is **−482**, or −48.2 dB. [The current bridge](../src/system/cri.cpp#L289-L310) passes roughly **0.00389** there. A fade can therefore retain a quiet signal after the original control reaches zero.

For pan, CRI_ADXI `0x27E4–0x2980` and `0x5274–0x52B0` use integer tables and bounded channel settings. The 31 entries at `0xD310` follow the cosine scaled by 255 and rounded down. Center gives 180. There is further processing including the table at `0xD38C`. [The mixer](../src/audio/mixer.cpp#L78-L92) computes floating-point sine and cosine, about 0.70711 each at center, then [multiplies samples directly](../src/audio/mixer.cpp#L351-L366). The broad pan shape agrees. The port skips the integer control steps. A table entry alone does not establish the final analog gain or prove that the runs used a specific fade setting.

### Master and channel multiplication

The game's update at EE `0x00108BE0–0x00108BF0` sends 127 to both master channels. SKSOUND `0x0370–0x0444` and `0x0A64–0x0C94`, [the bound calls](../src/system/sound.cpp#L99-L135) and [the service notes](iop_services.md#L175-L178) account for master `0x3FFF` and effect level 60 becoming 15,480. [The native kit](../src/audio/sound_kit.cpp#L359-L374) remembers master changes during mute, restores them on unmute and divides the effect return by 32,768. It treats maximum master as exactly 1.

On the [physical volume probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#mixing), I compared the 125 active voice values with the dry left and right rings at decompressed offsets 144,432 and 145,456. Multiplying by twice the register values `0x3FFF` and `0x1234` and shifting down by 15 matched **125/125 on each side** of the SCPH-30001. The SCPH-70011 differed at 79 left and 20 right positions, each by one code. At maximum this measured rule uses 32,766/32,768. [The float mixer](../src/audio/mixer.cpp#L511-L521) retains fractions through several stages. This is a small, distinct issue from the large peaks in section 1.

## 7. Voice choice and Hall

### Effect routing is mostly right

**Disc routing confirmed. Core restrictions missing.** Sony distinguishes [which voices enter each mix](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=50) from [which mixes reach the output](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=51). MODHSYN `0x5D5C–0x5FA8` supports the low four bits used by [the tone reader](../src/audio/sound_kit.cpp#L125-L138) and [the trigger](../src/audio/sound_kit.cpp#L499-L503). Bits 0 and 1 are direct left and right, bits 2 and 3 send left and right to the effect. The code copies sends before turning off the dry channel. That ordering matters for echo-only sounds.

| Tone routing byte | Stored starts | Meaning for this game |
|---|---:|---|
| `03` | 2,033 | Direct stereo |
| `1F` | 683 | Direct stereo plus Hall, one core allowed |
| `1C` | 45 | Hall only, one core allowed |
| `2F` | 25 | Direct stereo plus Hall, the other core allowed |
| `0F` | 1 | Direct stereo plus Hall, no such restriction |
| `13` | 1 | Direct stereo, one core allowed |

There are **754 wet starts** and **754 core-restricted starts**, with different membership. COMSE 2/32 tone 127 is wet and unrestricted. `SKILL/085.SE` 0/0 tone 8 is dry and restricted. COMSE 0/0 tone 1 is a useful wet-only example.

Sony's two cores each have 24 voices. MODHSYN `0x725C–0x72EC`, `0x88E0–0x8968`, `0x8CF8–0x8E40` and masks at `0xC230` confine some requests to one group before choosing a free or replaceable voice. [VoiceStart](../src/audio/spu.h#L96-L110) drops those eligibility bits. [The allocator](../src/audio/spu.cpp#L361-L405) uses one set of 48. It favors a released voice, then lower priority and lower envelope, treats attacking voices as loud and protects higher priorities. All shipped effect tones have priority 10. Exact tie breaking, including which attacks count as new, remains open.

If 24 eligible positions are busy and 24 in the other group are idle, the port can keep a sound the kit would need to replace or refuse. The observed peak was nine voices, with no replacements. That limits this particular risk in these runs. It does not remove the difference in echo routing at low voice counts.

### The preset matches, the stereo processing differs

The runs ended with MMIX `0x0FC0` and `0x0FCC`. Reading them against [Sony's bit assignments](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=51) and [the measured paths](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#mixing) gives direct and wet voices on both cores, direct local stream input, and core 0 entering core 1 directly. These settings alone do not send streamed dialogue through Hall. The game selects `0x105`, meaning Hall plus clear. See [PS2SDK effect constants](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/common/include/libsd-common.h#L50-L63) and [the preset and offset conversion](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/libsd/src/effect.c#L25-L99).

All 16 packed Hall words at LIBSD `0x4F38` match that preset. [The port's parameters](../src/audio/spu.cpp#L193-L226) use the corresponding offsets in groups of four, a [22,256-position delay store](../src/audio/spu.h#L136-L150), two reflection paths including a crossed one, four delayed contributions and two final echo-shaping stages. The 39 coefficients used when halving and restoring the rate include the current sample. The duplicated history permits a continuous read across a wrap. The absolute coefficient sum stays below 65,536, consistent with the widened output multiply.

Three differences remain.

1. **Two independent effects become one.** [The routing bridge](../src/system/sound.cpp#L41-L48) takes the second core's settings and [the synthesizer](../src/audio/spu.h#L177-L193) has one Hall history. For equal settings at small signals a shared linear effect can be close. Different gains, clipping, feedback rounding and independent resets can change the result.
2. **Both sides run together.** [The native effect](../src/audio/spu.cpp#L227-L255) updates both channels on even phases and moves the cursor after both. [PS2 measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#reverb) show alternating channels, with a cursor change between their turns. This affects echoes that travel across channels. The native four delayed products also share a final shift. The measured model shifts each product. The absolute first side depends on when the test started, as [the experimenters explain](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/discoveries.md#L4696-L4702).
3. **Disabling freezes the tail.** [Effect control](../src/audio/spu.cpp#L432-L442) can explicitly clear history, which is appropriate for a clear request. [Rendering](../src/audio/spu.cpp#L507-L514) skips the whole effect when disabled. The measured hardware write-enable bit leaves existing echoes readable while inhibiting new writes. The last 1,024-word write-disabled probe at byte 222,356 still contained 534 and 518 nonzero words respectively, with a peak of only three codes. A kit operation may also change the return level or clear the effect. Check that sequence before predicting an audible stale tail in the game.

**Independent phase check.** I took the first delay-only [probe](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/scripts/iop-probe#L853-L942) at output byte 156,760, aligned to its wet input and verified identical left and right input samples. I used the source's filter coefficients, the probe's simple delay and volume settings and both possible alternating phases. For each side I compared 66 consecutive samples, offsets 6 through 71 after twice the sum of its half-rate delays (20 or 30, plus 10 and 12). Opposite phases gave the better fit on both machines.

| Unit | Largest left/right error in codes, preferred phases | Largest error if each side takes the opposite phase |
|---|---:|---:|
| SCPH-30001 | 1 / 1 | 12 / 6 |
| SCPH-70011 | 3 / 2 | 11 / 7 |

This isolates the alternating timing with a simple pulse response. The actual game's full Hall decay has yet to be measured against a console.

## 8. Timing and expression

### The clock and the kit's timer

**Clock conversion verified. Event precision differs from the original scheduling model.** [AudioSystem](../src/audio/audio_system.h#L12-L25) constructs the mixer before the kit, begins in virtual mode, advances sequences to the requested time, then renders or publishes the time. [Mixer constants](../src/audio/mixer.h#L27-L37) divide the [294,912,000 Hz EE clock](https://psi-rockin.github.io/ps2tek/) by [48,000 Hz](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=11). There are exactly 6,144 cycles per stereo frame. Integer division floors a timestamp within a frame. Fractional cycles do not accumulate a rounding error because each update starts from the absolute clock. All three main runs produced precisely the expected integer frame count.

[The event calculation](../src/audio/sound_kit.cpp#L61-L75) avoids a large intermediate multiplication, keeps fractional time across MIDI tempo changes and uses 48 frames per effect tick on this disc. [The scheduler](../src/audio/sound_kit.cpp#L449-L466) takes the earliest event, ordering simultaneous sequences by track and handle, then processes same-time events within the sequence. A virtual render covers the interval up to, and excluding, its target. An event exactly at that target applies to the next frame. This is consistent within the PC clock.

SKSOUND's default timer is 4,167 microseconds, about 200 output frames. MODSESQ `0x07F4–0x08BC` establishes intervals, and `0x1B74–0x1D2C` services due events across the handle slots. An exact millisecond timestamp in the file does not imply that a PS2 voice starts at that instant. On the default periodic service, a due event can wait nearly one more tick. In **31 sequences**, some event times fall between ideal 200-frame boundaries, including **81 stored starts**. BSE 2/21 starts at 0, 60 and 120 ms. The COMSE 0/10 jump repeats at 70 ms intervals. Even a grid-aligned event can be offset by the player's starting phase. The default, phase, any override and the instant the kit commits changes to voices need separate checks. The 81 starts identify where to look. No console lateness was measured for them.

### Slides, vibrato and tremolo

A slide changes pitch in one direction. Vibrato repeatedly moves pitch up and down. Tremolo repeatedly changes loudness.

- [The effect event reader](../src/audio/sound_kit.cpp#L259-L303) and [its player](../src/audio/sound_kit.cpp#L507-L568) understand all 34 stored slides. Parameter 14 goes up (25 cases) and 15 goes down (nine). Durations are 600, 1,000, 1,500 or 1,600 ms. MODSESQ `0x1168`, MODHSYN `0x25A4`, `0xAF78–0xB030` and `0xAED8–0xAF48` convert cents to integer units of 1/128 semitone and use a timer step count. The count is the whole part of `milliseconds × 256 / timer units`, less one step and with a minimum of one. [The port](../src/audio/spu.cpp#L350-L359) instead derives a per-frame ratio from the already rounded pitch and [updates it every audio frame](../src/audio/spu.cpp#L481-L488). A smooth glide can end close to the right pitch while taking a different path there. BSE 3/3 has three downward slides of 400 cents over one second, beginning at staggered times.
- **110 tones in 28 files** use oscillation. Sixty use pitch alone, 43 loudness alone and seven both. [Parsing](../src/audio/sound_kit.cpp#L123-L139) retains signed depth for both halves of the wave, period, fade and start flags. In those tones I found no random wave, delayed start, nonzero initial phase, velocity-dependent depth or release-only start. One has a fade. Omitting those unused modes is low risk for this image.
- [The oscillator](../src/audio/spu.cpp#L140-L168) and [application to voices](../src/audio/spu.cpp#L337-L343) follow the main saw, triangle and square shapes and the approximate 240 Hz update. MODHSYN `0xA068`, `0x9A4C`, `0x4A24` and `0x4C80` are the relevant paths. The module uses a 200-entry sine table with interpolation at `0xA1C8–0xA1E4` and `0x99A4–0x9A14`. The PC uses a mathematical sine for **20 tones**. The PC also schedules [200-frame intervals](../src/audio/spu.h#L62-L80) from each key start, converts milliseconds with a fixed 1,066 timer units and applies a floating-point pitch ratio. The exact phase of the first update, table rounding and last fade step remain unverified in a game scene.

### Envelopes

An envelope controls how a sound rises, falls, holds and fades after release. [The two words and state](../src/audio/spu.h#L33-L60) and [the four phases](../src/audio/spu.cpp#L59-L134) agree with [Sony's ADSR fields](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=45) on mode, direction, rate and sustain level. The code waits for the rate counter, rounds exponential decreases downward and slows exponential rises above `0x6000`. For faster rates it reduces the amount per step, at the transition it changes both amount and wait, and for slower rates it increases the wait. That distinction is supported by [measured envelope behavior](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#the-envelope). A rule that says simply to wait four times longer is incomplete.

- Across all 2,791 effect tones the sustain level field is 15 and the sustain rate is the slowest descending linear setting. Decay is 15 for 2,787 tones and 13 for four. **2,347** share the pair `80FF / 5FCB`. The only release rates are 9 and 11–15. These common cases deserve more weight than arbitrary register combinations.
- The archived fast attack reaches 14,336, 28,672, 32,767 and then 16,383 in the section 4 setup. The slow sustain setting shows no movement in a 200-sample watch. This agrees over that interval. [The hold rule](../src/audio/spu.cpp#L59-L70) treats certain slowest encodings as stopped forever. A short observation cannot distinguish a very slow step from a permanent hold.
- Both archived units report a brief negative release level when a fast linear release at rate 0 falls from 16,383 through −1 to zero. [The code clamps immediately](../src/audio/spu.cpp#L114-L130). That is a register-level discrepancy in the probe. Rate 0 is absent from the shipped effect tones, and the reading alone cannot establish a negative audible sample. This is a low priority.

## 9. Bank and sequence handling

### What the disc contains

The counts here come from an independent, bounded walk of the disc tables and event lengths. A stored start counts the instruction once, regardless of looping. “Tones” includes valid records with no start, and “recordings” counts entries that several tones may share.

| Effects bank | Recordings | Tones | Sequences | Stored starts | Releases | Slides | Modulated tones |
|---|---:|---:|---:|---:|---:|---:|---:|
| COMSE | 53 | 191 | 105 | 191 | 18 | 0 | 0 |
| Effects BSE | 53 | 842 | 264 | 842 | 76 | 19 | 14 |
| TEST | 6 | 6 | 3 | 6 | 0 | 0 | 0 |
| 464 skill files | 1,130 | 1,752 | 927 | 1,749 | 173 | 15 | 96 |
| **Total** | **1,242** | **2,791** | **1,299** | **2,788** | **267** | **34** | **110** |

**Good coverage of the shipped format.** [Generic chunk and offset handling](../src/audio/sound_kit.cpp#L15-L46) checks bounds, uses highest index plus one, preserves absent entries and finds the next larger offset to bound a record. [The bank parser](../src/audio/sound_kit.cpp#L83-L197) uses the HD length, BD size, aligned recording offsets, sample rates, signed tuning, priority, routing and two envelope words. Compare [PS2SDK's format definitions](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/sdhd/include/sdhd.h), [its bank reader](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/sdhd/src/sdhd.c#L167-L235) and [VGMTrans's Sony bank structures](https://github.com/vgmtrans/vgmtrans/blob/8978a6014976504c3e83f4497fafbe38a4052c43/src/main/formats/SonyPS2/SonyPS2InstrSet.h). The game's own Setb records and MODHSYN `0x86F4` and `0x59F0` settle the effect-specific details.

Every populated tone set has an eight-byte header, 50-byte records, low index zero and a matching upper index. The parser derives count from available bytes and assumes that stride. It would misread another layout, but this assumption holds across these files. Every tone's velocity curve and group/limit fields are zero. Recording flags are read into [VagEntry](../src/audio/sound_kit.h#L16-L35), while playback follows the actual block flags. The six flagged loop entries agree. The section 2 anomaly is a genuine mismatch even though all container records fit their tables.

[Sequence parsing](../src/audio/sound_kit.cpp#L199-L247) correctly treats nested offsets as relative to the sequence chunk. All checked chunk and set defaults are neutral at 127 volume, center pan 64 and resolution 1,000. Every effect sequence has resolution 1,000. Reading only the per-sequence controls is justified for these files. The separate data copy and copied tone fields allow the original header storage to be freed.

**Event results.** The four-byte limit on [variable-length time values](../src/audio/sound_kit.cpp#L249-L257) suffices. All 1,299 instruction streams reached the expected end exactly. Every trigger resolved to a valid tone and recording. Every release or slide referred to an earlier start. The release's extra value was zero in all 267 cases. No raw sequence repeated the same started tone before expanding the loop. [The event state](../src/audio/sound_kit.h#L90-L126) and [execution loop](../src/audio/sound_kit.cpp#L507-L568) match the observed forms.

Only COMSE 0/10 uses loop instructions. Its marker and counted jump use ID 1, target offset 17 relative to the sequence header, form 1 targeting the opcode after its time value, and 22 repeats. This gives 23 passes over two starts, **46 starts** there and **2,832** across all effects after expansion. MODSESQ `0x13EC` and [the existing COMSE checks](../src/diagnostics/run_selftest_audio.cpp#L1150-L1205) support this interpretation. Eight loop slots, the alternate target form and endless-loop handling are not challenged by this corpus. Zero-time bad jumps have checks, but this is no general claim of safety for arbitrary malformed files.

### Lifetime and handles

[The kit](../src/audio/sound_kit.h#L128-L184) stores eight banks, 16 sequence data slots, eight tracks and 32 handles per track. [Replacement and deletion](../src/audio/sound_kit.cpp#L311-L358) parse a replacement before discarding the old one, leave a failed replacement intact and stop further instructions for deleted data. The wrapper selects the requested IDs and checks the loaded parts. [Handle selection](../src/audio/sound_kit.cpp#L376-L429) wraps around after the last candidate and checks occupancy on that track. A separate serial identifies each start, so reusing a handle does not release an earlier tail.

- **Ordinary end is correct.** MODSESQ `0x1960–0x197C` and `0x1BC0–0x1C58` distinguish running out of instructions from releasing voices. [Normal finish and detach](../src/audio/sound_kit.cpp#L432-L447) leave the sound playing. **789** sequences reach their end instruction at time zero. Releasing every voice then would silence many short effects. SKSESQ `0x0B44`, SKHSYNTH `0x0C5C` and MODHSYN `0x06A8` also matter when disposing of headers and players.
- **Explicit stop is distinct.** [The wrapper](../src/system/sound.cpp#L293-L341) checks the player's status, advances time, and [releases by serial](../src/audio/spu.cpp#L407-L421). It maintains the shared search counter even after a missing sequence. The existing [wrapper checks](../src/diagnostics/run_selftest_audio.cpp#L1566-L1589) cover the unusual −102, −302 and −304 cases. None of the three main runs issued an explicit sequence stop. The number reported as ended counts natural finishes, including parser failures, and excludes some forced removals.
- **Operation 7 is incomplete.** SKSESQ `0x0CFC–0x0FB4` passes 1 for this start form versus 257 for the ordinary form. MODSESQ `0x21F8–0x2484` and its end path use bit `0x100` for automatic handle release. The native wrapper starts both identically and the kit always frees on finish. It cannot report a retained but ended handle. I found no demonstrated use of operation 7 in play. See [the game's sound wrapper map](platform-bindings.tsv#L136-L147).

### The separate MIDI bank

`SOUND/BSE` is distinct from `SOUND/SPU/BSE`. It has **one program, 29 splits, 29 single-layer sample sets, 29 samples and 16 recording entries**. Sample volume is 100 and priority 10 throughout. [The structures](../src/audio/sound_kit.h#L37-L88) and [selection code](../src/audio/sound_kit.cpp#L570-L614) follow the program, key and velocity ranges down to a sample. [Channel controls](../src/audio/spu.cpp#L328-L348) also update active voices. The same continuous pitch and volume approximations apply here. The MIDI path does not preserve a separate wet route in the voice start.

I walked all **17** sequences separately, following Sony's compressed status and time rules. All use division 480. There are 59 starts, 59 one-byte key releases, 17 program selections, 17 control changes (all channel volume), 17 tempo events and 17 track ends. I counted 46 uses of a carried status and 35 suppressed time fields. [The decoder](../src/audio/sound_kit.cpp#L616-L705) handles that vocabulary. Compare [the VGMTrans event reader](https://github.com/vgmtrans/vgmtrans/blob/8978a6014976504c3e83f4497fafbe38a4052c43/src/main/formats/SonyPS2/SonyPS2Seq.cpp#L55-L106) and [PS2SDK's SQ reader](https://github.com/ps2dev/ps2sdk/blob/88b94d2e9f33ac94eaa78cff827dcd7b7502bb8c/iop/sound/sdsq/src/sdsq.c#L243-L353). Other controller meanings, pressure, pan changes and pitch bends receive little or no validation from these recordings.

The kit can exercise this format directly in [the self-test](../src/diagnostics/run_selftest_audio.cpp#L1104-L1145). [The loaded-module inventory](iop_services.md#L30-L38) and [project requirements](../DESIGN.txt#L457-L465) describe the game's effect-only player path. All three runs reported zero MIDI notes. The presence of MIDI data and drivers on the disc alone does not show the game uses them.

## 10. Streams and movies

### Music, speech and rate conversion

**The two rate paths match the disc's ordinary conversions.** I checked 20-byte ADX headers of the standalone files and indexed members of 366 AFS archives, using member bounds and big-endian ADX lengths. The result agrees with [the project inventory](audio_streams.tsv). Compare [vgmstream's ADX fields](https://github.com/vgmstream/vgmstream/blob/cd98dc3337de202a7bf641a3e6e718546f1ecb99/src/meta/adx.c#L57-L73) and [FFmpeg's ADX header handling](https://github.com/FFmpeg/FFmpeg/blob/af5a59b3094dc1e465d28855bc825e39bf2202c3/libavcodec/adxdec.c#L37-L83). Both are format references. Original game behavior comes from the EE and CRI_ADXI on this disc.

| Location | 24 kHz mono | 24 kHz stereo | 48 kHz mono | 48 kHz stereo | Total |
|---|---:|---:|---:|---:|---:|
| BGM.CVM, standalone | 0 | 109 | 0 | 114 | 223 |
| DATA.CVM, standalone | 62 | 313 | 0 | 3 | 378 |
| DATA.CVM, AFS entries | 12,171 | 0 | 25 | 0 | 12,196 |
| **Outside movies** | **12,233** | **422** | **25** | **117** | **12,797** |
| Movie openings, separately | 0 | 0 | 0 | 41 | 41 |

The 12,797 count is exhausted **before** adding movies. Of those streams, 12,655 are 24 kHz and 142 are 48 kHz. I found encoding 3, 18-byte blocks per channel and four-bit data in the headers. Thirty standalone files use ADX version 3. The rest use version 4. The end-to-end sound of individual recordings was outside this header check.

CRI_ADXI `0x9650–0x96CC` selects the equal-rate copy at `0xA2CC` or the double-rate path at `0xA3BC`. The latter starts with a pending zero and zero history. The inner and leftover loops at `0xA418–0xA444` and `0xA6E0–0xA770` alternate an integer midpoint and a source value, carrying state over an odd output boundary. With inputs `a, b` the beginning is `0, floor(a/2), a, floor((a+b)/2)`. For negative odd sums this rounds downward. [The mixer](../src/audio/mixer.cpp#L317-L375) yields exactly this pattern at 24 kHz and copies integer-aligned samples at 48 kHz before gain. [The existing known-answer check](../src/diagnostics/run_selftest_audio.cpp#L213-L224) includes both signs. A forced flush resets history and fraction. The last midpoint, a stopped stream with no following input and an in-place rate change are separate boundary cases. The generalized converter for other rates has no such source on this disc.

The 24 kHz path deliberately smooths high frequencies. Applying the synthesizer's Gaussian filter to speech or replacing this simple doubling with a different PC resampler would depart from the disc driver. [Sony's input path](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=28) and [physical input-buffer measurements](https://github.com/ooPo/project-emotion/blob/507df8e6cfcbb328970047b2caea01a4a98786fb/docs/hardware/spu2-hardware.md#autodma) support treating the already mixed stream differently from compressed effect voices. The direct native handoff leaves the original driver's block latency and final integer summation unverified.

### Movies

I followed MPEG packet lengths through the first 256 KiB of each of **42** SFD files, reading packet headers and initial ADX fields. **41** showed one stereo 48 kHz audio ID. Their first audio and video presentation timestamps agreed. `SOUND/P3CT003.SFD` had no audio there. The distinct `SFD/P3CT003.SFD` does have audio. The [movie inventory](movies.tsv) agrees. These are opening checks, with separate whole-movie counts below. They cannot rule out every later timing discontinuity or a new stream ID deep in a movie.

**35** of the 41 ADX lengths end partway through a 32-sample block. [The decoder bridge](../src/media/movie.cpp#L334-L365) limits the last frame to the declared length, interleaves the channels and timestamps the blocks from the cumulative sample count. [FFmpeg's decoder contract](https://ffmpeg.org/doxygen/trunk/group__lavc__decoding.html) explains how completed frames reach this code. Four full plays in the runs matched the declared sample-frame counts exactly.

| Movie under `SFD/` | Disc declaration | Run report |
|---|---:|---:|
| `GAME_START.SFD` | 1,249,249 | 1,249,249 |
| `P3CT001_01.SFD` | 11,131,131 | 11,131,131 |
| `P3FCT001.SFD` | 5,077,072 | 5,077,072 |
| `P3FCT002.SFD` | 6,838,832 | 6,838,832 |

[The movie player](../src/system/movie.cpp#L199-L255) advances by picture time, queues up to 250 ms ahead and marks a completed track. [The drain step](../src/system/movie.cpp#L28-L51) trims elapsed samples. [The mixer](../src/audio/mixer.cpp#L95-L130) receives interleaved 16-bit pairs, separates the channels, configures stereo left and right, flushes a format change and distinguishes end from close. Natural end allows queued sound to finish. Close discards through the recorded write boundary.

**Open sync risk.** Once queued, blocks carry no individual presentation timestamp into the mixer. They concatenate at the stream's playback position. If a block should begin after a gap, the mixer has no independent way to put that gap back. The count above is decoded length. It cannot prove that every decoded frame played at the right instant, especially across a skipped picture, interruption, loop or device drift. No movie-slot starvation was reported.

**Surround option remains unverified.** [The design](../DESIGN.txt#L473-L477) expects CRI's Dolby Pro Logic II encoding to stay in translated code. [The PL2ENC version stamp](library_stamps.tsv#L13) at EE `0x007A8408` has references without a direct entry path. [PS2RNA setup](../src/system/cri.cpp#L94-L108) establishes stereo output. A stereo pair can already carry encoded surround. Two output channels therefore establish neither success nor absence of that option. The three scripts provide no controlled option-on versus option-off comparison. No independent encoder belongs in the mixer on the basis of this evidence.

## 11. Live playback

The PS2 has a sound clock and a game processor. Windows adds an independently paced audio device. [The port's live timing policy](audio_rules.md#L28-L54) deliberately allows streams to respond promptly while effects follow a published game clock. The cases here are established by following the code. Their frequency on a user's PC is unmeasured. Muted virtual runs cannot settle them.

### The clock can wait while the sound advances

**Material risk to long notes, stops and echo tails.** [The public clock contract](../src/audio/mixer.h#L161-L175) and [AudioSystem](../src/audio/audio_system.h#L18-L25) keep the position of commands within published game time. [The live loop](../src/audio/mixer.cpp#L486-L524) can render more audio frames than it advances that position.

Suppose the output requests 128 frames, the game has published exactly the current position, and the next command is still in the future. The position advances **zero**, yet the stream and synthesizer render **128** frames. The voice can progress about 2.67 ms through its recording and envelope. Repeating this while the game stalls can allow a sound to finish before its scheduled release. During catch-up the reverse can happen. [The time correction](../src/audio/mixer.cpp#L432-L451) can skip command time and later apply overdue starts together, without aging each newly created voice by the missed interval. The clock variable alone cannot show that the sounds kept their spacing.

There is also a narrow ordering window. The renderer collects commands **before** acquiring the latest published time. If the producer posts a command and publishes a later time between those steps, the renderer can advance using the new time with its old queue view. A command due inside the current chunk can then be applied at the next check, up to 128 frames later in an ordinary chunk. This is a scheduling case even though the underlying ring uses proper one-producer, one-consumer publication.

### Replacing a bank can change a queued sound

[One 16-byte block](../src/audio/spu.h#L25-L28) is read or written atomically on the target platform. [Uploads](../src/audio/spu.cpp#L15-L28) check bounds and preserve neighboring bytes on partial writes. [Block reads](../src/audio/spu.cpp#L306-L326) check end, alignment and backing storage. These are useful protections. They make an individual block consistent, without pinning a whole recording to one version.

[The transfer function](../src/system/sound.cpp#L140-L154) advances time, posts a stop for overlapping byte ranges and then overwrites the data. [Live posting](../src/audio/mixer.cpp#L38-L62) changes the stop's time to zero. [The stop](../src/audio/spu.cpp#L423-L435) examines only active voices. A previously queued start still waiting for its nonzero time can survive the stop, then begin using replacement bytes under the old pitch and envelope. A currently sounding voice could also read a new block before the stop is collected. In headless runs advancement first renders the preceding interval. Stopping overlapping sounds outright is itself a deliberate simplification documented under [A-KIT-MEMORY](audio_rules.md#L298-L306). Sony also [warns about overwriting active waveform data](https://manuals.plus/m/1531ae3887986eb7f5bb768bb4e714a9bc0adf9d2d75d83fda6344a2f0875475.pdf#page=12).

The [2 MiB backing store](../src/system/iop_sif.cpp#L127-L128) has the documented capacity of [the PS2 sound memory](https://www.psdevwiki.com/ps2/index.php/SPU2). It serves as native bank storage. The runs recorded 312–316 transfers each. Their totals do not establish a harmful overlap. A useful later comparison would follow one old start, one overlapping upload and the next start in their actual order. Block integrity and the identity of the recording that should play are separate questions.

### Stream buffering, resynchronization and counters

- **Correct ordinary cases.** [Twenty slots](../src/audio/mixer.h#L27-L37) reserve 0–15 for PS2RNA and 16–19 for movie players. There are 65,536 source samples per channel, about 1.37 seconds at 48 kHz or 2.73 at 24 kHz. [The writer](../src/audio/mixer.cpp#L65-L76) tags each sample with its position. [The reader](../src/audio/mixer.cpp#L317-L375) checks those tags, advances both stereo channels together, skips overwritten samples together and keeps the prior value for interpolation. [Flush, pause and close](../src/audio/mixer.cpp#L251-L285) have distinct effects. Holding a stream does not consume it. Captured write positions keep later writes available after a flush.
- **What a zero counter means.** An underrun is recorded when a previously supplied, unfinished channel first has no sample available. Initial emptiness, an ended stream and some overwritten-tag failures can yield silence without a new underrun. A stereo interruption can count twice, once for each channel. An overrun counts a recovery action, regardless of the number of lost frames. The counters measure events. They cannot tell how long silence lasted or detect every gap a listener might hear.
- **Clock drift.** [The correction loop](../src/audio/mixer.cpp#L455-L484) compares the first channel's position with the game's consumption estimate over windows of about four seconds, taking the first average as a reference. It ignores offsets within two milliseconds and spreads a one-source-sample correction over 64 output frames after a 960-frame pause. At most `48000 / (960 + 64) = 46.875` source samples per second can be corrected this way. That is about **0.098% at 48 kHz** and **0.195% at 24 kHz**. Existing documentation gives only the first percentage. The same fractional stepping works at both shipped rates. The initial reference can retain a startup offset, and movie slots lack the PS2RNA feedback counter.
- **Device gaps.** [The live timing constants](../src/audio/mixer.cpp#L12-L20) allow larger skips after a device falls about 100 ms behind. The stream skip is limited by the least available channel. The gap branch clears the current averaging window but keeps the earlier reference and any correction already owed. How this sounds after a real device change is open. The [existing simulated-device checks](../src/diagnostics/run_selftest_audio.cpp#L343-L450) exercise drift of 500 parts per million and interruptions. They do not compare a sustained effect, a replacement bank and a long movie together against a physical device.

### Command ordering under pressure

[The command ring](../src/audio/mixer.h#L47-L98) publishes a written slot before making it visible. [The renderer](../src/audio/mixer.cpp#L393-L413) sorts available events by time and then submission order. [The command handlers](../src/audio/mixer.cpp#L169-L315) carry voice owner and tone, slide duration, controls, master changes, reverb gain, clear and stop commands. At the same timestamp the original order is preserved among events with that timestamp. In live mode stream commands and range stops are explicitly made immediate. Master, reverb and voice commands keep their time. This can move a fade or mute relative to a stream start. Immediate commands are exempt from the late count.

Two capacity edges deserve lower priority. When 8,192 accepted live commands are outstanding, more are dropped and counted. A dropped stop can leave a loop running. In virtual mode a full incoming ring triggers a drain and can enlarge the pending storage. If that pending storage is already filled solely with future commands and a newly queued earlier event arrives without filling the incoming ring, collection has no room to see it before the first pending event. The normal game scheduler posts due events in order. I found no occurrence in these scripts. The public low-level `post` also checks only some stream command kinds for a bad slot. The normal typed entry points validate their slots. This last point concerns defensive bounds, with no observed game failure.

## 12. Diagnostics

[The statistics and output routines](../src/audio/mixer.cpp#L378-L391) count stereo frames and measure the larger absolute channel for peak. [The JSON writer](../src/audio/mixer.cpp#L571-L603) divides summed energy by both channels for RMS, a measure of average signal strength. A frame is counted as sounding if either channel exceeds 0.001, or −60 dB relative to full scale. Quieter audio can still exist. The report distinguishes samples pushed per channel from elapsed stereo frames. It should be read after rendering has stopped or on the virtual owner, as [the API specifies](../src/audio/mixer.h#L216-L242).

- [WAV output](../src/audio/mixer.cpp#L631-L654) writes ordinary little-endian 16-bit stereo PCM with four bytes per frame and checks rate, channel pairing and RIFF length. [The fingerprint](../src/audio/mixer.cpp#L547-L569) uses the same sample conversion and the requested half-open time range. They support repeatability checks. Both discard over-range information described in section 1.
- [Render setup](../src/audio/mixer.cpp#L29-L34) preallocates scratch space. The ordinary inner render loop has no explicit allocation, file I/O or logging. [Optional headless capture](../src/audio/mixer.h#L219-L229) reserves two minutes and [grows its vector](../src/audio/mixer.cpp#L527-L544) beyond that. Virtual queue pressure can allocate too. The claim in the header that neither path allocates is accurate for the inner callback, overly broad for all of `advance_to`. This distinction matters for performance recordings.
- [MixerThread](../src/audio/mixer.cpp#L611-L625) creates its buffer before processing, renders in 64–2,048-frame blocks and relies on a blocking sink to pace it and eventually return before shutdown. Disabling virtual mode alone does not enable the live clock. The regular player uses the [SDL pull path](../src/ui/audio_device.cpp#L104-L130). I found no evidence that this secondary thread explains the measured game peaks.

## Game runs and reproduction

I used the existing Windows release tool dated 26 December 2026, after the last source change under `src/audio` (`9d3bda6`). I did not build a new executable or change any test. The runs were muted, headless, at the original aspect ratio and scale. Tartarus used a copy of the local seed on the scratch card. The table describes three distinct play paths, excluding repeated prefixes and verification reruns.

| Measurement | The Journey | The Answer | Tartarus walk |
|---|---:|---:|---:|
| Presents | 37,100 | 37,100 | 4,600 |
| EE cycles | 367,030,331,965 | 367,059,852,656 | 47,183,483,043 |
| Virtual seconds | 1,244.542 | 1,244.642 | 159.992 |
| Stereo frames | 59,738,009 | 59,742,814 | 7,679,603 |
| Peak before capture | 0.984756 | 2.035874 | 0.707960 |
| RMS across the run | 0.106810 | 0.125367 | 0.063191 |
| Sequence starts / natural ends | 191 / 191 | 143 / 143 | 32 / 32 |
| Voice starts / releases | 347 / 12 | 273 / 28 | 51 / 0 |
| Most simultaneous voices | 4 | 9 | 4 |
| Sound transfers / banks created | 312 / 2 | 316 / 5 | 312 / 2 |
| PS2RNA handles created | 49 | 237 | 1 |
| PS2RNA samples consumed, as reported | 28,494,012 | 26,179,528 | 2,090,887 |
| Movie starts / pictures given | 5 / 10,722 | 4 / 7,772 | 1 / 82 |

All three returned success. Each reported **zero** missing tones, unknown events, stolen voices, late commands, dropped commands, mixer underruns, mixer overruns and PS2RNA samples missed. None exercised an explicit sequence stop or a MIDI note in play. There were 671 voice starts in total. They can include the same sound many times. These runs do not cover every chapter, every battle skill, a full memory-card lifecycle or a physical audio device.

### Repeat the measurements

From PowerShell at `D:\fes-recompilation`, the tool invocation is `D:\fes-recompilation\build\release\p3fes-tool.exe run` followed by one row's arguments. Each normal run writes [the tool's standard report format](../src/audio/mixer.cpp#L581-L603) into `data/local/reports/run.json`. A subsequent run replaces that file. These measurements are recorded here because the previous local report was restored after the audit.

| Purpose | Arguments after `run` |
|---|---|
| 76 existing checks | `--selftest audio` |
| The Journey | `--headless --input data/local/input/journey_to_lobby.txt --frames 37100 --seconds 600` |
| The Answer | `--headless --input data/local/input/answer_text.txt --frames 37100 --seconds 600` |
| Peak boundary | Same Answer input with `--frames 26040` and then `--frames 26041`, each with `--seconds 300` |
| Tartarus | `--headless --input data/local/input/tartarus_walk.txt --frames 4600 --card-seed data/local/cards/user-20261209 --seconds 180` |

The first 12 hexadecimal digits of the local input SHA-256 values are `69662aa45895` for The Journey, `bb9e9080f0ad` for The Answer and `2fad33d0c9f4` for Tartarus. These identify the exact local scripts without including their contents or the save. The timeout is a host safety limit. The displayed times come from virtual EE cycles.

### What the 76 passing checks establish

The [decoder and envelope cases](../src/diagnostics/run_selftest_audio.cpp#L56-L176), [stream checks](../src/diagnostics/run_selftest_audio.cpp#L194-L341), [synthetic tone cases](../src/diagnostics/run_selftest_audio.cpp#L716-L946), [disc bank checks](../src/diagnostics/run_selftest_audio.cpp#L990-L1205) and [translated wrapper checks](../src/diagnostics/run_selftest_audio.cpp#L1516-L1589) establish that the release tool behaves as its examples expect. Several examples encode the current rounding or accept an approximate amplitude. The timing cases check repetition and relative spacing. They do not contain a hardware-derived first-sample position, tests of every packed skill or an isolated, overdriven two-core mix. This explains the clean self-test alongside the differences above.

### Corrections to the research record

These observations describe the notes as they stood at the audited revision. The follow-up updated the audio, service and movie notes.

| Existing description | More precise reading |
|---|---|
| [F-VAGI and F-SETB](audio_rules.md#L191-L219) | Five recording rates occur. Only 1,458 of 2,791 effect tones have volume 127. The volume field has 12 different values. |
| [Three-bank event comment](../src/audio/sound_kit.h#L90-L103) | The count of 372 covers the three loose effect banks. The skill files add 927. |
| [A-VAG, A-ADSR and A-INTERP](audio_rules.md#L112-L144) | Separate the PS1 conventions from measured PS2 behavior. Keep the machine model next to the expected rounding and envelope results. |
| [A-KIT-TIME](audio_rules.md#L293-L297) and [A-LIVE](audio_rules.md#L30-L54) | Exact virtual timestamps and a periodically serviced sound kit give different guarantees. Live command time and voice progress can also diverge. |
| [Project movie count](../DESIGN.txt#L81-L85), [older dual-path example](movies.md#L52-L59) and [current inventory](movies.tsv) | The opening packet checks and current inventory support one audio stream in `SFD/P3CT003.SFD` and none in `SOUND/P3CT003.SFD`. The older four-stream example and range up to nine should be treated as stale. |
| [Command posting comment](../src/audio/mixer.h#L153-L159) | A full virtual ring drains into pending storage at the current position. [The implementation](../src/audio/mixer.cpp#L51-L61) does not advance to the submitted command's future time. |

## Priorities identified by the original audit

1. **Resolve loudness before changing global gains.** Use the repeatable Answer interval to establish the order and limits of stream, voice, Hall and master mixing. Keep an unclipped measurement as well as the final listening signal.
2. **Confirm `19D.SE` in an actual battle.** Check the requested sequence, registered size, early stop or replacement, then compare the tail. Preserve safe uploaded-data bounds.
3. **Choose a documented PS2 reference unit.** Compare onset, end, prediction, interpolation and the envelope separately on that unit. Keep results for the second model so a genuine hardware difference is not mistaken for a regression.
4. **Use the game's integer controls.** The fixed-pitch and centered-gain examples in sections 5 and 6 are especially easy to isolate. Then check timed slides, oscillators, core selection and the stereo Hall return.
5. **Compare sustained sounds in live play.** Exercise a device stall, bank replacement and movie transition with the same inputs as a virtual run. Track which recording played and for how long, along with the existing command and underrun counts.

The strongest remaining evidence gap is a synchronized capture of this game's output on an identified PS2. Published hardware tests settle several individual operations. They cannot by themselves certify the final sound of either campaign.
