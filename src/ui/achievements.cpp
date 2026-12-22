#include "ui/achievements.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>

#include <rc_client.h>
#include <rc_consoles.h>

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#include "cpu/layout.h"
#include "ui/version.h"

namespace p3fes::ui {
namespace {

void wipe(std::string& value) {
    SecureZeroMemory(value.data(), value.size());
    value.clear();
}

// Keep only the login token and username, protected by Windows for this user. Never put either
// into settings, diagnostic reports or the log. The file follows the player's --user directory.
bool save_login(const fs::path& path, const rc_client_user_t& user) {
    std::string plain = std::format("{}\n{}", user.username, user.token);
    DATA_BLOB input{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(plain.data())}, output{};
    const bool ok = CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    wipe(plain);
    if (!ok) return false;
    std::unique_ptr<void, decltype(&LocalFree)> data(output.pbData, LocalFree);
    try {
        write_file(path, {output.pbData, output.cbData});
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool read_login(const fs::path& path, std::string& username, std::string& token) {
    DATA_BLOB output{};
    try {
        InputFile file(path);
        if (!file.size() || file.size() > 16384) return false;
        std::vector<u8> bytes(file.size());
        file.read(0, bytes);
        DATA_BLOB input{static_cast<DWORD>(bytes.size()), bytes.data()};
        if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
            return false;
    } catch (const std::exception&) {
        return false;
    }
    const std::string_view plain(reinterpret_cast<char*>(output.pbData), output.cbData);
    const auto split = plain.find('\n');
    if (split != std::string_view::npos) {
        username = plain.substr(0, split);
        token = plain.substr(split + 1);
    }
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return !username.empty() && !token.empty();
}

using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

// A worker owns its connection. Only API posts can carry credentials. Badge requests are
// anonymous GETs to the media host, with no redirects or cookies on either connection.
class Connection {
public:
    Connection(const std::wstring& agent, const wchar_t* host)
        : session_(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0),
                   WinHttpCloseHandle) {
        if (session_ && WinHttpSetTimeouts(session_.get(), 5000, 5000, 10000, 10000))
            connection_.reset(WinHttpConnect(session_.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    }
    int send(const std::wstring& path, std::string& body, std::string* form = nullptr);

private:
    Internet session_;
    Internet connection_{nullptr, WinHttpCloseHandle};
};

constexpr size_t kMaxBadgeBytes = 256 * 1024;

int Connection::send(const std::wstring& path, std::string& body, std::string* form) {
    constexpr int failed = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
    if (!connection_) return failed;
    Internet request(WinHttpOpenRequest(connection_.get(), form ? L"POST" : L"GET", path.c_str(), nullptr, nullptr,
                                        nullptr, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)))
        return failed;
    const DWORD length = form ? static_cast<DWORD>(form->size()) : 0;
    const auto* headers = form ? L"Content-Type: application/x-www-form-urlencoded\r\n" : nullptr;
    if (!WinHttpSendRequest(request.get(), headers, form ? -1L : 0, form ? form->data() : nullptr, length, length, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        return failed;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                             &status, &size, nullptr)) return failed;
    char chunk[16384];
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), chunk, sizeof(chunk), &read)) return failed;
        if (!read) return static_cast<int>(status);
        body.append(chunk, read);
        SecureZeroMemory(chunk, read);
        if (body.size() > (form ? 16 * 1024 * 1024 : kMaxBadgeBytes)) return RC_API_SERVER_RESPONSE_CLIENT_ERROR;
    }
}

int post(const std::wstring& agent, const std::string& url, std::string& form, std::string& body) {
    constexpr std::string_view host = "https://retroachievements.org";
    if (!url.starts_with("https://retroachievements.org/") || form.empty())
        return RC_API_SERVER_RESPONSE_CLIENT_ERROR;
    Connection api(agent, L"retroachievements.org");
    return api.send(std::wstring(url.begin() + host.size(), url.end()), body, &form);
}

std::string badge_url(const rc_client_achievement_t& achievement, bool earned) {
    char url[512]{};
    const int state = earned ? RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED : RC_CLIENT_ACHIEVEMENT_STATE_ACTIVE;
    if (rc_client_achievement_get_image_url(&achievement, state, url, sizeof(url)) != RC_OK) return {};
    return url;
}

std::unique_ptr<Achievements::Badge> decode_badge(std::span<const u8> png) {
    if (png.empty() || png.size() > kMaxBadgeBytes) return {};
    int w, h, channels;
    if (!stbi_info_from_memory(png.data(), int(png.size()), &w, &h, &channels) || w != h || w > 256) return {};
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &w, &h, &channels, STBI_rgb_alpha),
        stbi_image_free);
    if (!pixels || w != h) return {};
    auto badge = std::make_unique<Achievements::Badge>();
    badge->width = static_cast<u32>(w);
    badge->height = static_cast<u32>(h);
    badge->rgba.assign(pixels.get(), pixels.get() + w * h * 4);
    return badge;
}

// Badge names are shared by players. Only use the service's numeric PNG names as local filenames.
std::unique_ptr<Achievements::Badge> load_badge(const fs::path& cache, const std::string& url,
                                               const std::wstring& agent, std::optional<Connection>& media) {
    constexpr std::string_view prefix = "https://media.retroachievements.org/Badge/";
    if (!url.starts_with(prefix)) return {};
    const auto name = std::string_view(url).substr(prefix.size());
    const auto digits = name.find_first_not_of("0123456789");
    if (digits == 0 || digits > 12 || (name.substr(digits) != ".png" && name.substr(digits) != "_lock.png"))
        return {};
    const auto path = cache / name;
    std::error_code ec;
    if (fs::exists(path, ec)) {
        try {
            InputFile file(path);
            if (file.size() <= kMaxBadgeBytes) {
                std::vector<u8> bytes(file.size());
                file.read(0, bytes);
                if (auto image = decode_badge(bytes)) return image;
            }
        } catch (const std::exception&) {
            // A missing or unreadable cache entry can be fetched again.
        }
    }

    if (!media) media.emplace(agent, L"media.retroachievements.org");
    std::string body;
    const int code = media->send(L"/Badge/" + std::wstring(name.begin(), name.end()), body);
    if (code < 0) media.reset();
    if (code != 200) return {};
    const std::span<const u8> bytes(reinterpret_cast<const u8*>(body.data()), body.size());
    auto image = decode_badge(bytes);
    if (image) {
        try {
            write_file(path, bytes);
        } catch (const std::exception&) {
            // Display the downloaded badge even if the cache is read-only.
        }
    }
    return image;
}

} // namespace

// The worker owns authentication, disc identification and HTTP. Only the original vblank hook
// advances the runtime and can read memory. Neither the UI nor a network wait holds the runtime lock.
struct Achievements::Impl {
    const std::string iso;
    const fs::path login_file;
    std::wstring agent = std::format(L"NewMoon-P3FES/{} (Windows) ", kVersion);
    rc_client_t* client = nullptr;
    std::mutex runtime;
    std::atomic<bool> ticking{false};
    bool in_frame = false, remember = false, saved_login = false;

    std::mutex view;
    Status status;
    std::deque<Notice> notices;
    std::atomic<bool> pending{false};

    using Job = std::move_only_function<void()>;
    std::mutex queue;
    std::condition_variable ready;
    std::deque<Job> jobs;
    bool closing = false;
    std::thread worker;

    // Loading artwork must never delay a session request or an unlock. Only visible rows
    // and notifications request badges. The render thread takes each image once for upload.
    struct BadgeRequest {
        std::unique_ptr<Badge> image;
        std::chrono::steady_clock::time_point retry;
    };
    const fs::path badge_cache;
    std::mutex badge_mutex;
    std::condition_variable_any badge_ready;
    std::unordered_map<std::string, BadgeRequest> badges;
    std::deque<std::string> badge_queue;
    std::jthread badge_worker;

    Impl(const fs::path& image, const fs::path& user, const fs::path& cache)
        : iso(display(image)), login_file(user / "retroachievements.dat"), badge_cache(cache) {
        create_client();
        char clause[64]{};
        rc_client_get_user_agent_clause(client, clause, sizeof(clause));
        agent.append(clause, clause + std::strlen(clause));
        status.phase = Phase::SigningIn;
        badge_worker = std::jthread([this](std::stop_token stop) { fetch_badges(stop); });
        worker = std::thread([this] { run(); });
        enqueue([this] { resume(); });
    }

    void create_client() {
        client = rc_client_create(read, request);
        rc_client_set_hardcore_enabled(client, 0); // recompilations are casual only
        rc_client_set_userdata(client, this);
        rc_client_set_event_handler(client, event);
        rc_client_set_allow_background_memory_reads(client, 0);
    }

    ~Impl() {
        // The EE has joined. Complete outstanding server calls before freeing their callback data.
        badge_worker.request_stop();
        {
            std::lock_guard lock(queue);
            closing = true;
        }
        ready.notify_one();
        worker.join();
        settle_client();
        rc_client_destroy(client);
    }

    // Before a client is let go: unloading its game raises the events still pending, and for the last achievement of a set
    // ("game completed") rcheevos 12.5 then reads the game it has just cleared. A reset raises that event while it is there.
    void settle_client() { rc_client_reset(client); }

    void enqueue(Job job) {
        {
            std::lock_guard lock(queue);
            jobs.push_back(std::move(job));
        }
        ready.notify_one();
    }

    void run() {
        for (;;) {
            std::unique_lock lock(queue);
            ready.wait(lock, [this] { return closing || !jobs.empty(); });
            if (jobs.empty()) return;
            Job job = std::move(jobs.front());
            jobs.pop_front();
            lock.unlock();
            job();
        }
    }

    void fetch_badges(std::stop_token stop) {
        std::optional<Connection> media;
        for (;;) {
            std::unique_lock lock(badge_mutex);
            badge_ready.wait(lock, stop, [this] { return !badge_queue.empty(); });
            if (stop.stop_requested()) return;
            auto url = std::move(badge_queue.front());
            badge_queue.pop_front();
            lock.unlock();
            auto image = load_badge(badge_cache, url, agent, media);
            lock.lock();
            if (auto it = badges.find(url); it != badges.end()) {
                it->second.image = std::move(image);
                it->second.retry = std::chrono::steady_clock::now() + std::chrono::minutes(1);
            }
        }
    }

    std::unique_ptr<Badge> take_badge(const std::string& url, bool priority) {
        using Clock = std::chrono::steady_clock;
        std::lock_guard lock(badge_mutex);
        auto& request = badges[url];
        if (request.image) {
            auto result = std::move(request.image);
            badges.erase(url);
            return result;
        }
        if (request.retry <= Clock::now()) {
            request.retry = Clock::time_point::max();
            if (priority) badge_queue.push_front(url);
            else badge_queue.push_back(url);
            badge_ready.notify_one();
        } else if (priority) {
            const auto it = std::find(badge_queue.begin(), badge_queue.end(), url);
            if (it != badge_queue.end()) std::rotate(badge_queue.begin(), it, it + 1);
        }
        return {};
    }

    static Impl& self(rc_client_t* client) { return *static_cast<Impl*>(rc_client_get_userdata(client)); }

    // RetroAchievements maps the PS2 scratchpad immediately after main RAM. Never follow a
    // game-supplied pointer into another page of the guest window.
    static u32 read(u32 address, u8* buffer, u32 size, rc_client_t* client) {
        if (!self(client).in_frame) return 0;
        if (address < layout::kRamSize) {
            if (size > layout::kRamSize - address) return 0;
        } else {
            const u32 offset = address - layout::kRamSize;
            if (offset >= layout::kScratchpadSize || size > layout::kScratchpadSize - offset) return 0;
            address = layout::kScratchpad + offset;
        }
        std::memcpy(buffer, layout::host_address(address), size);
        return size;
    }

    static void request(const rc_api_request_t* api, rc_client_server_callback_t done, void* context, rc_client_t* c) {
        auto& app = self(c);
        app.enqueue([&app, done, context, url = std::string(api->url),
                     form = std::string(api->post_data ? api->post_data : "")]() mutable {
            std::string body;
            const int code = post(app.agent, url, form, body);
            wipe(form);
            if (code < 0) body = "Could not reach RetroAchievements.";
            const rc_api_server_response_t response{body.c_str(), body.size(), code};
            {
                std::lock_guard lock(app.runtime);
                done(&response, context);
                // With background reads disabled, rc_client queues activation for the next frame.
                if (rc_client_get_load_game_state(app.client) == RC_CLIENT_LOAD_GAME_STATE_STARTING_SESSION)
                    app.ticking = true;
            }
            wipe(body);
        });
    }

    void notify(Notice notice) {
        std::lock_guard lock(view);
        notices.push_back(std::move(notice));
        pending = true;
    }

    void error(Phase phase, const char* message) {
        ticking = false;
        {
            std::lock_guard lock(view);
            status.phase = phase;
            status.message = message;
        }
        notify({"RetroAchievements", message, "Open Achievements in settings to try again."});
    }

    void resume() {
        std::error_code ec;
        if (!fs::exists(login_file, ec) && !ec) {
            std::lock_guard lock(view);
            status = {};
            return;
        }
        std::string username, token;
        if (!read_login(login_file, username, token)) {
            error(Phase::SavedLoginFailed, "Could not read the saved login.");
            return;
        }
        std::lock_guard lock(runtime);
        remember = saved_login = true;
        rc_client_begin_login_with_token(client, username.c_str(), token.c_str(), logged_in, this);
        wipe(token);
    }

    void finish_sign_out() {
        {
            std::lock_guard guard(runtime);
            // An in-flight award can queue one immediate retry. Finish those callbacks before
            // disposing of this client. Delayed retries must never follow a different login.
            {
                std::lock_guard lock(queue);
                if (!jobs.empty()) {
                    jobs.push_back([this] { finish_sign_out(); });
                    return;
                }
            }
            settle_client();
            rc_client_logout(client);
            rc_client_destroy(client);
            create_client();
        }
        std::error_code ec;
        fs::remove(login_file, ec);
        {
            std::lock_guard lock(badge_mutex);
            badge_queue.clear();
            badges.clear();
        }
        std::lock_guard guard(view);
        notices.clear();
        pending = false;
        status = {};
        if (ec) {
            status.phase = Phase::SavedLoginFailed;
            status.message = "Signed out, but Windows could not delete the saved login.";
        }
    }

    static void logged_in(int result, const char*, rc_client_t* c, void* data) {
        auto& app = *static_cast<Impl*>(data);
        const auto* user = rc_client_get_user_info(c);
        if (result != RC_OK || !user) {
            const bool rejected = result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN ||
                                  result == RC_ACCESS_DENIED;
            app.error(app.saved_login ? Phase::SavedLoginFailed : Phase::SignedOut,
                      !rejected ? "Sign-in failed. Check your connection." :
                      app.saved_login ? "Saved login expired. Forget it and sign in again." :
                                        "Sign-in failed. Check your username and password.");
            return;
        }
        if (app.remember && !save_login(app.login_file, *user))
            app.notify({"RetroAchievements", "Could not save the login.", "You are signed in for this session."});
        {
            std::lock_guard lock(app.view);
            app.status.player = user->display_name;
        }
        app.load();
    }

    void load() {
        {
            std::lock_guard lock(view);
            status.phase = Phase::Loading;
            status.message.clear();
        }
        rc_client_begin_identify_and_load_game(client, RC_CONSOLE_PLAYSTATION_2, iso.c_str(), nullptr, 0,
                                               loaded, this);
    }

    static void loaded(int result, const char*, rc_client_t*, void* data) {
        auto& app = *static_cast<Impl*>(data);
        if (result != RC_OK) {
            app.error(Phase::LoadFailed, result == RC_NO_GAME_LOADED || result == RC_NOT_FOUND
                ? "No achievement set was found for this disc." : "Could not load achievements for this disc.");
            return;
        }
        app.refresh(true);
    }

    void refresh(bool initial) {
        enqueue([this, initial] {
            std::lock_guard lock(runtime);
            const auto* info = rc_client_get_game_info(client);
            if (!info) return;
            auto game = std::make_shared<Game>();
            game->title = info->title;
            auto* list = rc_client_create_achievement_list(client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE,
                                                           RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
            if (list) {
                for (u32 i = 0; i < list->num_buckets; ++i) {
                    const auto& bucket = list->buckets[i];
                    for (u32 j = 0; j < bucket.num_achievements; ++j) {
                        const auto& a = *bucket.achievements[j];
                        const bool earned = a.state == RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED;
                        game->entries.push_back({a.title, a.description, a.points, earned,
                                                a.state == RC_CLIENT_ACHIEVEMENT_STATE_DISABLED, badge_url(a, earned)});
                        game->total_points += a.points;
                        if (earned) {
                            ++game->earned;
                            game->points += a.points;
                        }
                    }
                }
                rc_client_destroy_achievement_list(list);
            }
            {
                std::lock_guard guard(view);
                if (status.phase == Phase::SigningOut) return;
                status.phase = Phase::Ready;
                status.game = game;
            }
            if (initial)
                notify({"RetroAchievements  |  Casual", game->title,
                        std::format("{} of {} achievements earned.", game->earned, game->entries.size())});
        });
    }

    static void event(const rc_client_event_t* event, rc_client_t* c) {
        auto& app = self(c);
        switch (event->type) {
        case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED: {
            const auto& a = *event->achievement;
            app.notify({std::format("Achievement unlocked  |  {} points", a.points), a.title, a.description,
                        badge_url(a, true)});
            app.refresh(false);
            break;
        }
        case RC_CLIENT_EVENT_GAME_COMPLETED:
            app.notify({"RetroAchievements", "Game completed", "You earned every achievement."});
            break;
        case RC_CLIENT_EVENT_DISCONNECTED:
            {
                std::lock_guard guard(app.view);
                app.status.message = "Some unlocks are waiting to sync. Stay signed in and keep the game open.";
            }
            app.notify({"RetroAchievements", "Unlocks pending", "Stay in game while we retry the connection."});
            break;
        case RC_CLIENT_EVENT_RECONNECTED:
            {
                std::lock_guard guard(app.view);
                app.status.message.clear();
            }
            app.notify({"RetroAchievements", "Connection restored", "Pending unlocks synced."});
            break;
        case RC_CLIENT_EVENT_SERVER_ERROR:
            app.notify({"RetroAchievements", "Sync failed", "Check your progress online."});
            break;
        default: break;
        }
    }
};

Achievements::Achievements() = default;
Achievements::~Achievements() = default;

void Achievements::start(const fs::path& iso, const fs::path& user, const fs::path& cache) {
    impl_ = std::make_unique<Impl>(iso, user, cache);
}

std::unique_ptr<Achievements::Badge> Achievements::take_badge(const std::string& url, bool priority) {
    if (!impl_ || url.empty()) return {};
    return impl_->take_badge(url, priority);
}

void Achievements::frame(bool first) {
    if (!impl_ || !impl_->ticking) return;
    std::lock_guard lock(impl_->runtime);
    if (!impl_->ticking) return;
    impl_->in_frame = true;
    if (first) rc_client_reset(impl_->client);
    rc_client_do_frame(impl_->client);
    impl_->in_frame = false;
}

// A game still being activated reads memory from here, and would lose every achievement to the failed reads, so only a
// loaded one is served. The worker can hold the runtime for the length of a disc hash: then the next call does it.
void Achievements::idle() {
    if (!impl_ || !impl_->ticking) return;
    const std::unique_lock lock(impl_->runtime, std::try_to_lock);
    if (lock && impl_->ticking && rc_client_get_load_game_state(impl_->client) == RC_CLIENT_LOAD_GAME_STATE_DONE)
        rc_client_idle(impl_->client);
}

Achievements::Status Achievements::status() const {
    if (!impl_) return {};
    std::lock_guard lock(impl_->view);
    return impl_->status;
}

void Achievements::sign_in(const char* username, const char* password, bool remember) {
    if (!impl_) return;
    std::lock_guard lock(impl_->view);
    if (impl_->status.phase != Phase::SignedOut) return;
    impl_->status = {};
    impl_->status.phase = Phase::SigningIn;
    impl_->enqueue([&app = *impl_, name = std::string(username), secret = std::string(password), remember]() mutable {
        std::lock_guard guard(app.runtime);
        app.saved_login = false;
        app.remember = remember;
        rc_client_begin_login_with_password(app.client, name.c_str(), secret.c_str(), Impl::logged_in, &app);
        wipe(secret);
    });
}

void Achievements::retry() {
    if (!impl_) return;
    std::lock_guard lock(impl_->view);
    auto& s = impl_->status;
    if (s.phase == Phase::SavedLoginFailed) {
        s = {};
        s.phase = Phase::SigningIn;
        impl_->enqueue([&app = *impl_] { app.resume(); });
    } else if (s.phase == Phase::LoadFailed) {
        s.phase = Phase::Loading;
        impl_->enqueue([&app = *impl_] {
            std::lock_guard guard(app.runtime);
            app.load();
        });
    }
}

void Achievements::sign_out() {
    if (!impl_) return;
    std::lock_guard lock(impl_->view);
    if (impl_->status.phase != Phase::Ready && impl_->status.phase != Phase::SavedLoginFailed &&
        impl_->status.phase != Phase::LoadFailed) return;
    impl_->status = {};
    impl_->status.phase = Phase::SigningOut;
    impl_->ticking = false;
    impl_->enqueue([&app = *impl_] { app.finish_sign_out(); });
}

bool Achievements::has_notice() const { return impl_ && impl_->pending; }

bool Achievements::next_notice(Notice& notice) {
    if (!has_notice()) return false;
    std::lock_guard lock(impl_->view);
    if (impl_->notices.empty()) return false;
    notice = std::move(impl_->notices.front());
    impl_->notices.pop_front();
    impl_->pending = !impl_->notices.empty();
    return true;
}

} // namespace p3fes::ui
