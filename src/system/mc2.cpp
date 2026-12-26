// libmc2 and the memory cards as natives (DESIGN.txt section 3, "mc"; knowledge/iop_services.md S-MC2 rules). libmc2
// is a memory-card file system running on the EE over raw page I/O (it reaches the IOP only through libdbc), so the
// binding is at its public functions: the ten the game calls (Init, CreateSocket, CheckAsync, GetInfo, Format, Stat,
// Read, Write, CreateFile, MakeDir). The calls are asynchronous as the library promises: the issuing call returns 0 and
// takes the one command slot, the effect and the result come when the caller polls sceMc2CheckAsync after a
// vertical blank. A card is a folder (slot 1: empty and formatted, made fresh for each run; slot 2: no card); the free
// space is counted in 1,024-byte clusters from what the folder holds, as the library counts the FAT.

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>

#ifdef _WIN32
#include <process.h>
#define P3FES_GETPID _getpid
#else
#include <unistd.h>
#define P3FES_GETPID getpid
#endif

#include "system/console_clock.h"
#include "system/guest_memory.h"
#include "system/memcard.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

namespace {

// libmc2's error codes (knowledge/iop_services.md S-MC2-ERRORS: the game masks them to their low 16 bits).
constexpr s32 kOk = 0, kNotInitialised = static_cast<s32>(0x8101'8001u), kBadHandle = static_cast<s32>(0x8101'8002u),
              kBusy = static_cast<s32>(0x8101'0010u), kBadArgument = static_cast<s32>(0x8101'0016u),
              kNoSocket = static_cast<s32>(0x8101'0017u), kPathTooLong = static_cast<s32>(0x8101'005Bu),
              kNoCard = static_cast<s32>(0x8101'0013u), kNotFormatted = static_cast<s32>(0x8101'002Fu),
              kNotFound = static_cast<s32>(0x8101'0002u), kExists = static_cast<s32>(0x8101'0011u),
              kNoSpace = static_cast<s32>(0x8101'001Cu), kIoError = static_cast<s32>(0x8101'006Fu),
              kMediaChanged = static_cast<s32>(0x8101'9003u), kTooDeep = static_cast<s32>(0x8101'9004u);

// The commands (sceMc2's command codes: the worker's dispatch table at 0x007be570).
enum Command : s32 { kGetInfo = 2, kFormat = 3, kRead = 5, kWrite = 6, kCreateFile = 7, kMakeDir = 11, kStat = 14 };

using memcard::clusters_for;
using memcard::free_clusters;
// The path libmc2 resolves: absolute from the card's root; "." and ".." handled; '?', '*' and control characters
// are refused, a component of 0x20 characters or more is too long. Returns the components, or an error code.
struct Resolved {
    s32 error = kOk;
    std::vector<std::string> parts;
};
Resolved resolve(const std::string& path) {
    Resolved r;
    std::string part;
    const auto flush = [&] {
        if (part.empty() || part == ".") {
        } else if (part == "..") {
            if (!r.parts.empty()) r.parts.pop_back();
        } else if (!memcard::valid_name(part)) {
            r.error = kBadArgument;
        } else {
            r.parts.push_back(part);
        }
        part.clear();
    };
    for (const char ch : path) {
        if (ch == '/') {
            flush();
            continue;
        }
        if (ch == '?' || ch == '*' || static_cast<unsigned char>(ch) < 0x20) {
            r.error = kBadArgument;
            return r;
        }
        part += ch;
        if (part.size() >= 0x20) {
            r.error = kPathTooLong;
            return r;
        }
    }
    flush();
    return r;
}

fs::path host_path(const Mc2State& m, u32 slot, const std::vector<std::string>& parts) {
    fs::path p = m.folder[slot];
    if (memcard::linked_entry(p)) return {};
    for (const std::string& part : parts) {
        p /= part;
        if (memcard::linked_entry(p)) return {};
    }
    return p;
}

// A card's entries carry a time. Headless runs keep a fixed one (two runs are identical); in play it is the host's
// local time in the settings' time zone (system/console_clock.h).
void write_time(u32 at, const DateTime& time) {
    u8 bytes[8];
    encode_mc_time(time, bytes);
    std::memcpy(guest_ptr(at), bytes, 8);
}

} // namespace

void mc2_open_cards(Services& s) {
    Mc2State& m = s.mc2;
    if (s.options.card_directory.empty()) {
        m.present = {false, false};
        m.formatted = {false, false};
        return;
    }
    std::error_code ec;
    if (s.options.persistent_cards) {
        // Play: one folder per slot, kept between runs; both slots hold a formatted card.
        m.folder[0] = s.options.card_directory / "slot1";
        m.folder[1] = s.options.card_directory / "slot2";
        for (size_t i = 0; i < 2; ++i) {
            fs::create_directories(m.folder[i], ec);
            m.present[i] = m.formatted[i] = !ec && !memcard::linked_entry(m.folder[i]);
        }
        // Before the game runs, so waiting for a card job of the overlay holds nothing up.
        std::unique_lock<std::mutex> card_lock;
        if (s.pad.live) card_lock = std::unique_lock(s.pad.live->cards);
        memcard::recover_saves(s.options.card_directory);
        return;
    }
    // The seed can be anywhere, including above the requested scratch path.
    // Check existing ancestors before creating anything inside it.
    const fs::path& seed = s.options.card_seed;
    if (!seed.empty()) {
        if (!fs::is_directory(seed)) fail("the card seed {} is not a folder", display(seed));
        for (auto p = fs::weakly_canonical(fs::absolute(s.options.card_directory));; p = p.parent_path()) {
            if (fs::exists(p) && fs::equivalent(p, seed)) fail("the scratch card cannot be inside its seed");
            if (p == p.root_path()) break;
        }
    }
    if (!fs::create_directories(s.options.card_directory))
        fail("scratch card folder already exists: {}", display(s.options.card_directory));
    m.owns_scratch = true;
    m.folder[0] = s.options.card_directory / "slot1";
    m.folder[1] = s.options.card_directory / "slot2";
    fs::create_directories(m.folder[0]);
    if (!seed.empty()) {
        fs::copy(seed, m.folder[0], fs::copy_options::recursive | fs::copy_options::skip_symlinks, ec);
        if (ec) fail("cannot copy the card seed {} into the scratch card: {}", display(seed), ec.message());
    }
}

void mc2_close_cards(Services& s) {
    std::error_code ec;
    if (s.mc2.owns_scratch) {
        fs::remove_all(s.options.card_directory, ec);
        s.mc2.owns_scratch = false;
    }
}

fs::path scratch_card_directory(const fs::path& local) {
    // Process IDs are reused. Leave a previous run's folder alone after an interruption.
    const auto root = local / "scratch_card";
    const auto name = std::format("run{}", static_cast<unsigned>(P3FES_GETPID()));
    auto path = root / name;
    for (unsigned n = 1; fs::exists(path); ++n) path = root / std::format("{}-{}", name, n);
    return path;
}
namespace natives {

using cpu::Context;

namespace {

// Runs a command's effect when its poll finds it due; returns libmc2's result code. Guest memory is written here only.
s32 execute(Services& s, Mc2Command& cmd) {
    Mc2State& m = s.mc2;
    Mc2Socket& sock = m.sockets[static_cast<size_t>(cmd.socket)];
    const u32 slot = sock.slot;
    // The overlay imported, exported over or deleted a save: the library sees the card change.
    if (s.pad.live) {
        const u32 changed = s.pad.live->cards_changed.exchange(0);
        for (Mc2Socket& other : m.sockets)
            if (other.valid && (changed & (1u << other.slot))) other.needs_revalidation = true;
    }
    const bool present = m.present[slot], formatted = m.formatted[slot];
    std::error_code ec;
    if (present && memcard::linked_entry(m.folder[slot])) return kIoError;
    if (cmd.code == kGetInfo) {
        // The info struct {card type 2, formatted, free clusters}: nothing for an absent card, {2, 0, 0} unformatted.
        if (!present) return kNoCard;
        if (!formatted) {
            sock.needs_revalidation = false;
            wr32(cmd.a, 2), wr32(cmd.a + 4, 0), wr32(cmd.a + 8, 0);
            return kNotFormatted;
        }
        wr32(cmd.a, 2), wr32(cmd.a + 4, 1), wr32(cmd.a + 8, static_cast<u32>(free_clusters(m.folder[slot])));
        if (sock.needs_revalidation) {
            sock.needs_revalidation = false;
            return kMediaChanged;
        }
        return kOk;
    }
    // Every other command first needs a card that is present, formatted and revalidated by a GetInfo.
    if (!present || sock.needs_revalidation) return kNoCard;
    if (!formatted && cmd.code != kFormat) return kNotFormatted;
    if (cmd.code == kFormat) {
        fs::remove_all(m.folder[slot], ec);
        if (ec) return kIoError;
        fs::create_directories(m.folder[slot], ec);
        if (ec) return kIoError;
        m.formatted[slot] = true;
        sock.needs_revalidation = false;
        return ec ? kIoError : kOk;
    }
    const Resolved path = resolve(cmd.path);
    if (path.error != kOk) return path.error;
    const fs::path target = host_path(m, slot, path.parts);
    if (target.empty()) return kBadArgument;
    const bool exists = fs::exists(target, ec);
    if (ec) return kIoError;
    const bool is_directory = exists && fs::is_directory(target, ec);
    switch (cmd.code) {
    case kStat: {
        if (!exists) return kNotFound;
        const u32 out = cmd.a;
        std::memset(guest_ptr(out), 0, 0x38);
        const auto times = s.options.host_clock ? memcard::entry_times(target, s.options.clock_offset_minutes) : memcard::EntryTimes{};
        write_time(out, times.created), write_time(out + 8, times.modified);
        u64 size = 0;
        if (is_directory) {
            size = 2;
            for (const auto& e : fs::directory_iterator(target, ec)) (void)e, ++size;
        } else {
            size = fs::file_size(target, ec);
        }
        if (ec) return kIoError;
        wr32(out + 0x10, static_cast<u32>(size));
        const u32 attr = is_directory ? 0x8427u : (size > 0 ? 0x8497u : 0x8417u);
        guest_write<u16>(out + 0x14, static_cast<u16>(attr));
        const std::string name = path.parts.empty() ? "/" : path.parts.back();
        std::memcpy(guest_ptr(out + 0x18), name.c_str(), std::min<size_t>(name.size(), 31));
        return kOk;
    }
    case kRead: {
        if (!exists || is_directory) return kNotFound;
        const u64 length = fs::file_size(target, ec);
        if (ec || length > memcard::kAllocatableClusters * 1024) return kIoError;
        const u32 buffer = cmd.a, offset = cmd.b;
        u32 size = cmd.c;
        if (offset > length) return kBadArgument;
        if (size == 0) size = static_cast<u32>(length - offset); // 0 means the rest of the file
        const u32 n = static_cast<u32>(std::min<u64>(size, length - offset));
        if (n) {
            std::ifstream in(target, std::ios::binary);
            if (!in) return kIoError;
            in.seekg(offset);
            in.read(reinterpret_cast<char*>(guest_ptr(buffer)), n);
            if (static_cast<u32>(in.gcount()) != n) return kIoError;
        }
        m.bytes_read += n;
        return static_cast<s32>(n);
    }
    case kWrite: {
        // The data goes into the file at the offset; the file never shrinks. The call is atomic: a temporary file is
        // written and renamed over the original.
        if (!exists || is_directory) return kNotFound;
        const u32 buffer = cmd.a, offset = cmd.b, size = cmd.c;
        const u64 length = fs::file_size(target, ec);
        if (ec || length > memcard::kAllocatableClusters * 1024) return kIoError;
        if (offset > length) return kBadArgument;
        const u64 new_length = std::max<u64>(length, u64{offset} + size);
        if (clusters_for(new_length) > clusters_for(length) &&
            clusters_for(new_length) - clusters_for(length) > free_clusters(m.folder[slot]))
            return kNoSpace;
        std::vector<u8> content(new_length);
        if (length) {
            std::ifstream in(target, std::ios::binary);
            if (!in.read(reinterpret_cast<char*>(content.data()), static_cast<std::streamsize>(length))) return kIoError;
        }
        if (size) std::memcpy(content.data() + offset, guest_ptr(buffer), size);
        memcard::replace_contents(m.folder[slot], target, content);
        m.bytes_written += size;
        return static_cast<s32>(size);
    }
    case kCreateFile:
    case kMakeDir: {
        if (path.parts.empty() || exists) return kExists;
        const bool directory = cmd.code == kMakeDir;
        // A directory sits one level below the root; the file's parent must exist.
        if (directory && path.parts.size() > 1) return kTooDeep;
        std::vector<std::string> parent_parts(path.parts.begin(), path.parts.end() - 1);
        if (!fs::is_directory(host_path(m, slot, parent_parts), ec)) return kNotFound;
        const auto parent = target.parent_path();
        const u64 growth = memcard::directory_clusters(parent, 1) - memcard::directory_clusters(parent);
        if (free_clusters(m.folder[slot]) < growth + (directory ? 1u : 0u)) return kNoSpace;
        if (directory) {
            fs::create_directory(target, ec);
        } else {
            std::ofstream out(target, std::ios::binary | std::ios::trunc);
            if (!out) return kIoError;
        }
        return ec ? kIoError : kOk;
    }
    default:
        break;
    }
    return kNotFound;
}

// The public call pattern shared by every wrapper (libmc2 0x005136f8 and the others): checks, then the one command
// slot. Returns the code the call returns, kOk (0) when the command was taken.
s32 issue(u32 handle, s32 code, std::string path, u32 a, u32 b, u32 c, bool has_path) {
    Services& s = services();
    Mc2State& m = s.mc2;
    if (!m.initialised) return kNotInitialised;
    if (handle >= m.sockets.size() || !m.sockets[handle].valid) return kBadHandle;
    if (has_path && path.size() >= 0x80) return kPathTooLong;
    if (m.command.code != 0) {
        ++m.busy_refusals;
        return kBusy;
    }
    Mc2Command& cmd = m.command;
    cmd = Mc2Command{};
    cmd.socket = static_cast<s32>(handle);
    cmd.code = code;
    cmd.a = a, cmd.b = b, cmd.c = c;
    cmd.path = std::move(path);
    cmd.issued_at_vblank = s.kernel.display().fields;
    ++m.issued;
    ++m.by_command[static_cast<size_t>(code) & 15];
    return kOk;
}

} // namespace

// sceMc2Init(0) (0x005130e8): the library starts: no socket, nothing outstanding.
void mc2_init(Context& c) {
    Mc2State& m = services().mc2;
    m.initialised = true;
    m.sockets = {};
    m.command = Mc2Command{};
    wr32(0x0078'27D8, 1); // the library's init flag
    set_result(c, 0);
}

// sceMc2CreateSocket(desc, unused) (0x00513368): desc[4] is the slot code (2 or 3: slot 1 or 2), desc[8] must be 0.
// Returns the socket handle; the first GetInfo then answers "media changed".
void mc2_create_socket(Context& c) {
    Mc2State& m = services().mc2;
    const u32 desc = arg32(c, 0);
    if (!m.initialised) return set_result(c, kNotInitialised);
    if (rd32(desc + 4) - 2 >= 2 || rd32(desc + 8) != 0) return set_result(c, kBadArgument);
    for (size_t i = 0; i < m.sockets.size(); ++i)
        if (!m.sockets[i].valid) {
            m.sockets[i] = Mc2Socket{true, rd32(desc + 4) - 2, true};
            return set_result(c, static_cast<s32>(i));
        }
    set_result(c, kNoSocket);
}

// sceMc2CheckAsync(cmd_out, result_out) (0x00514900): -1 when nothing is outstanding, 0 while the command runs (it
// takes at least one vertical blank), 1 when it has finished: its effects are then in guest memory, its result is
// stored and the slot is free.
void mc2_check_async(Context& c) {
    Services& s = services();
    Mc2Command& cmd = s.mc2.command;
    if (cmd.code == 0) return set_result(c, -1);
    const u32 cmd_out = arg32(c, 0), result_out = arg32(c, 1);
    if (cmd_out) wr32(cmd_out, static_cast<u32>(cmd.code));
    if (s.kernel.display().fields <= cmd.issued_at_vblank) return set_result(c, 0);
    // The overlay is importing, exporting or deleting a save while the game runs: the command finishes at a later poll,
    // as on a slow card. The EE thread never waits for the lock.
    std::unique_lock<std::mutex> card_lock;
    if (s.pad.live) {
        card_lock = std::unique_lock(s.pad.live->cards, std::try_to_lock);
        if (!card_lock.owns_lock()) return set_result(c, 0);
    }
    try {
        cmd.result = execute(s, cmd);
    } catch (const std::filesystem::filesystem_error&) {
        cmd.result = kIoError;
    } catch (const Failure&) {
        cmd.result = kIoError;
    }
    // The Journey probes each original save in order. Let the UI offer an import only after an empty scan.
    if (s.pad.live && cmd.code == kRead && cmd.b == 0 && cmd.c == memcard::kCarryOverHeader) {
        const std::string_view path(cmd.path);
        const int index = memcard::carry_over_index(path.substr(path.rfind('/') + 1));
        if (index >= 0) {
            auto& socket = s.mc2.sockets[static_cast<size_t>(cmd.socket)];
            if (index == 0) socket.found_carry_over = false;
            if (cmd.result == static_cast<s32>(cmd.c)) socket.found_carry_over = true;
            if (index == memcard::kCarryOverSlots - 1 && !socket.found_carry_over)
                s.pad.live->offer_transfer.store(true);
        }
    }
    if (result_out) wr32(result_out, static_cast<u32>(cmd.result));
    ++s.mc2.completed;
    cmd = Mc2Command{};
    set_result(c, 1);
}

void mc2_get_info(Context& c) { set_result(c, issue(arg32(c, 0), kGetInfo, {}, arg32(c, 1), 0, 0, false)); }
void mc2_format(Context& c) { set_result(c, issue(arg32(c, 0), kFormat, {}, 0, 0, 0, false)); }
void mc2_stat(Context& c) {
    set_result(c, issue(arg32(c, 0), kStat, guest_string(arg32(c, 1), 0x100), arg32(c, 2), 0, 0, true));
}
void mc2_read(Context& c) {
    set_result(c, issue(arg32(c, 0), kRead, guest_string(arg32(c, 1), 0x100), arg32(c, 2), arg32(c, 3), arg32(c, 4), true));
}
void mc2_write(Context& c) {
    set_result(c, issue(arg32(c, 0), kWrite, guest_string(arg32(c, 1), 0x100), arg32(c, 2), arg32(c, 3), arg32(c, 4), true));
}
void mc2_create_file(Context& c) {
    set_result(c, issue(arg32(c, 0), kCreateFile, guest_string(arg32(c, 1), 0x100), 0, 0, 0, true));
}
void mc2_make_dir(Context& c) {
    set_result(c, issue(arg32(c, 0), kMakeDir, guest_string(arg32(c, 1), 0x100), 0, 0, 0, true));
}

} // namespace natives

} // namespace p3fes::system
