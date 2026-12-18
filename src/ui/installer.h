#pragma once
// The installer's window (DESIGN.txt section 11): `p3fes --install`, also shown when the game files are missing, and
// opened by Install.cmd after it builds. p3fes-tool stays headless (AGENTS.md item 8), so the window is here: an ISO
// picker (SDL3's file dialog), a copy into "Shin Megami Tensei - Persona 3 FES\" with progress and a SHA-256 check,
// and the headless steps (selftest, extract, census, recompile --stage all) run as child processes with progress.
// Every failure is explained in plain words: the wrong region, the wrong game, a bad dump, no room.

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/file.h"

struct SDL_Window;

namespace p3fes::ui {

class ImGuiHost;

struct InstallerOptions {
    fs::path root;          // the project folder
    fs::path target_folder; // where the disc image is copied (default: the game folder under root)
    fs::path source;        // --source: start with this image, without the file dialog
    bool run_steps = true;  // the headless steps (false for a --target elsewhere)
    bool copy_only = false; // --copy-only: skip the identity checks and the steps (a test of the copy)
    bool exit_when_done = false;
    fs::path screenshot; // --install-screenshot: a PNG of the window when it finishes (with exit_when_done)
    std::string reason;  // why the installer opened ("the game files are missing")
};

struct InstallerStep {
    std::string name;
    enum class State { Waiting, Running, Done, Failed } state = State::Waiting;
    std::string detail;
};

class Installer {
public:
    Installer(SDL_Window* window, InstallerOptions options);
    ~Installer();
    // Runs the window until it is closed (or finished, with exit_when_done). Returns 0 when the install completed,
    // 1 when it did not.
    int run();

private:
    struct Shared;
    void worker(fs::path source);
    bool check_source(const fs::path& source, std::string& problem);
    bool copy_image(const fs::path& source, fs::path& installed, std::string& problem);
    bool run_tool(const std::vector<std::string>& arguments, std::string& problem);
    void set_step(size_t index, InstallerStep::State state, std::string detail = {});
    void draw(ImGuiHost& host);
    void pick_file(bool folder = false);

    SDL_Window* window_;
    InstallerOptions options_;
    std::mutex mutex_;
    std::vector<InstallerStep> steps_;
    std::string status_, problem_;
    std::atomic<double> progress_{0};
    std::atomic<bool> working_{false}, finished_{false}, succeeded_{false}, cancel_{false};
    std::thread thread_;
    fs::path picked_;
    bool picked_ready_ = false;
    std::atomic<bool> dialog_open_{false};
#ifdef P3FES_PLAYER
    fs::path destination_;
    bool picking_folder_ = false;
#endif
};

} // namespace p3fes::ui
