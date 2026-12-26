#pragma once

#include <memory>
#include <string>
#include <vector>

#include "common/file.h"

namespace p3fes::ui {

// The overlay sees immutable copies. All pointers returned by rcheevos stay inside the client.
class Achievements {
public:
    struct Entry {
        std::string title, description;
        u32 points;
        bool earned, unsupported;
        std::string badge_url;
    };
    struct Game {
        std::string title;
        std::vector<Entry> entries;
        u32 earned = 0, points = 0, total_points = 0;
    };
    enum class Phase { SignedOut, SigningIn, SavedLoginFailed, Loading, LoadFailed, Ready, SigningOut };
    struct Status {
        Phase phase = Phase::SignedOut;
        std::string player, message;
        std::shared_ptr<const Game> game;
    };
    struct Notice {
        std::string heading, title, detail;
        std::string badge_url{};
        bool unlock = false;
    };
    struct Badge {
        u32 width, height;
        std::vector<u8> rgba;
    };

    Achievements();
    ~Achievements();
    void start(const fs::path& iso, const fs::path& user, const fs::path& cache);
    void frame(bool first); // EE thread, once per original vertical blank, with RAM mapped
    void idle();            // about once a second while no game runs: sends the unlocks still waiting

    Status status() const;
    void sign_in(const char* username, const char* password, bool remember);
    void retry();
    void sign_out();
    bool has_notice() const;
    bool next_notice(Notice& notice);
    // Request once, then transfer the decoded pixels to the overlay when ready. Never waits for I/O.
    std::unique_ptr<Badge> take_badge(const std::string& url, bool priority);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace p3fes::ui
