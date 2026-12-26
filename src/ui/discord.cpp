#include "ui/discord.h"

#include <windows.h>

#include "common/json.h"
#include "common/json_read.h"

namespace p3fes::ui {
namespace {

// https://docs.discord.com/developers/topics/rpc
constexpr char kDiscordAppId[] = "1586432403990253580";
constexpr char kDiscordName[] = "New Moon";
constexpr char kDiscordDetails[] = "Persona 3 FES Recompilation";
constexpr char kDiscordIcon[] = "https://raw.githubusercontent.com/timftw21/p3fes-recompilation/main/resources/p3fes.png";
constexpr u64 kRetryMs = 10000;
enum DiscordOpcode : u32 { kHandshake = 0, kFrame = 1, kPing = 3, kPong = 4 };

} // namespace

DiscordPresence::~DiscordPresence() { clear(); }

bool DiscordPresence::connect() {
    for (int i = 0; i < 10; ++i) {
        const auto name = std::format(LR"(\\?\pipe\discord-ipc-{})", i);
        const auto pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                      SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) continue;
        // Never wait for a busy or unresponsive desktop client on the game's event loop.
        DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
        if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
            CloseHandle(pipe);
            continue;
        }
        pipe_ = pipe;
        JsonWriter hello;
        hello.begin_object().field("v", 1).field("client_id", kDiscordAppId).end_object();
        return send(kHandshake, hello.text());
    }
    return false;
}

void DiscordPresence::disconnect() {
    if (pipe_) CloseHandle(pipe_);
    pipe_ = nullptr;
    ready_ = false;
    incoming_.clear();
}

// One little-endian opcode and length, then exactly that many bytes of payload.
bool DiscordPresence::send(u32 opcode, std::string_view body) {
    const u32 header[] = {opcode, static_cast<u32>(body.size())};
    std::string packet(reinterpret_cast<const char*>(header), sizeof(header));
    packet.append(body);
    DWORD written = 0;
    return WriteFile(pipe_, packet.data(), static_cast<DWORD>(packet.size()), &written, nullptr) && written == packet.size();
}

bool DiscordPresence::receive(s64 started) {
    char bytes[8192];
    DWORD count = 0;
    if (!ReadFile(pipe_, bytes, sizeof(bytes), &count, nullptr)) return GetLastError() == ERROR_NO_DATA;
    if (!count) return false;
    incoming_.append(bytes, count);
    // Pipe reads may split a frame, or return several at once.
    size_t offset = 0;
    while (incoming_.size() - offset >= 8) {
        const auto* header = reinterpret_cast<const u8*>(incoming_.data() + offset);
        const auto opcode = load<u32>(header), size = load<u32>(header + 4);
        if (size > 64 * 1024) return false;
        if (incoming_.size() - offset < 8 + size) break;
        const std::string_view body(incoming_.data() + offset + 8, size);
        if (opcode == kPing) {
            if (!send(kPong, body)) return false;
        } else if (opcode == kFrame) {
            JsonValue message;
            std::string error;
            if (!json_parse(body, message, error) || !message.is_object()) return false;
            const auto event = message.string_or("evt");
            if (event == "ERROR") return false;
            if (!ready_ && event == "READY" && message.string_or("cmd") == "DISPATCH") {
                if (!activity(started)) return false;
                ready_ = true;
            }
        } else if (opcode != kPong) { // CLOSE or an unknown opcode
            return false;
        }
        offset += 8 + size;
    }
    incoming_.erase(0, offset);
    return true;
}

bool DiscordPresence::activity(s64 started) {
    JsonWriter request;
    request.begin_object().field("cmd", "SET_ACTIVITY").field("nonce", std::to_string(++nonce_));
    request.key("args").begin_object().field("pid", GetCurrentProcessId()).key("activity");
    if (!started) {
        request.null();
    } else {
        request.begin_object().field("type", 0).field("name", kDiscordName).field("details", kDiscordDetails);
        request.key("timestamps").begin_object().field("start", started).end_object();
        request.key("assets").begin_object().field("large_image", kDiscordIcon).field("large_text", kDiscordName).end_object();
        request.end_object();
    }
    request.end_object().end_object();
    return send(kFrame, request.text());
}

void DiscordPresence::update(s64 started) {
    const u64 now = GetTickCount64();
    if (!pipe_) {
        if (now < retry_at_) return;
        retry_at_ = now + kRetryMs;
        if (!connect()) disconnect();
        return;
    }
    if (!receive(started) || (!ready_ && now >= retry_at_)) {
        disconnect();
        retry_at_ = now + kRetryMs;
    }
}

void DiscordPresence::clear() {
    if (ready_) activity(0);
    disconnect();
    retry_at_ = 0;
}

} // namespace p3fes::ui
