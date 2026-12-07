# Persona 3 FES recompilation

An unofficial native version of the PlayStation 2 game *Shin Megami Tensei: Persona 3 FES* (North America, SLUS-21621) for Windows x64. The game's code is translated to C++ ahead of time, and every system it uses (graphics, sound, movies, input, memory cards, disc access) is reimplemented natively at the software interface the game calls. Nothing emulates PlayStation 2 hardware. [DESIGN.txt](DESIGN.txt) holds the full design.

**There are no downloads.** You build the game yourself from your own copy of the disc. Game files and compiled game code are not distributed here. See [Legal](#legal).

**Early development.** Steps 1 to 3 of the [implementation order](DESIGN.txt) are done, and steps 4 and 5 are far enough along that the opening hours of both campaigns run with picture and sound, though not yet faithfully. The disc is verified and catalogued in [knowledge/](knowledge/README.md); the whole executable is translated to C++ and passes its CPU checks; the game runs on a native EE kernel (threads, semaphores, interrupts, a virtual clock with the NTSC display's vertical blanks) with native services in place of the IOP (disc, pads, memory cards, the sound kit, ADX), each binding listed with its evidence in `knowledge/platform-bindings.tsv`.

What works: the logos, the opening and title movies with their sound, the campaign select, the title menu, Config and Load Data, NEW GAME, the name entry, the opening dialogue with the speakers' portraits, and 4/7 in 3D (the dormitory's hallway, the walk to school, the school's entrance, lobby and hallway), framed as in real-hardware footage (`knowledge/references.json`); The Answer reaches its first dialogue. The Direct3D 11 renderer (`src/render/`) draws what the bindings record: the whole GS pixel pipeline in one pixel shader, checked against an exact model (`knowledge/render_rules.md`), RenderWare's 2D drawing with the driver's own blend and alpha-test registers and the Atlus image uploads, and RenderWare's standard 3D pipeline through one vertex shader with a C++ model, with lighting, linear fog, skinned characters in the vertex shader, RenderWare's material effects (light maps, environment maps and UV transforms; `knowledge/vu1_programs.md`) and the protagonist's shadow through RenderWare's immediate mode 3D. The game runs at its own 30 frames a second (a new frame every second vertical blank, as the console's interrupt chain gives it). Sound is one native 48 kHz mixer with a synthesizer for the sound kit's data and ADX streams (`knowledge/audio_rules.md`); Sofdec movies decode with FFmpeg (`knowledge/movies.md`). `p3fes.exe` is the game in a window with input, sound, memory cards, a settings overlay and an installer (see [Playing](#playing)).

Not yet: point and spot lights, the game's own 118 VU1 microprograms one by one, native geometry, part of one school hallway that the game does not draw yet, some dropped sound while streams start, raw memory-card images, and everything past 4/7: full-game parity and performance are step 6. There are no enhancements yet. See [knowledge/README.md](knowledge/README.md) for the findings of each step.

## AI disclosure

Anthropic Claude has assisted with development and research. Results are checked with the project's own diagnostics: known-answer self-tests, deterministic censuses of the disc and its executable, and comparison with independent records such as Redump's.

## Legal

This section describes the project's policy. It is not legal advice, and you are responsible for following the laws where you live.

- **Not affiliated with Atlus or SEGA.** This is an unofficial fan project, not affiliated with, endorsed or sponsored by Atlus Co., Ltd., SEGA Corporation or Sony Interactive Entertainment. *Persona* and *Shin Megami Tensei* are trademarks of Atlus; *PlayStation* is a trademark of Sony Interactive Entertainment. The names appear here only to identify the game this project works with.
- **No game content in this repository.** It holds original source code and factual records about the supported disc, used to verify your copy and work with it: file names, sizes, hashes, addresses and instruction statistics. It contains no game code, graphics, sound, text, movies or system software.
- **You need your own copy.** You must own the game and make the disc image from your own disc. Everything made from it, including the unpacked files in `data\local\` and the compiled game in `build\`, stays on your machine.
- **Nothing made from the game is shared.** A build will contain code translated from the game, so this project never distributes builds, and you should not share yours, your `data\local\` folder or your disc image.
- **No piracy.** Issues and pull requests that ask for, include or link to game files or builds will be closed.
- **Rights holders:** if you have a concern about this repository, please open an issue or contact the owner through GitHub.

## What you need

- Windows 10 or 11, x64, with a CPU that supports x86-64-v3 (AVX2).
- Visual Studio 2022 or newer with the C++ desktop workload (for the MSVC runtime, the Windows SDK and Ninja).
- LLVM/Clang 23 or newer and CMake 3.30 or newer.
- Your disc image of *Shin Megami Tensei: Persona 3 FES* (USA, SLUS-21621), as one `.iso` file.

## Building and checking your disc

1. Run `Install.cmd`. It builds the tools and the game's window, then opens the installer: pick your disc image (or put your `.iso` in `Shin Megami Tensei - Persona 3 FES\` first and it is used without asking). The installer copies it into that folder (the original is never changed), checks it (size, layout and SHA-256; the supported image matches Redump's verified dump), explains in plain words a wrong region, a different game or a bad dump, runs the tools' self-test, extracts the disc, records what it contains in `knowledge\` and translates the game's code. Then `Install.cmd` builds that code into `p3fes.exe`.
2. Run `Play.cmd` to start the game.

`build\release\p3fes-tool.exe` runs each step on its own (`selftest`, `verify`, `extract`, `census`, `inspect`). Every command prints JSON and saves it in `data\local\reports\`.

## Playing

`Play.cmd` starts `build\release\p3fes.exe`. The window is resizable and the game is shown at 4:3, pillarboxed in any window size. The game keeps its own pace on any monitor (59.94 blanks a second, a new frame every second blank); VSync only decides tearing. Settings are saved in `data\user\settings.json`, memory cards are the folders `data\user\memcards\slot1` and `slot2` (one folder per save), and captures go to `data\local\debug\`.

| Keys | |
|---|---|
| F1 | the settings overlay (pauses the game and its sound). On a gamepad: the Guide button, or Back + Start + L1 + R1 together |
| F9 | capture the next frame: its draw list, states and a PNG |
| F10 | capture five seconds of performance: per frame the EE, render and GPU time, hitches, median and 99th percentile |
| F11 or Alt+Enter | toggle windowed and borderless fullscreen |

Default keyboard controls (all remappable in the overlay, with PlayStation labels or positions; a gamepad is mapped by position, south is Cross): Cross X, Circle V, Square Z, Triangle C, L1 Q, R1 E, L2 [, R2 ], L3 F, R3 R, Start Return, Select Backspace, the D-pad on the arrow keys, the left stick on WASD and the right stick on IJKL. Rumble follows what the game asks of the pad, with a strength setting.

The overlay has display (window, borderless or fullscreen, monitor, VSync), system configuration (time zone, date format), enhancements (the Original switch; there are none yet), audio (volume, output device), controls (remapping, labels, rumble, dead zone), memory cards (each slot's saves with their icon.sys titles; import and export `.psu` files, including Persona 3 carry-over saves; raw card images are not supported), game files (what is installed) and an advanced view (pacing and capture buttons). Everything is reachable by keyboard, mouse or gamepad.

`p3fes.exe --smoke-test <seconds>` opens a window (never fullscreen, muted), runs the game that long, writes the last back buffer to `data\local\screenshots\play_smoke.png` and a report with the measured blanks per host second to `data\local\reports\p3fes_smoke_test.json`. `p3fes.exe --help` lists the other options.

## Translating the game's code

1. Run `build\release\p3fes-tool.exe recompile --stage all`. It writes the translated code to `data\local\generated\` (about a second).
2. Run `Build.cmd` again. It compiles that code into the tool (about a minute).
3. `p3fes-tool run --headless` starts the translated game on the native kernel and reports how it ended: a named stop (an unbound kernel call or library function, an IOP call, a hardware access outside a bound function), the threads, interrupt handlers, kernel calls and services' work, the graphics summary and the virtual time. `--frames N` ends the run after the Nth present (the game showing a new display buffer) and reports that frame's summary and the display mode; `--trace-calls` adds the targets of the indirect calls.
4. `p3fes-tool boot --plan` lists, from the executable alone, what stands between the boot path and the first frame: the kernel calls, the IOP calls by server and function number, and the hardware accesses by function, each with its binding status. `p3fes-tool run --selftest threads` checks the scheduler, context switch, interrupts and clock, and `run --selftest services` the native services (the disc's sectors against the image, the pads, the scratch memory card, the sound kit, ADX output, the timers) through the generated thunks, and `run --selftest graphics` the graphics bindings (the virtual display and its presents, the DMAC registers and scratchpad copies, libgraph and libdma, the DMA queue, RenderWare's device functions, the draw list). `recompile --safe-points blocks` builds the diagnostic mode that delivers interrupts at every basic block.
5. `p3fes-tool run --headless` renders every frame offscreen on the GPU (WARP when there is none) and `run --screenshots 1,100,300` or `--screenshot-every 50` (add `last` for the final frame) writes PNGs of the presented display buffer to `data\local\screenshots\`: `frame_000100.png` at 4:3 (640 x 480 for the game's 640 x 448) and `frame_000100_native.png` at 1x. The report's `renderer` block has the draws, state changes, texture uploads and GPU time per frame. `--no-render` skips the renderer, `--warp` forces WARP, `--d3d-debug` turns on the D3D11 debug layer. `--input <file>` drives port 1's DualShock 2 from a script, one command per line (`12 press cross for 3 frames`, `40 hold start`, `50 release all`, `60 stick lx 255`; frame N is the frame the Nth present shows; `src/system/input_script.h` has the grammar), and `--stop-on-opaque` ends the run at the first transfer of GS packets that nothing is bound for, naming the function that sent it. `run --selftest render` also writes a test card to `data\local\screenshots\render_testcard.png`.

The CPU checks compare the translated code with independent references. They need [Unicorn 2.1.4](https://github.com/unicorn-engine/unicorn/archive/refs/tags/2.1.4.tar.gz) saved as `data\local\downloads\unicorn-2.1.4.tar.gz`; `third_party\unicorn\build.cmd` checks it and builds it. Then run `p3fes-tool recompile --stage tests`, `Build.cmd`, and `p3fes-tool cpu --unicorn`, `cpu --unicorn-functions`, `cpu --model` and `cpu --mmi`. Unicorn is used by these checks only and is never part of the game.

## License

The project's own code is licensed under the GNU General Public License, version 3 or later ([LICENSE](LICENSE)). Third-party code keeps its own licenses ([THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)).
