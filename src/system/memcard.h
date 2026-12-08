#pragma once
// Memory cards on the host (DESIGN.txt section 3, "mc"; knowledge/memory_cards.md). A card is a folder
// (data/user/memcards/slot1, slot2); each save is a folder inside it holding the save's files (icon.sys, the icon
// models and the data files). The listing, the .psu import and export (uLaunchELF's and mymc's single-save format)
// and the free-space accounting live here, pure host code the overlay and `run --selftest cards` use, and libmc2's
// native shares the accounting so the game and the overlay agree on how full a card is.

#include <string>
#include <vector>

#include "common/file.h"
#include "system/console_clock.h"

namespace p3fes::memcard {

inline constexpr size_t kSlots = 2;
// An empty formatted 8 MB card has this many allocatable 1,024-byte clusters (UNVERIFIED, knowledge/iop_services.md
// S-MC2-GEOMETRY).
inline constexpr u64 kAllocatableClusters = 8135;

u64 clusters_for(u64 bytes);
// The clusters a card folder uses: each directory (the root included) ceil(entries / 2) with "." and ".." counted,
// each file ceil(size / 1024).
u64 used_clusters(const fs::path& card);
u64 free_clusters(const fs::path& card);
u64 directory_clusters(const fs::path& directory, unsigned extra_entries = 0);
bool linked_entry(const fs::path& path);
void replace_contents(const fs::path& card, const fs::path& target, std::span<const u8> data);
struct EntryTimes { system::DateTime created, modified; };
EntryTimes entry_times(const fs::path& path, int offset_minutes = 0);

// An exclusively created sibling of a card, on the same volume for atomic renames.
class CardStaging {
public:
    explicit CardStaging(const fs::path& card);
    ~CardStaging();
    CardStaging(const CardStaging&) = delete;
    CardStaging& operator=(const CardStaging&) = delete;
    fs::path path;
    bool keep = false;
};

// A save as the overlay lists it.
struct SaveInfo {
    std::string folder; // the directory name on the card (e.g. BASLUS-21621Save1)
    std::string title;  // icon.sys's title in UTF-8 (empty when there is none or it cannot be read)
    u32 files = 0;
    u64 bytes = 0;           // the files' total size
    u64 clusters = 0;        // what the save takes on the card
    bool carry_over = false; // an original Persona 3 save (BASLUS-21569Save...) that FES imports
    system::DateTime modified;
};
std::vector<SaveInfo> list_saves(const fs::path& card);

// icon.sys: "PS2D", the line break position at +6 and 68 bytes of Shift-JIS title at +0xC0. Returns the title with the
// two lines joined by a space, or an empty string when the file is not an icon.sys.
std::string icon_sys_title(std::span<const u8> icon_sys);
std::string shift_jis_to_utf8(std::span<const u8> text);

// ---- .psu ----
struct PsuFile {
    std::string name;
    std::vector<u8> data;
    system::DateTime created, modified;
};
struct PsuSave {
    std::string folder;
    system::DateTime created, modified;
    std::vector<PsuFile> files;
};
// The bytes of a .psu: 512-byte entries in the card's directory-entry layout (the save's directory, ".", "..", then
// each file's entry followed by its data padded to 1,024 bytes). Deterministic.
std::vector<u8> write_psu(const PsuSave& save);
bool parse_psu(std::span<const u8> bytes, PsuSave& save, std::string& error);
// A name the card may hold: 1 to 31 characters, none of / \ : * ? " < > | or a control character, not "." or "..".
bool valid_name(std::string_view name);

// Reads a save folder into memory, and puts one into a card as a new folder (the old one is replaced when `replace`):
// written beside the card and renamed in, so a failure leaves the card as it was. False with a message in plain words.
bool read_save(const fs::path& card, std::string_view folder, PsuSave& save, std::string& error);
bool write_save(const fs::path& card, const PsuSave& save, bool replace, std::string& error);

bool export_psu(const fs::path& card, std::string_view folder, const fs::path& psu, std::string& error);
bool import_psu(const fs::path& psu, const fs::path& card, bool replace, std::string& imported_folder,
                std::string& error);
bool delete_save(const fs::path& card, std::string_view folder, std::string& error);

} // namespace p3fes::memcard
