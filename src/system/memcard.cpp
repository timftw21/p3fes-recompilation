#include "system/memcard.h"

#include <algorithm>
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

system::DateTime file_time_to_date_time(const fs::path& path) {
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    if (ec) return {};
    // The file clock counts from 1601-01-01 (the Windows FILETIME epoch); unix time is 11,644,473,600 s later.
    const s64 since_1601 = std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
    return system::date_time_from_unix(since_1601 - kFileTimeToUnix, 0);
}

void set_file_time(const fs::path& path, const system::DateTime& t) {
    if (t.year < 1980) return;
    std::error_code ec;
    const auto since_1601 = std::chrono::seconds(system::unix_from_date_time(t, 0) + kFileTimeToUnix);
    fs::last_write_time(path, fs::file_time_type(std::chrono::duration_cast<fs::file_time_type::duration>(since_1601)),
                        ec);
}

std::vector<u8> read_all(const fs::path& path) { return read_file(path); }

} // namespace

u64 clusters_for(u64 bytes) { return (bytes + 1023) / 1024; }

u64 used_clusters(const fs::path& card) {
    std::error_code ec;
    u64 used = 0;
    const auto directory_clusters = [&](const fs::path& dir) {
        u64 entries = 2;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            (void)e;
            ++entries;
        }
        return (entries + 1) / 2;
    };
    used += directory_clusters(card);
    for (const auto& e : fs::directory_iterator(card, ec)) {
        if (e.is_directory(ec)) {
            used += directory_clusters(e.path());
            for (const auto& f : fs::directory_iterator(e.path(), ec))
                if (f.is_regular_file(ec)) used += clusters_for(f.file_size(ec));
        } else if (e.is_regular_file(ec)) {
            used += clusters_for(e.file_size(ec));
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
    for (const char ch : name) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F || std::string_view("/\\:*?\"<>|").find(ch) != std::string_view::npos) return false;
    }
    return true;
}

std::vector<SaveInfo> list_saves(const fs::path& card) {
    std::vector<SaveInfo> saves;
    std::error_code ec;
    if (!fs::is_directory(card, ec)) return saves;
    for (const auto& e : fs::directory_iterator(card, ec)) {
        if (!e.is_directory(ec)) continue;
        SaveInfo s;
        s.folder = e.path().filename().string();
        s.clusters = 1;
        u64 entries = 2;
        for (const auto& f : fs::directory_iterator(e.path(), ec)) {
            if (!f.is_regular_file(ec)) continue;
            const std::string name = f.path().filename().string();
            if (name.ends_with(".tmp")) continue;
            ++s.files, ++entries;
            const u64 size = f.file_size(ec);
            s.bytes += size;
            s.clusters += clusters_for(size);
        }
        s.clusters = (entries + 1) / 2 + (s.clusters - 1);
        const fs::path icon = e.path() / "icon.sys";
        if (fs::is_regular_file(icon, ec)) {
            try {
                s.title = icon_sys_title(read_all(icon));
            } catch (const std::exception&) {
            }
        }
        s.carry_over = s.folder.starts_with("BASLUS-21569Save");
        s.modified = file_time_to_date_time(e.path());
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
    if (!(mode & 0x20)) {
        error = "this file does not start with a save folder entry, so it is not a .psu save";
        return false;
    }
    const u32 count = load<u32>(bytes, 4);
    if (count < 2 || count > 4096) {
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
        if (m & 0x10) {
            if (!valid_name(name)) {
                error = std::format("the .psu save holds a file named '{}', which a memory card cannot hold", name);
                return false;
            }
            const size_t padded = (static_cast<size_t>(size) + kDataAlign - 1) / kDataAlign * kDataAlign;
            if (size > (8u << 20) || at + size > bytes.size()) {
                error = std::format("the file '{}' in the .psu save is cut short", name);
                return false;
            }
            PsuFile f;
            f.name = name, f.created = created, f.modified = modified;
            f.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                          bytes.begin() + static_cast<std::ptrdiff_t>(at + size));
            save.files.push_back(std::move(f));
            at += std::min(padded, bytes.size() - at);
        } else if (!(m & 0x20) || (name != "." && name != "..")) {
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
    if (!fs::is_directory(dir, ec)) {
        error = std::format("the card has no save '{}'", folder);
        return false;
    }
    save.folder = std::string(folder);
    std::vector<fs::path> names;
    for (const auto& f : fs::directory_iterator(dir, ec))
        if (f.is_regular_file(ec) && !f.path().filename().string().ends_with(".tmp")) names.push_back(f.path());
    std::ranges::sort(names);
    system::DateTime newest;
    bool first = true;
    try {
        for (const fs::path& p : names) {
            PsuFile f;
            f.name = p.filename().string();
            f.data = read_all(p);
            f.created = f.modified = file_time_to_date_time(p);
            if (first || system::unix_from_date_time(f.modified, 0) > system::unix_from_date_time(newest, 0))
                newest = f.modified;
            first = false;
            save.files.push_back(std::move(f));
        }
    } catch (const std::exception& e) {
        error = std::format("a file of the save could not be read: {}", e.what());
        return false;
    }
    save.created = save.modified = newest;
    return true;
}

bool write_save(const fs::path& card, const PsuSave& save, bool replace, std::string& error) {
    if (!valid_name(save.folder)) {
        error = "that is not a save folder name";
        return false;
    }
    std::error_code ec;
    const fs::path target = card / save.folder;
    const bool exists = fs::exists(target, ec);
    if (exists && !replace) {
        error = std::format("the card already holds a save named '{}'", save.folder);
        return false;
    }
    // Room: the new save's clusters against the free space plus what the old one gives back.
    u64 needed = (save.files.size() + 2 + 1) / 2;
    for (const PsuFile& f : save.files) needed += clusters_for(f.data.size());
    needed += 1; // the save's entry in the root directory (the root's own clusters grow every second entry)
    u64 available = free_clusters(card);
    if (exists) {
        u64 old = 1;
        for (const auto& f : fs::directory_iterator(target, ec))
            if (f.is_regular_file(ec)) old += clusters_for(f.file_size(ec));
        available += old;
    }
    if (needed > available) {
        error = std::format("the card has {} KB free and the save needs about {} KB", available, needed);
        return false;
    }
    const fs::path staging = card.parent_path() / (card.filename().string() + ".import");
    try {
        fs::remove_all(staging, ec);
        fs::create_directories(staging);
        for (const PsuFile& f : save.files) {
            if (!valid_name(f.name)) {
                error = std::format("'{}' is not a file name a memory card can hold", f.name);
                fs::remove_all(staging, ec);
                return false;
            }
            write_file(staging / f.name, f.data);
            set_file_time(staging / f.name, f.modified);
        }
        if (exists) fs::remove_all(target, ec);
        fs::create_directories(card);
        fs::rename(staging, target);
    } catch (const std::exception& e) {
        fs::remove_all(staging, ec);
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
    if (!fs::is_directory(card / std::string(folder), ec)) {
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
