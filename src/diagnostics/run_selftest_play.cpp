// run --selftest cards | input | play (DESIGN.txt section 8): the pure parts of the playable executable, headless
// and without SDL: the memory card folder model and .psu files, the input mapping and remapping, the settings
// file, the clock helpers and the frame pacer against a clock of its own. Nothing here needs the disc or a window.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <print>
#include <thread>

#include "diagnostics/run.h"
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
    void check(std::string_view name, bool ok, std::string_view detail = {}) {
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
    t.check("an empty card has 8,134 free clusters (the root directory takes one)", [&] {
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

} // namespace

int play_selftest(const Paths& paths, JsonWriter& out) {
    Checks t(out);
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
        pacer.set_paused(true);
        std::atomic<bool> returned{false};
        std::thread ee([&] {
            clock.now += 3'000'000;
            pacer.vblank(2);
            returned = true;
        });
        for (int i = 0; i < 1000 && !pacer.parked(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool parked = pacer.parked() && !returned;
        clock.now += 500'000'000; // half a second passes while the overlay is open
        pacer.set_paused(false);
        ee.join();
        t.check("a pause parks the EE thread at the blank and the time spent paused is not seen by the guest",
                parked && returned && pacer.paused_ns() >= 500'000'000 && pacer.hitches() == 0);
        const u64 at = clock.now.load();
        pacer.vblank(3);
        t.check("the schedule goes on from the resume (one period after the blank that waited)",
                std::abs(static_cast<double>(clock.now.load() - at) / 1e6 - kPeriodMs) < 0.01);
        pacer.set_paused(true);
        std::thread stopper([&] {
            for (int i = 0; i < 1000 && !pacer.parked(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            pacer.shutdown();
        });
        pacer.vblank(4);
        stopper.join();
        t.check("shutdown releases a parked EE thread", !pacer.parked());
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
        std::atomic<bool> stop{false};
        std::atomic<int> bad{0};
        std::thread audio([&] {
            float local[32 * 2];
            while (!stop.load()) {
                system::pull_audio(local, 32);
                // every buffer is the ramp or silence, never a mix of the two
                const bool ramp_buffer = local[2 * 3] == 3.0f, silent = local[2 * 3] == 0.0f;
                if (!ramp_buffer && !silent) ++bad;
            }
        });
        for (int i = 0; i < 2000; ++i) {
            system::set_audio_source(nullptr, nullptr);
            system::set_audio_source(
                [](void* user, float* out, int frames) {
                    ++static_cast<Ramp*>(user)->calls;
                    for (int j = 0; j < frames; ++j)
                        out[2 * j] = static_cast<float>(j), out[2 * j + 1] = -static_cast<float>(j);
                },
                &ramp);
        }
        stop = true;
        audio.join();
        system::set_audio_source(nullptr, nullptr);
        system::pull_audio(buffer, 64);
        t.check("replacing the source while the audio thread pulls never gives a torn buffer, and a null source is "
                "silence again",
                bad.load() == 0 && !system::audio_source_connected() && buffer[2 * 5] == 0.0f);
    }

    // Settings.
    {
        ui::Settings s;
        s.display.mode = ui::WindowMode::Borderless;
        s.display.monitor = 1;
        s.display.vsync = false;
        s.display.window_width = 1600;
        s.system.time_zone_from_host = false;
        s.system.time_zone_minutes = -300;
        s.system.date_format = ui::DateFormat::MonthDayYear;
        s.system.clock_24h = false;
        s.audio.volume = 0.35f;
        s.audio.device = "Speakers (Test)";
        s.controls.playstation_labels = false;
        s.controls.rumble = 0.5f;
        s.controls.bindings.controls[static_cast<size_t>(input::Control::Cross)].key = input::sdl::kSpace;
        const std::string json = ui::settings_to_json(s);
        ui::Settings back;
        std::string error;
        t.check("settings survive a write and a read", ui::settings_from_json(json, back, error) && back == s, error);
        t.check("a second write is identical", ui::settings_to_json(back) == json);
        ui::Settings clamped;
        t.check("a value out of range is clamped and unknown keys are ignored",
                ui::settings_from_json(
                    R"({"version":99,"mystery":1,"audio":{"volume":7},"display":{"monitor":-3,"scale":100}})", clamped,
                    error) &&
                    clamped.audio.volume == 1.0f && clamped.display.monitor == 0 && clamped.display.scale == 8,
                error);
        ui::Settings bad;
        t.check("text that is not JSON is an error and leaves the defaults",
                !ui::settings_from_json("{not json", bad, error) && bad == ui::Settings{} && !error.empty(), error);
        const fs::path file = paths.local / "selftest_settings" / "settings.json";
        std::error_code ec;
        fs::remove_all(file.parent_path(), ec);
        ui::Settings loaded;
        t.check("a missing settings file gives the defaults",
                ui::load_settings(file, loaded, error) && loaded == ui::Settings{});
        t.check("settings save atomically and load back",
                ui::save_settings(file, s, error) && ui::load_settings(file, loaded, error) && loaded == s &&
                    !fs::exists(file.string() + ".tmp"),
                error);
        fs::remove_all(file.parent_path(), ec);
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
