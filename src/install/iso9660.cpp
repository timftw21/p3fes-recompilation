#include "install/iso9660.h"

namespace p3fes {

namespace {

std::string trimmed(std::span<const u8> bytes) {
    std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    while (!text.empty() && (text.back() == ' ' || text.back() == '\0')) text.pop_back();
    return text;
}

// "YYYYMMDDHHMMSScc" plus a signed offset in 15-minute units.
std::string long_date(std::span<const u8> d) {
    if (d[0] == '0' && d[1] == '0' && d[2] == '0' && d[3] == '0') return {};
    const auto s = [&](size_t at, size_t n) { return std::string(reinterpret_cast<const char*>(d.data() + at), n); };
    const int quarter = static_cast<s8>(d[16]);
    const int minutes = quarter * 15;
    return std::format("{}-{}-{} {}:{}:{}.{} {}{:02}:{:02}", s(0, 4), s(4, 2), s(6, 2), s(8, 2), s(10, 2), s(12, 2),
                       s(14, 2), minutes < 0 ? '-' : '+', std::abs(minutes) / 60, std::abs(minutes) % 60);
}

std::string short_date(std::span<const u8> d) {
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", 1900 + d[0], d[1], d[2], d[3], d[4], d[5]);
}

}  // namespace

IsoVolume::IsoVolume(const FileSource& file, u64 base, u64 limit, std::string name)
    : file_(file), base_(base), limit_(limit), name_(std::move(name)) {
    std::array<u8, kSectorSize> pvd{};
    if (base_ + 17 * kSectorSize > file_.size()) fail("{}: too small for an ISO 9660 volume", name_);
    file_.read(base_ + 16 * kSectorSize, pvd);
    if (pvd[0] != 1 || std::memcmp(pvd.data() + 1, "CD001", 5) != 0)
        fail("{}: no ISO 9660 primary volume descriptor at sector 16", name_);
    const std::span<const u8> p(pvd);
    info_.system_id = trimmed(p.subspan(8, 32));
    info_.volume_id = trimmed(p.subspan(40, 32));
    info_.volume_space_sectors = load<u32>(p, 80);
    info_.volume_set_id = trimmed(p.subspan(190, 128));
    info_.publisher_id = trimmed(p.subspan(318, 128));
    info_.preparer_id = trimmed(p.subspan(446, 128));
    info_.application_id = trimmed(p.subspan(574, 128));
    info_.copyright_file_id = trimmed(p.subspan(702, 37));
    info_.abstract_file_id = trimmed(p.subspan(739, 37));
    info_.bibliographic_file_id = trimmed(p.subspan(776, 37));
    info_.created = long_date(p.subspan(813, 17));
    info_.modified = long_date(p.subspan(830, 17));
    if (u64{info_.volume_space_sectors} * kSectorSize > limit_)
        fail("{}: the volume claims {} sectors, more than its {} bytes", name_, info_.volume_space_sectors, limit_);
    const auto root = p.subspan(156, 34);
    walk(load<u32>(root, 2), load<u32>(root, 10), "", 0);
    std::ranges::sort(files_, [](const IsoEntry& a, const IsoEntry& b) {
        return a.lba != b.lba ? a.lba < b.lba : a.path < b.path;
    });
}

void IsoVolume::walk(u32 lba, u32 size, const std::string& prefix, int depth) {
    if (depth > 16) fail("{}: directories nest deeper than 16 levels at {}", name_, prefix);
    if (u64{lba} * kSectorSize + size > limit_) fail("{}: directory {} lies outside the volume", name_, prefix);
    ++info_.directories;
    std::vector<u8> data(size);
    file_.read(base_ + u64{lba} * kSectorSize, data);
    size_t i = 0;
    while (i < data.size()) {
        const u8 length = data[i];
        if (length == 0) {
            i = (i / kSectorSize + 1) * kSectorSize;
            continue;
        }
        if (length < 34 || i + length > data.size()) fail("{}: bad directory record in {}", name_, prefix);
        const std::span<const u8> rec(data.data() + i, length);
        i += length;
        const u8 name_length = rec[32];
        if (33u + name_length > length) fail("{}: bad name length in {}", name_, prefix);
        std::string name(reinterpret_cast<const char*>(rec.data() + 33), name_length);
        if (depth == 0) {
            const std::string visible = name == std::string(1, '\0') ? "." : name == std::string(1, '\1') ? ".." : name;
            root_entries_.push_back({visible, load<u32>(rec, 10), (rec[25] & 2) != 0});
        }
        if (name == std::string(1, '\0') || name == std::string(1, '\1')) continue;
        if (const auto semicolon = name.find(';'); semicolon != std::string::npos) name.resize(semicolon);
        if (!name.empty() && name.back() == '.') name.pop_back();
        const u32 extent = load<u32>(rec, 2);
        const u32 extent_size = load<u32>(rec, 10);
        const bool directory = (rec[25] & 2) != 0;
        if (directory) {
            walk(extent, extent_size, prefix + name + "/", depth + 1);
        } else {
            if (u64{extent} * kSectorSize + extent_size > limit_)
                fail("{}: file {}{} lies outside the volume", name_, prefix, name);
            files_.push_back({prefix + name, extent, extent_size, short_date(rec.subspan(18, 7)),
                              u64{lba} * kSectorSize + i - length});
        }
    }
}

const IsoEntry* IsoVolume::find(std::string_view path) const {
    const std::string wanted = lower(path);
    for (const IsoEntry& e : files_)
        if (lower(e.path) == wanted) return &e;
    return nullptr;
}

void IsoVolume::read(const IsoEntry& entry, u64 offset, std::span<u8> out) const {
    if (offset > entry.size || entry.size - offset < out.size())
        fail("{}: read of {} bytes at {} is past the end of {}", name_, out.size(), offset, entry.path);
    file_.read(file_offset(entry) + offset, out);
}

std::vector<u8> IsoVolume::read_all(const IsoEntry& entry) const {
    std::vector<u8> data(entry.size);
    read(entry, 0, data);
    return data;
}

std::vector<u8> IsoVolume::read_head(const IsoEntry& entry, u32 max_bytes) const {
    std::vector<u8> data(std::min(entry.size, max_bytes));
    read(entry, 0, data);
    return data;
}

}  // namespace p3fes
