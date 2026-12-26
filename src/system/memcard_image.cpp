// Raw 8 MB memory card images (.ps2) on the host: the console's card file system read into saves and written from them
// (knowledge/memory_cards.md, M-RAW-*). The layout is recalled from the public descriptions of the format (mymc's
// ps2mc.py and ps2mc_ecc.py, ps2savetools' "PlayStation 2 Memory Card File System"); `run --selftest cards` checks that
// what is written reads back and that hostile images are refused.

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <set>
#include <utility>

#include "system/memcard.h"

namespace p3fes::memcard {

namespace {

constexpr u32 kPages = 16384, kPageData = 512, kSpare = 16, kPagesPerCluster = 2, kPagesPerBlock = 16;
constexpr u32 kCluster = kPageData * kPagesPerCluster, kClusters = kPages / kPagesPerCluster;
constexpr u32 kEntry = 512, kEntriesPerCluster = kCluster / kEntry, kFatPerCluster = kCluster / 4;
// A formatted 8 MB card has indirect FAT cluster 8, FAT clusters 9 to 40, the physical allocation
// area from 41 (8,135 clusters including replacements) and two backup erase blocks at the end.
constexpr u32 kIndirectCluster = 8, kFatFirstCluster = 9, kFatClusters = 32, kAllocOffset = 41;
constexpr u32 kAllocEnd = kClusters - kAllocOffset - 2 * kPagesPerBlock / kPagesPerCluster;
constexpr u32 kBackupBlock1 = kPages / kPagesPerBlock - 1, kBackupBlock2 = kBackupBlock1 - 1;
constexpr u32 kChainEnd = 0xFFFF'FFFF, kFree = 0x7FFF'FFFF, kInUse = 0x8000'0000;
constexpr u16 kModeDirectory = 0x8427, kModeDotDot = 0xA426, kModeFile = 0x8497;
constexpr u16 kExists = 0x8000, kIsFile = 0x0010, kIsDirectory = 0x0020;
constexpr char kMagic[] = "Sony PS2 Memory Card Format ";
constexpr char kVersion[] = "1.2.0.0";
static_assert(kAllocatableClusters <= kAllocEnd);

struct Tables {
    std::array<u8, 256> parity{}, column{};
    Tables() {
        constexpr std::array<u8, 7> masks = {0x55, 0x33, 0x0F, 0x00, 0xAA, 0xCC, 0xF0};
        for (u32 b = 0; b < 256; ++b) parity[b] = static_cast<u8>(std::popcount(b) & 1);
        for (u32 b = 0; b < 256; ++b) {
            u8 m = 0;
            for (u32 i = 0; i < masks.size(); ++i) m |= static_cast<u8>(parity[b & masks[i]] << i);
            column[b] = m;
        }
    }
};
const Tables& tables() {
    static const Tables t;
    return t;
}

// The image as clusters of 1,024 data bytes, whatever its page layout.
class Reader {
public:
    Reader(std::span<const u8> bytes, bool ecc) : bytes_(bytes), stride_(ecc ? kPageData + kSpare : kPageData) {}
    void cluster(u32 index, u8* out) const {
        for (u32 p = 0; p < kPagesPerCluster; ++p)
            std::memcpy(out + p * kPageData, bytes_.data() + size_t{index * kPagesPerCluster + p} * stride_, kPageData);
    }
    std::span<const u8> page(u32 index) const { return bytes_.subspan(size_t{index} * stride_, kPageData); }

private:
    std::span<const u8> bytes_;
    size_t stride_;
};

struct Entry {
    u16 mode = 0;
    u32 length = 0, cluster = 0;
    system::DateTime created, modified;
    std::string name;
};

Entry decode_entry(const u8* e) {
    Entry out;
    out.mode = load<u16>(e);
    out.length = load<u32>(e + 4);
    out.created = system::decode_mc_time(e + 8);
    out.cluster = load<u32>(e + 0x10);
    out.modified = system::decode_mc_time(e + 0x18);
    out.name = std::string(c_string(std::span<const u8>(e + 0x40, 32)));
    return out;
}

void encode_entry(u8* e, u16 mode, u32 length, u32 cluster, u32 dir_entry, const system::DateTime& created,
                  const system::DateTime& modified, std::string_view name) {
    std::memset(e, 0, kEntry);
    std::memcpy(e, &mode, 2);
    std::memcpy(e + 4, &length, 4);
    system::encode_mc_time(created, e + 8);
    std::memcpy(e + 0x10, &cluster, 4);
    std::memcpy(e + 0x14, &dir_entry, 4);
    system::encode_mc_time(modified, e + 0x18);
    std::memcpy(e + 0x40, name.data(), std::min<size_t>(name.size(), 31));
}

// The card after its superblock is read: the FAT of the allocatable clusters, and chains through it.
class Card {
public:
    Card(const Reader& r, u32 alloc_offset, u32 alloc_end) : r_(r), offset_(alloc_offset), end_(alloc_end) {}
    std::vector<u32> fat;

    // The chain from `first` (relative to the allocatable area), each cluster once, ending at the end marker.
    bool chain(u32 first, std::vector<u32>& out, std::string& error) {
        out.clear();
        for (u32 c = first;;) {
            if (c >= end_) {
                error = "the card image has a broken cluster chain";
                return false;
            }
            out.push_back(c);
            // Consume the link in our private FAT. A second visit, even from another
            // file or directory, would give the same cluster two owners.
            const u32 next = std::exchange(fat[c], 0u);
            if (!(next & kInUse)) {
                error = "the card image has a chain through a free or already used cluster";
                return false;
            }
            if (next == kChainEnd) return true;
            c = next & ~kInUse;
        }
    }
    void read(u32 relative, u8* out) const { r_.cluster(offset_ + relative, out); }

private:
    const Reader& r_;
    u32 offset_, end_;
};

// The entries of a directory whose first cluster is `first` and which holds `count` entries.
bool read_directory(Card& card, u32 first, u32 count, std::vector<Entry>& out, std::string& error) {
    out.clear();
    if (count < 2 || count > kMaxDirectoryEntries) {
        error = "the card image has a directory with an impossible number of entries";
        return false;
    }
    std::vector<u32> clusters;
    if (!card.chain(first, clusters, error)) return false;
    if (clusters.size() * kEntriesPerCluster < count) {
        error = "the card image has a directory shorter than its entries";
        return false;
    }
    std::array<u8, kCluster> buffer{};
    for (u32 i = 0; i < count; ++i) {
        if (i % kEntriesPerCluster == 0) card.read(clusters[i / kEntriesPerCluster], buffer.data());
        out.push_back(decode_entry(buffer.data() + (i % kEntriesPerCluster) * kEntry));
    }
    for (size_t i = 0; i < 2; ++i) {
        if (out[i].name != (i ? ".." : ".") ||
            (out[i].mode & (kExists | kIsFile | kIsDirectory)) != (kExists | kIsDirectory)) {
            error = "the card image has invalid self or parent directory entries";
            return false;
        }
    }
    return true;
}

// Names in an image must stay distinct when materialised on a Windows card.
bool unique_name(std::set<std::string>& names, const std::string& name, std::string& error) {
    if (valid_name(name) && names.insert(lower(name)).second) return true;
    error = std::format("invalid or duplicate card entry '{}'", name);
    return false;
}

} // namespace

std::array<u8, 3> card_ecc(std::span<const u8, 128> chunk) {
    const Tables& t = tables();
    u8 column = 0x77, line0 = 0x7F, line1 = 0x7F;
    for (u32 i = 0; i < 128; ++i) {
        const u8 b = chunk[i];
        column ^= t.column[b];
        if (t.parity[b]) {
            line0 ^= static_cast<u8>(~i);
            line1 ^= static_cast<u8>(i);
        }
    }
    return {column, static_cast<u8>(line0 & 0x7F), line1};
}

bool parse_card_image(std::span<const u8> bytes, CardImageContents& contents, std::string& error) {
    contents = CardImageContents{};
    if (bytes.size() != kCardImageBytes && bytes.size() != kCardImageBytesNoEcc) {
        error = std::format("this file is {} bytes, not an 8 MB memory card image ({} bytes with ECC, {} without)",
                            bytes.size(), kCardImageBytes, kCardImageBytesNoEcc);
        return false;
    }
    const Reader reader(bytes, bytes.size() == kCardImageBytes);
    const std::span<const u8> super = reader.page(0);
    if (std::memcmp(super.data(), kMagic, sizeof kMagic - 1) != 0) {
        error = "this file is not a formatted PS2 memory card image (no superblock)";
        return false;
    }
    const u16 page_len = load<u16>(super, 0x28), pages_per_cluster = load<u16>(super, 0x2A);
    const u32 clusters_per_card = load<u32>(super, 0x30), alloc_offset = load<u32>(super, 0x34),
              alloc_end = load<u32>(super, 0x38), root = load<u32>(super, 0x3C);
    if (page_len != kPageData || pages_per_cluster != kPagesPerCluster || clusters_per_card != kClusters ||
        alloc_offset >= kClusters || alloc_end == 0 || alloc_end > kClusters - alloc_offset) {
        error = "the card image's superblock describes a card this build cannot read (not an 8 MB card)";
        return false;
    }
    // The FAT: ifc_list (32 words at 0x50) names the indirect clusters, each listing FAT clusters of 256 entries.
    Card card(reader, alloc_offset, alloc_end);
    card.fat.assign(alloc_end, kFree);
    std::array<u8, kCluster> indirect{}, fat{};
    std::set<u32> fat_clusters;
    for (u32 k = 0; k < alloc_end; k += kFatPerCluster) {
        const u32 fat_index = k / kFatPerCluster, ifc = load<u32>(super, 0x50 + 4 * (fat_index / kFatPerCluster));
        if (!ifc || ifc >= alloc_offset) {
            error = "the card image's FAT is out of range";
            return false;
        }
        reader.cluster(ifc, indirect.data());
        const u32 fat_cluster = load<u32>(indirect.data() + 4 * (fat_index % kFatPerCluster));
        if (!fat_cluster || fat_cluster >= alloc_offset || fat_cluster == ifc || !fat_clusters.insert(fat_cluster).second) {
            error = "the card image's FAT is out of range or overlaps another table";
            return false;
        }
        reader.cluster(fat_cluster, fat.data());
        for (u32 i = 0; i < kFatPerCluster && k + i < alloc_end; ++i) card.fat[k + i] = load<u32>(fat.data() + 4 * i);
    }
    // The root: its "." entry holds the number of entries.
    std::array<u8, kCluster> first{};
    if (root != 0) {
        error = "the card image's root directory must start at allocation cluster zero";
        return false;
    }
    card.read(root, first.data());
    std::vector<Entry> root_entries;
    if (!read_directory(card, root, load<u32>(first.data() + 4), root_entries, error)) return false;
    std::array<u8, kCluster> data{};
    std::set<std::string> folders;
    for (size_t i = 2; i < root_entries.size(); ++i) {
        const Entry& d = root_entries[i];
        if (!(d.mode & kExists)) continue; // a deleted entry
        if (!(d.mode & kIsDirectory)) {
            contents.skipped.push_back(std::format("{} (a file in the root, not a save)", d.name));
            continue;
        }
        if (!valid_name(d.name)) {
            contents.skipped.push_back(std::format("{} (a name this build's cards cannot hold)", d.name));
            continue;
        }
        if (!unique_name(folders, d.name, error)) return false;
        std::vector<Entry> entries;
        if (!read_directory(card, d.cluster, d.length, entries, error)) return false;
        PsuSave save;
        save.folder = d.name, save.created = d.created, save.modified = d.modified;
        std::set<std::string> files;
        std::string why;
        for (size_t j = 2; j < entries.size() && why.empty(); ++j) {
            const Entry& f = entries[j];
            if (!(f.mode & kExists)) continue;
            if (!(f.mode & kIsFile)) why = "it holds a folder";
            else if (!valid_name(f.name)) why = std::format("it holds a file named '{}'", f.name);
            else if (f.length > (8u << 20)) why = "it holds a file larger than a card";
            if (!why.empty()) break;
            if (!unique_name(files, f.name, error)) return false;
            PsuFile file;
            file.name = f.name, file.created = f.created, file.modified = f.modified;
            if (f.length) {
                std::vector<u32> clusters;
                if (!card.chain(f.cluster, clusters, error)) return false;
                if (clusters.size() * size_t{kCluster} < f.length) {
                    error = std::format("the file {}/{} in the card image is cut short", d.name, f.name);
                    return false;
                }
                file.data.resize(f.length);
                for (size_t c = 0; c * kCluster < f.length; ++c) {
                    card.read(clusters[c], data.data());
                    std::memcpy(file.data.data() + c * kCluster, data.data(),
                                std::min<size_t>(kCluster, f.length - c * kCluster));
                }
            }
            save.files.push_back(std::move(file));
        }
        if (!why.empty()) {
            contents.skipped.push_back(std::format("{} ({}, which this build's cards cannot hold)", d.name, why));
            continue;
        }
        contents.saves.push_back(std::move(save));
    }
    return true;
}

std::vector<u8> write_card_image(const std::vector<PsuSave>& saves, bool ecc, std::string& error) {
    if (saves.size() > kMaxDirectoryEntries - 2) {
        error = "too many saves for a card directory";
        return {};
    }
    std::set<std::string> folders;
    const auto dir_clusters = [](size_t entries) { return static_cast<u32>((entries + 1) / kEntriesPerCluster); };
    u64 needed = dir_clusters(saves.size() + 2);
    for (const PsuSave& s : saves) {
        if (!unique_name(folders, s.folder, error)) return {};
        if (s.files.size() > kMaxDirectoryEntries - 2) {
            error = "too many files for a save directory";
            return {};
        }
        std::set<std::string> files;
        needed += dir_clusters(s.files.size() + 2);
        for (const PsuFile& f : s.files) {
            if (!unique_name(files, f.name, error)) return {};
            needed += clusters_for(f.data.size());
        }
    }
    if (needed > kAllocatableClusters) {
        error = std::format("the saves need {} KB, more than one 8 MB card holds ({} KB)", needed, kAllocatableClusters);
        return {};
    }
    // The data area, cluster by cluster (allocated in order from the root), and the FAT.
    std::vector<u8> clusters(size_t{kClusters} * kCluster, 0);
    std::vector<u32> fat(size_t{kFatClusters} * kFatPerCluster, kFree);
    u32 next = 0;
    const auto allocate = [&](u32 count) {
        const u32 start = next;
        for (u32 i = 0; i < count; ++i) fat[start + i] = i + 1 < count ? kInUse | (start + i + 1) : kChainEnd;
        next += count;
        return start;
    };
    const auto at = [&](u32 relative) { return clusters.data() + size_t{kAllocOffset + relative} * kCluster; };
    const system::DateTime now = saves.empty() ? system::DateTime{} : saves.front().modified;
    const u32 root = allocate(dir_clusters(saves.size() + 2));
    const auto root_entry = [&](size_t i) { return at(root + static_cast<u32>(i / 2)) + (i % 2) * kEntry; };
    encode_entry(root_entry(0), kModeDirectory, static_cast<u32>(saves.size() + 2), 0, 0, now, now, ".");
    encode_entry(root_entry(1), kModeDotDot, 0, 0, 0, now, now, "..");
    for (size_t i = 0; i < saves.size(); ++i) {
        const PsuSave& s = saves[i];
        const u32 dir = allocate(dir_clusters(s.files.size() + 2));
        encode_entry(root_entry(i + 2), kModeDirectory, static_cast<u32>(s.files.size() + 2), dir, 0, s.created,
                     s.modified, s.folder);
        const auto entry = [&](size_t j) { return at(dir + static_cast<u32>(j / 2)) + (j % 2) * kEntry; };
        encode_entry(entry(0), kModeDirectory, 0, root, static_cast<u32>(i + 2), s.created, s.modified, ".");
        encode_entry(entry(1), kModeDotDot, 0, 0, 0, s.created, s.modified, "..");
        for (size_t j = 0; j < s.files.size(); ++j) {
            const PsuFile& f = s.files[j];
            const u32 count = static_cast<u32>(clusters_for(f.data.size()));
            const u32 start = count ? allocate(count) : kChainEnd;
            encode_entry(entry(j + 2), kModeFile, static_cast<u32>(f.data.size()), start, 0, f.created, f.modified,
                         f.name);
            if (count) std::memcpy(at(start), f.data.data(), f.data.size());
        }
    }
    // The superblock, the indirect FAT cluster and the FAT clusters.
    u8* super = clusters.data();
    std::memcpy(super, kMagic, sizeof kMagic - 1);
    std::memcpy(super + 0x1C, kVersion, sizeof kVersion - 1);
    const auto put16 = [](u8* p, u16 v) { std::memcpy(p, &v, 2); };
    const auto put32 = [](u8* p, u32 v) { std::memcpy(p, &v, 4); };
    put16(super + 0x28, kPageData);
    put16(super + 0x2A, kPagesPerCluster);
    put16(super + 0x2C, kPagesPerBlock);
    put16(super + 0x2E, 0xFF00);
    put32(super + 0x30, kClusters);
    put32(super + 0x34, kAllocOffset);
    put32(super + 0x38, kAllocEnd);
    put32(super + 0x3C, root);
    put32(super + 0x40, kBackupBlock1);
    put32(super + 0x44, kBackupBlock2);
    put32(super + 0x50, kIndirectCluster);
    for (u32 i = 0; i < 32; ++i) put32(super + 0xD0 + 4 * i, 0xFFFF'FFFF); // no bad blocks
    super[0x150] = 2;    // card type: PS2
    super[0x151] = 0x2B; // card flags as a card reports them: 0x01 ECC, 0x08 bad blocks listed, not 0x10 (erased is 0)
    for (u32 i = 0; i < kFatClusters; ++i) {
        put32(clusters.data() + size_t{kIndirectCluster} * kCluster + 4 * i, kFatFirstCluster + i);
        std::memcpy(clusters.data() + size_t{kFatFirstCluster + i} * kCluster, fat.data() + size_t{i} * kFatPerCluster,
                    kCluster);
    }
    // Backup block 2 is erased, which is all ones, the spare bytes too. Anything else tells a console that a write was
    // cut short, and it copies backup block 1 over the erase block named there: zeros would name the superblock's.
    std::memset(clusters.data() + size_t{kBackupBlock2} * kPagesPerBlock * kPageData, 0xFF, kPagesPerBlock * kPageData);
    if (!ecc) return clusters;
    std::vector<u8> image(kCardImageBytes, 0);
    for (u32 p = 0; p < kPages; ++p) {
        u8* page = image.data() + size_t{p} * (kPageData + kSpare);
        if (p / kPagesPerBlock == kBackupBlock2) {
            std::memset(page, 0xFF, kPageData + kSpare);
            continue;
        }
        std::memcpy(page, clusters.data() + size_t{p} * kPageData, kPageData);
        for (u32 c = 0; c < 4; ++c) {
            const auto e = card_ecc(std::span<const u8, 128>(page + c * 128, 128));
            std::memcpy(page + kPageData + c * 3, e.data(), 3);
        }
    }
    return image;
}

bool read_card_image(const fs::path& image, CardImageContents& contents, std::string& error) {
    try {
        const InputFile file(image);
        const u64 size = file.size();
        if (size != kCardImageBytes && size != kCardImageBytesNoEcc) {
            error = std::format("this file is {} bytes, not an 8 MB memory card image", size);
            return false;
        }
        std::vector<u8> bytes(size);
        file.read(0, bytes);
        return parse_card_image(bytes, contents, error);
    } catch (const std::exception& e) {
        error = std::format("the file could not be read: {}", e.what());
        return false;
    }
}

bool import_card_image(const fs::path& image, const fs::path& card, std::vector<std::string>& imported,
                       std::vector<std::string>& skipped, std::string& error) {
    imported.clear(), skipped.clear();
    CardImageContents contents;
    if (!read_card_image(image, contents, error)) return false;
    skipped = contents.skipped;
    for (const PsuSave& save : contents.saves) {
        std::string why;
        if (!write_save(card, save, true, why)) {
            error = std::format("{} could not be imported: {}{}", save.folder, why,
                                imported.empty() ? "" : std::format(" ({} saves were imported before it)", imported.size()));
            return false;
        }
        imported.push_back(save.folder);
    }
    return true;
}

bool export_card_image(const fs::path& card, const fs::path& image, std::string& error) {
    std::vector<PsuSave> saves;
    try {
        // The overlay's best-effort listing can omit inaccessible saves.
        // An export must fail before replacing a backup with an incomplete image.
        if (linked_entry(card) || !fs::is_directory(card) || used_clusters(card) > kAllocatableClusters) {
            error = "the card folder is inaccessible or too large to export";
            return false;
        }
        for (const auto& entry : fs::directory_iterator(card)) {
            if (linked_entry(entry.path())) {
                error = "the card contains a linked entry";
                return false;
            }
            if (!entry.is_directory()) continue;
            PsuSave save;
            if (!read_save(card, entry.path().filename().string(), save, error)) return false;
            saves.push_back(std::move(save));
        }
        std::ranges::sort(saves, {}, &PsuSave::folder);
    } catch (const std::exception& e) {
        error = std::format("the card folder could not be read: {}", e.what());
        return false;
    }
    const std::vector<u8> bytes = write_card_image(saves, true, error);
    if (bytes.empty()) return false;
    try {
        write_file(image, bytes);
    } catch (const std::exception& e) {
        error = std::format("the card image could not be written: {}", e.what());
        return false;
    }
    return true;
}

} // namespace p3fes::memcard
