# Persona 3 FES recompilation

An unofficial native version of the PlayStation 2 game *Shin Megami Tensei: Persona 3 FES* (North America, SLUS-21621) for Windows x64. The game's code is translated to C++ ahead of time, and every system it uses (graphics, sound, movies, input, memory cards, disc access) is reimplemented natively at the software interface the game calls. Nothing emulates PlayStation 2 hardware. [DESIGN.txt](DESIGN.txt) holds the full design.

**There are no downloads.** You build the game yourself from your own copy of the disc. Game files and compiled game code are not distributed here. See [Legal](#legal).

**Early development.** Steps 1 and 2 of the [implementation order](DESIGN.txt) are done: the disc is verified and catalogued in [knowledge/](knowledge/README.md), and the whole executable is translated to C++, builds, and passes its CPU checks. The game does not run yet: a headless run stops at its first kernel call, which step 3 binds.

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

1. Put your `.iso` in `Shin Megami Tensei - Persona 3 FES\`.
2. Run `Install.cmd`. It builds the tools, runs their self-tests, verifies your disc (size and SHA-256; the supported image matches Redump's verified dump) and records what it contains in `knowledge\`.

`build\release\p3fes-tool.exe` runs each step on its own (`selftest`, `verify`, `extract`, `census`, `inspect`). Every command prints JSON and saves it in `data\local\reports\`.

## Translating the game's code

1. Run `build\release\p3fes-tool.exe recompile --stage all`. It writes the translated code to `data\local\generated\` (about a second).
2. Run `Build.cmd` again. It compiles that code into the tool (about a minute).
3. `p3fes-tool run --headless` starts the translated game. For now it stops at the first kernel call.

The CPU checks compare the translated code with independent references. They need [Unicorn 2.1.4](https://github.com/unicorn-engine/unicorn/archive/refs/tags/2.1.4.tar.gz) saved as `data\local\downloads\unicorn-2.1.4.tar.gz`; `third_party\unicorn\build.cmd` checks it and builds it. Then run `p3fes-tool recompile --stage tests`, `Build.cmd`, and `p3fes-tool cpu --unicorn`, `cpu --unicorn-functions`, `cpu --model` and `cpu --mmi`. Unicorn is used by these checks only and is never part of the game.

## License

The project's own code is licensed under the GNU General Public License, version 3 or later ([LICENSE](LICENSE)). Third-party code keeps its own licenses ([THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)).
