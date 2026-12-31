// run --selftest services: the native services (src/system/iop_sif.cpp, cdvd.cpp, pad.cpp, mc2.cpp, sound.cpp, cri.cpp,
// timers.cpp) against the verified disc image, through the thunks the recompiler generates for the bound library
// functions (the table of guest functions), called from a guest thread on the native kernel with prepared arguments. The
// real boot reaches graphics before it exercises most of these; this is how their rules are checked until it does.
// Nothing here decodes guest instructions or runs an IOP module.

#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <print>

#include "cpu/arena.h"
#include "cpu/guest.h"
#include "diagnostics/run.h"
#include "install/disc.h"
#include "system/guest_memory.h"
#include "system/kernel.h"
#include "system/natives.h"
#include "system/services.h"

#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

using namespace p3fes::cpu;
using namespace p3fes::system;

namespace p3fes {

namespace {

struct Result {
    std::string name;
    bool ok = false;
    std::string detail;
};
std::vector<Result>* g_results = nullptr;
fs::path g_iso;

void expect(bool ok, std::string name, std::string detail = {}) { g_results->push_back({std::move(name), ok, std::move(detail)}); }

// A bound library function the way translated code calls it: the thunk of the generated table, arguments in $a0 and on.
u64 call(Context& c, u32 address, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 t0 = 0, u64 t1 = 0) {
    GuestFn fn = lookup_function(address);
    if (!fn) throw GuestStop(StopReason::UnknownIndirectTarget, 0, address, 0, "the services selftest");
    c.gpr[4].lo = a0, c.gpr[5].lo = a1, c.gpr[6].lo = a2, c.gpr[7].lo = a3, c.gpr[8].lo = t0, c.gpr[9].lo = t1;
    c.gpr[31].lo = 0x0020'0008;
    fn(c);
    return c.gpr[2].lo;
}
s32 call32(Context& c, u32 address, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 t0 = 0, u64 t1 = 0) {
    return static_cast<s32>(call(c, address, a0, a1, a2, a3, t0, t1));
}
u32 kernel_call(Context& c, s32 number, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0) {
    c.gpr[3].lo = static_cast<u64>(static_cast<s64>(number));
    c.gpr[4].lo = a0, c.gpr[5].lo = a1, c.gpr[6].lo = a2;
    syscall(c, 0x0020'8000);
    return static_cast<u32>(c.gpr[2].lo);
}
void finish(Context& c) { kernel_call(c, 4, 0); } // KExit

void put_string(u32 at, std::string_view text) {
    for (size_t i = 0; i < text.size(); ++i) guest_write<u8>(at + static_cast<u32>(i), static_cast<u8>(text[i]));
    guest_write<u8>(at + static_cast<u32>(text.size()), 0);
}
// Back-edges of a busy loop: the virtual clock advances 16 EE cycles each.
void spin_cycles(Context& c, u64 cycles) {
    for (u64 i = 0; i < cycles / 16; ++i) poll_loop(c, 0x0020'0050u);
}
void spin_vblanks(Context& c, u64 count) {
    const u64 target = running_kernel()->display().fields + count;
    while (running_kernel()->display().fields < target) poll_loop(c, 0x0020'0054u);
}

constexpr u32 kA = 0x0040'0000, kB = 0x0041'0000, kC = 0x0050'0000; // guest areas the scenarios use

// ---- the scenarios ----

void sif_boot(Context& c) {
    call(c, 0x005068A8, 0); // sceSifInitRpc
    expect(rd32(0x0077F4B0) == 1 && rd32(0x0077F4A8) == 1, "sceSifInitRpc sets both SIF flags and builds the command table",
           std::format("flags {} {}", rd32(0x0077F4B0), rd32(0x0077F4A8)));
    expect(rd32(0x00966A58 + 0x1C) == 0x00966C00 && rd32(0x00966A80 + 12) == 0x00505F48, "the command table sceSifAddCmdHandler walks is in place");
    expect(call32(c, 0x0050B598) == 0, "sceSifInitIopHeap succeeds");
    put_string(kA, "cdrom0:\\LIB31\\IOPRP310.IMG;1");
    expect(call32(c, 0x0050CA18, kA) == 1 && services().sif.reboots == 1 && rd32(0x0077F4B0) == 0,
           "sceSifRebootIop accepts the IOPRP310 image, clears the SIF flags and returns 1");
    expect(call32(c, 0x0050C9C8) == 1, "sceSifSyncIop returns 1");
    call(c, 0x005068A8, 0);
    const char* modules[] = {"SIO2MAN", "SIO2D", "PADMAN", "DBCMAN", "MC2_S1", "LIBSD", "CRI_ADXI", "SDRDRV", "MODHSYN",
                             "MODMSIN", "MODSESQ", "SKSOUND", "SKHSYNTH", "SKHSYNTH", "SKSESQ"};
    bool all = true;
    for (const char* m : modules) {
        put_string(kA, std::format("cdrom0:\\LIB31\\{}.IRX;1", m));
        const bool args = std::string_view(m) == "CRI_ADXI";
        if (args) put_string(kB, "sdinit=0 spucore=1");
        all &= call32(c, 0x0050C4E8, kA, args ? 20 : 0, args ? kB : 0) > 0;
    }
    expect(all && services().modules.size() == 15 && services().modules[6].args == "sdinit=0 spucore=1" &&
               services().modules[13].name == "SKHSYNTH",
           "sceSifLoadModule accepts the fifteen loads in order, repeats SKHSYNTH, records each with its arguments");
    // The IOP heap: handles in the IOP address space.
    const u32 a = static_cast<u32>(call(c, 0x0050B620, 0x1000)), b = static_cast<u32>(call(c, 0x0050B690, 0, 0x2000, 0));
    expect(a != 0 && b != 0 && a != b && (a & 63) == 0 && (b & 63) == 0 && a >= IopMemory::kHeapBase,
           "the IOP heap hands out distinct 64-byte aligned handles", std::format("{:#x} {:#x}", a, b));
    expect(call32(c, 0x0050B710, a) == 0 && call32(c, 0x0050B710, a) == -1, "freeing an allocation succeeds once, a repeat is refused");
    expect(static_cast<u32>(call(c, 0x0050B620, 0x800)) == a, "the freed block is the first fit again (reproducible addresses)");
    // SIF DMA: a copy at once into the IOP address space; the status call says finished.
    for (u32 i = 0; i < 0x100; ++i) guest_write<u8>(kC + i, static_cast<u8>(i * 7 + 1));
    wr32(kB, kC | 0x3000'0000), wr32(kB + 4, b), wr32(kB + 8, 0x100), wr32(kB + 12, 0);
    const s32 id = call32(c, 0x00506088, kB, 1);
    expect(id != 0 && std::memcmp(services().iop.data(b), guest_ptr(kC), 0x100) == 0 && static_cast<s32>(kernel_call(c, 118, static_cast<u32>(id))) == -1,
           "sceSifSetDma copies the descriptor's bytes into the IOP address space and sceSifDmaStat reports it finished");
    finish(c);
}

void sif_bad_module(Context& c) {
    call(c, 0x005068A8, 0);
    put_string(kA, "cdrom0:\\LIB31\\MODMIDI.IRX;1");
    call(c, 0x0050C4E8, kA, 0, 0);
    finish(c);
}

void fileio(Context& c) {
    put_string(kA, "rom0:ROMVER");
    const s32 fd = call32(c, 0x00508670, kA, 1, 0);
    std::string text;
    for (int i = 0; i < 0x100; ++i) {
        guest_write<u8>(kB, 0xEE);
        const s32 n = call32(c, 0x00508CB8, static_cast<u32>(fd), kB, 1);
        if (n != 1) break;
        const u8 ch = guest_read<u8>(kB);
        if (ch == 0) break;
        text += static_cast<char>(ch);
    }
    guest_write<u8>(kB, 0xEE);
    const s32 at_end = call32(c, 0x00508CB8, static_cast<u32>(fd), kB, 1);
    expect(fd == 0 && text == "0200AC20050620\n" && at_end == 0 && guest_read<u8>(kB) == 0xEE && call32(c, 0x00508900, static_cast<u32>(fd)) == 0,
           "sceOpen/sceRead/sceClose serve rom0:ROMVER one byte at a time; the end of the file reads 0 and writes nothing", text);
    put_string(kA, "cdrom0:\\");
    const s32 dir = call32(c, 0x00509ED0, kA);
    bool found = false, lib31 = false;
    int entries = 0;
    while (call32(c, 0x0050A100, static_cast<u32>(dir), kB) > 0 && entries < 100) {
        ++entries;
        if (guest_string(kB + 0x40) == "LIB31" && rd32(kB) == 0x1000) lib31 = true;
        if (guest_string(kB + 0x40) == "SLUS_216.21;1" && rd32(kB + 8) == 9096860) found = true;
    }
    expect(dir >= 0 && found && lib31 && entries == 8 && call32(c, 0x00509F98, static_cast<u32>(dir)) == 0,
           "sceDopen/sceDread/sceDclose list the disc's root with ';1' names and sizes", std::format("{} entries", entries));
    finish(c);
}

void fileio_host_device(Context& c) {
    put_string(kA, "host0:file.bin");
    call(c, 0x00508670, kA, 1, 0);
    finish(c);
}

// libcdvd: sectors compared with the ISO's bytes, searches, the busy rules and an abort.
struct CdvdOutcome {
    bool bytes_match = false, search_ok = false, rules_ok = false, break_ok = false;
    u64 completion_cycles = 0;
    std::string detail;
};
CdvdOutcome g_cdvd;
void cdvd(Context& c) {
    call(c, 0x00510460, 0), call(c, 0x00511040, 2);
    put_string(kA, "\\DATA.CVM;1");
    const bool found = call32(c, 0x0050FC38, kB, kA, 0) == 1 && rd32(kB) == 584363 && rd32(kB + 4) == 3367428096u && guest_string(kB + 8) == "DATA.CVM;1";
    put_string(kA, "\\BGM.CVM;1");
    const bool bgm = call32(c, 0x0050FC38, kB, kA, 0) == 1 && rd32(kB) == 457947 && rd32(kB + 4) == 258899968;
    put_string(kA, "\\BTL.CVM;1");
    const bool btl = call32(c, 0x0050FC38, kB, kA, 0) == 1 && rd32(kB) == 633 && rd32(kB + 4) == 936579072;
    put_string(kA, "\\NOPE.BIN;1");
    g_cdvd.search_ok = found && bgm && btl && call32(c, 0x0050FC38, kB, kA, 0) == 0;
    g_cdvd.detail = std::format("data {} bgm {} btl {}", found, bgm, btl);
    expect(call32(c, 0x00510E30) == 0x14 && call32(c, 0x00510960, 0) == 2 && call32(c, 0x00510EF0) == 0, "disc type is PS2 DVD, the drive is ready, no error");

    // A read: busy at once, a second read refused, sceCdSync(0) waits for the completion, then the bytes are the disc's.
    memset(guest_ptr(kC), 0xCD, 0x800 * 0x200);
    const u64 before = running_kernel()->now();
    const s32 accepted = call32(c, 0x00510B80, 584363, 0x200, kC, 0);
    const s32 busy_sync = call32(c, 0x00510148, 1);
    const s32 refused = call32(c, 0x00510B80, 16, 4, kA, 0);
    const bool untouched = guest_read<u8>(kC) == 0xCD; // nothing appears before the completion falls due
    const s32 waited = call32(c, 0x00510148, 0);
    g_cdvd.completion_cycles = running_kernel()->now() - before;
    const s32 idle_sync = call32(c, 0x00510148, 1);
    std::vector<u8> expected(0x800 * 0x200);
    InputFile iso(g_iso);
    iso.read(u64{584363} * 2048, expected);
    g_cdvd.bytes_match = std::memcmp(guest_ptr(kC), expected.data(), expected.size()) == 0;
    g_cdvd.rules_ok = accepted == 1 && busy_sync == 1 && refused == 0 && untouched && waited == 0 && idle_sync == 0 &&
                      call32(c, 0x00510EF0) == 0;
    // An abort: the read stops, the flag clears.
    memset(guest_ptr(kC), 0xCD, 0x800 * 4);
    const bool started = call32(c, 0x00510B80, 100, 4, kC, 0) == 1;
    const bool broken = call32(c, 0x00510F88) == 1 && call32(c, 0x00510148, 1) == 0 && guest_read<u8>(kC) == 0xCD;
    g_cdvd.break_ok = started && broken && running_kernel()->io_in_flight == 0;
    finish(c);
}

// libpad: the states a connected DualShock 2 walks through, the mode request, the data the game reads; port 2 is empty.
void pad(Context& c) {
    call(c, 0x00511138, 0);
    const bool opened = call32(c, 0x00511590, 0, 0, 0x007E0840) == 1 && call32(c, 0x00511590, 1, 0, 0x007E0740) == 1;
    expect(opened && call32(c, 0x00511590, 0, 0, 0x007E0840) == 0 && call32(c, 0x00511590, 0, 1, 0x007E0841) == 0,
           "scePadPortOpen opens a port once and refuses an open port or an unaligned area");
    expect(call32(c, 0x00511A58, 0, 0) == 5 && call32(c, 0x00511A58, 0, 1) == 99, "a port just opened reports EXECCMD; a port that is not open reports 99");
    spin_vblanks(c, 3);
    const s32 early = call32(c, 0x00511A58, 0, 0);
    spin_vblanks(c, 12);
    const s32 stable = call32(c, 0x00511A58, 0, 0), empty = call32(c, 0x00511A58, 1, 0);
    expect(early == 1 && stable == 6 && empty == 0 && call32(c, 0x00511BC0, 0, 0) == 0,
           "port 1 walks FINDPAD to STABLE and never reports FINDCTP1; port 2 is DISCONN", std::format("{} {} {}", early, stable, empty));
    expect(call32(c, 0x00511C50, 0, 0, static_cast<u64>(-1), 0) == 2, "scePadInfoAct reports two actuators");
    const u8 digital_expected[4] = {0, 0x41, 0xFF, 0xFF};
    memset(guest_ptr(kA), 0x55, 0x40);
    const s32 length = call32(c, 0x005119E0, 0, 0, kA);
    expect(length == 4 && std::memcmp(guest_ptr(kA), digital_expected, 4) == 0 && guest_read<u8>(kA + 4) == 0x55,
           "scePadRead returns the digital frame with every button released");
    expect(call32(c, 0x00511FB8, 0, 0, 1, 3) == 1 && call32(c, 0x00511A58, 0, 0) == 5 && call32(c, 0x00511BC0, 0, 0) == 2 &&
               call32(c, 0x00511FB8, 0, 0, 1, 3) == 0,
           "scePadSetMainMode is accepted once, reads as EXECCMD with request state BUSY while it runs and refuses a second");
    spin_vblanks(c, 6);
    const s32 length2 = call32(c, 0x005119E0, 0, 0, kA);
    expect(call32(c, 0x00511A58, 0, 0) == 6 && call32(c, 0x00511BC0, 0, 0) == 0 && length2 == 8 && guest_read<u8>(kA + 1) == 0x73 &&
               guest_read<u8>(kA + 4) == 0x80 && guest_read<u8>(kA + 7) == 0x80,
           "the analog frame follows: id 0x73 and the sticks centred");
    const u8 align[6] = {0, 1, 0xFF, 0xFF, 0xFF, 0xFF};
    std::memcpy(guest_ptr(kB), align, 6);
    const bool aligned = call32(c, 0x00512138, 0, 0, kB) == 1;
    spin_vblanks(c, 4);
    guest_write<u8>(kB, 0x40), guest_write<u8>(kB + 1, 0xFF);
    expect(aligned && call32(c, 0x00512070, 0, 0, kB) == 1 && services().pad.slots[0][0].rumble_updates == 1,
           "scePadSetActAlign and scePadSetActDirect are accepted and the rumble request is recorded");
    expect(call32(c, 0x00511590, 0, 0, 0x007E0840) == 0 && call32(c, 0x005119E0, 1, 0, kA) == 0,
           "port 2 reads nothing");
    call(c, 0x0051C3B8); // sceDbcInit
    expect(rd32(0x00782B00) == 1, "sceDbcInit returns at once");
    finish(c);
}

// libmc2 and the scratch card: the game's own call sequence, the cluster accounting, the error codes.
s32 mc2_wait(Context& c, s32* command = nullptr) {
    s32 cmd = 0, result = 0;
    for (int i = 0; i < 4; ++i) {
        const s32 r = call32(c, 0x00514900, kA + 0x100, kA + 0x104);
        if (r == 1) {
            result = static_cast<s32>(rd32(kA + 0x104));
            cmd = static_cast<s32>(rd32(kA + 0x100));
            break;
        }
        spin_vblanks(c, 1);
    }
    if (command) *command = cmd;
    return result;
}
fs::path g_card_folder;
void memory_card(Context& c) {
    call(c, 0x005130E8, 0);
    wr32(kB, 2), wr32(kB + 4, 2), wr32(kB + 8, 0), wr32(kB + 12, 0);
    const s32 sock = call32(c, 0x00513368, kB, 0);
    expect(sock >= 0, "sceMc2CreateSocket returns a handle for slot 1");
    const u32 info = kC;
    expect(call32(c, 0x005136F8, static_cast<u32>(sock), info) == 0 && call32(c, 0x005136F8, static_cast<u32>(sock), info) == static_cast<s32>(0x8101'0010u),
           "a command is taken at once and a second before the first is collected is busy (0x81010010)");
    expect(call32(c, 0x00514900, kA + 0x100, kA + 0x104) == 0, "the first poll right after the call says still running");
    const s32 first = mc2_wait(c);
    expect(static_cast<u32>(first) == 0x8101'9003u && rd32(info) == 2 && rd32(info + 4) == 1 && rd32(info + 8) == 8000,
           "the first GetInfo after CreateSocket answers 'media changed' with {2, formatted, 8000 free}",
           std::format("{:#x} {} {}", static_cast<u32>(first), rd32(info + 8), rd32(info + 4)));
    call32(c, 0x005136F8, static_cast<u32>(sock), info);
    expect(mc2_wait(c) == 0, "the second GetInfo answers 0");
    expect(call32(c, 0x00514900, kA + 0x100, kA + 0x104) == -1, "with nothing outstanding the poll answers -1");
    // The save: directory, three files, free space and error codes.
    put_string(kA + 0x200, "/BASLUS-21621Save0");
    put_string(kA + 0x300, "/BASLUS-21621Save0/BASLUS-21621Save0");
    put_string(kA + 0x400, "/BASLUS-21621Save0/icon.sys");
    call32(c, 0x005140F8, static_cast<u32>(sock), kA + 0x200);
    const s32 made = mc2_wait(c);
    call32(c, 0x005140F8, static_cast<u32>(sock), kA + 0x200);
    const s32 again = mc2_wait(c);
    put_string(kA + 0x500, "/a/b");
    call32(c, 0x005140F8, static_cast<u32>(sock), kA + 0x500);
    const s32 nested = mc2_wait(c);
    expect(made == 0 && static_cast<u32>(again) == 0x8101'0011u && static_cast<u32>(nested) == 0x8101'9004u,
           "MakeDir creates one level below the root; an existing directory is 0x81010011; a second level is 0x81019004");
    call32(c, 0x00513DE8, static_cast<u32>(sock), kA + 0x300);
    const s32 created = mc2_wait(c);
    std::vector<u8> data(36182);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i * 13 + 5);
    std::memcpy(guest_ptr(kC + 0x1000), data.data(), data.size());
    call32(c, 0x00513CC8, static_cast<u32>(sock), kA + 0x300, kC + 0x1000, 0, data.size());
    const s32 written = mc2_wait(c);
    call32(c, 0x005136F8, static_cast<u32>(sock), info);
    mc2_wait(c);
    // root (2 + 1 entries: 2 clusters) + the save's directory (2 + 1: 2) + the file (36): 8,001 - 40 = 7,961
    const u32 free_after = rd32(info + 8);
    expect(created == 0 && written == 36182 && free_after == 7961,
           "CreateFile and Write store the file; the free clusters fall by the directory and the file's 1,024-byte clusters",
           std::format("created {:#x} written {} free {}", static_cast<u32>(created), written, free_after));
    call32(c, 0x005137B8, static_cast<u32>(sock), kA + 0x300, kB + 0x100);
    const s32 stat = mc2_wait(c);
    expect(stat == 0 && rd32(kB + 0x100 + 0x10) == 36182 && guest_string(kB + 0x100 + 0x18) == "BASLUS-21621Save0" &&
               guest_read<u16>(kB + 0x100 + 0x14) == 0x8497,
           "Stat reports the size, the name and the attribute 0x8497 of a written file");
    memset(guest_ptr(kC + 0x20000), 0, data.size());
    call32(c, 0x00513968, static_cast<u32>(sock), kA + 0x300, kC + 0x20000, 0, data.size());
    const s32 read = mc2_wait(c);
    expect(read == 36182 && std::memcmp(guest_ptr(kC + 0x20000), data.data(), data.size()) == 0, "Read returns the bytes that were written");
    call32(c, 0x005137B8, static_cast<u32>(sock), kA + 0x400, kB + 0x100);
    expect(static_cast<u32>(mc2_wait(c)) == 0x8101'0002u, "Stat of a file that does not exist is 0x81010002");
    // Format wipes the card.
    call32(c, 0x00513598, static_cast<u32>(sock));
    const s32 formatted = mc2_wait(c);
    call32(c, 0x005136F8, static_cast<u32>(sock), info);
    mc2_wait(c);
    expect(formatted == 0 && rd32(info + 8) == 8000, "Format erases the card: every cluster but the root's is free again");
    g_card_folder = services().options.card_directory;
    expect(fs::exists(g_card_folder / "slot1"), "the scratch card is a folder while the run lasts");
    // Slot 2 holds no card.
    wr32(kB, 2), wr32(kB + 4, 3), wr32(kB + 8, 0), wr32(kB + 12, 0);
    const s32 sock2 = call32(c, 0x00513368, kB, 0);
    call32(c, 0x005136F8, static_cast<u32>(sock2), info);
    expect(sock2 >= 0 && static_cast<u32>(mc2_wait(c)) == 0x8101'0013u, "slot 2 has no card: GetInfo is 0x81010013");
    finish(c);
}

// The sound state and the kit's ids and error codes.
void sound(Context& c) {
    expect(call32(c, 0x00512868) == 0, "sceSdRemoteInit returns 0");
    call(c, 0x005129C0, 1, 0x8010, 0x0980, 0x3FFF);
    call(c, 0x005129C0, 1, 0x8010, 0x0800, 0x0FC0);
    expect(services().sound.params[0x980] == 0x3FFF && services().sound.params[0x800] == 0x0FC0, "SetParam stores the core parameters");
    expect(call32(c, 0x00512D48, 0x20) > 0 && rd32(0x007827A0) == 0, "sceSdRemoteCallbackInit clears the handler words and reports a thread");
    call(c, 0x0051DB00, 0, 0x8F, 0);
    call(c, 0x0051DB00, 3, 0x83, 0x105, 0x3C, 0);
    call(c, 0x0051DB00, 3, 0x84, 0x3C, 0x3C);
    call(c, 0x0051DB00, 3, 0x82, 1);
    call(c, 0x0051DB00, 3, 0x80, 0x7F, 0x7F);
    const SoundState& s = services().sound;
    expect(s.params.at(0x981) == 0x3FFF && s.params.at(0xB80) == 15480 && s.effect_mode[0] == 0x105 && s.effect_enable[1] == 1,
           "the kit's set operations: master volume 127 -> 0x3fff, effect volume 60 -> 15480, effect mode 0x105, enable");
    // Banks: IOP heap -> SIF DMA -> VoiceTrans -> sound memory; HD, BD and a player.
    const u32 iop = static_cast<u32>(call(c, 0x0050B690, 0, 0x1000, 0));
    for (u32 i = 0; i < 0x1000; ++i) guest_write<u8>(kC + i, static_cast<u8>(i ^ 0x5A));
    wr32(kB, kC), wr32(kB + 4, iop), wr32(kB + 8, 0x1000), wr32(kB + 12, 0);
    call(c, 0x00506088, kB, 1);
    expect(call32(c, 0x0051DBC0, 1, iop, 0x5010, 0x1000) == 0x1000 && std::memcmp(reinterpret_cast<const u8*>(services().sound.spu2_ram.data()) + 0x5010, guest_ptr(kC), 0x1000) == 0,
           "a voice transfer copies the IOP's bytes into sound memory");
    // The wrappers parse their input. Exercise both rejected data and valid empty HD and SQ containers.
    expect(call32(c, 0x0051DC70, 3, static_cast<u64>(-1), iop, 0x100, 0x5010, 0x1000) == -102 &&
           call32(c, 0x0051DDF0, 0, static_cast<u64>(-1), iop, 0x80) == -102,
           "malformed sound files return a parameter error without taking a slot");
    const auto empty_file = [&](u32 offset, const char* tag, u32 size) {
        u8* p = services().iop.data(iop + offset);
        std::memset(p, 0xFF, size);
        std::memcpy(p, "IECSsreV", 8);
        const u32 version_size = 16, header_size = size - 16;
        std::memcpy(p + 8, &version_size, 4);
        std::memcpy(p + 16, tag, 8);
        std::memcpy(p + 24, &header_size, 4);
        std::memcpy(p + 28, &size, 4);
    };
    empty_file(0, "IECSdaeH", 0x50);
    empty_file(0x100, "IECSuqeS", 0x30);
    // One set of one sequence that only waits a second: a player takes sound-effect data alone, and a stop needs one
    // that plays.
    const u8 effects[0x50] = {'I', 'E', 'C', 'S', 'q', 's', 'e', 'S', 0x50, 0, 0, 0, 0, 0, 0, 0,
                              0x10, 0, 0, 0, 0x7F, 0x40, 0xE8, 3, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                              0x24, 0, 0, 0, 0, 0, 0, 0, 0x0C, 0, 0, 0, 0x7F, 0x40, 0xE8, 3, 0xFF, 0xFF, 0xFF, 0xFF,
                              0x38, 0, 0, 0, 0x10, 0, 0, 0, 0x7F, 0x40, 0xE8, 3, 3, 0, 0, 0, 0, 0, 0, 0, 0x87, 0x68, 0xFF};
    const u32 file_size = 0x30 + sizeof(effects), chunk = 0x30;
    std::memcpy(services().iop.data(iop + 0x130), effects, sizeof(effects));
    std::memcpy(services().iop.data(iop + 0x11C), &file_size, 4);
    std::memcpy(services().iop.data(iop + 0x128), &chunk, 4);
    const s32 bank = call32(c, 0x0051DC70, 3, static_cast<u64>(-1), iop, 0x100, 0x5010, 0x1000);
    const s32 entry = call32(c, 0x0051DC70, 5, static_cast<u64>(-1), static_cast<u64>(bank), 0, 0);
    const s32 data = call32(c, 0x0051DDF0, 0, static_cast<u64>(-1), iop + 0x100, file_size, 0);
    const s32 player = call32(c, 0x0051DDF0, 5, static_cast<u64>(entry), static_cast<u64>(data), 0, 0);
    const s32 started = call32(c, 0x0051DF58, static_cast<u64>(player), 0, 10, 0, 0);
    const s32 bad_bank = call32(c, 0x0051DC70, 5, static_cast<u64>(-1), 7, 0, 0);
    expect(bank == 0 && entry == 0 && data == 0 && player == 0 && started == 0 && bad_bank == -201,
           "the kit creates a bank, an entry, sequence data and a player with ids from 0; an unloaded bank is -201",
           std::format("{} {} {} {} {} {}", bank, entry, data, player, started, bad_bank));
    expect(call32(c, 0x0051DF58, static_cast<u64>(player), 2, 10, 0, 0) == -302 && call32(c, 0x0051DF58, static_cast<u64>(player), 2, 10, 0, 0) == -304 &&
               call32(c, 0x0051DDF0, 5, static_cast<u64>(entry), static_cast<u64>(data), 0, 0) == -202,
           "a sequence stops once (-302); a second stop is -304; a second player on the track is -202");
    expect(call32(c, 0x0051DD48, 1, bank) == 0 && s.banks[bank].flags == 2 &&
               call32(c, 0x0051DC70, 1, bank, iop, 0x100) == bank && s.banks[bank].flags == 3 &&
               call32(c, 0x0051DD48, 2, bank) == 0 && s.banks[bank].flags == 1,
           "a bank can replace its header and delete its body independently");
    finish(c);
}

// CRI's PS2RNA: handles in the guest table, transfers from an SJRBF ring, consumption on the virtual clock.
void ps2rna(Context& c) {
    wr32(0x007A'93F0, 15), wr32(0x007A'93F8, 1); // SetupVoice(5, 5)
    call(c, 0x0055FF70);
    // Two ring buffer SJs of 0x4000 bytes with a 0xc0-byte margin, filled with a ramp.
    const u32 sj[2] = {kA, kA + 0x40}, buffers[2] = {kC, kC + 0x10000};
    for (int ch = 0; ch < 2; ++ch) {
        std::memset(guest_ptr(sj[ch]), 0, 0x40);
        wr32(sj[ch] + 0x0C, 0x4000), wr32(sj[ch] + 0x10, 0), wr32(sj[ch] + 0x14, 0), wr32(sj[ch] + 0x18, 0);
        wr32(sj[ch] + 0x1C, buffers[ch]), wr32(sj[ch] + 0x20, 0x4000), wr32(sj[ch] + 0x24, 0xC0);
        for (u32 i = 0; i < 0x2000 + 96; ++i) guest_write<s16>(buffers[ch] + 2 * i, static_cast<s16>((i % 0x2000) * (ch ? -1 : 1)));
    }
    wr32(kB, sj[0]), wr32(kB + 4, sj[1]);
    const u32 handle = static_cast<u32>(call(c, 0x00560758, kB, 2));
    expect(handle == 0x007AB850 && guest_read<u8>(handle) == 1, "PS2RNA_Create takes the first slot of the guest handle table");
    const u32 sj_ok = rd32(handle + 0x28);
    expect(sj_ok == 0x4000 && call32(c, 0x00560eb0, handle) == 0 && call32(c, 0x00560f18, handle) == 0x2000,
           "a new handle has an empty output ring: nothing queued, 8,192 samples of room");
    wr32(handle + 0x30, 48000);
    guest_write<u8>(handle + 0x52, 2);
    call(c, 0x00560c88, handle, 1);
    spin_cycles(c, 4'000'000);
    call(c, 0x00561138); // ExecServer: starts the transfer
    const s32 queued_a = call32(c, 0x00560eb0, handle);
    call(c, 0x00561138);
    const s32 queued_b = call32(c, 0x00560eb0, handle);
    expect(queued_a > 0 && queued_b >= queued_a && queued_b <= 0x2000 && rd32(sj[0] + 0x0C) < 0x4000,
           "ExecServer moves chunks from the ADX decoder's ring into the output ring (the source's data area shrinks)",
           std::format("{} {}", queued_a, queued_b));
    // Play: the ring drains at the sample rate of virtual time, published when ExecServer runs.
    guest_write<u8>(handle + 0x50, 1);
    call(c, 0x00561138);
    const s32 at_start = call32(c, 0x00560eb0, handle);
    spin_cycles(c, kEeHz / 10); // 0.1 s: 4,800 samples
    call(c, 0x00561138);
    const s32 later = call32(c, 0x00560eb0, handle);
    expect(at_start - later >= 4750 && at_start - later <= 4850 && call32(c, 0x00560eb0, handle) == later,
           "while playing, the queue falls by sfreq samples per second of virtual time and only changes inside ExecServer",
           std::format("{} -> {}", at_start, later));
    call(c, 0x00560c88, handle, 0);
    call(c, 0x00560af8, handle);
    expect(guest_read<u8>(handle) == 0 && call32(c, 0x00560eb0, handle) == 0, "PS2RNA_Destroy frees the slot");
    finish(c);
}

// The EE timers as views of the guest clock.
u64 g_timer_trace[8] = {};
u32 g_overflow_handler_calls = 0;
void overflow_handler(Context& c) {
    ++g_overflow_handler_calls;
    c.gpr[2].lo = 0;
}
void timers(Context& c) {
    const u32 pc = 0x0020'0100;
    timer_store(c, pc, 0x1000'0010, 0x0081); // CLKS 1 (bus clock / 16), count enable
    timer_store(c, pc, 0x1000'0000, 0);
    spin_cycles(c, 256'000); // 16,000 back-edges = 256,000 EE cycles = 8,000 ticks of 32 cycles
    g_timer_trace[0] = timer_load(c, pc, 0x1000'0000);
    timer_store(c, pc, 0x1000'0000, 0x1234);
    g_timer_trace[1] = timer_load(c, pc, 0x1000'0000);
    timer_store(c, pc, 0x1000'0010, 0x0001); // stop counting
    const u32 frozen = timer_load(c, pc, 0x1000'0000);
    spin_cycles(c, 3200);
    g_timer_trace[2] = frozen == timer_load(c, pc, 0x1000'0000) ? 1 : 0;
    // 16-bit wrap and the overflow flag: 70,000 ticks of the bus clock / 16 = 2,240,000 EE cycles.
    timer_store(c, pc, 0x1000'0810, 0x0081);
    timer_store(c, pc, 0x1000'0800, 0);
    spin_cycles(c, 2'240'000);
    g_timer_trace[3] = timer_load(c, pc, 0x1000'0800);
    g_timer_trace[4] = timer_load(c, pc, 0x1000'0810) & 0x800;
    timer_store(c, pc, 0x1000'0810, 0x0881); // clears the flag, keeps counting
    g_timer_trace[5] = timer_load(c, pc, 0x1000'0810) & 0x800;
    // The overflow interrupt of timer 0 (the game's own use): INTC cause 9, enabled, a handler in the chain.
    kernel_call(c, 16, 9, 0x0020'0400, 0);    // AddIntcHandler
    kernel_call(c, 20, 9);                    // _EnableIntc
    timer_store(c, pc, 0x1000'0000, 0);
    timer_store(c, pc, 0x1000'0010, 0x0281);
    spin_cycles(c, 3 * 2'097'152 + 100'000);  // three overflows of 65,536 ticks of 32 cycles
    g_timer_trace[6] = g_overflow_handler_calls;
    finish(c);
}
void timer_compare_interrupt(Context& c) { timer_store(c, 0x0020'0110, 0x1000'0010, 0x0141); } // CMPE
void timer_overflow_on_t1(Context& c) { timer_store(c, 0x0020'0120, 0x1000'0810, 0x0281); }
void timer_comp_hold(Context& c) {
    timer_store(c, 0x0020'0130, 0x1000'0020, 0x1234);
    timer_store(c, 0x0020'0134, 0x1000'0030, 0x5678);
    g_timer_trace[7] = timer_load(c, 0x0020'0138, 0x1000'0020) << 16 | timer_load(c, 0x0020'013C, 0x1000'0030);
    finish(c);
}

struct Outcome {
    RunResult result;
    bool stopped_with(StopReason reason) const { return result.stop && result.stop->reason == reason; }
    bool exited() const { return stopped_with(StopReason::Exit) && result.stop->arg0 == 0; }
    std::string describe() const {
        if (!result.stop) return "no stop";
        return std::format("{} '{}' pc 0x{:x}", stop_reason_name(result.stop->reason), result.stop->text, result.stop->pc);
    }
};

Outcome run_scenario(const Paths& paths, GuestFn main, bool with_services = true, u32 timer_overflow = 0x1) {
    KernelOptions options;
    options.time_limit_cycles = 60 * kEeHz;
    options.timer_overflow_interrupts = timer_overflow;
    options.gp = 0x007D'2CF0;
    Kernel kernel(options);
    ServiceOptions so;
    so.iso = g_iso;
    so.card_directory = scratch_card_directory(paths.local);
    Outcome out;
    {
        std::unique_ptr<Services> keep;
        if (with_services) keep = std::make_unique<Services>(kernel, so);
        out.result = kernel.run(main);
    }
    return out;
}

} // namespace

int services_selftest(const Paths& paths, JsonWriter& out) {
    std::vector<Result> results;
    g_results = &results;
    out.begin_object().key("checks").begin_array();
    bool all = true;
    const auto flush = [&] {
        for (const Result& r : results) {
            out.begin_object().field("check", r.name).field("ok", r.ok);
            if (!r.detail.empty()) out.field("detail", r.detail);
            out.end_object();
            std::println(stderr, "{} {}{}{}", r.ok ? "ok    " : "FAILED", r.name, r.ok || r.detail.empty() ? "" : ": ", r.ok ? "" : r.detail);
            all &= r.ok;
        }
        results.clear();
    };
#if !P3FES_HAVE_GUEST
    expect(false, "the guest code is built (run p3fes-tool recompile --stage all, then build again)");
    flush();
    out.end_array().field("ok", false).end_object();
    return 1;
#else
    try {
        g_iso = paths.iso.empty() ? find_iso(paths.root) : paths.iso;
        Arena arena;
        std::vector<FunctionEntry> table(guest::kFunctionTable, guest::kFunctionTable + guest::kFunctionTableSize);
        table.push_back({0x0020'0400u, overflow_handler}); // the stand-in handler of the timer 0 scenario
        std::ranges::sort(table, [](const FunctionEntry& a, const FunctionEntry& b) { return a.address < b.address; });
        set_function_table(table.data(), table.size());
        {
            Outcome o = run_scenario(paths, sif_boot);
            expect(o.exited(), "the SIF, heap and module scenario ends cleanly", o.describe());
            flush();
            Outcome bad = run_scenario(paths, sif_bad_module);
            expect(bad.stopped_with(StopReason::IopReached) && std::string_view(bad.result.stop->text).contains("MODMIDI"),
                   "a module the game never loads (MODMIDI) stops the run with IopReached naming it", bad.describe());
            Outcome host = run_scenario(paths, fileio_host_device);
            expect(host.stopped_with(StopReason::IopReached) && std::string_view(host.result.stop->text).contains("host0:"),
                   "a development device path (host0:) stops the run with IopReached naming it", host.describe());
            Outcome fio = run_scenario(paths, fileio);
            expect(fio.exited(), "the fileio scenario ends cleanly", fio.describe());
            flush();
        }
        {
            Outcome a = run_scenario(paths, cdvd);
            const CdvdOutcome first = g_cdvd;
            Outcome b = run_scenario(paths, cdvd);
            expect(a.exited() && first.search_ok, "sceCdLayerSearchFile finds the three CVM archives with the lsn and size the disc index gives", first.detail);
            expect(first.bytes_match, "sceCdRead delivers 512 sectors of DATA.CVM byte for byte as the disc image holds them (compared with an independent read)");
            expect(first.rules_ok, "a read is busy at once, a second is refused, nothing appears before the completion falls due, sceCdSync(0) waits for it");
            expect(first.break_ok, "sceCdBreak aborts a read in flight and the buffer is left untouched");
            expect(a.result.cycles == b.result.cycles && first.completion_cycles == g_cdvd.completion_cycles && first.completion_cycles >= 294'912,
                   "two runs give the same virtual time and the same completion latency (determinism)",
                   std::format("{} vs {} cycles, latency {}", a.result.cycles, b.result.cycles, first.completion_cycles));
            flush();
        }
        {
            Outcome o = run_scenario(paths, pad);
            expect(o.exited(), "the pad scenario ends cleanly", o.describe());
            flush();
        }
        {
            Outcome o = run_scenario(paths, memory_card);
            expect(o.exited(), "the memory card scenario ends cleanly", o.describe());
            expect(!g_card_folder.empty() && !fs::exists(g_card_folder), "the scratch card is removed when the run ends");
            flush();
        }
        {
            Outcome o = run_scenario(paths, sound);
            expect(o.exited(), "the sound scenario ends cleanly", o.describe());
            Outcome r = run_scenario(paths, ps2rna);
            expect(r.exited(), "the PS2RNA scenario ends cleanly", r.describe());
            flush();
        }
        {
            Outcome o = run_scenario(paths, timers);
            const u64 ticks = g_timer_trace[0];
            expect(o.exited() && ticks >= 7990 && ticks <= 8010, "a timer 0 counter at CLKS 1 reads the guest clock: 8,000 ticks after 256,000 EE cycles",
                   std::format("{}", ticks));
            expect(g_timer_trace[1] >= 0x1234 && g_timer_trace[1] <= 0x1234 + 2 && g_timer_trace[2] == 1,
                   "a store to COUNT sets where later reads continue; clearing the count enable freezes it",
                   std::format("{:#x}", g_timer_trace[1]));
            expect(g_timer_trace[3] >= 70'000 - 65'536 - 2 && g_timer_trace[3] <= 70'000 - 65'536 + 2 && g_timer_trace[4] == 0x800 && g_timer_trace[5] == 0,
                   "the counter is 16 bits and wraps; MODE reads the overflow flag until a write of 1 clears it",
                   std::format("{} {:#x} {:#x}", g_timer_trace[3], g_timer_trace[4], g_timer_trace[5]));
            expect(g_timer_trace[6] == 3, "timer 0's overflow interrupt (the game's software time base) reaches its INTC 9 handler at each wrap",
                   std::format("{}", g_timer_trace[6]));
            Outcome cmp = run_scenario(paths, timer_compare_interrupt, false);
            Outcome t1 = run_scenario(paths, timer_overflow_on_t1, false);
            Outcome off = run_scenario(paths, timers, false, 0);
            expect(cmp.stopped_with(StopReason::HardwareReached) && std::string_view(cmp.result.stop->text) == "T0_MODE",
                   "a MODE that enables a compare interrupt stops with HardwareReached naming T0_MODE", cmp.describe());
            expect(t1.stopped_with(StopReason::HardwareReached) && std::string_view(t1.result.stop->text) == "T1_MODE",
                   "an overflow interrupt on a timer other than 0 stops with HardwareReached naming T1_MODE", t1.describe());
            expect(off.stopped_with(StopReason::HardwareReached), "with the allowance off, timer 0's overflow interrupt stops too", off.describe());
            Outcome ch = run_scenario(paths, timer_comp_hold, false);
            expect(ch.exited() && g_timer_trace[7] == 0x1234'5678, "COMP and HOLD stores are recorded and read back",
                   std::format("{} {:#x}", ch.describe(), g_timer_trace[7]));
            flush();
        }
        {
            // Resume at the CRT's call to exit after main returns. This goes through
            // the disc's SDK teardown, including its two MTC0 Wired instructions.
            arena.load_image(EeImage(read_file(paths.executable())));
            Outcome o = run_scenario(paths, [](Context& c) {
                c.gpr[29].lo = 0x01FF'0000;
                call(c, 0x0051'F6A0, 37);
            });
            expect(o.stopped_with(StopReason::Exit) && o.result.stop->arg0 == 37 && o.result.tlb_entries_set == 48 &&
                       o.result.context && o.result.context->cop0[cop0reg::Wired] == 31,
                   "the SDK restores all 48 TLB entries and passes the return status to KExit",
                   std::format("{} ({} entries)", o.describe(), o.result.tlb_entries_set));
            flush();
        }
        set_function_table(nullptr, 0);
    } catch (const Failure& e) {
        expect(false, "the services scenarios could run", e.what());
        flush();
    }
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
#endif
}

} // namespace p3fes
