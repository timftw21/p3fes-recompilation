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
    };

    Achievements();
    ~Achievements();
    void start(const fs::path& iso, const fs::path& user);
    void frame(bool first); // EE thread, once per original vertical blank, with RAM mapped

    Status status() const;
    void sign_in(const char* username, const char* password, bool remember);
    void retry();
    void sign_out();
    bool has_notice() const;
    bool next_notice(Notice& notice);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace p3fes::ui
