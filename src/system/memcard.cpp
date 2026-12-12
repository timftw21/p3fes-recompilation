#include "system/memcard.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#endif

namespace p3fes::memcard {

namespace {

constexpr u16 kDirectoryMode = 0x8427, kFileMode = 0x8497;
constexpr size_t kEntrySize = 512, kDataAlign = 1024;
constexpr s64 kFileTimeToUnix = 11644473600;

system::DateTime from_file_time(FILETIME time, int offset_minutes) {
    const u64 ticks = u64{time.dwHighDateTime} << 32 | time.dwLowDateTime;
    return system::date_time_from_unix(static_cast<s64>(ticks / 10'000'000) - kFileTimeToUnix, offset_minutes);
}

void set_file_times(const fs::path& path, const system::DateTime& created, const system::DateTime& modified) {
    const auto convert = [](const system::DateTime& t, FILETIME& ft) {
        SYSTEMTIME st{};
        st.wYear = t.year, st.wMonth = t.month, st.wDay = t.day;
        st.wHour = t.hour, st.wMinute = t.minute, st.wSecond = t.second;
        return SystemTimeToFileTime(&st, &ft);
    };
    FILETIME c{}, m{};
    const FILETIME* creation = convert(created, c) ? &c : nullptr;
    const FILETIME* modification = convert(modified, m) ? &m : nullptr;
    if (!creation && !modification) return;
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) fail("cannot set the time on {}", display(path));
    const bool saved = SetFileTime(h, creation, nullptr, modification) != 0;
    CloseHandle(h);
    if (!saved) fail("cannot set the time on {}", display(path));
}

} // namespace

EntryTimes entry_times(const fs::path& path, int offset_minutes) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        fail("cannot read the time on {}", display(path));
    return {from_file_time(data.ftCreationTime, offset_minutes), from_file_time(data.ftLastWriteTime, offset_minutes)};
}

void replace_contents(const fs::path& card, const fs::path& target, std::span<const u8> data) {
    CardStaging staging(card);
    const fs::path temp = staging.path / "write";
    write_file(temp, data);
    WIN32_FILE_ATTRIBUTE_DATA original{};
    if (!GetFileAttributesExW(target.c_str(), GetFileExInfoStandard, &original))
        fail("cannot read the creation time of {}", display(target));
    HANDLE h = CreateFileW(temp.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) fail("cannot open the new card file");
    const bool ok = SetFileTime(h, &original.ftCreationTime, nullptr, nullptr) != 0;
    CloseHandle(h);
    if (!ok) fail("cannot preserve the creation time of {}", display(target));
    fs::rename(temp, target);
}

bool linked_entry(const fs::path& path) {
    const DWORD flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_REPARSE_POINT);
}

CardStaging::CardStaging(const fs::path& card) {
    static std::atomic<u64> serial{0};
    fs::create_directories(card);
    do {
        path = card.parent_path() / std::format(".p3fes-card-{}-{}", GetCurrentProcessId(), serial.fetch_add(1));
    } while (!fs::create_directory(path));
}

CardStaging::~CardStaging() {
    std::error_code ec;
    if (!keep) fs::remove_all(path, ec);
}

u64 clusters_for(u64 bytes) { return bytes / 1024 + (bytes % 1024 != 0); }

u64 directory_clusters(const fs::path& directory, unsigned extra_entries) {
    u64 entries = 2 + extra_entries;
    if (fs::exists(directory))
        for (const auto& entry : fs::directory_iterator(directory)) {
            (void)entry;
            ++entries;
        }
    return (entries + 1) / 2;
}

u64 used_clusters(const fs::path& card) {
    if (linked_entry(card)) return kAllocatableClusters;
    u64 used = directory_clusters(card);
    if (!fs::exists(card)) return used;
    for (const auto& e : fs::directory_iterator(card)) {
        if (linked_entry(e.path())) continue;
        if (e.is_directory()) {
            used += directory_clusters(e.path());
            for (const auto& f : fs::directory_iterator(e.path()))
                if (!linked_entry(f.path()) && f.is_regular_file()) used += clusters_for(f.file_size());
        } else if (e.is_regular_file()) {
            used += clusters_for(e.file_size());
        }
    }
    return used;
}

u64 free_clusters(const fs::path& card) {
    const u64 used = used_clusters(card);
    return used >= kAllocatableClusters ? 0 : kAllocatableClusters - used;
}

std::string shift_jis_to_utf8(std::span<const u8> text) {
#ifdef _WIN32
    if (text.empty()) return {};
    const int wide = MultiByteToWideChar(932, 0, reinterpret_cast<const char*>(text.data()),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (wide <= 0) return {};
    std::wstring w(static_cast<size_t>(wide), L'\0');
    MultiByteToWideChar(932, 0, reinterpret_cast<const char*>(text.data()), static_cast<int>(text.size()), w.data(),
                        wide);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), wide, out.data(), bytes, nullptr, nullptr);
    return out;
#else
    std::string out;
    for (const u8 b : text) out += b < 0x80 ? static_cast<char>(b) : '?';
    return out;
#endif
}

std::string icon_sys_title(std::span<const u8> sys) {
    if (sys.size() < 0xC0 + 4 || std::memcmp(sys.data(), "PS2D", 4) != 0) return {};
    const size_t available = std::min<size_t>(68, sys.size() - 0xC0);
    std::span<const u8> raw = sys.subspan(0xC0, available);
    size_t length = 0;
    while (length < raw.size() && raw[length] != 0) ++length;
    raw = raw.first(length);
    const size_t split = std::min<size_t>(load<u16>(sys, 6), raw.size());
    std::string first = shift_jis_to_utf8(raw.first(split)), second = shift_jis_to_utf8(raw.subspan(split));
    const auto trim = [](std::string& s) {
        // spaces and the ideographic space (U+3000, E3 80 80)
        for (;;) {
            if (!s.empty() && (s.back() == ' ' || s.back() == '\n'))
                s.pop_back();
            else if (s.size() >= 3 && s.compare(s.size() - 3, 3, "\xE3\x80\x80") == 0)
                s.resize(s.size() - 3);
            else
                break;
        }
    };
    trim(first), trim(second);
    if (first.empty()) return second;
    return second.empty() ? first : first + " " + second;
}

bool valid_name(std::string_view name) {
    if (name.empty() || name.size() > 31 || name == "." || name == "..") return false;
    if (name.back() == ' ' || name.back() == '.') return false;
    std::string stem = lower(name.substr(0, name.find('.')));
    while (stem.ends_with(' ')) stem.pop_back();
    if (stem == "con" || stem == "nul" || stem == "prn" || stem == "aux" || stem == "conin$" || stem == "conout$" ||
        (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9'))
        return false;
    for (const char ch : name) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F || std::string_view("/\\:*?\"<>|").find(ch) != std::string_view::npos) return false;
    }
    return true;
}

std::vector<SaveInfo> list_saves(const fs::path& card) {
    std::vector<SaveInfo> saves;
    std::error_code ec;
    if (linked_entry(card) || !fs::is_directory(card, ec)) return saves;
    for (const auto& e : fs::directory_iterator(card, ec)) {
        if (linked_entry(e.path()) || !e.is_directory(ec)) continue;
        SaveInfo s;
        s.folder = e.path().filename().string();
        s.clusters = 1;
        u64 entries = 2;
        for (const auto& f : fs::directory_iterator(e.path(), ec)) {
            if (linked_entry(f.path()) || !f.is_regular_file(ec)) continue;
            ++s.files, ++entries;
            const u64 size = f.file_size(ec);
            if (ec) continue;
            s.bytes += size;
            s.clusters += clusters_for(size);
        }
        s.clusters = (entries + 1) / 2 + (s.clusters - 1);
        const fs::path icon = e.path() / "icon.sys";
        if (!linked_entry(icon) && fs::is_regular_file(icon, ec)) {
            try {
                InputFile file(icon);
                std::array<u8, 0xC0 + 68> header;
                const auto bytes = std::span(header).first(std::min<u64>(file.size(), header.size()));
                if (!bytes.empty()) file.read(0, bytes);
                s.title = icon_sys_title(bytes);
            } catch (const std::exception&) {
            }
        }
        s.carry_over = s.folder.starts_with("BASLUS-21569Save");
        try { s.modified = entry_times(e.path()).modified; }
        catch (const std::exception&) { continue; }
        saves.push_back(std::move(s));
    }
    std::ranges::sort(saves, [](const SaveInfo& a, const SaveInfo& b) { return a.folder < b.folder; });
    return saves;
}

// ---- .psu ----

namespace {

void put_entry(std::vector<u8>& out, u16 mode, u32 length, const system::DateTime& created,
               const system::DateTime& modified, std::string_view name) {
    const size_t at = out.size();
    out.resize(at + kEntrySize, 0);
    u8* e = out.data() + at;
    std::memcpy(e + 0, &mode, 2);
    std::memcpy(e + 4, &length, 4);
    system::encode_mc_time(created, e + 8);
    system::encode_mc_time(modified, e + 0x18);
    std::memcpy(e + 0x40, name.data(), std::min<size_t>(name.size(), 31));
}

// A file's data is padded to a multiple of 1,024 bytes counted from where the data starts.
void put_data(std::vector<u8>& out, const std::vector<u8>& data) {
    const size_t at = out.size();
    out.insert(out.end(), data.begin(), data.end());
    out.resize(at + (data.size() + kDataAlign - 1) / kDataAlign * kDataAlign, 0);
}

} // namespace

std::vector<u8> write_psu(const PsuSave& save) {
    std::vector<u8> out;
    put_entry(out, kDirectoryMode, static_cast<u32>(save.files.size() + 2), save.created, save.modified, save.folder);
    put_entry(out, kDirectoryMode, 0, save.created, save.modified, ".");
    put_entry(out, kDirectoryMode, 0, save.created, save.modified, "..");
    for (const PsuFile& f : save.files) {
        put_entry(out, kFileMode, static_cast<u32>(f.data.size()), f.created, f.modified, f.name);
        put_data(out, f.data);
    }
    return out;
}

bool parse_psu(std::span<const u8> bytes, PsuSave& save, std::string& error) {
    save = PsuSave{};
    if (bytes.size() < kEntrySize * 3) {
        error = "this file is too small to be a .psu save";
        return false;
    }
    const auto entry_name = [&](size_t at) { return std::string(c_string(bytes.subspan(at + 0x40, 32))); };
    const u16 mode = load<u16>(bytes, 0);
    if ((mode & 0x30) != 0x20) {
        error = "this file does not start with a save folder entry, so it is not a .psu save";
        return false;
    }
    const u32 count = load<u32>(bytes, 4);
    if (count < 2 || count > kMaxDirectoryEntries) {
        error = "the .psu save claims an impossible number of files";
        return false;
    }
    save.folder = entry_name(0);
    if (!valid_name(save.folder)) {
        error = std::format("the save folder name '{}' is not a name a memory card can hold", save.folder);
        return false;
    }
    save.created = system::decode_mc_time(bytes.data() + 8);
    save.modified = system::decode_mc_time(bytes.data() + 0x18);
    size_t at = kEntrySize;
    for (u32 i = 0; i < count; ++i) {
        if (at + kEntrySize > bytes.size()) {
            error = "the .psu save is cut short";
            return false;
        }
        const u16 m = load<u16>(bytes, at);
        const u32 size = load<u32>(bytes, at + 4);
        const std::string name = entry_name(at);
        const system::DateTime created = system::decode_mc_time(bytes.data() + at + 8);
        const system::DateTime modified = system::decode_mc_time(bytes.data() + at + 0x18);
        at += kEntrySize;
        if (i < 2) {
            if ((m & 0x30) != 0x20 || name != (i == 0 ? "." : "..")) {
                error = "the .psu save has invalid directory entries";
                return false;
            }
        } else if ((m & 0x30) == 0x10) {
            if (!valid_name(name)) {
                error = std::format("the .psu save holds a file named '{}', which a memory card cannot hold", name);
                return false;
            }
            const size_t padded = (static_cast<size_t>(size) + kDataAlign - 1) / kDataAlign * kDataAlign;
            if (size > (8u << 20) || padded > bytes.size() - at) {
                error = std::format("the file '{}' in the .psu save is cut short", name);
                return false;
            }
            PsuFile f;
            f.name = name, f.created = created, f.modified = modified;
            f.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                          bytes.begin() + static_cast<std::ptrdiff_t>(at + size));
            save.files.push_back(std::move(f));
            at += padded;
        } else {
            error = std::format("the .psu save holds an entry '{}' this build does not understand", name);
            return false;
        }
    }
    return true;
}

bool read_save(const fs::path& card, std::string_view folder, PsuSave& save, std::string& error) {
    save = PsuSave{};
    if (!valid_name(folder)) {
        error = "that is not a save folder name";
        return false;
    }
    const fs::path dir = card / std::string(folder);
    std::error_code ec;
    if (linked_entry(card) || linked_entry(dir) || !fs::is_directory(dir, ec)) {
        error = std::format("the card has no save '{}'", folder);
        return false;
    }
    save.folder = std::string(folder);
    try {
        std::vector<fs::path> names;
        for (const auto& f : fs::directory_iterator(dir)) {
            if (names.size() >= kMaxDirectoryEntries - 2) {
                error = "the save contains too many files to export";
                return false;
            }
            if (linked_entry(f.path()) || !f.is_regular_file() || !valid_name(f.path().filename().string())) {
                error = "the save contains an entry that cannot be exported";
                return false;
            }
            names.push_back(f.path());
        }
        std::ranges::sort(names);
        u64 needed = (names.size() + 3) / 2;
        for (const fs::path& p : names) {
            PsuFile f;
            f.name = p.filename().string();
            const InputFile file(p);
            needed += clusters_for(file.size());
            if (needed > kAllocatableClusters) {
                error = "the save is larger than a memory card";
                return false;
            }
            f.data.resize(file.size());
            if (!f.data.empty()) file.read(0, f.data);
            const auto times = entry_times(p);
            f.created = times.created, f.modified = times.modified;
            save.files.push_back(std::move(f));
        }
        const auto times = entry_times(dir);
        save.created = times.created, save.modified = times.modified;
    } catch (const std::exception& e) {
        error = std::format("a file of the save could not be read: {}", e.what());
        return false;
    }
    return true;
}

bool write_save(const fs::path& card, const PsuSave& save, bool replace, std::string& error) {
    if (!valid_name(save.folder)) {
        error = "that is not a save folder name";
        return false;
    }
    const fs::path target = card / save.folder;
    try {
        const bool exists = fs::exists(target);
        if (linked_entry(card) || linked_entry(target) || (exists && !fs::is_directory(target))) {
            error = "the destination is not a regular save folder";
            return false;
        }
        if (exists && !replace) {
            error = std::format("the card already holds a save named '{}'", save.folder);
            return false;
        }
        u64 needed = (save.files.size() + 3) / 2;
        for (const PsuFile& file : save.files) {
            if (!valid_name(file.name)) {
                error = "the save contains an invalid file name";
                return false;
            }
            needed += clusters_for(file.data.size());
        }
        u64 occupied = used_clusters(card);
        if (exists) {
            occupied -= directory_clusters(target);
            for (const auto& f : fs::directory_iterator(target)) {
                if (linked_entry(f.path()) || !f.is_regular_file()) {
                    error = "the old save contains an unsupported directory entry";
                    return false;
                }
                occupied -= clusters_for(f.file_size());
            }
        } else {
            needed += directory_clusters(card, 1) - directory_clusters(card);
        }
        const u64 available = kAllocatableClusters - std::min(occupied, kAllocatableClusters);
        if (needed > available) {
            error = std::format("the card has {} KB free and the save needs {} KB", available, needed);
            return false;
        }
        CardStaging staging(card);
        const fs::path incoming = staging.path / "new", backup = staging.path / "previous";
        fs::create_directory(incoming);
        for (const PsuFile& f : save.files) {
            const fs::path dest = incoming / f.name;
            if (fs::exists(dest)) {
                error = std::format("the save contains a duplicate file name '{}'", f.name);
                return false;
            }
            write_file(dest, f.data);
            set_file_times(dest, f.created, f.modified);
        }
        set_file_times(incoming, save.created, save.modified);
        if (exists) fs::rename(target, backup);
        try {
            fs::rename(incoming, target);
        } catch (...) {
            if (exists) {
                staging.keep = true;
                std::error_code restore;
                fs::rename(backup, target, restore);
                if (restore) {
                    error = std::format("could not restore the original save. Its files are in {}", display(backup));
                    return false;
                }
                staging.keep = false;
            }
            throw;
        }
    } catch (const std::exception& e) {
        error = std::format("the save could not be written: {}", e.what());
        return false;
    }
    return true;
}

bool export_psu(const fs::path& card, std::string_view folder, const fs::path& psu, std::string& error) {
    PsuSave save;
    if (!read_save(card, folder, save, error)) return false;
    try {
        write_file(psu, write_psu(save));
    } catch (const std::exception& e) {
        error = std::format("the .psu file could not be written: {}", e.what());
        return false;
    }
    return true;
}

bool import_psu(const fs::path& psu, const fs::path& card, bool replace, std::string& imported_folder,
                std::string& error) {
    std::vector<u8> bytes;
    try {
        if (fs::file_size(psu) > kAllocatableClusters * kDataAlign + (kMaxDirectoryEntries + 1) * kEntrySize) {
            error = "the archive is larger than a single memory card save";
            return false;
        }
        bytes = read_file(psu);
    } catch (const std::exception& e) {
        error = std::format("the file could not be read: {}", e.what());
        return false;
    }
    PsuSave save;
    if (!parse_psu(bytes, save, error)) return false;
    if (!write_save(card, save, replace, error)) return false;
    imported_folder = save.folder;
    return true;
}

bool delete_save(const fs::path& card, std::string_view folder, std::string& error) {
    if (!valid_name(folder)) {
        error = "that is not a save folder name";
        return false;
    }
    std::error_code ec;
    if (linked_entry(card) || linked_entry(card / std::string(folder)) || !fs::is_directory(card / std::string(folder), ec)) {
        error = "the card has no such save";
        return false;
    }
    fs::remove_all(card / std::string(folder), ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    return true;
}

} // namespace p3fes::memcard
