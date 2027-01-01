// run --selftest cards | input | play (DESIGN.txt section 8): the pure parts of the playable executable, headless
// and without SDL: the memory card folder model and .psu files, the input mapping and remapping, the settings
// file, the clock helpers, the frame pacer against a clock of its own and the player's packages. Nothing here needs a
// window, and only some of the package checks need the disc (they are left out without it).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <print>
#include <thread>

#include "diagnostics/run.h"
#include "install/disc.h"
#include "mods/files.h"
#include "mods/patches.h"
#include "mods/textures.h"
#include "recompiler/elf.h"
#include "render/gs.h"
#include "system/audio_source.h"
#include "system/console_clock.h"
#include "system/memcard.h"
#include "system/pacer.h"
#include "ui/input_map.h"
#include "ui/settings.h"

namespace p3fes {

namespace {

struct Checks {
    JsonWriter& out;
    bool all = true;
    explicit Checks(JsonWriter& o) : out(o) { out.begin_object().key("checks").begin_array(); }
    // `detail` is a reference to the caller's string, read after `ok` was computed: clang-cl evaluates arguments right to
    // left (as MSVC does), so a string_view of an `error` that the check itself rewrites would be a stale view.
    void check(std::string_view name, bool ok, const std::string& detail = {}) {
        out.begin_object().field("check", name).field("ok", ok);
        if (!detail.empty()) out.field("detail", detail);
        out.end_object();
        std::println(stderr, "{} {}{}{}", ok ? "ok    " : "FAILED", name, ok || detail.empty() ? "" : ": ",
                     ok ? "" : detail);
        all &= ok;
    }
    int finish() {
        out.end_array().field("ok", all).end_object();
        return all ? 0 : 1;
    }
};

std::vector<u8> pattern(size_t size, u32 seed) {
    std::vector<u8> v(size);
    u32 x = seed * 2654435761u + 1;
    for (u8& b : v) {
        x = x * 1664525u + 1013904223u;
        b = static_cast<u8>(x >> 24);
    }
    return v;
}

// icon.sys with a Shift-JIS title of two full-width lines: FES / SAVE.
std::vector<u8> make_icon_sys() {
    std::vector<u8> sys(0x3A0, 0);
    std::memcpy(sys.data(), "PS2D", 4);
    sys[6] = 6; // the line break after the first three characters
    const u8 title[] = {0x82, 0x65, 0x82, 0x64, 0x82, 0x72, 0x82, 0x72, 0x82, 0x60, 0x82, 0x75, 0x82, 0x64};
    std::memcpy(sys.data() + 0xC0, title, sizeof(title));
    return sys;
}

} // namespace

int cards_selftest(const Paths& paths, JsonWriter& out) {
    Checks t(out);
    using namespace memcard;
    const fs::path work = paths.local / "selftest_cards";
    std::error_code ec;
    fs::remove_all(work, ec);
    const fs::path card = work / "slot1";
    fs::create_directories(card);

    // The folder model: one folder per save holding its files.
    const std::vector<u8> icon_sys = make_icon_sys(), data_a = pattern(12345, 1), data_b = pattern(1024, 2), empty;
    fs::create_directories(card / "BASLUS-21621Save1");
    write_file(card / "BASLUS-21621Save1" / "icon.sys", icon_sys);
    write_file(card / "BASLUS-21621Save1" / "BASLUS-21621Save1", data_a);
    write_file(card / "BASLUS-21621Save1" / "list.ico", data_b);
    write_file(card / "BASLUS-21621Save1" / "empty", empty);
    fs::create_directories(card / "BASLUS-21569Save1");
    write_file(card / "BASLUS-21569Save1" / "BASLUS-21569Save1", pattern(300, 3));

    const std::vector<SaveInfo> saves = list_saves(card);
    t.check("the card lists its saves in name order, one per folder",
            saves.size() == 2 && saves[0].folder == "BASLUS-21569Save1" && saves[1].folder == "BASLUS-21621Save1");
    t.check("a save's files, bytes and clusters are counted (the directory takes two entries' worth)",
            saves.size() == 2 && saves[1].files == 4 &&
                saves[1].bytes == icon_sys.size() + data_a.size() + data_b.size() &&
                saves[1].clusters ==
                    3 + clusters_for(icon_sys.size()) + clusters_for(data_a.size()) + clusters_for(data_b.size()),
            saves.size() == 2
                ? std::format("{} files, {} bytes, {} clusters", saves[1].files, saves[1].bytes, saves[1].clusters)
                : "");
    t.check("the original Persona 3 saves (BASLUS-21569Save) are marked as carry-over",
            saves.size() == 2 && saves[0].carry_over && !saves[1].carry_over);
    t.check("icon.sys's Shift-JIS title is read and its two lines joined",
            saves.size() == 2 &&
                saves[1].title ==
                    "\xEF\xBC\xA6\xEF\xBC\xA5\xEF\xBC\xB3 \xEF\xBC\xB3\xEF\xBC\xA1\xEF\xBC\xB6\xEF\xBC\xA5",
            saves.size() == 2 ? saves[1].title : "");
    t.check("a file that is not an icon.sys has no title",
            icon_sys_title(data_b).empty() && icon_sys_title({}).empty());
    t.check("an empty card has 8,000 free clusters (the root directory takes one)", [&] {
        const fs::path blank = work / "blank";
        fs::create_directories(blank);
        return free_clusters(blank) == kAllocatableClusters - 1;
    }());

    // .psu: export, remove, import, and the files are byte-identical.
    const fs::path psu = work / "save1.psu";
    std::string error;
    t.check("a save exports to a .psu file", export_psu(card, "BASLUS-21621Save1", psu, error), error);
    const std::vector<u8> psu_bytes = read_file(psu);
    t.check("the .psu is the save's entry, '.', '..' and then each file's entry and data padded to 1,024 bytes",
            psu_bytes.size() ==
                    512 * 3 + 4 * 512 + 13312 /*12345 bytes*/ + 0 /*empty*/ + 1024 /*icon.sys*/ + 1024 /*list.ico*/
                && load<u16>(psu_bytes, 0) == 0x8427 && load<u32>(psu_bytes, 4) == 6 && psu_bytes[0x40] == 'B' &&
                psu_bytes[512 * 3 + 0x40] != 0,
            std::format("{} bytes", psu_bytes.size()));
    const auto before = [&] {
        std::vector<std::pair<std::string, std::vector<u8>>> files;
        for (const auto& e : fs::directory_iterator(card / "BASLUS-21621Save1"))
            files.emplace_back(e.path().filename().string(), read_file(e.path()));
        std::ranges::sort(files);
        return files;
    }();
    t.check("a save is deleted from the card",
            delete_save(card, "BASLUS-21621Save1", error) && !fs::exists(card / "BASLUS-21621Save1"), error);
    std::string imported;
    t.check("the .psu imports back as a save folder of the same name",
            import_psu(psu, card, false, imported, error) && imported == "BASLUS-21621Save1", error);
    const auto after = [&] {
        std::vector<std::pair<std::string, std::vector<u8>>> files;
        for (const auto& e : fs::directory_iterator(card / "BASLUS-21621Save1"))
            files.emplace_back(e.path().filename().string(), read_file(e.path()));
        std::ranges::sort(files);
        return files;
    }();
    t.check("the imported files are byte-identical to the exported ones (the empty file and the exact multiple too)",
            before == after && before.size() == 4);
    const fs::path psu2 = work / "save1_again.psu";
    t.check("exporting the imported save again gives the same .psu bytes",
            export_psu(card, "BASLUS-21621Save1", psu2, error) && read_file(psu2) == psu_bytes, error);
    {
        // A card's times are Japan time: nine hours ahead of the file's UTC time, whatever the host's zone.
        const auto seconds = [](const system::DateTime& time) { return system::unix_from_date_time(time, 0); };
        const std::string file(reinterpret_cast<const char*>(psu_bytes.data()) + 512 * 3 + 0x40);
        const system::DateTime in_psu = system::decode_mc_time(psu_bytes.data() + 512 * 3 + 0x18),
                               on_disk = entry_times(card / "BASLUS-21621Save1" / file).modified;
        PsuSave dated;
        dated.folder = "DATED";
        dated.created = dated.modified = {2007, 1, 1, 9, 0, 0};
        dated.files = {{"data", {1}, {2006, 12, 31, 9, 30, 0}, {2007, 1, 1, 9, 0, 5}}};
        const fs::path dated_card = work / "dated";
        const bool wrote = write_save(dated_card, dated, false, error);
        const EntryTimes got = wrote ? entry_times(dated_card / "DATED" / "data") : EntryTimes{};
        t.check("a .psu's times are Japan time: the file's UTC time and nine hours, both ways",
                wrote && seconds(in_psu) - seconds(on_disk) == 9 * 3600 &&
                    got.modified == system::DateTime{2007, 1, 1, 0, 0, 5} &&
                    got.created == system::DateTime{2006, 12, 31, 0, 30, 0},
                std::format("{} s, {}", seconds(in_psu) - seconds(on_disk), error));
    }
    t.check("importing over an existing save asks for replace",
            !import_psu(psu, card, false, imported, error) && error.contains("already"), error);
    t.check("importing with replace works", import_psu(psu, card, true, imported, error), error);

    PsuSave collision;
    collision.folder = imported;
    collision.files = {{"data", {1}, {}, {}}, {"DATA", {2}, {}, {}}};
    t.check("a duplicate name in a replacement preserves the previous save",
            !write_save(card, collision, true, error) && read_file(card / imported / imported) == data_a);
    const fs::path filler = card / "filler";
    write_file(filler, {});
    fs::resize_file(filler, free_clusters(card) * 1024);
    t.check("an existing save fits its own space on a full card",
            free_clusters(card) == 0 && import_psu(psu, card, true, imported, error));
    fs::remove(filler);
    {
        // A name no ANSI code page has a character for (half of a surrogate pair).
        const fs::path unnameable = card / std::wstring{L'S', wchar_t{0xD800}};
        fs::create_directories(unnameable);
        size_t found = 0;
        std::string thrown;
        try { found = list_saves(card).size(); } catch (const std::exception& e) { thrown = e.what(); }
        t.check("a folder whose name cannot be a save's is left out of the list", found == 2, thrown);
        fs::remove_all(unnameable);
    }
    {
        PsuSave several;
        several.folder = "SEVERAL";
        for (const char* name : {"a", "b", "c", "d"}) several.files.push_back({name, {1}, {}, {}});
        const fs::path busy_card = work / "busy";
        bool ok = write_save(busy_card, several, false, error), refused = false;
        {
            const InputFile held(busy_card / "SEVERAL" / "c"); // open without letting others delete it
            refused = !delete_save(busy_card, "SEVERAL", error);
        }
        ok = ok && refused && list_saves(busy_card).size() == 1 && list_saves(busy_card)[0].files == 4;
        t.check("a save with a file in use is not deleted, nor any part of it", ok, error);
        t.check("it is deleted once the file is closed, and nothing stays beside the card",
                delete_save(busy_card, "SEVERAL", error) && list_saves(busy_card).empty() &&
                    std::ranges::none_of(fs::directory_iterator(work), [](const fs::directory_entry& e) {
                        return e.path().filename().native().starts_with(L".p3fes-card-");
                    }),
                error);
    }

    // What a program that died in the middle of a replacement leaves beside the cards (M-RECOVER).
    {
        const fs::path cards = work / "recover", slot = cards / "slot2";
        fs::create_directories(slot);
        const auto staged = [&](const fs::path& folder, const char* save, bool unfinished) {
            write_file(folder / "previous" / "slot2" / save / "data", std::vector<u8>{1});
            if (unfinished) write_file(folder / "new" / "data", std::vector<u8>{2});
        };
        const auto first_byte = [&](const char* save) {
            const fs::path file = slot / save / "data";
            return fs::exists(file) ? int{read_file(file).at(0)} : -1;
        };
        // No process has id 1: ids are multiples of 4.
        staged(cards / ".p3fes-card-1-1-0", "LOST", true);
        staged(cards / ".p3fes-card-1-1-1", "TAKEN", true);
        write_file(slot / "TAKEN" / "data", std::vector<u8>{3});
        staged(cards / ".p3fes-card-1-1-2", "REPLACED", false);
        CardStaging live(slot);
        staged(live.path, "BUSY", true);
        // This program's id with another start time: the id was used again.
        const std::string name = display(live.path.filename());
        const fs::path reused = cards / (name.substr(0, name.find('-', std::strlen(".p3fes-card-"))) + "-1-3");
        staged(reused, "REUSED", true);
        recover_saves(cards);
        t.check("a save moved aside by a replacement that never finished goes back to its card",
                first_byte("LOST") == 1 && !fs::exists(cards / ".p3fes-card-1-1-0") && first_byte("REUSED") == 1 &&
                    !fs::exists(reused));
        t.check("it never replaces a save the card has, and is kept", first_byte("TAKEN") == 3 &&
                fs::exists(cards / ".p3fes-card-1-1-1" / "previous" / "slot2" / "TAKEN" / "data"));
        t.check("after a finished replacement the old save is removed, not put back",
                first_byte("REPLACED") == -1 && !fs::exists(cards / ".p3fes-card-1-1-2"));
        t.check("the folder of a program that is still running is left alone",
                first_byte("BUSY") == -1 && fs::exists(live.path / "previous" / "slot2" / "BUSY" / "data") &&
                    fs::exists(live.path / "new" / "data"));
    }

    // Hostile and damaged files are refused with a plain message and leave the card as it was.
    std::vector<u8> bad = psu_bytes;
    bad.resize(bad.size() - 2000);
    PsuSave parsed;
    t.check("a cut-short .psu is refused", !parse_psu(bad, parsed, error) && error.contains("cut short"), error);
    t.check("a file that is not a .psu is refused", !parse_psu(pattern(5000, 9), parsed, error), error);
    PsuSave hostile;
    hostile.folder = "EVIL";
    hostile.files.push_back({"..\\escape", {1, 2, 3}, {}, {}});
    const std::vector<u8> hostile_bytes = write_psu(hostile);
    t.check("a file name that climbs out of the save is refused",
            !parse_psu(hostile_bytes, parsed, error) && error.contains("cannot hold"), error);
    hostile.folder = "..";
    t.check("a save folder named '..' is refused", !parse_psu(write_psu(hostile), parsed, error), error);
    const size_t listed = list_saves(card).size();
    t.check("the card is unchanged after the refusals", listed == 2 && !fs::exists(work / "escape"));
    PsuSave huge;
    huge.folder = "HUGE";
    huge.files.push_back({"big", std::vector<u8>(9u << 20, 7), {}, {}});
    t.check("a save that does not fit the card is refused",
            !write_save(card, huge, false, error) && error.contains("free"), error);
    t.check("names: slashes, colons, control characters and dots are refused, ordinary names pass",
            !valid_name("a/b") && !valid_name("a:b") && !valid_name("..") && !valid_name("") &&
                !valid_name(std::string(32, 'x')) && valid_name("BASLUS-21621Save1") &&
                valid_name(std::string(31, 'x')));

    // Raw card images (.ps2, knowledge/memory_cards.md M-RAW-*): a card's saves go out and come back byte for byte.
    {
        std::vector<PsuSave> all;
        for (const SaveInfo& s : list_saves(card)) {
            PsuSave save;
            if (read_save(card, s.folder, save, error)) all.push_back(std::move(save));
        }
        const auto same = [](const std::vector<PsuSave>& a, const std::vector<PsuSave>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
                if (a[i].folder != b[i].folder || a[i].created != b[i].created || a[i].modified != b[i].modified ||
                    a[i].files.size() != b[i].files.size())
                    return false;
                for (size_t j = 0; j < a[i].files.size(); ++j) {
                    const PsuFile &x = a[i].files[j], &y = b[i].files[j];
                    if (x.name != y.name || x.data != y.data || x.created != y.created || x.modified != y.modified)
                        return false;
                }
            }
            return true;
        };
        t.check("the ECC of 128 zero bytes is 77 7F 7F (the spare area of an erased page)", [] {
            const std::array<u8, 128> zero{};
            const auto e = card_ecc(zero);
            return e[0] == 0x77 && e[1] == 0x7F && e[2] == 0x7F;
        }());
        const std::vector<u8> image = write_card_image(all, true, error);
        t.check("a card's saves write as an 8,650,752-byte image (512-byte pages, each with 16 bytes of ECC)",
                all.size() == 2 && image.size() == kCardImageBytes, error);
        t.check("each page's spare area holds the ECC of its four 128-byte parts", [&] {
            for (const u32 page : {0u, 18u, 82u, 83u, 16383u}) {
                const u8* p = image.data() + size_t{page} * 528;
                for (u32 c = 0; c < 4; ++c) {
                    const auto e = card_ecc(std::span<const u8, 128>(p + c * 128, 128));
                    if (std::memcmp(p + 512 + c * 3, e.data(), 3) != 0) return false;
                }
            }
            return image.size() == kCardImageBytes;
        }());
        const std::vector<u8> plain = write_card_image(all, false, error);
        // A console takes a block 2 that is not erased for a write cut short and copies block 1 over the block it names.
        t.check("backup block 2 is erased to ones, spare bytes too, so a console has nothing to repair", [&] {
            const auto erased = [](const std::vector<u8>& card_image, size_t page_bytes) {
                const size_t block = size_t{16} * page_bytes, at = load<u32>(card_image, 0x44) * block;
                return at == 1022 * block && card_image.size() >= at + block &&
                       std::ranges::all_of(std::span(card_image).subspan(at, block), [](u8 b) { return b == 0xFF; });
            };
            return erased(image, 528) && erased(plain, 512);
        }());
        CardImageContents back;
        const bool parsed_ok = parse_card_image(image, back, error);
        t.check("the image reads back as the same saves, files and times", parsed_ok && same(all, back.saves) &&
                back.skipped.empty(), error);
        CardImageContents back_plain;
        t.check("an image without ECC (8,388,608 bytes) reads back the same",
                plain.size() == kCardImageBytesNoEcc && parse_card_image(plain, back_plain, error) &&
                    same(all, back_plain.saves),
                error);
        const fs::path image_file = work / "card.ps2", other = work / "slot2";
        std::vector<std::string> imported_saves, skipped_saves;
        std::vector<PsuSave> other_saves;
        const bool through_files = export_card_image(card, image_file, error) &&
                                   import_card_image(image_file, other, imported_saves, skipped_saves, error);
        for (const SaveInfo& s : list_saves(other)) {
            PsuSave save;
            if (read_save(other, s.folder, save, error)) other_saves.push_back(std::move(save));
        }
        t.check("a card exported to a .ps2 file imports into an empty card with the same files and times",
                through_files && imported_saves.size() == 2 && same(all, other_saves), error);
        std::vector<u8> looped = image;
        const u32 to_itself = 0x8000'0000; // the root's FAT entry points back at the root (FAT cluster 9 is page 18)
        std::memcpy(looped.data() + 18 * 528, &to_itself, 4);
        CardImageContents refused;
        t.check("an image whose FAT loops is refused", !parse_card_image(looped, refused, error) &&
                error.contains("chain"), error);
        t.check("a file of another size and an unformatted image are refused",
                !parse_card_image(pattern(1000, 4), refused, error) &&
                    !parse_card_image(std::vector<u8>(kCardImageBytes, 0), refused, error) &&
                    error.contains("superblock"),
                error);
        PsuSave big;
        big.folder = "BIG";
        big.files.push_back({"data", std::vector<u8>(8u << 20, 1), {}, {}});
        t.check("saves that do not fit one card are refused",
                write_card_image({big}, true, error).empty() && error.contains("more than"), error);
    }

    // The clock helpers.
    const system::DateTime epoch = system::date_time_from_unix(0, 0);
    t.check("unix time 0 is 1970-01-01 00:00:00",
            epoch.year == 1970 && epoch.month == 1 && epoch.day == 1 && epoch.hour == 0);
    const system::DateTime jst = system::date_time_from_unix(1167609600, 9 * 60);
    t.check("2007-01-01 00:00 UTC in UTC+9 reads 09:00 on the same day",
            jst.year == 2007 && jst.month == 1 && jst.day == 1 && jst.hour == 9 && jst.minute == 0);
    const system::DateTime west = system::date_time_from_unix(1167609600, -5 * 60);
    t.check("... and 19:00 on 2006-12-31 in UTC-5",
            west.year == 2006 && west.month == 12 && west.day == 31 && west.hour == 19);
    t.check("a date time round-trips through unix seconds in any zone",
            system::unix_from_date_time(system::date_time_from_unix(1700000123, 330), 330) == 1700000123 &&
                system::unix_from_date_time(system::date_time_from_unix(951782400 + 86399, -480), -480) ==
                    951782400 + 86399);
    u8 mc[8], cd[8];
    system::encode_mc_time(jst, mc);
    system::encode_cd_clock(jst, cd);
    t.check("sceMcStDateTime is binary (second, minute, hour, day, month, year) and sceCdCLOCK is BCD",
            mc[3] == 9 && mc[4] == 1 && mc[5] == 1 && mc[6] == 0xD7 && mc[7] == 0x07 && cd[3] == 0x09 &&
                cd[5] == 0x01 && cd[6] == 0x01 && cd[7] == 0x07 && system::decode_mc_time(mc) == jst);

    fs::remove_all(work, ec);
    return t.finish();
}

int input_selftest(JsonWriter& out) {
    Checks t(out);
    using namespace input;
    const Bindings defaults = default_bindings();
    {
        bool unique = true;
        for (size_t i = 0; i < kControlCount; ++i)
            for (size_t j = i + 1; j < kControlCount; ++j)
                if (defaults.controls[i].key != 0 && defaults.controls[i].key == defaults.controls[j].key)
                    unique = false;
        t.check("the default keyboard bindings give every key to one control", unique);
        bool buttons = true;
        for (size_t i = 0; i < kControlCount; ++i)
            for (size_t j = i + 1; j < kControlCount; ++j)
                if (defaults.controls[i].button >= 0 && defaults.controls[i].button == defaults.controls[j].button)
                    buttons = false;
        t.check("... and every gamepad button to one control", buttons);
    }
    {
        t.check("libpad's button word: Select is bit 0, Start 3, Up 4, L2 8, Triangle 12, Square 15",
                static_cast<unsigned>(Control::Select) == 0 && static_cast<unsigned>(Control::Start) == 3 &&
                    static_cast<unsigned>(Control::Up) == 4 && static_cast<unsigned>(Control::L2) == 8 &&
                    static_cast<unsigned>(Control::Triangle) == 12 && static_cast<unsigned>(Control::Square) == 15);
        Snapshot idle;
        const PadFrame f0 = compute_frame(defaults, idle);
        t.check("with nothing down the frame is idle: no button, sticks centred, no pressure",
                f0.buttons == 0 && f0.axes == std::array<u8, 4>{0x80, 0x80, 0x80, 0x80} &&
                    f0.pressure == std::array<u8, 12>{});
        Snapshot s;
        s.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::Cross)].key));
        s.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::Start)].key));
        const PadFrame f1 = compute_frame(defaults, s);
        t.check("a key presses its button, at full pressure",
                f1.buttons == (0x4000 | 0x0008) && f1.pressure[6] == 0xFF && f1.pressure[7] == 0);
        Snapshot sticks;
        sticks.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::LeftStickUp)].key));
        sticks.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::RightStickLeft)].key));
        const PadFrame f2 = compute_frame(defaults, sticks);
        Snapshot right_key;
        right_key.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::LeftStickRight)].key));
        const PadFrame f3 = compute_frame(defaults, right_key);
        t.check("stick keys move the sticks all the way (up and left are 0, right is 255; order right X, right Y, left "
                "X, left Y)",
                f2.axes[0] == 0 && f2.axes[1] == 0x80 && f2.axes[2] == 0x80 && f2.axes[3] == 0 && f2.buttons == 0 &&
                    f3.axes[2] == 255 && f3.axes[3] == 0x80,
                std::format("{} {} {} {} / {}", f2.axes[0], f2.axes[1], f2.axes[2], f2.axes[3], f3.axes[2]));
        Snapshot both;
        both.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::LeftStickLeft)].key));
        both.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::LeftStickRight)].key));
        t.check("opposite stick keys cancel", compute_frame(defaults, both).axes[2] == 0x80);
    }
    {
        Snapshot pad;
        pad.gamepad = true;
        pad.buttons.set(sdl::kButtonSouth);
        pad.buttons.set(sdl::kButtonDpadLeft);
        pad.axes[sdl::kAxisLeftTrigger] = 32767;
        pad.axes[sdl::kAxisRightTrigger] = 3000;
        pad.axes[sdl::kAxisLeftX] = 32767;
        pad.axes[sdl::kAxisLeftY] = 0;
        pad.axes[sdl::kAxisRightX] = 4000; // inside the dead zone
        pad.axes[sdl::kAxisRightY] = -4000;
        const PadFrame f = compute_frame(defaults, pad);
        Snapshot up_pad = pad;
        up_pad.axes[sdl::kAxisLeftX] = 0;
        up_pad.axes[sdl::kAxisLeftY] = -32768;
        const PadFrame up = compute_frame(defaults, up_pad);
        t.check("a gamepad's buttons, its trigger past half travel (L2, not R2) and the D-pad map to the button word",
                f.buttons == (0x4000 | 0x0080 | 0x0100), std::format("0x{:04x}", f.buttons));
        t.check("a gamepad's sticks reach 255 and 0 at full travel and read centred inside the dead zone",
                f.axes[2] == 255 && f.axes[3] == 0x80 && f.axes[0] == 0x80 && f.axes[1] == 0x80 && up.axes[3] == 0,
                std::format("{} {} {} {}", f.axes[0], f.axes[1], f.axes[2], f.axes[3]));
        pad.axes[sdl::kAxisLeftX] = 16384;
        pad.axes[sdl::kAxisLeftY] = 0;
        const PadFrame half = compute_frame(defaults, pad, 0.2f);
        t.check("half travel is between the centre and the end, after the dead zone",
                half.axes[2] > 0x90 && half.axes[2] < 0xE0, std::format("{}", half.axes[2]));
        Snapshot absent = pad;
        absent.gamepad = false;
        t.check("a gamepad that is not attached contributes nothing", compute_frame(defaults, absent).buttons == 0);
    }
    {
        // Diagonals. A host stick has a round gate and a DualShock 2 a square one; the mapping stretches the circle
        // onto the square after the dead zone (input_map.cpp, stick()) so that a full diagonal reaches 0x00 / 0xFF on
        // both axes. The game (S-PAD-LIVE) runs only when the stick's length reaches 125 of 128, so it needs that.
        enum class Move { Idle, Walk, Run };
        // What the game's field mover (guest 0x001e05b0) does with a left stick: each axis is byte - 128 (0x001e0700 to
        // 0x001e0850); it stays idle while both are within 48 either way (0x001e0b54 to 0x001e0b8c); an axis within
        // 48 reads as 0 (0x001e0c90 to 0x001e0cfc); the length (0x004c6ac0) is clamped to 128 (0x001e0e50) and the
        // protagonist walks, at speed 13, while it is under 125 (the compare at 0x001e0e6c) and runs from 125 on.
        const auto field_move = [](u8 byte_x, u8 byte_y) {
            float x = static_cast<float>(byte_x) - 128.0f, y = static_cast<float>(byte_y) - 128.0f;
            if (std::fabs(x) <= 48.0f && std::fabs(y) <= 48.0f) return Move::Idle;
            if (std::fabs(x) <= 48.0f) x = 0.0f;
            if (std::fabs(y) <= 48.0f) y = 0.0f;
            const float length = std::min(128.0f, std::sqrt(x * x + y * y));
            return length < 125.0f ? Move::Walk : Move::Run;
        };
        const auto move_name = [](Move m) { return m == Move::Idle ? "idle" : m == Move::Walk ? "walk" : "run"; };
        // The left stick of a gamepad at SDL axis values (y is positive downwards), with the default dead zone.
        const auto left = [&](int ax, int ay) {
            Snapshot s;
            s.gamepad = true;
            s.axes[sdl::kAxisLeftX] = static_cast<s16>(ax);
            s.axes[sdl::kAxisLeftY] = static_cast<s16>(ay);
            return compute_frame(defaults, s);
        };
        const auto keys = [&](std::initializer_list<Control> down) {
            Snapshot s;
            for (const Control c : down) s.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(c)].key));
            return compute_frame(defaults, s);
        };
        const auto run_of = [&](const PadFrame& f) { return field_move(f.axes[2], f.axes[3]); };

        // A full diagonal: both axes at +-23,170 (a round gate's 45 degrees, 0.707 each), in all four directions.
        constexpr int kFull = 23170, kWeak = 21000;
        const PadFrame full_dr = left(kFull, kFull), full_ul = left(-kFull, -kFull), full_ur = left(kFull, -kFull),
                       full_dl = left(-kFull, kFull);
        t.check("a full gamepad diagonal reaches 0 and 255 on both axes, in all four directions",
                full_dr.axes[2] == 255 && full_dr.axes[3] == 255 && full_ul.axes[2] == 0 && full_ul.axes[3] == 0 &&
                    full_ur.axes[2] == 255 && full_ur.axes[3] == 0 && full_dl.axes[2] == 0 && full_dl.axes[3] == 255,
                std::format("{},{} {},{} {},{} {},{}", full_dr.axes[2], full_dr.axes[3], full_ul.axes[2],
                            full_ul.axes[3], full_ur.axes[2], full_ur.axes[3], full_dl.axes[2], full_dl.axes[3]));
        t.check("... and the right stick does the same",
                [&] {
                    Snapshot s;
                    s.gamepad = true;
                    s.axes[sdl::kAxisRightX] = -kFull;
                    s.axes[sdl::kAxisRightY] = kFull;
                    const PadFrame f = compute_frame(defaults, s);
                    return f.axes[0] == 0 && f.axes[1] == 255 && f.axes[2] == 0x80 && f.axes[3] == 0x80;
                }());
        // A pad whose gate stops short of the circle (a worn or low-travel one) still reaches the corner.
        const PadFrame weak_dr = left(kWeak, kWeak), weak_ul = left(-kWeak, -kWeak), weak_ur = left(kWeak, -kWeak),
                       weak_dl = left(-kWeak, kWeak);
        t.check("a weaker diagonal (21,000 each way, 91% of the circle) is stretched to nearly the corner too",
                weak_dr.axes[2] >= 0xF0 && weak_dr.axes[3] >= 0xF0 && weak_ul.axes[2] <= 0x10 &&
                    weak_ul.axes[3] <= 0x10 && weak_ur.axes[2] >= 0xF0 && weak_ur.axes[3] <= 0x10 &&
                    weak_dl.axes[2] <= 0x10 && weak_dl.axes[3] >= 0xF0,
                std::format("{},{} {},{}", weak_dr.axes[2], weak_dr.axes[3], weak_ul.axes[2], weak_ul.axes[3]));
        t.check("a full DS4 diagonal (23,170) passes the game's run threshold of 125 (compare at 0x001e0e6c), as does a "
                "weaker one (21,000), in all four directions",
                run_of(full_dr) == Move::Run && run_of(full_ul) == Move::Run && run_of(full_ur) == Move::Run &&
                    run_of(full_dl) == Move::Run && run_of(weak_dr) == Move::Run && run_of(weak_ul) == Move::Run &&
                    run_of(weak_ur) == Move::Run && run_of(weak_dl) == Move::Run,
                std::format("{} {} {} {} / {} {} {} {}", move_name(run_of(full_dr)), move_name(run_of(full_ul)),
                            move_name(run_of(full_ur)), move_name(run_of(full_dl)), move_name(run_of(weak_dr)),
                            move_name(run_of(weak_ul)), move_name(run_of(weak_ur)), move_name(run_of(weak_dl))));
        // The four cardinals are unchanged: exactly 0 and 255, and a run.
        const PadFrame c_right = left(32767, 0), c_left = left(-32768, 0), c_down = left(0, 32767),
                       c_up = left(0, -32768);
        t.check("a full cardinal push is still exactly 0 or 255 on its axis and centred on the other, and runs",
                c_right.axes[2] == 255 && c_right.axes[3] == 0x80 && c_left.axes[2] == 0 && c_left.axes[3] == 0x80 &&
                    c_down.axes[2] == 0x80 && c_down.axes[3] == 255 && c_up.axes[2] == 0x80 && c_up.axes[3] == 0 &&
                    run_of(c_right) == Move::Run && run_of(c_left) == Move::Run && run_of(c_down) == Move::Run &&
                    run_of(c_up) == Move::Run);
        // The dead zone is unchanged: a diagonal inside it is centred (0.12 each way is a length of 0.17), and one
        // just outside it moves off the centre by a byte or two, in its own direction.
        const PadFrame dead = left(4000, 4000), dead_n = left(-4000, 4000), just_out = left(5000, 5000);
        t.check("a diagonal inside the dead zone stays centred, and one just outside it leaves the centre in its direction",
                dead.axes[2] == 0x80 && dead.axes[3] == 0x80 && dead_n.axes[2] == 0x80 && dead_n.axes[3] == 0x80 &&
                    just_out.axes[2] > 0x80 && just_out.axes[2] == just_out.axes[3] && just_out.axes[2] < 0x90,
                std::format("{},{}", just_out.axes[2], just_out.axes[3]));
        // A half diagonal (length 0.6, so half way after the dead zone) stays well short of full, and the game walks.
        const PadFrame half_dr = left(13900, 13900), half_ul = left(-13900, -13900);
        t.check("a half diagonal stays well short of full (0x90 to 0xE0 and 0x20 to 0x70) and the game walks",
                half_dr.axes[2] > 0x90 && half_dr.axes[2] < 0xE0 && half_dr.axes[3] > 0x90 && half_dr.axes[3] < 0xE0 &&
                    half_ul.axes[2] > 0x20 && half_ul.axes[2] < 0x70 && half_ul.axes[3] > 0x20 &&
                    half_ul.axes[3] < 0x70 && run_of(half_dr) == Move::Walk && run_of(half_ul) == Move::Walk,
                std::format("{},{} {},{} {}", half_dr.axes[2], half_dr.axes[3], half_ul.axes[2], half_ul.axes[3],
                            move_name(run_of(half_dr))));
        const PadFrame most_cardinal = left(29490, 0); // 90% of the travel, 93% of the dead zone to the outer edge
        t.check("a cardinal push of 90% of the travel still walks (the walk zone is kept)",
                most_cardinal.axes[2] > 0xC0 && most_cardinal.axes[2] < 0xFD &&
                    run_of(most_cardinal) == Move::Walk,
                std::format("{} {}", most_cardinal.axes[2], move_name(run_of(most_cardinal))));
        // The outer 5% of the travel reads as full (input_map.cpp, kOuterEdge): a pad that stops a little short of
        // its gate still reaches 0 / 255 and runs, cardinal or diagonal.
        const PadFrame edge_right = left(31200, 0), edge_up = left(0, -31200), edge_diag = left(-22000, 22000);
        const PadFrame cardinal_run = left(30600, 0); // 93.4% of the travel: 125 of 128
        t.check("the outer 5% of the travel reads as full: a cardinal push at 95% is 255 or 0 and runs, a diagonal "
                "at 95% of the circle is the corner, and a cardinal push runs from about 93%",
                edge_right.axes[2] == 255 && edge_up.axes[3] == 0 && edge_diag.axes[2] == 0 &&
                    edge_diag.axes[3] == 255 && run_of(edge_right) == Move::Run && run_of(edge_up) == Move::Run &&
                    run_of(cardinal_run) == Move::Run,
                std::format("{} {} {},{} {} {}", edge_right.axes[2], edge_up.axes[3], edge_diag.axes[2],
                            edge_diag.axes[3], cardinal_run.axes[2], move_name(run_of(cardinal_run))));
        // A small deflection keeps its direction: 2 to 1 in, 2 to 1 out (within a byte's rounding).
        const PadFrame two_to_one = left(20000, 10000);
        const int dx = two_to_one.axes[2] - 0x80, dy = two_to_one.axes[3] - 0x80;
        t.check("a deflection keeps its direction through the stretch (2 to 1 in is 2 to 1 out)",
                dx > dy && dy > 0 && std::abs(dx - 2 * dy) <= 2, std::format("{} {}", dx, dy));
        // Along any direction the output only grows with the deflection (and never changes sign).
        bool monotonic = true;
        std::string where;
        for (const int degrees : {0, 10, 30, 45, 70, 90, 135, 200, 250, 300, 345}) {
            const double a = degrees * 3.14159265358979 / 180.0;
            int last_x = 0, last_y = 0;
            for (int step = 0; step <= 260; ++step) {
                const double r = step * 0.005; // up to 1.3, past the gate
                const int ax = static_cast<int>(std::lround(std::cos(a) * r * 32767.0));
                const int ay = static_cast<int>(std::lround(std::sin(a) * r * 32767.0));
                const PadFrame f = left(std::clamp(ax, -32768, 32767), std::clamp(ay, -32768, 32767));
                const int ox = f.axes[2] - 0x80, oy = f.axes[3] - 0x80;
                const bool sign_ok = (ox == 0 || (ox > 0) == (ax > 0)) && (oy == 0 || (oy > 0) == (ay > 0));
                if (!sign_ok || std::abs(ox) < std::abs(last_x) || std::abs(oy) < std::abs(last_y)) {
                    monotonic = false;
                    where = std::format("{} degrees at {:.3f}: {},{} after {},{}", degrees, r, ox, oy, last_x, last_y);
                }
                last_x = ox;
                last_y = oy;
            }
        }
        t.check("along every direction the output only grows with the deflection", monotonic, where);

        // Keys: a diagonal is a full push of both, so it reaches the corner, and opposite keys still cancel.
        const PadFrame w_d = keys({Control::LeftStickUp, Control::LeftStickRight}),
                       w_a = keys({Control::LeftStickUp, Control::LeftStickLeft}),
                       s_d = keys({Control::LeftStickDown, Control::LeftStickRight}),
                       s_a = keys({Control::LeftStickDown, Control::LeftStickLeft});
        t.check("a keyboard diagonal (W+D, W+A, S+D, S+A) reaches 0 and 255 on both axes, and the game runs",
                w_d.axes[2] == 255 && w_d.axes[3] == 0 && w_a.axes[2] == 0 && w_a.axes[3] == 0 &&
                    s_d.axes[2] == 255 && s_d.axes[3] == 255 && s_a.axes[2] == 0 && s_a.axes[3] == 255 &&
                    run_of(w_d) == Move::Run && run_of(s_a) == Move::Run,
                std::format("{},{} {},{} {},{} {},{}", w_d.axes[2], w_d.axes[3], w_a.axes[2], w_a.axes[3], s_d.axes[2],
                            s_d.axes[3], s_a.axes[2], s_a.axes[3]));
        const PadFrame ijkl = keys({Control::RightStickUp, Control::RightStickRight});
        t.check("... the right stick's keys too (I+L), leaving the left stick centred",
                ijkl.axes[0] == 255 && ijkl.axes[1] == 0 && ijkl.axes[2] == 0x80 && ijkl.axes[3] == 0x80);
        const PadFrame cancel = keys({Control::LeftStickLeft, Control::LeftStickRight, Control::LeftStickUp}),
                       cancel_y = keys({Control::LeftStickUp, Control::LeftStickDown, Control::LeftStickRight});
        t.check("opposite keys cancel on their own axis only, so the other key still goes all the way",
                cancel.axes[2] == 0x80 && cancel.axes[3] == 0 && cancel_y.axes[2] == 255 && cancel_y.axes[3] == 0x80,
                std::format("{},{} {},{}", cancel.axes[2], cancel.axes[3], cancel_y.axes[2], cancel_y.axes[3]));
        // The pad's own deflection and a key together: the key wins on its axis, the pad's deflection stays on the
        // other (0.707 down is byte 0xDB, and the circle needs no stretch because the key's axis is already full).
        Snapshot mixed;
        mixed.gamepad = true;
        mixed.axes[sdl::kAxisLeftX] = -kFull;
        mixed.axes[sdl::kAxisLeftY] = kFull;
        mixed.keys.set(static_cast<size_t>(defaults.controls[static_cast<size_t>(Control::LeftStickRight)].key));
        const PadFrame mix = compute_frame(defaults, mixed);
        t.check("a key moves its axis all the way over the pad's deflection of that axis, the other axis is the pad's",
                mix.axes[2] == 255 && mix.axes[3] >= 0xD8 && mix.axes[3] <= 0xDC && run_of(mix) == Move::Run,
                std::format("{},{}", mix.axes[2], mix.axes[3]));
    }
    {
        // Remapping: a key moves, taking it from its old control.
        Bindings b = defaults;
        const int x_key = b.controls[static_cast<size_t>(Control::Cross)].key;
        const Control taken = assign_key(b, Control::Circle, x_key);
        t.check("binding a key that another control has takes it from that control",
                taken == Control::Cross && b.controls[static_cast<size_t>(Control::Cross)].key == 0 &&
                    b.controls[static_cast<size_t>(Control::Circle)].key == x_key);
        t.check("a key bound to the control it already has is not a conflict",
                assign_key(b, Control::Circle, x_key) == Control::Count);
        const Control taken_button = assign_button(b, Control::L2, sdl::kButtonSouth);
        t.check("binding a gamepad button takes it from its control and drops a trigger binding",
                taken_button == Control::Cross &&
                    b.controls[static_cast<size_t>(Control::L2)].button == sdl::kButtonSouth &&
                    b.controls[static_cast<size_t>(Control::L2)].trigger_axis == -1 &&
                    b.controls[static_cast<size_t>(Control::Cross)].button == -1);
        clear_key(b, Control::Start);
        t.check("a key can be cleared", b.controls[static_cast<size_t>(Control::Start)].key == 0);
        Snapshot s;
        s.keys.set(static_cast<size_t>(x_key));
        t.check("after the remap the key presses Circle", compute_frame(b, s).buttons == 0x2000);
        // Triggers: L1 and L2 of a gamepad change places, and a trigger given a button can have the trigger again.
        Bindings swapped = defaults;
        const auto of = [&](Control c) { return swapped.controls[static_cast<size_t>(c)]; };
        const Control had_axis = assign_trigger(swapped, Control::L1, sdl::kAxisLeftTrigger);
        const Control had_button = assign_button(swapped, Control::L2, sdl::kButtonLeftShoulder);
        t.check("binding a trigger takes it from its control and drops a button binding",
                had_axis == Control::L2 && had_button == Control::Count && of(Control::L1).button == -1 &&
                    of(Control::L1).trigger_axis == sdl::kAxisLeftTrigger && of(Control::L2).trigger_axis == -1);
        Snapshot pulled;
        pulled.gamepad = true;
        pulled.axes[sdl::kAxisLeftTrigger] = 32767;
        t.check("a trigger bound to L1 presses L1", compute_frame(swapped, pulled).buttons == 0x0400);
        assign_trigger(swapped, Control::L2, sdl::kAxisLeftTrigger);
        t.check("a control that was given a button takes its trigger back",
                of(Control::L2).trigger_axis == sdl::kAxisLeftTrigger && of(Control::L2).button == -1 &&
                    compute_frame(swapped, pulled).buttons == 0x0100);
        t.check("the program's own keys (Esc, F1, F3, F9, F10, F11) are not for binding, and no default is one of them",
                reserved_key(41) && reserved_key(58) && reserved_key(60) && reserved_key(66) && reserved_key(67) &&
                    reserved_key(68) && !reserved_key(59) && !reserved_key(0) &&
                    std::ranges::none_of(defaults.controls, [](const Binding& one) { return reserved_key(one.key); }));
    }
    {
        // The settings close on a press of Cross (0x4000) while Down (0x0040) is held too.
        u16 held = 0x4040;
        PadFrame f;
        const auto after = [&](u16 buttons) {
            f = PadFrame{};
            f.buttons = buttons;
            f.axes = {1, 2, 3, 4};
            withhold_held(f, held);
            return f.buttons;
        };
        const u16 closing = after(0x4040), with_start = after(0x4048), cross_up = after(0x0040), again = after(0x4040),
                  down_up = after(0x4000), down = after(0x4040);
        t.check("a button held when the settings close stays up for the game until it is let go, any other passes",
                closing == 0 && with_start == 0x0008 && cross_up == 0 && again == 0x4000 && down_up == 0x4000 &&
                    down == 0x4040 && f.axes == std::array<u8, 4>{1, 2, 3, 4},
                std::format("{:04x} {:04x} {:04x} {:04x} {:04x} {:04x}", closing, with_start, cross_up, again, down_up, down));
    }
    {
        const PadFrame f = [&] {
            PadFrame x;
            x.buttons = 0xA5C3;
            x.axes = {1, 2, 254, 255};
            return unpack_frame(pack_frame(x));
        }();
        t.check("a frame packs into one 64-bit word and back",
                f.buttons == 0xA5C3 && f.axes == std::array<u8, 4>{1, 2, 254, 255});
        t.check("the idle word is the idle frame", unpack_frame(kIdleFrame) == PadFrame{});
    }
    {
        const u8 align[6] = {0, 1, 0xFF, 0xFF, 0xFF, 0xFF};
        const u8 act[6] = {1, 0x80, 0, 0, 0, 0};
        const Rumble full = rumble_from_actuators(align, act, 1.0f);
        const Rumble half = rumble_from_actuators(align, act, 0.5f);
        const Rumble off = rumble_from_actuators(align, act, 0.0f);
        t.check("rumble: the small motor is on or off, the large one follows its byte, both scale with the strength",
                full.small_motor == 65535 && full.large_motor == 0x8080 && half.small_motor == 32768 &&
                    half.large_motor == 0x4040 && off.small_motor == 0 && off.large_motor == 0,
                std::format("{} {} / {} {}", full.small_motor, full.large_motor, half.small_motor, half.large_motor));
        const u8 same[6] = {0x96, 0x96, 0, 0, 0, 0}; // the game gives both motors one intensity
        const Rumble even = rumble_from_actuators(align, same, 1.0f);
        t.check("rumble: the small motor follows bit 0 of its byte, so an even intensity leaves it off",
                even.small_motor == 0 && even.large_motor == 0x9696,
                std::format("{} {}", even.small_motor, even.large_motor));
        const u8 none[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        t.check("an unaligned request rumbles nothing", rumble_from_actuators(none, act, 1.0f) == Rumble{});
    }
    t.check("labels: PlayStation names, or positions", control_name(Control::Cross, true) == "Cross" &&
                                                           control_name(Control::Cross, false) == "South face" &&
                                                           button_name(sdl::kButtonSouth, true) == "Cross" &&
                                                           button_name(sdl::kButtonSouth, false) == "South (A)" &&
                                                           axis_name(sdl::kAxisRightTrigger) == "Right trigger");
    return t.finish();
}

namespace {

// A clock the test moves by hand: sleeping advances it.
class FakeClock final : public system::PacerClock {
public:
    std::atomic<u64> now{1'000'000'000};
    u64 slept = 0;
    u64 now_ns() override { return now.load(); }
    void sleep_until_ns(u64 deadline) override {
        if (deadline > now.load()) {
            slept += deadline - now.load();
            now.store(deadline);
        }
    }
};

// Player packages (src/mods/). A synthetic archive, sprite and patches, then dummy packages against the disc's own index.
// `executable` is the extracted SLUS_216.21 and `iso` the disc image; the parts that need them are skipped without them.
void mods_checks(Checks& t, const fs::path& work, const fs::path& executable, const fs::path& iso) {
    using namespace mods;
    // Some paths below are longer than the 259 characters Windows usually allows.
    const auto deep = [](const fs::path& path) { return fs::path(L"\\\\?\\" + fs::absolute(path).native()); };
    std::error_code ec;
    fs::remove_all(deep(work), ec);
    const auto patch = [&](std::string_view text) {
        write_text(work / "patch.pnach", text);
        return work / "patch.pnach";
    };
    std::vector<u8> ram(32u << 20);
    const auto word = [&](u32 at) { return load<u32>(ram.data() + at); };

    { // a block that clears its own trigger, a plain line inside a block and a new group
        Patches p;
        const u32 groups = p.add(patch("patch=1,EE,D083C000,extended,02000000\n"
                                       "patch=1,EE,1083C000,extended,00000001\n"
                                       "patch=1,EE,0083C020,word,00000007\n"
                                       "patch=1,EE,2083C010,extended,12345678\n"
                                       "patch=1,EE,D083C030,extended,02000001\n"
                                       "patch=1,EE,2083C034,extended,00000009\n"
                                       "[Other]\npatch=1,EE,2083C038,extended,0000000A\n"));
        p.apply_data(ram.data(), true);
        t.check("a PNACH condition is tested once for its whole block",
                word(0x83C000) == 1 && word(0x83C010) == 0x12345678 && word(0x83C020) == 7);
        t.check("a PNACH condition ends at a labelled group", word(0x83C034) == 0 && word(0x83C038) == 10 && groups == 1);
        p.apply_data(ram.data(), false);
        ram[0x83C010] = 0;
        p.apply_data(ram.data(), false);
        t.check("a PNACH block whose condition fails writes nothing", ram[0x83C010] == 0);
    }
    { // a helper routine with its data in one byte string, and a data word below the executable
        Patches p;
        p.add(patch("patch=1,EE,009D2D30,bytes,9d00023c502d428ca8c50e0800000000efbeaddeefcdab89\n"
                    "patch=1,EE,000F0000,double,00000000AFBF0000\npatch=1,EE,000F0008,word,CAFEF00D\n"));
        p.split();
        std::vector<u8> code;
        for (const auto& write : p.writes)
            code.push_back((write.address >= 0x9D2D30 && write.address < 0x9D2D40) || write.address < 0xF0008);
        p.drop_code(code);
        std::ranges::fill(ram, u8{0});
        p.apply_data(ram.data(), true);
        t.check("the data in a code patch reaches guest memory and its instructions do not",
                code.size() == 9 && p.writes.size() == 2 && word(0x9D2D30) == 0 && word(0x9D2D40) == 0xDEADBEEF &&
                    word(0x9D2D44) == 0x89ABCDEF && word(0xF0000) == 0 && word(0xF0008) == 0xCAFEF00D);
    }
    { // archives
        const auto member = [](std::string_view name, std::span<const u8> data) {
            std::vector<u8> out(256 + (data.size() + 63) / 64 * 64);
            std::ranges::copy(name, out.begin());
            const u32 size = u32(data.size());
            std::memcpy(out.data() + 252, &size, 4);
            std::ranges::copy(data, out.begin() + 256);
            return out;
        };
        const auto join = [](std::initializer_list<std::vector<u8>> parts) {
            std::vector<u8> out;
            for (const auto& part : parts) out.insert(out.end(), part.begin(), part.end());
            out.resize(out.size() + 256);
            return out;
        };
        const auto bytes = [](const Source& file) { return file ? read_bytes(file, 0, file->size()) : std::vector<u8>{}; };
        const auto script = pattern(100, 1), changed = pattern(300, 2), model = pattern(70, 3);
        const auto outer = std::make_shared<Bytes>(
            join({member("init/inner.fpc", join({member("a.bf", script), member("b.rmd", model)})), member("c.bin", model)}));
        Source merged = outer;
        try {
            merged = merge_archive(outer, "x.pac", {{"init/inner/a.bf", std::make_shared<Bytes>(changed)}});
        } catch (const Failure&) { // the check below reads the unchanged archive
        }
        t.check("a loose file replaces a member of an FPC inside an archive",
                bytes(read_member(outer, "x.pac", "init/inner/a.bf")) == script &&
                    bytes(read_member(merged, "x.pac", "init/inner/a.bf")) == changed &&
                    bytes(read_member(merged, "x.pac", "init/inner.fpc/b.rmd")) == model &&
                    bytes(read_member(merged, "x.pac", "c.bin")) == model && !read_member(merged, "x.pac", "init/inner/z.bf"));

        // Three textures: "a", another "a" and a Shift-JIS name whose second byte is a backslash (U+8868).
        std::vector<u8> sprite(32 + 3 * 8);
        std::memcpy(sprite.data() + 8, "SPR0", 4);
        sprite[20] = 3, sprite[24] = 32;
        for (u32 i = 0; i < 3; ++i) {
            const u32 at = u32(sprite.size()), size = 80;
            std::memcpy(sprite.data() + 32 + 8 * i + 4, &at, 4);
            sprite.resize(at + size);
            std::memcpy(sprite.data() + at + 4, &size, 4);
            std::memcpy(sprite.data() + at + 8, "TMX0", 4);
            std::memcpy(sprite.data() + at + 36, i == 2 ? "\x95\x5C" : "a", i == 2 ? 2 : 1);
            sprite[at + 64] = u8(i + 1);
        }
        const auto spr = std::make_shared<Bytes>(sprite);
        const auto texture = [&](std::string_view name) {
            const auto file = read_member(spr, "x.spr", std::string(name));
            return file ? int(read_bytes(file, 64, 1)[0]) : 0;
        };
        t.check("sprite textures have Aemulus's numbers and UTF-8 names",
                texture("a.tmx") == 1 && texture("a(2).tmx") == 2 && texture("a(1).tmx") == 0 &&
                    texture("\xE8\xA1\xA8.tmx") == 3);
    }
    { // a 64 x 64 PSMCT24 name as PCSX2 writes it for the game's TEXA (TA0 0, TA1 0x80)
        const auto key = texture_key("0123456789abcdef-80001981"), indexed = texture_key("0123456789abcdef-1-00005994");
        t.check("a 24-bit texture's name matches its format",
                key && indexed && key->format == texture_format(render::psm::CT24, 64, 64) &&
                    indexed->format == texture_format(render::psm::T4, 64, 64));
    }
    if (fs::exists(executable)) {
        const EeImage image(read_file(executable));
        u32 slot = 0x700000;
        while (image.word(slot)) slot += 4;
        for (const bool as_bytes : {false, true}) {
            Patches p;
            p.add(patch(as_bytes ? std::format("patch=1,EE,{:08X},bytes,302d9d00\npatch=1,EE,009D2D30,bytes,0800e00300000000\n", slot)
                                 : std::format("patch=1,EE,{:08X},word,009D2D30\npatch=1,EE,009D2D30,word,03E00008\n", slot)));
            EeImage copy = image;
            const auto callbacks = p.prepare(copy);
            t.check(std::format("a new callback given as {} is found", as_bytes ? "bytes" : "words"),
                    callbacks == std::vector<u32>{0x9D2D30});
        }
        // I_B_07CA.BIN is empty and shares its LBA with I_B_0811A.BIN.
        std::vector<u8> memory(image.end());
        std::ranges::copy(image.image(), memory.begin() + image.base());
        Result moved;
        moved.rofs["DATA.CVM"] = {{77046, 0, 77048, 0}, {77046, 297856, 77048, 297856}, {79966, 263744, 79966, 4096}};
        std::string error;
        try {
            moved.mount(memory.data());
        } catch (const Failure& e) {
            error = e.what();
        }
        u32 records = 0;
        const std::span<const u8> index(memory.data() + 0x5E5150, 378768);
        for (u64 at = 0; at + 16 <= index.size(); at += 8) {
            const u32 size = load<u32>(index, at), lba = load<u32>(index, at + 8);
            records += lba == 77048 && (size == 0 || size == 297856);
            records += lba == 79966 && size == 4096;
        }
        t.check("an empty file and its neighbour at one LBA are both relocated", error.empty() && records == 3, error);
    }
    if (iso.empty()) return;
    // Packages. Every file is a dummy; nothing is written outside `work`.
    const fs::path root = work / "mods";
    const auto cheat = [&](std::string_view package, std::string_view name, std::string_view text) {
        write_text(root / utf8_path(package) / "cheats" / utf8_path(name), text);
    };
    cheat("One", "94A82AAA.pnach", "patch=1,EE,0083B000,word,00000003\n");
    cheat("Two", "94A82AAA.pnach", "patch=1,EE,0083B010,word,00000004\n");
    cheat("Europe", "SLES-55354_8DEBD446.pnach", "patch=1,EE,0083B020,word,00000005\n");
    cheat("Serial", "SLUS-21621_94A82AAA.pnach", "patch=1,EE,0083B030,word,00000006\n");
    const auto load = [&](std::initializer_list<std::string> names) {
        const std::vector<std::string> list(names);
        return load_packages(iso, root, &list);
    };
    const auto warned = [](const Result& r, std::string_view text) {
        return std::ranges::any_of(r.warnings, [&](const auto& w) { return w.contains(text); });
    };
    const auto pair = load({"One", "Two", "Serial"});
    t.check("code mods with the same file name do not conflict",
            pair.conflicts == 0 && pair.warnings.empty() && pair.files.size() == 3 && pair.patches.count == 3);
    const auto europe = load({"Europe"});
    t.check("a PNACH for another serial is refused", europe.patches.count == 0 && warned(europe, "Different game version"));
    cheat("Groups", "94A82AAA.pnach", "[3x]\npatch=1,EE,0083B000,word,3\n[10x]\npatch=1,EE,0083B000,word,A\n");
    const auto groups = load({"Groups"});
    t.check("labelled groups and values that override each other in one file are reported",
            groups.conflicts == 1 && warned(groups, "2 labelled groups") && warned(groups, "one address"));

    // A folder past Windows's 259 characters, and a name that is not Unicode next to a good file.
    const fs::path nested = root / "Long" / std::wstring(200, L'x') / "Inner";
    fs::create_directories(deep(nested / "cheats"));
    write_text(deep(nested / "cheats" / "94A82AAA.pnach"), "patch=1,EE,0083B040,word,00000007\n");
    std::string found;
    for (const auto& package : discover(root))
        if (package.name == "Inner") found = package.folder;
    t.check("a package behind a long path is found and loaded", !found.empty() && load({found}).patches.count == 1);
    fs::create_directories(root / "Odd" / "DATA");
    write_text(root / "Odd" / "DATA" / fs::path(std::wstring(L"bad") + wchar_t(0xD800) + L".bin"), "x");
    cheat("Odd", "94A82AAA.pnach", "patch=1,EE,0083B050,word,00000008\n");
    const auto odd = load({"Odd", "One"});
    t.check("one unreadable name does not turn off the other files",
            odd.patches.count == 2 && warned(odd, "not valid Unicode"));

    // A file before the shared LBAs grows by two sectors, so everything after it moves.
    write_file(root / "Grow" / "DATA" / "BUSTUP" / "BUST_DUMMY.BIN", pattern(267840, 4));
    // The field's PAC and FPC share a name; this model is in the FPC.
    write_file(root / "Field" / "DATA" / "FIELD" / "PACK" / "F004_007" / "m004_072.RMD", pattern(5000, 5));
    std::string error;
    try {
        const auto grown = load({"Grow", "Field"});
        t.check("a grown portrait relocates every later file", grown.disc && grown.warnings.empty(),
                grown.warnings.empty() ? "" : grown.warnings.front());
        t.check("a loose field model goes to the archive that has it",
                grown.files.contains("data/field/pack/f004_007.fpc/m004_072.rmd"));
        const IsoVolume disc(*grown.disc, 0, grown.disc->size(), "disc");
        const auto* cvm = disc.find("DATA.CVM");
        const IsoVolume data(*grown.disc, disc.file_offset(*cvm) + 0x1800, cvm->size - 0x1800, "DATA.CVM");
        const auto* portrait = data.find("BUSTUP/BUST_DUMMY.BIN");
        t.check("the assembled disc has the new file", portrait && data.read_all(*portrait) == pattern(267840, 4));
    } catch (const std::exception& e) {
        error = e.what();
    }
    t.check("a relocated disc passes the ROFS check", error.empty(), error);
    fs::remove_all(deep(work), ec);
}

} // namespace

int play_selftest(const Paths& paths, JsonWriter& out) {
    Checks t(out);
    fs::path iso;
    try {
        iso = paths.iso.empty() ? find_iso(paths.root) : paths.iso;
    } catch (const Failure&) { // the package checks need the disc
    }
    mods_checks(t, paths.local / "selftest_mods", paths.executable(), iso);
    constexpr double kPeriodMs = 1001.0 / 60.0; // 16.6833
    {
        FakeClock clock;
        system::FramePacer pacer(clock);
        clock.now += 2'000'000;
        pacer.vblank(1); // the first blank starts the schedule
        const u64 start = clock.now.load();
        for (u64 field = 2; field <= 61; ++field) {
            clock.now += 2'000'000; // the guest ran 2 ms
            pacer.vblank(field);
        }
        const double elapsed_ms = static_cast<double>(clock.now.load() - start) / 1e6;
        t.check("a guest faster than the display is held to 59.94 blanks a second (60 blanks take 1,001 ms)",
                std::abs(elapsed_ms - 60 * kPeriodMs) < 0.01 && pacer.hitches() == 0 && pacer.vblanks() == 61,
                std::format("{:.4f} ms, {} hitches", elapsed_ms, pacer.hitches()));
        t.check("the guest's own time is reported without the sleep", std::abs(pacer.last().ee_ms - 2.0f) < 0.001f,
                std::format("{}", pacer.last().ee_ms));
        const auto span = pacer.span();
        t.check("the measured rate over the run is 59.94",
                std::abs(60.0 / (static_cast<double>(span.last_ns - span.first_ns) / 1e9) - 59.94) < 0.1);
    }
    {
        FakeClock clock;
        system::FramePacer pacer(clock);
        for (u64 field = 1; field <= 10; ++field) {
            clock.now += 1'000'000;
            pacer.vblank(field);
        }
        const u64 before = clock.now.load();
        clock.now += 100'000'000; // a 100 ms stall: six blanks behind
        pacer.vblank(11);
        t.check("a stall of several blanks is one hitch, with no sleep", pacer.hitches() == 1 && pacer.last().hitch &&
                                                                             pacer.last().late_ms > 80 &&
                                                                             clock.now.load() == before + 100'000'000);
        const u64 at = clock.now.load();
        clock.now += 1'000'000;
        pacer.vblank(12); // the next blank is due one period after the stalled one, not at once
        const double slept_ms = static_cast<double>(clock.now.load() - at) / 1e6;
        t.check("the blanks after a hitch are not delivered in a burst: the next waits a whole period",
                std::abs(slept_ms - kPeriodMs) < 0.01 && pacer.hitches() == 1, std::format("{:.3f} ms", slept_ms));
        clock.now += 16'000'000 + 5'000'000; // 3.3 ms late, under a whole blank
        pacer.vblank(13);
        t.check("a blank less than a period late is delivered at once and is not a hitch",
                pacer.hitches() == 1 && pacer.last().late_ms > 3.0f && !pacer.last().hitch);
    }
    {
        FakeClock clock;
        system::FramePacer pacer(clock);
        pacer.vblank(1);
        pacer.shutdown();
        const u64 at = clock.now.load();
        pacer.vblank(2);
        pacer.vblank(3);
        t.check("after shutdown the blanks are not paced (the end of the run never waits)",
                clock.now.load() == at && pacer.vblanks() == 1);
        pacer.reset(); // a restart: the new run's blanks count from its own field 0
        pacer.vblank(1);
        const u64 first = clock.now.load();
        clock.now += 2'000'000;
        pacer.vblank(2);
        t.check("reset paces again from a new schedule with the counters from zero (a restart)",
                std::abs(static_cast<double>(clock.now.load() - first) / 1e6 - kPeriodMs) < 0.01 &&
                    pacer.vblanks() == 2 && pacer.hitches() == 0 && pacer.span().first_field == 1);
    }
    {
        FakeClock clock;
        system::FramePacer pacer(clock);
        const bool early = pacer.frame_late(1, 1, 2);
        pacer.vblank(10);
        const u64 start = clock.now.load();
        // An extra frame at step / steps of the two blanks from a field on (33.367 ms) is late once its time has passed.
        const auto late_at = [&](u64 ns, u64 field, u32 step, u32 steps) {
            clock.now = start + ns;
            return pacer.frame_late(field, step, steps);
        };
        t.check("an extra frame is late once its share of the tick has passed, counted from its own blank",
                !late_at(16'600'000, 10, 1, 2) && late_at(16'700'000, 10, 1, 2) && !late_at(16'700'000, 10, 2, 2) &&
                    !late_at(33'300'000, 10, 2, 2) && late_at(33'400'000, 10, 2, 2) && !late_at(33'400'000, 12, 1, 2) &&
                    late_at(50'100'000, 12, 1, 2));
        t.check("no frame is late before the schedule starts, or for a blank before it",
                !early && !late_at(1'000'000'000, 9, 1, 2));
        clock.now = start + 100'000'000;
        pacer.vblank(11); // a hitch: the schedule restarts here
        t.check("after a hitch the extra frames are timed from the new schedule",
                pacer.hitches() == 1 && !late_at(116'600'000, 11, 1, 2) && late_at(116'700'000, 11, 1, 2));
    }

    // The audio pull interface.
    {
        float buffer[64 * 2];
        std::ranges::fill(buffer, 9.0f);
        system::pull_audio(buffer, 64);
        t.check("with no source connected the device pulls silence",
                !system::audio_source_connected() && std::ranges::all_of(buffer, [](float v) { return v == 0.0f; }));
        struct Ramp {
            int calls = 0;
        } ramp;
        system::set_audio_source(
            [](void* user, float* out, int frames) {
                ++static_cast<Ramp*>(user)->calls;
                for (int i = 0; i < frames; ++i)
                    out[2 * i] = static_cast<float>(i), out[2 * i + 1] = -static_cast<float>(i);
            },
            &ramp);
        system::pull_audio(buffer, 64);
        t.check("a connected source fills the buffer (interleaved, left first) through the pull function",
                system::audio_source_connected() && ramp.calls == 1 && buffer[2 * 5] == 5.0f &&
                    buffer[2 * 5 + 1] == -5.0f);
        // Two sources take turns while the audio thread pulls. Each fills the whole buffer with its own value and
        // notices a pull that begins or ends after set_audio_source() has replaced it (its state could be gone by then).
        struct Tone {
            float value;
            std::atomic<bool> owned{false};
            std::atomic<int> pulls{0}, late{0};
        } tones[2] = {{3.0f}, {7.0f}};
        const system::AudioPullFn fill = [](void* user, float* out, int frames) {
            Tone& tone = *static_cast<Tone*>(user);
            const bool before = tone.owned.load();
            ++tone.pulls;
            std::ranges::fill(std::span(out, static_cast<size_t>(frames) * 2), tone.value);
            if (!before || !tone.owned.load()) ++tone.late;
        };
        std::atomic<bool> stop{false};
        std::atomic<int> torn{0};
        std::thread audio([&] {
            std::vector<float> local(4096 * 2);
            while (!stop.load()) {
                system::pull_audio(local.data(), 4096);
                const float first = local[0];
                if ((first != 0.0f && first != 3.0f && first != 7.0f) ||
                    !std::ranges::all_of(local, [&](float v) { return v == first; }))
                    ++torn;
            }
        });
        int never_pulled = 0;
        for (int i = 0; i < 2000; ++i) {
            Tone &next = tones[i & 1], &previous = tones[(i & 1) ^ 1];
            const int seen = next.pulls.load();
            next.owned = true;
            system::set_audio_source(fill, &next);
            previous.owned = false;
            // Wait until the audio thread is in a pull of it: the next change comes in the middle.
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            while (next.pulls.load() == seen && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
            if (next.pulls.load() == seen) ++never_pulled;
        }
        system::set_audio_source(nullptr, nullptr);
        tones[0].owned = tones[1].owned = false;
        const int pulled = tones[0].pulls + tones[1].pulls;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const bool silent_after = tones[0].pulls + tones[1].pulls == pulled;
        stop = true;
        audio.join();
        system::pull_audio(buffer, 64);
        t.check("replacing the source while the audio thread pulls never gives a buffer of two sources",
                torn == 0 && never_pulled == 0, std::format("{} torn, {} never pulled", torn.load(), never_pulled));
        t.check("no pull of a source runs once set_audio_source() has replaced it",
                tones[0].late == 0 && tones[1].late == 0 && silent_after,
                std::format("{} late pulls", tones[0].late + tones[1].late));
        t.check("a null source is silence again", !system::audio_source_connected() && buffer[2 * 5] == 0.0f);
    }

    // Settings.
    {
        ui::Settings s;
        s.display.mode = ui::WindowMode::Borderless;
        s.display.monitor = 1;
        s.display.vsync = false;
        s.display.stats_overlay = true;
        s.display.discord_rich_presence = true;
        s.display.window_width = 1600;
        s.system.time_zone_from_host = false;
        s.system.time_zone_minutes = -300;
        s.system.date_format = ui::DateFormat::MonthDayYear;
        s.system.clock_24h = false;
        s.audio.volume = 0.35f;
        s.audio.device = "Speakers (Test)";
        s.audio.mute_on_focus_loss = true;
        s.controls.playstation_labels = false;
        s.controls.rumble = 0.5f;
        s.controls.dead_zone = 0.35f;
        s.mods = {"Second", "A folder with spaces"}; // the order is the load order
        s.enhancements.frame_rate = 144;
        s.enhancements.original = false;
        s.enhancements.skip_opening = true;
        s.enhancements.resolution_scale = 3;
        s.enhancements.widescreen = true;
        s.enhancements.anisotropy = 16;
        s.enhancements.anti_aliasing = ui::AntiAliasing::Fxaa;
        s.controls.bindings.controls[static_cast<size_t>(input::Control::Cross)].key = input::sdl::kSpace;
        const std::string json = ui::settings_to_json(s);
        ui::Settings back;
        std::string error;
        t.check("settings survive a write and a read", ui::settings_from_json(json, back, error) && back == s, error);
        t.check("a second write is identical", ui::settings_to_json(back) == json);
        ui::Settings clamped;
        t.check("settings clamp values, ignore unknown keys and keep MSAA when both modes were enabled",
                ui::settings_from_json(
                    R"({"version":99,"mystery":1,"audio":{"volume":7},"display":{"monitor":-3},)"
                    R"("enhancements":{"resolution_scale":100,"msaa":4,"fxaa":true}})",
                    clamped, error) &&
                    clamped.audio.volume == 1.0f && clamped.display.monitor == 0 &&
                    clamped.enhancements.resolution_scale == 8 && clamped.enhancements.filters() == render::Filters{.msaa = 4},
                error);
        ui::Settings bad;
        t.check("text that is not JSON is an error and leaves the defaults",
                !ui::settings_from_json("{not json", bad, error) && bad == ui::Settings{} && !error.empty(), error);
        // Letters no ANSI code page has together: the settings are under the user's name for most players.
        const fs::path file = paths.local / L"selftest_settings \u30bb\u0416\u0e01" / "settings.json";
        std::error_code ec;
        fs::remove_all(file.parent_path(), ec);
        ui::Settings loaded;
        t.check("a missing settings file gives the defaults",
                ui::load_settings(file, loaded, error) && loaded == ui::Settings{});
        t.check("settings save atomically and load back",
                ui::save_settings(file, s, error) && ui::load_settings(file, loaded, error) && loaded == s &&
                    std::distance(fs::directory_iterator(file.parent_path()), fs::directory_iterator{}) == 1,
                error);
        const std::string_view broken = "{\"display\":";
        write_text(file, broken);
        const bool refused = !ui::load_settings(file, loaded, error) && loaded == ui::Settings{};
        const bool aside = ui::set_aside_settings(file, error) && ui::save_settings(file, s, error);
        const fs::path bad_file = file.parent_path() / "settings.json.bad";
        const std::vector<u8> kept = fs::exists(bad_file) ? read_file(bad_file) : std::vector<u8>{};
        t.check("a settings file that cannot be read is kept as settings.json.bad when the settings are saved",
                refused && aside && std::string_view(reinterpret_cast<const char*>(kept.data()), kept.size()) == broken &&
                    ui::load_settings(file, loaded, error) && loaded == s,
                error);
        fs::remove_all(file.parent_path(), ec);
        auto original = s.enhancements;
        original.original = true;
        t.check("the Original switch turns the resolution scale off and keeps its value",
                ui::effective_resolution_scale(s.enhancements) == 3 &&
                    ui::effective_resolution_scale(original) == 1 &&
                    ui::effective_resolution_scale(ui::EnhancementSettings{}) == 1);
        t.check("the Original switch turns widescreen off and keeps its value",
                ui::effective_widescreen(s.enhancements) && !ui::effective_widescreen(original) &&
                    !ui::effective_widescreen(ui::EnhancementSettings{}));
        t.check("Original disables filtering and anti-aliasing without losing the settings",
                ui::effective_filters(original) == render::Filters{} &&
                    ui::effective_filters(s.enhancements) == render::Filters{.anisotropy = 16, .fxaa = true});
        t.check("the time zone is the host's unless the settings say so",
                ui::time_zone_minutes(s.system) == -300 &&
                    ui::time_zone_minutes(ui::SystemSettings{}) == ui::host_time_zone_minutes());
        t.check("the notation word carries the date format and the clock",
                system::osd_config2_word(true, 0, false) == 0 &&
                    system::osd_config2_word(false, 2, true) == 0xB000u);
    }
    return t.finish();
}

} // namespace p3fes
