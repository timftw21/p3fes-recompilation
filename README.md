<p align="center">
  <img src="resources/p3fes.png" alt="New Moon project icon, a yellow-green crescent moon over the dark disc of the rest of the moon" width="128">
</p>

<h1 align="center">New Moon</h1>

<p align="center">
  <strong>An unofficial Shin Megami Tensei: Persona 3 FES recompilation</strong>
</p>

<p align="center">
  <em>From the creator of the <a href="https://github.com/timftw21/switchTTYD-recompilation">Paper Mario: The Thousand-Year Door</a>, <a href="https://github.com/timftw21/burnout2-recompilation">Burnout 2</a>, <a href="https://github.com/timftw21/scoobymm-recompilation">Scooby-Doo! Mystery Mayhem</a> and <a href="https://github.com/timftw21/smbd-recompilation">Super Monkey Ball Deluxe</a> recompilations.</em>
</p>

New Moon is an unofficial native version of the PlayStation 2 game *Shin Megami Tensei: Persona 3 FES* (North America, SLUS-21621) for Windows x64. It aims for accurate gameplay and the original presentation, with optional enhancements. <i>The game's code is translated to C++ ahead of time, and everything it uses (graphics, sound, movies, input, memory cards, disc access) is reimplemented natively where the game calls it. Nothing emulates PlayStation 2 hardware</i>.

**[Download New Moon Setup for Windows x64](https://github.com/timftw21/p3fes-recompilation/releases/latest/download/NewMoonSetup.exe)** · [Installation instructions](#offline-setup-windows-x64) · [Release notes](https://github.com/timftw21/p3fes-recompilation/releases/latest)

New Moon Setup builds the game offline from your own disc image. The installer contains the project runtime and compiler. All game code and assets come from your copy of the game. See [Legal](#legal).

**Early development.** Testing has reached April 26 in The Journey and the opening scenes of The Answer. Most of both campaigns remains untested. Expect bugs, missing effects and stops.

## What's new in v0.5.0

- **Higher frame rates.** Menus, calendar changes, battle effects and Shuffle Time animate more smoothly. Mitsuru's head no longer snaps back when she finishes speaking at the Tartarus entrance.
- **Performance.** In 144 fps tests, fewer frames ran late at the school gate and on the [city map](knowledge/frame_rate.md#april-25-and-26-at-144-fps). On the same trip across the map, that count fell from 28 to 5 out of 1,560 frames. The game still defaults to 29.97 fps.
- **Widescreen.** HP and SP gauges show the correct amounts. Shop and Velvet Room menus, battle markers and Persona level-up numbers stay aligned. The Dark Hour fade covers the full screen at the Tartarus entrance.
- **[Sound](knowledge/audio_accuracy_audit.md#results-after-the-fixes).** Pitch and volume changes start on time, reverb more closely matches the PS2, and two skill sound effects now play to the end. A loud passage in The Answer no longer clips.
- **[Movies](knowledge/cpu_media_accuracy_audit.md#results-after-the-fixes).** Colors and shading more closely match the PS2. Sound and picture now share a clock when a movie starts or loops.
- **Anti-aliasing.** Choose **Off**, **FXAA**, **MSAA 4x** or **MSAA 8x** under **F1 → Enhancements**. If you previously enabled both FXAA and MSAA, New Moon keeps your MSAA level.

## Screenshots

<p align="center">
  <a href="resources/screenshots/title-screen.jpg"><img src="resources/screenshots/title-screen.jpg" alt="Persona 3 FES title screen" width="49%"></a>
  <a href="resources/screenshots/yukari-dialogue.jpg"><img src="resources/screenshots/yukari-dialogue.jpg" alt="Yukari talking about the archery club in the dorm lounge" width="49%"></a>
  <br>
  <a href="resources/screenshots/dorm-entrance.jpg"><img src="resources/screenshots/dorm-entrance.jpg" alt="The protagonist outside the dorm entrance in the evening" width="49%"></a>
  <a href="resources/screenshots/tartarus-battle.jpg"><img src="resources/screenshots/tartarus-battle.jpg" alt="The party facing a Shadow in Tartarus with the Skill command selected" width="49%"></a>
</p>

## AI disclosure

Anthropic Claude has assisted with development and research. Changes are checked using known-answer self-tests, deterministic censuses of the disc and its executable, CPU checks against the Unicorn reference emulator and exact C++ models, scripted headless runs with image and audio fingerprints, and comparison with footage from real hardware. Those checks establish specific results, rather than complete game compatibility.

## Legal

This section describes the project's policy. It is not legal advice, and you are responsible for following the laws where you live.

- **Not affiliated with Atlus, SEGA or Sony.** This is an unofficial fan project, not affiliated with, endorsed or sponsored by Atlus Co., Ltd., SEGA Corporation or Sony Interactive Entertainment. *Persona* and *Shin Megami Tensei* are trademarks of Atlus; *PlayStation* is a trademark of Sony Interactive Entertainment. Their names appear here only to identify the game this project works with. *New Moon* is this project's own name and not an Atlus product. The project icon is original artwork.
- **No game content in this repository.** It holds original source code, third-party libraries under their own licenses, and factual records about the supported disc, used to verify your copy and work with it. These records are file names, sizes, hashes, addresses and instruction statistics. The repository contains no game code, graphics, sound, text, movies or system software.
- **You need your own copy.** You must own the game and make the disc image from your own disc. Everything made from it, including the unpacked files in `data\local\` and the compiled game in `build\`, stays on your machine.
- **Keep your installation private.** Only the standalone setup file is intended for distribution. The installed folder includes the disc copy, extracted executable and translated game module. Do not share that folder, your disc image or your developer build.
- **No piracy.** Issues and pull requests that ask for, include or link to game files, disc images, BIOS files or builds will be closed. This project does not help anyone obtain the game other than by making an image of a disc they own.
- **Rights holders:** if you have a concern about this repository, please open an issue or contact the owner through GitHub, and it will be addressed promptly.

## Current status

### Known issues

- Some VU1 effects and clipping still need visual checks. The renderer covers the 89 programs available to drawing pipelines. Of the remaining 29, one ends execution and [28 are unused in this build](knowledge/vu1_programs.md#unused-uploads-in-slus-21621).
- Some animations still pause briefly at higher frame rates, and scene changes can cause stutters.
- Some menus and effects may still display incorrectly in widescreen.
- Bugs and stops in parts of the game that have not been played yet.

### What works

- Startup, the logos, the opening and title movies with their sound, the campaign select, the title menu, Config, Load Data, NEW GAME and the name entry. The opening sequence replays after 45 seconds of inactivity on the title and campaign menus.
- Scripted runs of The Journey covered [New Game through April 25](knowledge/frame_rate.md#new-game-through-april-25-at-144-fps) and [continued into April 26](knowledge/frame_rate.md#april-25-and-26-at-144-fps). The route included school, shops, a Social Link, Persona fusion, Shuffle Time and a climb to floor 6 of Tartarus.
- The Answer starts and plays its opening scenes.
- 3D with lighting, fog, skinned characters, RenderWare's material effects (light maps, environment maps and UV transforms) and the protagonist's shadow, checked against footage from real hardware.
- The game uses ambient and directional lights. RenderWare also supports [point lights and spotlights](knowledge/vu1_programs.md#light-usage-in-slus-21621), which this version of the game leaves unused.
- The original 29.97 fps at 4:3 by default, with optional higher frame rates, widescreen, internal resolution scaling, anisotropic filtering and a choice of FXAA or MSAA. Extra frames run the game's movement, animation and drawing code, including held items, menu transitions and the field HUD.
- Sound: one native 48 kHz mixer with a synthesizer for the game's sound kit, ADX music and voices, and the game's Sofdec movies.
- Keyboard and controller input with rebinding and rumble. A controller's round stick gate is mapped onto the DualShock 2's square one, so diagonals run as they do on the console.
- Memory cards as folders, with `.psu` saves and whole 8 MB `.ps2` card images (the PCSX2 format) imported and exported. Card images have not yet been checked against ones made by PCSX2 or a console.
- Frame captures and performance captures for bug reports.

### What still needs work

- Testing the rest of both campaigns.
- The rest of the renderer, including remaining VU1 effects and native geometry.
- Visual and audio comparisons against real-hardware footage across the game.
- Measuring performance in battles and on deeper Tartarus floors.
- Checking higher frame rates and widescreen in more scenes, including battles. See [frame timing and coverage](knowledge/frame_rate.md).
- Linux through Proton, later. Windows comes first.

## Offline setup (Windows x64)

Use Windows 10 or 11 x64 with an AVX2-capable CPU, Direct3D 11 and your own unmodified US Persona 3 FES ISO (SLUS-21621, version 1.00). Allow 5 GB for the installation and another 1 GB of temporary space on the Windows drive.

1. Open `NewMoonSetup.exe` and choose your ISO. The default destination is `%LOCALAPPDATA%\Programs\New Moon`. **Change** lets you select another parent folder. Setup creates a new `New Moon` folder and leaves existing installations alone.
2. Select **Install**. Setup copies the disc, verifies its SHA-256, then translates and compiles the game on this PC. This can take several minutes. No network connection or developer tools are required.
3. Select **Play**. Later, open `p3fes.exe` in the installed folder. Press **F1** for Settings.

The installation is portable. To remove it, close the game and delete its folder. Back up `data\user` first to keep your memory cards and settings.

### Updating from an earlier version

1. Close the game and back up `data\user` from your old installation. If you use mods, back up the `mods` folder too.
2. In Setup, select **Change** and choose a different parent folder so the new installation has its own `New Moon` folder.
3. Before launching the new version, copy the folders you backed up into the new installation at the same paths. Check your saves, settings and mod order before removing the old installation.

If you exported a whole `.ps2` card **before v0.3.0**, export it again from New Moon before using it on a console or emulator. The older export could be erased the first time it is read.

### Building the installer

With the developer tools below and the pinned Windows x64 LLVM 23.1.6 distribution, run `.\Build.cmd windows-setup`. The only release file is `build\setup\release\NewMoonSetup.exe`. No ISO is needed to build it.

The setup preset excludes translated code, generated tests and local performance profiles. [The package list](src/setup/package.cmake) specifies the clean player and import library, project headers, native bindings, SDL, LLVM tools and headers, and notices. Setup builds `p3fes-guest.dll` from the player's verified disc. It keeps the compiler and build inputs under `data\local\compiler` so players can build code mods offline. Intermediate files are removed when the build ends.

## Building the game from source (Windows x64)

### What you need

- **Your own copy of the game:** a disc image of *Shin Megami Tensei: Persona 3 FES* (USA, SLUS-21621, version 1.00), as one `.iso` file made from your own disc. Other versions are refused. The image is checked against [the supported-target record](knowledge/supported_target.json), which matches Redump's verified dump (disc 4125).
- Windows 10 or 11 x64, with a CPU that supports AVX2.
- Visual Studio 2022 or newer, with the **Desktop development with C++** workload (the MSVC runtime and the Windows SDK).
- Clang/LLVM 23 or newer, including `clang-cl` and LLD, on your `PATH`. The LLVM installer offers to add it.
- CMake 3.30 or newer, and Ninja. Visual Studio's CMake tools include both.
- Git.
- A graphics card with Direct3D 11.
- About 10 GB of free disk space, the copy of your disc image included.

### Steps

Clone the repository, then run these from its folder in PowerShell:

```powershell
git clone https://github.com/timftw21/p3fes-recompilation.git
cd p3fes-recompilation
```

1. Run `.\Install.cmd`.
2. When the installer window opens, pick your disc image. If you put your `.iso` in `Shin Megami Tensei - Persona 3 FES\` beforehand, it is used without asking.
3. Double-click `build\release\p3fes.exe` or run `.\Play.cmd` to start the game.

Install.cmd does the following:

1. Builds the tools and the game's window.
2. Copies your disc image into `Shin Megami Tensei - Persona 3 FES\` and checks its size, layout and SHA-256.
3. Unpacks the disc into `data\local\`.
4. Translates the game's code to C++ and compiles it into `p3fes.exe`.

The first build is the longest step. Your original disc image is never modified. If something is wrong, the installer stops and says what in plain words, for example a disc from another region, a different game or a damaged dump.

To update, close the game, pull the new source and run `.\Install.cmd` again. Your memory cards and settings in `data\user\` are kept. If the build fails after an update, delete `data\local\generated\sources.cmake` and run `.\Install.cmd` again.

Windows release builds compile every game function ahead of time and spend most of the optimization time on frequently used functions. The build uses your local benchmark profile if available, or a list of addresses measured during the reference benchmarks. This shortens clean builds at the cost of larger executables and some runtime performance. See [build measurements](knowledge/README.md#build-time).

For full optimization, set `P3FES_FAST_RELEASE` to `OFF` in the `windows-release` CMake cache. Set it back to `ON` to restore the default. This option only affects builds from source. New Moon Setup and code mods keep their own compiler settings.

## Game settings

Press **F1** to open settings, or on a controller the **Guide** button or **Back + Start + L1 + R1** together. The game and its sound keep running while settings are open. The game gets the controls back when they close. Preferences save automatically to `data\user\settings.json`.

New Moon runs the blank part of startup at full speed on both launch and restart. Normal timing begins with the first game picture.

Save your progress before choosing **Restart**. An animated indicator stays on screen until the first new game frame. If code mods need compiling, the restart screen shows their build progress.

- **Game files** shows what is installed.
- **Display** lets you choose the window mode, monitor, vertical sync and Discord Rich Presence. Drag the edge of the window to resize it. The game uses 4:3 by default. Vertical sync limits higher frame rates to the current display's refresh rate.
- **System:** the console's system configuration: the time zone (taken from your computer by default) and the date format.
- Under **Enhancements**, turn off **Original** to change startup and graphics settings. Turning **Original** back on keeps your choices for later.
  - **Skip opening** goes straight to the title screen after the memory card check on the next launch or restart. Story movies and the title screen's idle replay are unchanged.
  - For frame rate, pick a fixed rate or **Match monitor** to follow the display the window is on. F3 shows the measured rate. Movies keep their recorded speed.
  - **Anisotropic filtering** (2x to 16x) keeps floors, walls and other textures clearer at an angle.
  - **Anti-aliasing** offers **Off**, **FXAA**, **MSAA 4x** or **MSAA 8x**. FXAA smooths the whole picture and can soften text. MSAA smooths the edges of 3D models and uses more graphics memory at higher settings.
- **Audio** controls volume and the output device. Enable **Mute on focus loss** to silence the game when you switch away. Your volume returns when you switch back.
- **Controls:** rebind keys, controller buttons and triggers, show PlayStation labels or positions, rumble strength and the stick dead zone.
- **Memory cards:** view, import, export or delete saves, manage whole cards and [transfer original Persona 3 data](#transferring-persona-3-data). An import asks before it replaces a save.
- Under **Achievements**, sign in to [RetroAchievements](https://retroachievements.org/) to earn achievements from the [Persona 3 FES set](https://retroachievements.org/game/2657). Wait for the set to load before playing. The tab lists badges in the website's display order and shows your progress and points. Each unlock plays a short chime as the full-color badge fades in at the top right. The chime follows the volume setting under **Audio**.
- Under **Mods**, enable mod folders and ZIPs, set their load order and review any problems. See [Using mods](#using-mods).
- **Advanced** shows frame pacing details, capture buttons and an achievement notification preview. You can try the badge and sound without signing in.

**Discord Rich Presence** is off by default. Open the Discord desktop app and enable **F1 → Display → Discord → Rich Presence** to show **New Moon** with the status **Persona 3 FES Recompilation**, the project icon and elapsed play time. [Discord's activity settings](https://support.discord.com/hc/en-us/articles/7931156448919-Activity-Sharing-on-Discord-FAQ) control who can see it.

RetroAchievements is optional. [Recompilations support casual mode only](https://docs.retroachievements.org/general/recomps-and-decomps). Hardcore mode and leaderboards are disabled. Signing in shares your game activity with RetroAchievements. If the connection drops, keep the game open and stay signed in until pending unlocks sync.

**Remember me** saves your username and login token in `data\user\retroachievements.dat`, protected by Windows. Your password is never saved. **Sign out** removes the saved login. Report issues specific to New Moon on the [project issue tracker](https://github.com/timftw21/p3fes-recompilation/issues).

Navigate settings by keyboard, mouse or controller. Use the keyboard to enter your login.

## Using mods

1. Download a mod for [Persona 3 FES (US) on GameBanana](https://gamebanana.com/games/8502). Use mods you trust and back up your saves before changing gameplay.
2. Open **F1 → Mods → Open mods folder**. Copy the ZIP straight into `mods` or put the unpacked mod in its own folder. Keep the internal paths intact. For example, a font replacement can be `mods\My Font.zip` with `DATA\FONT\FONT0.FNT` inside it, or `mods\My Font\DATA\FONT\FONT0.FNT`.
3. Click **Refresh**. Each top-level folder or ZIP has one checkbox for all its contents. Enable the mods you want and use the arrows to set their priority. If two mods replace the same file, the one higher on the list wins. Save your game and choose **Restart**.

New Moon reads standard unencrypted ZIPs and unpacks enabled ones into temporary storage. If a download contains several alternative versions, extract just the version you want into its own folder and keep the ZIP outside `mods`.

All mods start disabled. **Disable all** and restart to return to the original files. New Moon stores the list in your settings and leaves your ISO unchanged.

If a mod has conflicts or warnings, they appear under **Current session** after restarting. Disable the affected mod before playing if a required file or script is missing.

- **Game files** can come from Aemulus packages or a built HostFS folder containing `DATA`, `BTL` or `BGM`. Loose replacements can also target files inside Atlus archives and textures inside SPR sprites. New Moon applies Aemulus table patches to the version of each table loaded so far. Files that introduce entirely new disc paths are skipped and listed in the Mods tab.
- **Texture packs** can use the original PCSX2 hash filenames. Put the DDS or PNG files under `texture_override` or `replacements` inside your mod. Use whole-number multiples of the original dimensions. New Moon matches the base texture and palette. Higher internal resolutions show more detail.
- **Code patches** use the US game's `94A82AAA` PNACH files. Keep them in the package's `cheats` folder. The first start with a new combination can take several minutes while New Moon compiles a separate game module. Future starts reuse it. Supported formats include EE byte, short, word, double and byte-string writes, extended writes 0–2 and D/E comparisons on data. All labelled groups in a file are applied, so keep only the ones you want. Conditional instruction changes and emulator plugins are unsupported. Disable incompatible patches if the game fails to start or behaves unexpectedly.
- **Script sources** need [Atlus Script Tools](https://github.com/tge-was-taken/Atlus-Script-Tools/releases/tag/v1.0-1c557a092dd7610829b7215be0f0f5101acf1d72). Put `AtlusScriptCompiler.exe` and its supporting files in `tools\AtlusScriptCompiler` next to the game, or set `P3FES_SCRIPT_COMPILER` to the executable's full path. Mods that add script commands may also need [Aemulus's FES function definitions](https://github.com/TekkaGB/AemulusModManager/blob/master/Libraries/Persona3FES/Modules/Common/Functions.json) in the compiler's matching `Libraries` folder. Precompiled `.bf` and `.bmd` replacements work on their own.

For the [EXP increase pack](https://gamebanana.com/mods/632438), keep just one of the 3×, 5× or 10× patches. They modify the same instructions. [Quick Travel+](https://gamebanana.com/mods/398163) is only partially supported. Its scripts compile with Aemulus's definitions, but its two new sprite files have no original disc entries to replace.

## Controls

Controllers are mapped by position: the bottom face button is **Cross** and the right one is **Circle**. The triggers act as **L2** and **R2**.

| DualShock 2 | Keyboard |
| --- | --- |
| Left stick | W / A / S / D |
| Right stick | I / J / K / L |
| Cross / Circle / Square / Triangle | X / V / Z / C |
| L1 / R1 | Q / E |
| L2 / R2 | [ / ] |
| L3 / R3 | F / R |
| Start / Select | Enter / Backspace |
| D-pad | Arrow keys |
| Open settings | F1 |
| Capture a frame | F9 |
| Record performance | F10 (five seconds) |
| Windowed or borderless fullscreen | F11 or Alt+Enter |

Change bindings in **Controls**.

## Transferring Persona 3 data

Start **The Journey → New Game** and choose to transfer your data. If FES finds no saves, press **F1** while the hint is visible to open **Memory cards**. You can also go to **F1 → Memory cards → Persona 3 transfer** before starting.

- **Import file** accepts a `.psu` save or an 8 MB `.ps2` memory card. Choose **All files** to select a loose save file such as `BASLUS-21569Save0`.
- **Import folder** accepts an extracted save folder or the card folder containing it.

New Moon copies only original US Persona 3 saves into slot 1. Close Settings and select the save in FES to complete the transfer.

## Saves and bug reports

Each memory card is a folder, `data\user\memcards\slot1` and `slot2`, with one folder per save. Settings are in `data\user\settings.json`. **Back up the whole `data\user\` folder.**

If the game stops, its window shows the last frame and names the reason. Include that reason and any guest address or function shown in your issue.

F9 writes a folder to `data\local\debug\` with the frame as `frame.png`, its draw commands and states as `draw_list.json`, and `vertices.bin`. F10 writes `performance_<time>.json` there, with the EE, render and GPU time of every frame. To report a rendering bug, press F9 while it is on screen and attach `frame.png` and `draw_list.json`. To report a slowdown, press F10 while it happens and attach the `.json` file. `vertices.bin` holds the game's own geometry, so never attach it or anything else from `data\local\`.

## Development and credits

The game's MIPS R5900 code is translated ahead of time into native C++23 and compiled with Clang. There is no CPU emulator or interpreter at run time, and nothing emulates the PlayStation 2's hardware. Each system is bound natively where the game calls it:

- The EE kernel's calls are native, with the game's threads scheduled by priority as the console's kernel does.
- Native services stand in for the IOP: disc access, pads, memory cards, the Sony sound kit and CRI's ADX output.
- RenderWare 3.7's PS2 driver is replaced at its device interface, and Atlus's own drawing code where it builds GS packets. The Direct3D 11 renderer draws what they record, with the GS's whole pixel pipeline in one pixel shader, checked against an exact model.
- Every binding is listed with its evidence in [knowledge/platform-bindings.tsv](knowledge/platform-bindings.tsv).

Libraries and references:

- SDL3: the window, controllers, audio output and file dialogs.
- Dear ImGui: the settings and the installer.
- [rcheevos](https://github.com/RetroAchievements/rcheevos) provides RetroAchievements support.
- FFmpeg (an LGPL build): the game's Sofdec movies.
- stb_image loads achievement badges and stb_image_write saves screenshots and captures.
- Direct3D 11 and FXC from the Windows SDK: rendering, with every shader compiled at build time.
- Unicorn: the reference that the translated CPU code is checked against. Each developer builds it locally; it is never part of the game.
- PS2SDK and ps2tek: public documentation of the PlayStation 2's kernel calls and hardware registers, used as research references.

See [DESIGN.txt](DESIGN.txt), the [research notes](knowledge/README.md) and [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) for the requirements, evidence and dependency notices. Disc images, extracted game files, generated game sources, memory cards and local diagnostics are intentionally excluded from this repository.

### Developer tools

`build\release\p3fes-tool.exe` runs every step on its own, headless and without sound. Each command prints JSON, saves it to `data\local\reports\` and exits 0 when it passes, 1 when a check fails.

| Command | What it does |
| --- | --- |
| `selftest`, `verify`, `extract`, `census`, `inspect` | Check the tools, verify the disc, unpack and index it, and inspect the executable |
| `recompile --stage all` | Translate the game's code into `data\local\generated\`. `Build.cmd` then compiles it into the tools and the game |
| `mods --dir <folder>` | Check mod folders and ZIPs, list their replacements and conflicts, and check whether their code patches translate |
| `run --headless --mods <folder> --frames 1800` | Boot the selected folder's packages in alphabetical order, compiling code changes first if necessary. Runs without `--mods` ignore player settings |
| `run --headless` | Run the translated game offscreen and report how it ended. `--frames N`, `--screenshots 1,100,last`, `--input <script>` and `--audio-capture <file.wav>` stop, picture, drive and record it |
| `run --headless --fps 120 --ticks 1200 --frame-audit 1100 --check-timing` | Compare [task timing and motion](knowledge/frame_rate.md) against an original-rate run. Use `--no-render` for quick checks. Input scripts count original ticks at every rate. |
| `run --selftest <name>` | Check the scheduler (`threads`), the native services (`services`), the graphics bindings (`graphics`), the renderer (`render`), the audio (`audio`) and the play parts (`cards`, `input`, `play`) |
| `boot --plan` | List the kernel calls, IOP calls and hardware accesses ahead of the boot path, with their binding status |
| `cpu --model`, `cpu --mmi`, `cpu --unicorn`, `cpu --unicorn-functions` | Check the translated CPU code against exact models and against Unicorn |
| `bench`, `perf` | Benchmark fixed scenes and compare performance captures |

The Unicorn checks need [Unicorn 2.1.4](https://github.com/unicorn-engine/unicorn/archive/refs/tags/2.1.4.tar.gz) saved as `data\local\downloads\unicorn-2.1.4.tar.gz`. Run `third_party\unicorn\build.cmd`, then `p3fes-tool recompile --stage tests` and `Build.cmd`, before the `cpu` commands.

## License

This project's source code is licensed under the [GNU General Public License](LICENSE), version 3 or (at your option) any later version (GPL-3.0-or-later). Third-party components keep their own licenses, listed in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt). The license does not cover Shin Megami Tensei: Persona 3 FES itself or any of its game files, which remain the property of Atlus and are not distributed here.
