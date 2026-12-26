// p3fes: the game (DESIGN.txt sections 9 to 11). The window, the settings and the game itself; p3fes-tool is the
// headless one. Options:
//   (none)                   play
//   --install                the installer's window (also shown when the game files are missing)
//     --source <iso>           start with this disc image instead of asking for one
//     --target <folder>        copy the image there instead of into "Shin Megami Tensei - Persona 3 FES" (the
//                              headless steps are skipped: for tests)
//     --copy-only              only copy and show the progress (no checks, no steps)
//     --install-screenshot <png>  with --exit-when-done: a picture of the finished window
//     --exit-when-done         close the window when the install ends; the exit code says how it went
//   --smoke-test <seconds>   open a window (never fullscreen, muted), run for that many host seconds and save the
//                            last back buffer to data/local/screenshots/play_smoke.png. The report in
//                            data/local/reports/p3fes_smoke_test.json includes launch to first frame in milliseconds.
//                            Exit with 0, or 1 if the game stopped or the window did not show its picture.
//   --user <folder>          keep settings and memory cards there instead of data/user
//   --smoke-overlay <tab>    with --smoke-test: open the settings at tab 0-9 (Game files ... Advanced) for the screenshot
//   --smoke-captures         with --smoke-test of 8 seconds or more: take the F9 and F10 captures at second 1.
//                            --smoke-captures-at <seconds> takes them later. Allow 6 more seconds for the captures.
//   --smoke-restart <seconds> with --smoke-test: restart the game at that second, as the settings' Restart game does
//   --mute                   the audio device runs at volume 0

#include <cstdio>
#include <cstdlib>
#include <print>
#include <string_view>

#include <windows.h>
#include <shellapi.h>

#include "ui/app.h"

namespace {

// Explorer launches have no console. Keep an existing terminal's diagnostics and any redirected streams.
void connect_output() {
    if (_fileno(stdout) >= 0 && _fileno(stderr) >= 0) return;
    const bool console = AttachConsole(ATTACH_PARENT_PROCESS) || (IsDebuggerPresent() && AllocConsole());
    // std::println can throw on a stream with no backing handle.
    const char* output = console ? "CONOUT$" : "NUL";
    if (_fileno(stdout) < 0) std::freopen(output, "w", stdout);
    if (_fileno(stderr) < 0) std::freopen(output, "w", stderr);
}

constexpr const char* kUsage =
    R"(usage: p3fes [--install [--source <iso>] [--target <folder>] [--copy-only] [--exit-when-done]]
              [--smoke-test <seconds> [--smoke-overlay <tab>]] [--user <folder>] [--mute]
Without options it starts the game. F1 opens the settings, F9 captures the next frame, F10 five seconds of performance.
)";

} // namespace

// Preserve non-ASCII paths in the arguments: main()'s own are in the ANSI code page.
#ifdef P3FES_PLAYER
int wmain(int argc, wchar_t** wide) {
#else
int main() {
    int argc = 0;
    wchar_t** const wide = CommandLineToArgvW(GetCommandLineW(), &argc);
#endif
    std::vector<std::string> args;
    std::vector<const char*> argv;
    args.reserve(argc);
    for (int i = 0; wide && i < argc; ++i) argv.push_back(args.emplace_back(p3fes::display(wide[i])).c_str());
    argc = static_cast<int>(argv.size());
    using namespace p3fes;
    connect_output();
    ui::AppOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto value = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::println(stderr, "error: {} needs a value\n{}", name, kUsage);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--install")
            options.install = true;
        else if (arg == "--source")
            options.install_source = utf8_path(value("--source"));
        else if (arg == "--target")
            options.install_target = utf8_path(value("--target"));
        else if (arg == "--install-screenshot")
            options.install_screenshot = utf8_path(value("--install-screenshot"));
        else if (arg == "--copy-only")
            options.install_copy_only = true;
        else if (arg == "--exit-when-done")
            options.install_exit_when_done = true;
        else if (arg == "--smoke-test") {
            options.smoke_seconds = std::atof(value("--smoke-test")), options.mute = true;
            if (options.smoke_seconds <= 0) {
                std::println(stderr, "error: --smoke-test wants a number of seconds above 0");
                return 2;
            }
        } else if (arg == "--smoke-overlay")
            options.smoke_overlay_tab = std::atoi(value("--smoke-overlay"));
        else if (arg == "--smoke-captures")
            options.smoke_captures = true;
        else if (arg == "--smoke-captures-at")
            options.smoke_captures_at = std::atof(value("--smoke-captures-at"));
        else if (arg == "--smoke-restart")
            options.smoke_restart_at = std::atof(value("--smoke-restart"));
        else if (arg == "--user")
            options.user_directory = utf8_path(value("--user"));
        else if (arg == "--mute")
            options.mute = true;
        else if (arg == "--help" || arg == "-h") {
            std::println("{}", kUsage);
            return 0;
        } else {
            std::println(stderr, "error: unknown option {}\n{}", arg, kUsage);
            return 2;
        }
    }
    try {
        ui::App app(options);
        return app.run();
    } catch (const std::exception& e) {
        std::println(stderr, "error: {}", e.what());
        return 3;
    }
}
