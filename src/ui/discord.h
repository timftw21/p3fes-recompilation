#pragma once

#include <atomic>
#include <string>

#include "common/bytes.h"

namespace p3fes::ui {

// Only the main thread talks to Discord. The overlay reads the connection status.
class DiscordPresence {
public:
    ~DiscordPresence();
    void update(s64 started);
    void clear();
    bool connected() const { return ready_.load(); }

private:
    bool connect();
    void disconnect();
    bool send(u32 opcode, std::string_view body);
    bool receive(s64 started);
    bool activity(s64 started); // zero clears the activity

    void* pipe_ = nullptr;
    std::atomic<bool> ready_{false};
    std::string incoming_;
    u64 retry_at_ = 0, nonce_ = 0;
};

} // namespace p3fes::ui
