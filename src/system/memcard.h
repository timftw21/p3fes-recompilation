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
// libmc2 reserves the end of the physical allocation area for replacement blocks.
// Its limit includes the root directory (knowledge/iop_services.md S-MC2-ACCOUNTING).
inline constexpr u64 kAllocatableClusters = 8001;
inline constexpr size_t kMaxDirectoryEntries = 4096; // includes "." and ".."

u64 clusters_for(u64 bytes);
// The clusters a card folder uses: each directory (the root included) ceil(entries / 2) with "." and ".." counted,
// each file ceil(size / 1024).
u64 used_clusters(const fs::path& card);
u64 free_clusters(const fs::path& card);
u64 directory_clusters(const fs::path& directory, unsigned extra_entries = 0);
bool linked_entry(const fs::path& path);
// Replaces a file's contents in one step, its data on the disk first; the file keeps its creation time.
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
// Puts back the saves a program that ended in the middle of a replacement had moved out of the cards in `cards` (the
// folder that holds slot1 and slot2), and removes its staging folders. Never replaces a save the card has, and leaves
// the folders of a program that is still running alone (M-RECOVER). Does not throw for a folder it cannot handle.
void recover_saves(const fs::path& cards);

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

// The Journey reads a header from each of the original US game's numbered saves before loading one in full.
inline constexpr int kCarryOverSlots = 16;
inline constexpr u32 kCarryOverHeader = 56;
int carry_over_index(std::string_view name); // 0 to 15, or -1 for a name FES never checks

// icon.sys: "PS2D", the line break position at +6 and 68 bytes of Shift-JIS title at +0xC0. Returns the title with the
// two lines joined by a space, or an empty string when the file is not an icon.sys.
std::string icon_sys_title(std::span<const u8> icon_sys);
std::string shift_jis_to_utf8(std::span<const u8> text);

// ---- .psu ----
// The times are the card's own: Japan time (M-PSU-TIME).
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
bool read_psu(const fs::path& psu, PsuSave& save, std::string& error);
// A name the card may hold: 1 to 31 characters, none of / \ : * ? " < > | or a control character, not "." or "..".
bool valid_name(std::string_view name);

// Reads a save folder into memory, and puts one into a card as a new folder (the old one is replaced when `replace`):
// written beside the card and renamed in, so a failure leaves the card as it was. False with a message in plain words.
bool read_save(const fs::path& card, std::string_view folder, PsuSave& save, std::string& error);
bool write_save(const fs::path& card, const PsuSave& save, bool replace, std::string& error);

// ---- raw 8 MB card images (.ps2: PCSX2's and mymc's format; knowledge/memory_cards.md M-RAW-*) ----
// The console's card file system: 16,384 pages of 512 bytes, each followed by 16 spare bytes of ECC in an image of
// 8,650,752 bytes (or without them in one of 8,388,608), a superblock, a two-level FAT and 1,024-byte clusters. A save is a
// folder in the root holding only files.
inline constexpr size_t kCardImageBytes = 16384 * 528, kCardImageBytesNoEcc = 16384 * 512;
struct CardImageContents {
    std::vector<PsuSave> saves;
    std::vector<std::string> skipped; // root entries that are not saves this build can hold, with the reason
};
bool parse_card_image(std::span<const u8> bytes, CardImageContents& contents, std::string& error);
bool read_card_image(const fs::path& image, CardImageContents& contents, std::string& error);
// Only the original Persona 3 saves from a .psu, a card image or an extracted save or card folder.
bool read_persona3_saves(const fs::path& source, std::vector<PsuSave>& saves, std::string& error);
// A formatted card holding `saves` (with ECC unless `ecc` is false). Empty, with `error`, when they do not fit.
std::vector<u8> write_card_image(const std::vector<PsuSave>& saves, bool ecc, std::string& error);
// The 3 ECC bytes of 128 bytes of a page (the card's Hamming code).
std::array<u8, 3> card_ecc(std::span<const u8, 128> chunk);
// Imports every save of an image into a card folder (a save of the same name is replaced, as a .psu import does) and
// exports a card folder's saves as one image. False with a message in plain words.
bool import_card_image(const fs::path& image, const fs::path& card, std::vector<std::string>& imported,
                       std::vector<std::string>& skipped, std::string& error);
bool export_card_image(const fs::path& card, const fs::path& image, std::string& error);

bool export_psu(const fs::path& card, std::string_view folder, const fs::path& psu, std::string& error);
bool import_psu(const fs::path& psu, const fs::path& card, bool replace, std::string& imported_folder,
                std::string& error);
bool delete_save(const fs::path& card, std::string_view folder, std::string& error);

} // namespace p3fes::memcard
