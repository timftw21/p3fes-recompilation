#pragma once
// ISO 9660 (ECMA-119) volumes: the PS2 disc itself and the volumes inside CRI CVM archives. Read-only,
// positional: every read goes to the underlying file at base + sector * 2048.

#include "common/file.h"

namespace p3fes {

inline constexpr u32 kSectorSize = 2048;

struct IsoEntry {
    std::string path;  // "DIR/NAME.EXT", version suffix removed, as stored (upper case)
    u32 lba = 0;       // relative to the volume's sector 0
    u32 size = 0;
    std::string recorded;  // the record's date and time, "YYYY-MM-DD HH:MM:SS"
    u64 record_offset = 0; // byte offset of the directory record relative to the volume
};

struct IsoDirectoryEntry {
    std::string name;
    u32 size;
    bool directory;
};

struct IsoVolumeInfo {
    std::string system_id, volume_id, volume_set_id, publisher_id, preparer_id, application_id;
    std::string copyright_file_id, abstract_file_id, bibliographic_file_id;
    std::string created, modified;  // "YYYY-MM-DD HH:MM:SS.cc +hh:mm"
    u32 volume_space_sectors = 0;
    u32 directories = 0;
};

class IsoVolume {
public:
    // base: byte offset of the volume's sector 0 in the file; limit: bytes the volume may occupy.
    IsoVolume(const FileSource& file, u64 base, u64 limit, std::string name);

    const std::string& name() const { return name_; }
    u64 base() const { return base_; }
    const IsoVolumeInfo& info() const { return info_; }
    const std::vector<IsoEntry>& files() const { return files_; }  // sorted by LBA, then path
    const std::vector<IsoDirectoryEntry>& root_entries() const { return root_entries_; }
    const IsoEntry* find(std::string_view path) const;              // case-insensitive

    u64 file_offset(const IsoEntry& entry) const { return base_ + u64{entry.lba} * kSectorSize; }
    void read(const IsoEntry& entry, u64 offset, std::span<u8> out) const;
    std::vector<u8> read_all(const IsoEntry& entry) const;
    std::vector<u8> read_head(const IsoEntry& entry, u32 max_bytes) const;

private:
    void walk(u32 lba, u32 size, const std::string& prefix, int depth);

    const FileSource& file_;
    u64 base_ = 0, limit_ = 0;
    std::string name_;
    IsoVolumeInfo info_;
    std::vector<IsoEntry> files_;
    std::vector<IsoDirectoryEntry> root_entries_;
};

}  // namespace p3fes
