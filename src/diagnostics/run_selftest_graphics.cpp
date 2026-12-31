// run --selftest graphics: the graphics bindings (src/system/graphics.cpp) through the thunks of the bound functions
// and the runtime's hardware hooks, called from a guest thread on the native kernel with prepared arguments. Each case
// checks the draw-list commands, the presents and the display mode that result, and that anything not bound stops the
// run naming it. The store-image case reads a prepared render target through the actual libgraph calls.

#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <print>
#include <set>

#include "common/fast_hash.h"
#include "cpu/arena.h"
#include "cpu/guest.h"
#include "diagnostics/run.h"
#include "install/disc.h"
#include "media/movie.h"
#include "system/guest_memory.h"
#include "system/kernel.h"
#include "system/natives.h"
#include "system/services.h"

#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

using namespace p3fes::cpu;
using namespace p3fes::system;

namespace p3fes::system::natives {
graphics::GsState rw_draw_state(GraphicsState& g); // system/graphics.cpp
}

namespace p3fes {

namespace {

struct Result {
    std::string name;
    bool ok = false;
    std::string detail;
};
std::vector<Result>* g_results = nullptr;
fs::path g_iso;

void expect(bool ok, std::string name, std::string detail = {}) {
    g_results->push_back({std::move(name), ok, std::move(detail)});
}

u64 call(Context& c, u32 address, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0) {
    GuestFn fn = lookup_function(address);
    if (!fn) throw GuestStop(StopReason::UnknownIndirectTarget, 0, address, 0, "the graphics selftest");
    c.gpr[4].lo = a0, c.gpr[5].lo = a1, c.gpr[6].lo = a2, c.gpr[7].lo = a3;
    c.gpr[31].lo = 0x0020'0008;
    fn(c);
    return c.gpr[2].lo;
}
s32 call32(Context& c, u32 address, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0) {
    return static_cast<s32>(call(c, address, a0, a1, a2, a3));
}
u32 kernel_call(Context& c, s32 number, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0) {
    c.gpr[3].lo = static_cast<u64>(static_cast<s64>(number));
    c.gpr[4].lo = a0, c.gpr[5].lo = a1, c.gpr[6].lo = a2, c.gpr[7].lo = a3;
    syscall(c, 0x0020'8000);
    return static_cast<u32>(c.gpr[2].lo);
}
void finish(Context& c) {
    kernel_call(c, 4, 0);
}
void spin_cycles(Context& c, u64 cycles) {
    for (u64 i = 0; i < cycles / 16; ++i) poll_loop(c, 0x0020'0050u);
}
void spin_vblanks(Context& c, u64 count) {
    const u64 target = running_kernel()->display().fields + count;
    while (running_kernel()->display().fields < target) poll_loop(c, 0x0020'0054u);
}

GraphicsState& gfx() {
    return running_services()->graphics;
}
u32 store64(Context& c, u32 address, u64 value) {
    hw_store64(c, 0x0020'0100, address, value);
    return 0;
}
u32 store32(Context& c, u32 address, u32 value) {
    hw_store32(c, 0x0020'0104, address, value);
    return 0;
}
u8 rd8(u32 a) {
    return guest_read<u8>(a);
}
void wr8(u32 a, u8 v) {
    guest_write<u8>(a, v);
}
u32 load32(Context& c, u32 address) {
    return hw_load32(c, 0x0020'0108, address);
}
u64 load64(Context& c, u32 address) {
    return hw_load64(c, 0x0020'010C, address);
}

u64 dispfb(u32 fbp, u32 fbw, u32 psm, u32 dbx, u32 dby) {
    return u64{fbp} | u64{fbw} << 9 | u64{psm} << 15 | u64{dbx} << 32 | u64{dby} << 43;
}

constexpr u32 kA = 0x0040'0000, kB = 0x0041'0000, kC = 0x0042'0000, kD = 0x0043'0000;
constexpr u32 kReadPtr = 0x007C'E9A0, kWritePtr = 0x007C'E99C, kBusy = 0x007C'E9B0, kFlip = 0x007C'E9AC,
              kCounter = 0x007C'E988, kLimit = 0x007C'E960;

// What the scenarios leave behind for the checks (the Services object is gone when the run is over).
struct Trace {
    u64 presents = 0, display_sets = 0, frames_recorded = 0;
    u32 csr_first = 0, csr_vsint = 0, csr_after_clear = 0, csr_field_parity = 0;
    u64 frame1_cycles = 0;
    bool frame1_ok = false, frame2_ok = false, circuit2_ok = false, mode_ok = false;
    std::vector<graphics::Command> commands;
    std::vector<graphics::GsState> states;
    std::vector<TargetRecord> targets;
    FrameSummary current;
    u32 values[16] = {};
    u64 counters[16] = {};
    std::string text;
};
Trace g_trace;

void snapshot(Context&) {
    GraphicsState& g = gfx();
    g_trace.commands = g.list.commands;
    g_trace.states = g.list.states;
    g_trace.targets = g.targets;
    g_trace.current = g.current;
    g_trace.presents = g.presents;
    g_trace.display_sets = g.display_sets;
}

// ---- the virtual display: CSR, the display registers, presents ----
void display(Context& c) {
    GraphicsState& g = gfx();
    g_trace.csr_first = static_cast<u32>(load64(c, 0x1200'1000));
    store64(c, 0x1200'0000, 0x8067); // PMODE: both circuits, alpha blended
    store64(c, 0x1200'0020, 1);      // SMODE2: interlaced, field mode
    store64(c, 0x1200'0080, 0x1bf9ff0183227cull);
    store64(c, 0x1200'00A0, 0x1be9ff0183227cull);
    store64(c, 0x1200'0070, dispfb(140, 10, 0, 0, 0)); // the first selection of each circuit is the set-up
    store64(c, 0x1200'0090, dispfb(140, 10, 0, 0, 1));
    g_trace.values[0] = static_cast<u32>(g.presents);
    store64(c, 0x1200'0070, dispfb(0, 10, 0, 0, 0)); // circuit 1 changes buffer: a present
    store64(c, 0x1200'0090, dispfb(0, 10, 0, 0, 1)); // circuit 2 follows: the same flip, not another frame
    g_trace.values[1] = static_cast<u32>(g.presents);
    store64(c, 0x1200'0070, dispfb(0, 10, 0, 0, 0)); // the same buffer again
    g_trace.values[2] = static_cast<u32>(g.presents);
    g_trace.frame1_ok = g.frames.size() == 1 && g.frames[0].frame == 1 && g.frames[0].buffer.fbp == 0 &&
                        g.frames[0].buffer.fbw == 10 && g.frames[0].circuit == 0 && g.frames[0].target != 0;
    store64(c, 0x1200'0070, dispfb(140, 10, 0, 0, 0)); // back: the second present
    g_trace.frame2_ok = g.frames.size() == 2 && g.frames[1].frame == 2 && g.frames[1].buffer.fbp == 140 &&
                        g.frames[1].cycles >= g.frames[0].cycles;
    store64(c, 0x1200'0000, 0x8062); // only circuit 2 enabled: it is the one counted
    store64(c, 0x1200'0090, dispfb(140, 10, 0, 0, 1));
    g_trace.circuit2_ok = g.frames.size() == 3 && g.frames[2].circuit == 1;
    const u32 before = static_cast<u32>(g.presents);
    store64(c, 0x1200'0070, dispfb(0, 10, 0, 0, 0)); // circuit 1 is off: its buffer is not shown
    g_trace.values[3] = static_cast<u32>(g.presents) - before;
    g_trace.mode_ok = g.gs.pmode == 0x8062 && (g.gs.smode2 & 1) && ((g.gs.display[0] >> 32) & 0xFFF) == 0x9FF &&
                      ((g.gs.display[0] >> 23) & 0xF) == 3 && g.shown[1].fbw == 10;
    // CSR: the revision, FINISH, the vertical blank flag and the field.
    spin_vblanks(c, 1);
    g_trace.csr_vsint = static_cast<u32>(load64(c, 0x1200'1000));
    store64(c, 0x1200'1000, 8); // writing 1 clears VSINT
    g_trace.csr_after_clear = static_cast<u32>(load64(c, 0x1200'1000));
    spin_vblanks(c, 1);
    g_trace.csr_field_parity = (static_cast<u32>(load64(c, 0x1200'1000)) >> 13) & 1;
    g_trace.values[4] = running_kernel()->display().field_parity;
    // IMR is the kernel's.
    store64(c, 0x1200'1010, 0xFF00);
    g_trace.values[5] = static_cast<u32>(kernel_call(c, 112)); // GsGetIMR
    // A word store writes the low half of a 64-bit register and keeps the high half.
    store64(c, 0x1200'00E0, 0x1122334455667788ull);
    store32(c, 0x1200'00E0, 0xAABBCCDDu);
    g_trace.counters[0] = g.gs.bgcolor;
    snapshot(c);
    finish(c);
}

// ---- the DMAC's registers and the scratchpad channels ----
void dmac(Context& c) {
    // D_STAT: the low half clears the bits written as 1, the high half toggles the masks.
    store32(c, 0x1000'E010, 0x0000'0300); // mask bits 8 and 9 off the default: toggled on
    store32(c, 0x1000'E010, 0x0300'0000);
    g_trace.values[0] = load32(c, 0x1000'E010);
    store32(c, 0x1000'E020, 0x0000'0123);
    g_trace.values[1] = load32(c, 0x1000'E020);
    store32(c, 0x1000'F590, 0x10000); // D_ENABLEW is read back through D_ENABLER
    g_trace.values[2] = load32(c, 0x1000'F520);
    // INTC: acknowledge and mask are the kernel's.
    Kernel& k = *running_kernel();
    k.intc_stat = 0x0000'000C;
    store32(c, 0x1000'F000, 0x4);
    g_trace.values[3] = load32(c, 0x1000'F000);
    k.intc_mask = 0;
    store32(c, 0x1000'F010, 0x0204);
    g_trace.values[4] = load32(c, 0x1000'F010);
    // Scratchpad channel 9 (to the scratchpad) and 8 (from it): normal mode copies at once.
    for (u32 i = 0; i < 0x80; ++i) guest_write<u8>(kA + i, static_cast<u8>(i * 5 + 3));
    store32(c, 0x1000'D410, kA);    // D9_MADR
    store32(c, 0x1000'D420, 8);     // D9_QWC
    store32(c, 0x1000'D480, 0x100); // D9_SADR
    store32(c, 0x1000'D400, 0x101); // D9_CHCR: start
    g_trace.counters[1] = std::memcmp(guest_ptr(0x7000'0100), guest_ptr(kA), 0x80) == 0;
    g_trace.values[5] = load32(c, 0x1000'D400) & 0x100; // STR clears
    g_trace.values[6] = load32(c, 0x1000'D420);         // QWC counts down to 0
    g_trace.values[7] = load32(c, 0x1000'D410) - kA;    // MADR advances by the bytes
    g_trace.values[8] = load32(c, 0x1000'D480);         // SADR advances
    g_trace.values[9] = load32(c, 0x1000'E010) & 0x200; // CIS9
    store32(c, 0x1000'D010, kB);                        // D8_MADR
    store32(c, 0x1000'D020, 8);                         // D8_QWC
    store32(c, 0x1000'D080, 0x100);                     // D8_SADR
    store32(c, 0x1000'D000, 0x100);                     // D8_CHCR
    g_trace.counters[2] = std::memcmp(guest_ptr(kB), guest_ptr(kA), 0x80) == 0;
    // Start at the last quadword and cross the end three times in one transfer.
    for (u32 i = 0; i < 0x8020; ++i) guest_write<u8>(kC + i, static_cast<u8>((i >> 14) * 37 + i));
    store32(c, 0x1000'D410, kC), store32(c, 0x1000'D420, 0x802), store32(c, 0x1000'D480, 0x3FF0),
        store32(c, 0x1000'D400, 0x101);
    g_trace.counters[3] = std::memcmp(guest_ptr(0x7000'3FF0), guest_ptr(kC + 0x8000), 0x10) == 0 &&
                          std::memcmp(guest_ptr(0x7000'0000), guest_ptr(kC + 0x8010), 0x10) == 0 &&
                          std::memcmp(guest_ptr(0x7000'0010), guest_ptr(kC + 0x4020), 0x3FE0) == 0;
    // Through the library wrappers the game uses (0x00580fe8: memory to the scratchpad; 0x00580f10: scratchpad out).
    for (u32 i = 0; i < 0x40; ++i) guest_write<u8>(kD + i, static_cast<u8>(0x11 * (i & 15) + i));
    call(c, 0x0058'0FE8, kD, 0x40, 0x200);
    memset(guest_ptr(kD + 0x100), 0, 0x40);
    call(c, 0x0058'0F10, 0x200, 0x40, kD + 0x100);
    g_trace.counters[4] = std::memcmp(guest_ptr(kD + 0x100), guest_ptr(kD), 0x40) == 0;
    g_trace.counters[5] = gfx().spr[0].transfers + gfx().spr[1].transfers;
    // The wait loops on CPCOND0 finish.
    g_trace.counters[6] = cop0_condition(c, 0x0020'0200) ? 1 : 0;
    finish(c);
}
void dmac_chain_mode(Context& c) {
    store32(c, 0x1000'D410, kA), store32(c, 0x1000'D420, 1), store32(c, 0x1000'D400, 0x105); // chain mode on channel 9
    finish(c);
}
void dmac_gif_channel(Context& c) {
    store32(c, 0x1000'A000, 0x101);
} // a drawing channel started by a direct store
void vif1_register(Context& c) {
    (void)hw_load32(c, 0x0020'0300, 0x1000'3C10);
} // VIF1_FBRST: not answered

// ---- the bound libgraph, libdma and scratchpad functions ----
void natives(Context& c) {
    GraphicsState& g = gfx();
    // sceGsPutDrawEnv: a giftag and the eight entries sceGsSetDefDrawEnv writes, then a clear packet's seven.
    const u64 addresses[8] = {0x4C, 0x4E, 0x18, 0x40, 0x1A, 0x46, 0x45, 0x47};
    const u64 frame = u64{140} | u64{10} << 16 | u64{0} << 24 | u64{0xFF000000} << 32;
    const u64 zbuf = u64{280} | u64{0x1} << 24 | u64{1} << 32;
    const u64 xyoffset = u64{0x6C00} | u64{0x7400} << 32;
    const u64 scissor = u64{0} | u64{639} << 16 | u64{0} << 32 | u64{447} << 48;
    const u64 test = 1 | u64{7} << 1 | u64{0x80} << 4 | u64{1} << 12 | u64{1} << 16 | u64{3} << 17;
    const u64 data[8] = {frame, zbuf, xyoffset, scissor, 1, 1, 1, test};
    wr64(kA, 8 + 7 - 1 + 1 - 1); // NLOOP 14: 15 quadwords with the tag
    wr64(kA + 8, 0x1000'0000'0000'0000);
    for (u32 i = 0; i < 8; ++i) wr64(kA + 0x10 + 0x10 * i, data[i]), wr64(kA + 0x18 + 0x10 * i, addresses[i]);
    const s32 put = call32(c, 0x004F'9850, kA);
    g_trace.values[0] = static_cast<u32>(put);
    g_trace.states = g.list.states;
    g_trace.counters[0] = g.list.states.size();
    g_trace.counters[1] = g.targets.size();
    g_trace.counters[2] = g.current.opaque_transfers;
    g_trace.counters[3] = g.current.opaque_qwords;
    // A draw environment that is not the library's layout is a transfer, not state.
    wr64(kB, 3);
    wr64(kB + 0x18, 0x99);
    call32(c, 0x004F'9850, kB);
    g_trace.counters[4] = g.current.opaque_transfers;
    g_trace.counters[5] = g.draw_env_nonstandard;
    // sceGsSyncPath and sceDmaSync wait for nothing.
    g_trace.values[1] = static_cast<u32>(call32(c, 0x004F'99D0, 0, 0));
    g_trace.values[2] = static_cast<u32>(call32(c, 0x004F'AEC0, 0x1000'A000, 1, 0));
    g_trace.counters[6] = g.current.waits;
    // sceDmaReset returns the old DMA enable bit and sets it for mode 1.
    g.dmac_ctrl = 1;
    g_trace.values[3] = static_cast<u32>(call32(c, 0x004F'A918, 1));
    g_trace.values[4] = g.dmac_ctrl & 1;
    // sceDmaSendN to the GIF is a record of a transfer with its size; to the scratchpad (channel 9) a copy.
    const u32 before = g.current.opaque_transfers;
    call(c, 0x004F'AC88, 0x1000'A000, 0x0050'0000, 13);
    g_trace.counters[7] = g.current.opaque_transfers - before;
    g_trace.counters[8] = g.current.opaque_qwords;
    for (u32 i = 0; i < 0x40; ++i) guest_write<u8>(kC + i, static_cast<u8>(i ^ 0x5A));
    call(c, 0x004F'AC88, 0x1000'D400, kC, 4);
    g_trace.counters[9] = std::memcmp(guest_ptr(0x7000'0000), guest_ptr(kC), 0x40) == 0;
    // sceDmaSend of a microprogram upload header (knowledge/vu_code.tsv) records the program.
    const u32 programs = g.current.programs;
    call(c, 0x004F'AC20, 0x1000'9000, g.vu_headers.empty() ? 0x005A'1D80 : g.vu_headers[1]);
    g_trace.counters[10] = g.current.programs - programs;
    g_trace.counters[11] = g.vu_headers.size();
    // sceGsResetPath and the VU, VIF and GIF reset are empty and native.
    call(c, 0x004F'9050);
    call32(c, 0x004D'6B10);
    snapshot(c);
    finish(c);
}
void dma_unknown_channel(Context& c) {
    call(c, 0x004F'AC88, 0x1000'B000, 0x0050'0000, 1);
} // channel 3 (from the IPU)
void unbound_function_stops(Context& c) {
    call(c, 0x0050'8F28, 0, 0, 0);
} // sceWrite: a development device

// ---- the game's DMA queue ----
void queue(Context& c) {
    GraphicsState& g = gfx();
    wr32(kA + 0, 0x43), wr32(kA + 4, 0);                          // 'C': nothing
    wr32(kA + 8, 1 | (4u << 12)), wr32(kA + 12, 0x0045'0000);     // VIF1, 4 quadwords from memory
    wr32(kA + 16, 2 | 0x100), wr32(kA + 20, 0x0046'0000);         // GIF, a chain
    wr32(kA + 24, 0x42 | (3u << 12)), wr32(kA + 28, 0x0047'0000); // the counter at 0x00470000 goes down by 3
    wr32(0x0047'0000, 10);
    wr32(kReadPtr, kA), wr32(kWritePtr, kA + 32);
    wr8(kBusy, 0), wr8(kFlip, 0);
    kernel_call(c, 18, 1, 0x004D'4350, 0, 0); // AddDmacHandler(1, runner)
    kernel_call(c, 18, 2, 0x004D'4350, 0, 0);
    kernel_call(c, 22, 1); // _EnableDmac
    kernel_call(c, 22, 2);
    call(c, 0x004D'4350, ~0ull); // run(-1): up to the first transfer, which starts and keeps the queue busy
    g_trace.values[0] = rd32(kReadPtr) - kA;
    g_trace.values[1] = rd8(kBusy);
    g_trace.counters[0] = g.transfers_vif1;
    spin_cycles(c, 600'000); // the completion interrupts continue the queue (events run when the slice ends)
    g_trace.values[2] = rd32(kReadPtr) - kA;
    g_trace.values[3] = rd8(kBusy);
    g_trace.counters[1] = g.transfers_gif;
    g_trace.values[4] = rd32(0x0047'0000);
    g_trace.counters[2] = g.opaque_by_sender.contains(0x004D'4350) ? g.opaque_by_sender.at(0x004D'4350) : 0;
    // A display flip entry ('A') stops the queue until the vertical blank handler takes it.
    wr32(kA + 32, 0x41), wr32(kA + 36, 0x0044'0000);
    wr32(kA + 40, 1 | (1u << 12)), wr32(kA + 44, 0x0045'1000);
    wr32(kWritePtr, kA + 48);
    call(c, 0x004D'4350, ~0ull);
    g_trace.values[5] = rd8(kFlip);
    g_trace.values[6] = rd32(kReadPtr) - kA;
    // The handler's early path: the counter below the limit counts up and nothing else happens.
    wr8(kLimit, 5), wr8(kCounter, 2);
    call(c, 0x004D'47F0, 2);
    g_trace.values[7] = rd8(kCounter);
    finish(c);
}

// ---- RenderWare's device functions, observed ----
void renderware(Context& c) {
    GraphicsState& g = gfx();
    const u32 camera = kA, texture = kA + 0x100, other = kA + 0x200;
    for (const u32 r : {camera, texture}) {
        wr32(r + 0x0C, 640), wr32(r + 0x10, 448), wr32(r + 0x14, 32);
    }
    wr32(texture + 0x0C, 128), wr32(texture + 0x10, 64);
    wr32(texture + 0x04, 0x0060'0000);                          // its pixels
    c.gpr[4].lo = 0, c.gpr[5].lo = camera, c.gpr[6].lo = 0x502; // RasterCreate(0, raster, camera | 8888)
    natives::rw_raster_create(c);
    c.gpr[5].lo = texture, c.gpr[6].lo = 0x504; // texture | 8888
    natives::rw_raster_create(c);
    g_trace.counters[0] = g.current.targets;
    g_trace.counters[1] = g.current.textures;
    g_trace.commands = g.list.commands;
    // Lock for writing, unlock: an upload of the raster's pixels.
    c.gpr[4].lo = kD, c.gpr[5].lo = texture, c.gpr[6].lo = 1;
    natives::rw_raster_lock(c);
    c.gpr[4].lo = 0, c.gpr[5].lo = texture, c.gpr[6].lo = 0;
    natives::rw_raster_unlock(c);
    g_trace.counters[2] = g.current.uploads;
    // The lock itself has no destination yet. The driver's libgraph pair supplies it below.
    c.gpr[4].lo = kD, c.gpr[5].lo = camera, c.gpr[6].lo = 2;
    natives::rw_raster_lock(c);
    // Render states: the texture raster, clamping, the depth write and blending.
    const auto set_state = [&](u32 state, u32 value) {
        c.gpr[4].lo = state, c.gpr[5].lo = value;
        natives::rw_render_state_set(c);
    };
    set_state(1, texture);
    set_state(3, 3), set_state(4, 1);
    wr64(0x007D'2CF0 - 0x4298, 1); // the CLAMP_1 image the driver's setter leaves for these two (G-RW-CLAMP)
    set_state(8, 0), set_state(6, 1);
    set_state(10, 5), set_state(11, 6); // source alpha over inverse source alpha
    set_state(9, 2);
    set_state(0x40, 1); // a state the table does not map
    const graphics::GsState& s = g.rw_state;
    g_trace.values[0] = s.texture;
    const graphics::GsState drawn = natives::rw_draw_state(g);
    g_trace.values[1] = drawn.wrap_s * 10 + drawn.wrap_t;
    g_trace.values[2] = s.depth_mask ? 1 : 0;
    g_trace.values[3] = s.blend ? 1 : 0;
    g_trace.values[4] = s.blend_a * 1000 + s.blend_b * 100 + s.blend_c * 10 + s.blend_d;
    g_trace.values[5] = s.bilinear ? 1 : 0;
    g_trace.counters[4] = g.rw_states_unmapped;
    // Destroying a raster ends its handle.
    c.gpr[4].lo = camera, c.gpr[5].lo = texture;
    natives::rw_raster_destroy(c);
    g_trace.counters[5] = g.rasters.size();
    // A pointer that is not a raster is ignored by lock and unlock.
    c.gpr[4].lo = kD, c.gpr[5].lo = other, c.gpr[6].lo = 1;
    natives::rw_raster_lock(c);
    snapshot(c);

    // A subrectangle spanning two rows must see the preceding upload, be packed
    // without the source pitch, and leave the rest of the guest buffer untouched.
    std::string error;
    g.renderer = render::Renderer::create({}, error);
    if (!g.renderer) throw std::runtime_error(error);
    store64(c, 0x1200'0070, dispfb(7, 1, 0, 0, 0));
    std::array<u32, 64 * 4> pixels;
    for (u32 i = 0; i < pixels.size(); ++i) pixels[i] = 0x80502000 + i;
    graphics::Command upload;
    upload.op = graphics::Cmd::Upload;
    upload.prim = u8(graphics::Kind::Target);
    upload.handle = g.targets.back().handle;
    upload.c = 64, upload.d = 4;
    upload.address = g.list.add_pixels(pixels.data(), sizeof(pixels));
    g.list.add(upload);
    wr32(kC + 128, 0x12345678);
    c.gpr[8].lo = 8, c.gpr[9].lo = 1, c.gpr[10].lo = 16, c.gpr[11].lo = 2;
    call(c, 0x004f9ce8, kB, 7 * 32, 1, 0);
    const bool stored = call32(c, 0x004f9e28, kB, kC) == 0;
    bool same = stored && rd32(kC + 128) == 0x12345678;
    for (u32 i = 0; i < 32; ++i) same &= rd32(kC + 4 * i) == pixels[72 + (i / 16) * 64 + i % 16];
    g_trace.counters[3] = same ? g.current.readbacks : 0;
    finish(c);
}

// ---- RenderWare's camera functions, observed (step 4) ----
void camera(Context& c) {
    GraphicsState& g = gfx();
    constexpr u32 kGpValue = 0x007D'2CF0;
    const u32 camera_a = kA, raster = kA + 0x200, depth_raster = kA + 0x240, colour = kA + 0x300;
    wr32(kGpValue - 0x4248, 0x40); // the driver's raster extension offset
    wr32(camera_a + 0x60, raster), wr32(camera_a + 0x64, depth_raster);
    for (const u32 r : {raster, depth_raster}) {
        wr32(r, r); // the parent: itself
        wr8(r + 0x20, 5);
        wr32(r + 0x0C, 256), wr32(r + 0x10, 128);
    }
    wr32(raster + 0x40 + 8, (77u << 5) | (4u << 14) | (0u << 20));        // page 77, 256 pixels wide, PSMCT32
    wr32(depth_raster + 0x40 + 8, (95u << 5) | (4u << 14) | (0x31u << 20)); // page 95, PSMZ24
    wr8(colour, 10), wr8(colour + 1, 20), wr8(colour + 2, 30), wr8(colour + 3, 255);
    c.gpr[4].lo = 0, c.gpr[5].lo = camera_a, c.gpr[6].lo = 0;
    natives::rw_camera_begin_update(c);
    g_trace.counters[0] = g.camera.active ? 1 : 0;
    g_trace.counters[1] = g.camera.frame && g.targets[g.camera.frame - 1].base == 77 ? 1 : 0;
    g_trace.counters[2] =
        g.camera.depth && g.targets[g.camera.depth - 1].base == 95 && g.targets[g.camera.depth - 1].depth ? 1 : 0;
    c.gpr[4].lo = camera_a, c.gpr[5].lo = colour, c.gpr[6].lo = 3; // colour and depth
    natives::rw_camera_clear(c);
    c.gpr[4].lo = 0, c.gpr[5].lo = camera_a, c.gpr[6].lo = 0;
    natives::rw_camera_end_update(c);
    g_trace.counters[3] = g.camera.active ? 1 : 0;
    g_trace.commands = g.list.commands;
    g_trace.counters[4] = g.targets.size();
    // The display camera (type 2) has no page of its own: it draws into the double buffer's back buffer, the FRAME word
    // chosen by the flip counter's parity.
    wr8(raster + 0x20, 2);
    wr64(0x0096'4B60, u64{140} | u64{10} << 16 | u64{0} << 24);
    wr64(0x0096'49F0, u64{0} | u64{10} << 16 | u64{0} << 24);
    wr64(kGpValue - 0x42C0, u64{280} | u64{1} << 24);
    wr32(kGpValue - 0x4278, 0);
    c.gpr[4].lo = camera_a, c.gpr[5].lo = colour, c.gpr[6].lo = 1;
    natives::rw_camera_clear(c);
    wr32(kGpValue - 0x4278, 1);
    natives::rw_camera_clear(c);
    g_trace.commands = g.list.commands;
    g_trace.targets = g.targets;
    // A palette raster's unlock uploads its entries, including alpha above 0x80, as they are.
    const u32 pal_raster = kA + 0x400, palette = kA + 0x500;
    wr32(pal_raster + 0x0C, 4), wr32(pal_raster + 0x10, 4), wr32(pal_raster + 0x14, 8);
    wr32(pal_raster + 0x08, palette);
    for (u32 i = 0; i < 256; ++i) wr32(palette + 4 * i, i | (i == 1 ? 0xFFu << 24 : i == 2 ? 0x6Fu << 24 : 0));
    c.gpr[4].lo = 0, c.gpr[5].lo = pal_raster, c.gpr[6].lo = 0x4504; // PAL8 | 8888 | texture
    natives::rw_raster_create(c);
    c.gpr[4].lo = 0, c.gpr[5].lo = pal_raster, c.gpr[6].lo = 0;
    natives::rw_raster_unlock_palette(c);
    g_trace.counters[5] = g.current.palettes;
    g_trace.counters[6] = g.list.pool.size();
    u32 alpha1 = 0, alpha2 = 0;
    if (g.list.pool.size() >= 12) {
        std::memcpy(&alpha1, g.list.pool.data() + 4, 4);
        std::memcpy(&alpha2, g.list.pool.data() + 8, 4);
    }
    g_trace.values[0] = alpha1 >> 24, g_trace.values[1] = alpha2 >> 24;
    finish(c);
}
// ---- step 5: the PS2All pipeline's bridge callback records a mesh as a DrawMesh ----
void ps2all(Context& c) {
    GraphicsState& g = gfx();
    const auto wf = [](u32 a, float v) { guest_write<float>(a, v); };
    const u32 camera = kA, raster = kA + 0x100, pipe = kA + 0x200, atomic = kA + 0x300, frame = kA + 0x400,
              geometry = kA + 0x500, target = kA + 0x600, positions = kA + 0x700, prelit = kA + 0x780,
              header = kA + 0x800, mesh = kA + 0x820, indices = kA + 0x840, material = kA + 0x860;
    // The camera: an identity view matrix, recipViewWindow (2, 4), near 1, far 100, zScale 1000, zShift -50, raster 16 x 16.
    for (u32 row = 0; row < 4; ++row)
        for (u32 col = 0; col < 4; ++col) wf(camera + 0x20 + 16 * row + 4 * col, row == col ? 1.0f : 0.0f);
    wf(camera + 0x70, 2.0f), wf(camera + 0x74, 4.0f), wf(camera + 0x78, 0.0f), wf(camera + 0x7C, 0.0f);
    wf(camera + 0x80, 1.0f), wf(camera + 0x84, 100.0f), wf(camera + 0x8C, 1000.0f), wf(camera + 0x90, -50.0f);
    wr32(camera + 0x60, raster), wr32(raster + 0x0C, 16), wr32(raster + 0x10, 16);
    g.camera.address = camera;
    // The atomic's frame: the LTM (+0x50) moves the model by (0, 0, 10).
    for (u32 row = 0; row < 4; ++row)
        for (u32 col = 0; col < 4; ++col) wf(frame + 0x50 + 16 * row + 4 * col, row == col ? 1.0f : 0.0f);
    wf(frame + 0x50 + 48 + 8, 10.0f);
    wr32(atomic + 4, frame), wr32(atomic + 0x18, geometry);
    // The geometry: four vertices in a morph target, prelit colours, tristrip, module material colour.
    wr32(geometry + 8, 1 | 2 | 8 | 0x40), wr32(geometry + 0x14, 4), wr32(geometry + 0x18, 1);
    wr32(geometry + 0x30, prelit), wr32(geometry + 0x5C, target);
    wr32(target + 0x14, positions);
    const float quad[4][3] = {{-5, -5, 0}, {5, -5, 0}, {-5, 5, 0}, {5, 5, 0}};
    for (u32 i = 0; i < 4; ++i) {
        for (u32 k = 0; k < 3; ++k) wf(positions + 12 * i + 4 * k, quad[i][k]);
        wr32(prelit + 4 * i, 255u | 128u << 8 | 0u << 16 | 255u << 24); // r 255, g 128, b 0, a 255
    }
    wr32(header, 1), wr32(mesh, indices), wr32(mesh + 4, 5), wr32(mesh + 8, material);
    const u16 strip[5] = {0, 0, 1, 2, 3}; // a leading degenerate triangle, as RenderWare's PS2 strips have
    for (u32 i = 0; i < 5; ++i) guest_write<u16>(indices + 2 * i, strip[i]);
    wr32(material, 0), wr32(material + 4, 100u | 200u << 8 | 50u << 16 | 255u << 24);
    wr32(pipe + 8, atomic), wr32(pipe + 0xC, header), wr32(pipe + 0x2C, mesh);
    const size_t before = g.list.commands.size();
    c.gpr[4].lo = pipe;
    natives::rw_probe_4a0e00(c);
    g_trace.counters[0] = g.ps2all_draws;
    g_trace.counters[1] = g.list.commands.size() - before;
    g_trace.commands = g.list.commands;
    g_trace.counters[2] = g.list.vertices.size();
    if (!g.list.meshes.empty()) {
        const graphics::MeshTransform& t = g.list.meshes.back();
        g_trace.values[0] = std::bit_cast<u32>(t.model_view[14]); // the frame's z translation reaches the matrix
        g_trace.values[1] = std::bit_cast<u32>(t.recip_view_window[1]);
        g_trace.values[2] = std::bit_cast<u32>(t.z_scale);
        g_trace.values[3] = std::bit_cast<u32>(t.colour_scale[1]); // the material's green over 255
        g_trace.values[4] = static_cast<u32>(t.raster_w);
    }
    if (g.list.vertices.size() >= 3) {
        g_trace.values[5] = std::bit_cast<u32>(g.list.vertices[0].g); // the prelit green, 128 scaled by 128 / 255
        g_trace.values[6] = std::bit_cast<u32>(g.list.vertices[0].x);
    }
    // The decoded triangles are cached by a hash of their sources: the same mesh again is a hit, a vertex that moved is a miss.
    natives::rw_probe_4a0e00(c);
    g_trace.counters[5] = g.ps2all_cache_hits;
    g_trace.counters[6] = g.ps2all_cache_misses;
    {
        // A hit is drawn by reference: the list holds the cached mesh, and resolved it is the first draw's vertices again.
        graphics::DrawList resolved = g.list;
        resolved.resolve_cached();
        g_trace.values[7] = g.list.commands.back().op == graphics::Cmd::DrawCached && g.list.cached.size() == 1 &&
                            g.list.vertices.size() == 6;
        g_trace.values[8] = resolved.commands.back().op == graphics::Cmd::DrawMesh && resolved.vertices.size() == 12 &&
                            std::memcmp(resolved.vertices.data(), resolved.vertices.data() + 6, 6 * sizeof(graphics::Vertex)) == 0;
    }
    wf(positions + 12, -6.0f);
    natives::rw_probe_4a0e00(c);
    g_trace.counters[7] = g.ps2all_cache_hits;
    g_trace.counters[8] = g.ps2all_cache_misses;
    // A native geometry (no vertex arrays) is counted and not drawn.
    wr32(geometry + 8, 0x0100'0000 | 1 | 2);
    natives::rw_probe_4a0e00(c);
    g_trace.counters[3] = g.ps2all_native;
    g_trace.counters[4] = g.ps2all_draws;
    // A scaled atomic overlaps two sectors sharing one lamp. The PS2All selector
    // and the lamp's model-space constants are observable without sending any packets.
    const u32 tie = kA + 0x900, sector = kA + 0xa00, link = kA + 0xc00, light = kA + 0xd00, lamp = kA + 0xe00;
    wr32(geometry + 8, 0x73), wr32(target + 0x18, positions), wf(material + 0x14, 0.5f);
    wr32(pipe + 4, kA + 0xf00), wr32(kA + 0xf18, kA + 0xf40), wr32(kA + 0xf44, 0x6b8d40);
    guest_write<u8>(pipe + 0x28, 0x20);
    for (u32 i = 0; i < 3; ++i) wf(frame + 0x50 + 20*i, 2.0f);
    wf(atomic + 0x34, 10), wf(atomic + 0x38, 4), wr32(atomic + 0x64, tie);
    for (u32 i = 0; i < 2; ++i) {
        const u32 head = sector + 0x100*i + 0x40, node = link + 16*i;
        wr32(tie + 16*i, i ? atomic + 0x64 : tie + 16), wr32(tie + 16*i + 8, head - 0x40);
        wr32(head, node), wr32(node, head), wr32(node + 8, light);
    }
    wr32(light, 0x00018203), wr32(light + 4, lamp), wf(light + 0x14, 8), wf(light + 0x18, 1);
    wf(light + 0x28, -0.25f), wf(lamp + 0x78, 1), wf(lamp + 0x88, 6);
    natives::rw_probe_4a0e00(c);
    const auto& draw = g.list.meshes.back();
    if (draw.local_count == 1 && draw.program == 0x6b8d40) {
        const auto& l = g.list.local_lights.at(draw.local_index)[0];
        g_trace.values[9] = l.position[2] == -2 && l.position[3] == 0.25f && l.axis[2] == 1 &&
                            l.axis[3] == -0.5f && l.colour[0] == 0.5f;
    }
    // An unevenly scaled atomic: the programs take the light through the LTM's inverse and scale it by the reciprocal length of
    // the inverse's at row (V-PS2ALL-LIGHT-SCALE), and the light's direction is used as it is.
    const u32 world = kA + 0x1000, sun = kA + 0x1100, sun_frame = kA + 0x1200, normals = kA + 0x1300;
    for (u32 i = 0; i < 3; ++i) wf(frame + 0x50 + 20*i, i == 0 ? 2.0f : i == 1 ? 4.0f : 0.5f);
    wr32(0x0096'0074, world), wr32(world + 0x3C, sun + 0x34), wr32(sun + 0x34, world + 0x3C);
    wr32(sun, 0x00010103), wr32(sun + 4, sun_frame), wf(sun + 0x18, 1), wf(sun_frame + 0x74, -2);
    // Normals as the instancer stores them: the low byte of the integer part of n * 127, however large n is.
    wr32(target + 0x18, normals);
    wf(normals, 1.0f), wf(normals + 4, -0.5f), wr32(normals + 8, 0x4242'FF35); // 48.749 * 127 = 6191 = 0x182f
    wr32(normals + 12, 0x53AE'0000), wr32(normals + 16, 0xEEEF'0000);          // too large for an integer: -1 and 0
    natives::rw_probe_4a0e00(c);
    {
        const auto& t = g.list.meshes.back();
        const float* n = &g.list.normals[size_t{g.list.commands.back().c} * 3];
        // The strip's last vertex stays last (2), so an odd triangle starts with 1 and 0.
        const float* n1 = n, * n0 = n + 3;
        g_trace.values[10] = t.normal_matrix[0] == 0.25f && t.normal_matrix[5] == 0.125f && t.normal_matrix[10] == 1.0f &&
                             t.light_direction[0][1] == -2.0f && t.light_colour[0][0] == 0.5f && t.ambient[3] == 1.0f;
        g_trace.values[11] = n0[0] == 127 / 128.0f && n0[1] == -63 / 128.0f && n0[2] == 47 / 128.0f && n1[0] == -1 / 128.0f &&
                             n1[1] == 0;
    }
    // Neither lit nor prelit: the instancer's black with alpha 1.
    wr32(geometry + 8, 0x43);
    natives::rw_probe_4a0e00(c);
    g_trace.values[12] = g.list.meshes.back().lit == 0 && g.list.vertices.back().r == 0 && g.list.vertices.back().a == 128;
    // A material with the dual effect on a geometry with one coordinate set (V-PS2ALL-MATFX): a second draw of the same
    // coordinates with the effect's texture and its slot's ALPHA and TEST.
    constexpr u32 kGpValue = 0x007D'2CF0;
    const u32 uv = kA + 0x1400, base = kA + 0x1500, dual = kA + 0x1600, fx = kA + 0x1700, rasters = kA + 0x1800;
    for (u32 i = 0; i < 2; ++i) {
        const u32 r = rasters + 0x100*i;
        wr32(r, r), wr32(r + 0x0C, 4), wr32(r + 0x10, 4), wr32(r + 0x14, 32), wr8(r + 0x20, 4), wr8(r + 0x23, 5);
        wr32(i ? dual : base, r);
    }
    for (u32 i = 0; i < 4; ++i) wf(uv + 8*i, 0.25f * i), wf(uv + 8*i + 4, 1);
    wr32(kGpValue - 0x4248, 0x40), wr32(kGpValue - 0x45B8, 0x40), wr32(material + 0x40, fx), wr32(material, base);
    wr32(fx, dual), wr32(fx + 0x80, 4), wr64(fx + 0x28, 0x44), wr64(fx + 0x30, 0x0100'0000), wr64(fx + 0x38, 0x0D);
    wr32(kA + 0xf44, 0x6ef130), wr32(geometry + 8, 0x4F), wr32(geometry + 0x34, uv);
    const size_t meshes = g.list.meshes.size(), vertices = g.list.vertices.size(), passes = g.ps2all_dual_passes;
    natives::rw_probe_4a0e00(c);
    if (g.list.meshes.size() == meshes + 2 && g.list.vertices.size() == vertices + 12) {
        const auto& s = g.list.states.back();
        bool same = true;
        for (size_t i = vertices; i < vertices + 6; ++i)
            same = same && g.list.vertices[i].u == g.list.vertices[i + 6].u && g.list.vertices[i].v == g.list.vertices[i + 6].v;
        g_trace.values[13] = same && g.list.vertices.back().u == 0.75f && g.ps2all_dual_passes == passes + 1 && s.blend &&
                             s.blend_a == 0 && s.blend_b == 1 && s.blend_c == 0 && s.blend_d == 1 && s.alpha_test &&
                             s.alpha_method == 6 && s.texture == g.rasters.at(rasters + 0x100).handle &&
                             g.list.states[g.list.states.size() - 2].texture == g.rasters.at(rasters).handle;
    }
    g_trace.values[14] = std::bit_cast<u32>(g.list.meshes.back().colour_unit[0]);
    finish(c);
}
// ---- step 5: RenderWare's Im3D bridge records the stash's vertices as a DrawMesh (G-RW-IM3D) ----
void im3d(Context& c) {
    GraphicsState& g = gfx();
    const auto wf = [](u32 a, float v) { guest_write<float>(a, v); };
    const u32 camera = kA, raster = kA + 0x100, pipe = kA + 0x200, stash = kA + 0x300, ltm = kA + 0x380,
              vertices = kA + 0x400, indices = kA + 0x500;
    for (u32 row = 0; row < 4; ++row)
        for (u32 col = 0; col < 4; ++col) wf(camera + 0x20 + 16 * row + 4 * col, row == col ? 1.0f : 0.0f);
    wf(camera + 0x80, 1.0f), wf(camera + 0x84, 100.0f), wf(camera + 0x8C, 1000.0f), wf(camera + 0x90, -50.0f);
    wr32(camera + 0x60, raster), wr32(raster + 0x0C, 16), wr32(raster + 0x10, 16);
    g.camera.address = camera;
    // The LTM moves the vertices by (0, 0, 10).
    for (u32 row = 0; row < 4; ++row)
        for (u32 col = 0; col < 4; ++col) wf(ltm + 16 * row + 4 * col, row == col ? 1.0f : 0.0f);
    wf(ltm + 48 + 8, 10.0f);
    // Four RxObjSpace3DVertex (36 bytes: position, colour bytes, normal, u, v) drawn as an indexed triangle fan.
    const float quad[4][3] = {{-5, -5, 0}, {5, -5, 0}, {5, 5, 0}, {-5, 5, 0}};
    for (u32 i = 0; i < 4; ++i) {
        const u32 p = vertices + 36 * i;
        for (u32 k = 0; k < 3; ++k) wf(p + 4 * k, quad[i][k]);
        wr32(p + 0xC, 255u | 128u << 8 | 0u << 16 | 64u << 24);
        wf(p + 0x1C, i == 1 || i == 2 ? 1.0f : 0.0f), wf(p + 0x20, i >= 2 ? 1.0f : 0.0f);
    }
    const u16 fan[4] = {0, 1, 2, 3};
    for (u32 i = 0; i < 4; ++i) guest_write<u16>(indices + 2 * i, fan[i]);
    wr32(stash, 0x19), wr32(stash + 4, ltm), wr32(stash + 0xC, vertices), wr32(stash + 0x24, 5);
    wr32(stash + 0x28, indices), wr32(stash + 0x2C, 4);
    wr32(pipe + 8, stash), wr32(pipe + 0x44, 0xFEFF'FFFFu); // the fixed material's colour (alpha 0xfe)
    constexpr u32 kGpValue = 0x007D'2CF0;
    const u64 prim_was = rd64(kGpValue - 0x4F30);
    wr64(kGpValue - 0x4F30, prim_was & ~u64{0x50}); // TME and ABE clear: untextured; the bridge's own rule blends
    const size_t before = g.list.commands.size();
    c.gpr[4].lo = pipe;
    natives::rw_bridge_4a2790(c);
    g_trace.counters[0] = g.im3d_draws;
    g_trace.counters[1] = g.list.commands.size() - before;
    g_trace.counters[2] = g.list.vertices.size();
    if (!g.list.meshes.empty()) {
        const graphics::MeshTransform& t = g.list.meshes.back();
        g_trace.values[0] = std::bit_cast<u32>(t.model_view[14]);
        g_trace.values[1] = std::bit_cast<u32>(t.colour_scale[3]);
        g_trace.values[2] = static_cast<u32>(t.colour_unit[0]);
    }
    if (g.list.vertices.size() >= 6) {
        const graphics::Vertex& v = g.list.vertices[g.list.vertices.size() - 6 + 4]; // the second triangle's second vertex: 2
        g_trace.values[3] = std::bit_cast<u32>(v.x), g_trace.values[4] = std::bit_cast<u32>(v.u);
        g_trace.values[5] = std::bit_cast<u32>(v.g), g_trace.values[6] = std::bit_cast<u32>(v.a);
    }
    if (!g.list.states.empty()) {
        const graphics::GsState& s = g.list.states.back();
        g_trace.values[7] = (s.blend ? 1u : 0u) | (s.textured ? 2u : 0u);
    }
    // Lines are not drawn: counted as skipped.
    wr32(stash + 0x24, 1);
    natives::rw_bridge_4a2790(c);
    g_trace.counters[3] = g.im3d_skipped;
    g_trace.counters[4] = g.im3d_draws;
    wr64(kGpValue - 0x4F30, prim_was);
    finish(c);
}// ---- scripted input (run --input): port 1's pad follows the script ----
void pad_script(Context& c) {
    call(c, 0x0051'1138, 0);        // scePadInit
    call(c, 0x0051'1590, 0, 0, kA); // scePadPortOpen(0, 0, area)
    spin_vblanks(c, 12);            // the pad becomes stable
    call(c, 0x0051'19E0, 0, 0, kB); // scePadRead(0, 0, buffer)
    g_trace.values[0] = rd8(kB + 2) | rd8(kB + 3) << 8;
    g_trace.values[1] = rd8(kB + 1);
    finish(c);
}
// ---- --frames ----
void presents_to_limit(Context& c) {
    store64(c, 0x1200'0000, 0x8067);
    store64(c, 0x1200'0070, dispfb(140, 10, 0, 0, 0));
    store64(c, 0x1200'0070, dispfb(0, 10, 0, 0, 0)); // present 1
    g_trace.counters[0] = gfx().presents;
    store64(c, 0x1200'0070, dispfb(140, 10, 0, 0, 0)); // present 2 reaches the limit and stops the run
    finish(c);
}

struct Outcome {
    RunResult result;
    bool stopped_with(StopReason reason) const { return result.stop && result.stop->reason == reason; }
    bool exited() const { return stopped_with(StopReason::Exit) && result.stop->arg0 == 0; }
    std::string describe() const {
        if (!result.stop) return "no stop";
        return std::format("{} '{}' pc 0x{:x} arg0 0x{:x}", stop_reason_name(result.stop->reason), result.stop->text,
                           result.stop->pc, result.stop->arg0);
    }
};

// ---- the 2D drawing: Im2D, the image upload, the raster upload, and Sofdec's player (step 5) ----
void args(Context& c, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 t0 = 0) {
    c.gpr[4].lo = a0, c.gpr[5].lo = a1, c.gpr[6].lo = a2, c.gpr[7].lo = a3, c.gpr[8].lo = t0;
}
void write_vertex(u32 p, float x, float y, float u, float v, float r, float g, float b, float a) {
    guest_write<float>(p, x), guest_write<float>(p + 4, y), guest_write<float>(p + 8, 65535.0f);
    guest_write<float>(p + 0x10, u), guest_write<float>(p + 0x14, v), guest_write<float>(p + 0x18, 0.5f);
    guest_write<float>(p + 0x20, r), guest_write<float>(p + 0x24, g), guest_write<float>(p + 0x28, b), guest_write<float>(p + 0x2C, a);
}
void draw2d(Context& c) {
    GraphicsState& g = gfx();
    // A 640 x 448 texture raster (8888) lives at the next powers of two: the game's movie texture coordinates assume them.
    const u32 raster = kA + 0x200;
    wr32(raster + 0x0C, 640), wr32(raster + 0x10, 448), wr32(raster + 0x14, 32);
    args(c, 0, raster, 0x584);
    natives::rw_raster_create(c);
    g_trace.values[0] = 0;
    for (const graphics::Command& cmd : g.list.commands)
        if (cmd.op == graphics::Cmd::CreateTexture && cmd.a == 1024 && cmd.b == 512 && cmd.c == 0) g_trace.values[0] = 1;
    // The Atlus image upload: width / 16 by height / 16 pixels of PSMCT32 from `data` into the raster.
    for (u32 i = 0; i < 640 * 448; ++i) wr32(kB + 4 * i, 0x80000000u | i);
    const size_t before = g.list.commands.size();
    args(c, raster, kB, 40, 28);
    natives::game_upload_image(c);
    for (size_t i = before; i < g.list.commands.size(); ++i) {
        const graphics::Command& cmd = g.list.commands[i];
        if (cmd.op == graphics::Cmd::Upload && cmd.c == 640 && cmd.d == 448 && cmd.reserved == 0 &&
            cmd.address + 640 * 448 * 4 <= g.list.pool.size() &&
            std::memcmp(g.list.pool.data() + cmd.address, guest_ptr(kB), 640 * 448 * 4) == 0)
            g_trace.values[1] = 1;
    }
    g_trace.counters[0] = g.game_image_uploads;
    for (u32 filter = 1; filter <= 6; ++filter) {
        args(c, 9, filter);
        natives::rw_render_state_set(c);
        if (g.rw_state.bilinear) g_trace.values[12] |= 1u << filter;
    }
    // The render states of the movie quad, then four vertices as a strip.
    const u32 verts = kC;
    write_vertex(verts + 0x00, 0, 0, 0, 0, 255, 255, 255, 255);
    write_vertex(verts + 0x40, 0, 448, 0, 0.875f, 255, 255, 255, 255);
    write_vertex(verts + 0x80, 640, 0, 0.625f, 0, 255, 255, 255, 255);
    write_vertex(verts + 0xC0, 640, 448, 0.625f, 0.875f, 255, 255, 255, 128);
    for (const auto& [state, value] : {std::pair<u32, u32>{1, raster}, {6, 0}, {8, 0}, {10, 5}, {11, 9}, {9, 1}, {12, 1}}) {
        args(c, state, value);
        natives::rw_render_state_set(c);
    }
    // The register images the translated setter leaves (G-RW-BLEND): PRIM with TME and ABE, ALPHA_1 0x44 (source
    // alpha 5 with the destination index kept at its start value, inverse source alpha: destination 9 is outside the
    // driver's table) and TEST_1 with the alpha test on (an 8888 raster), GEQUAL 0x40, AFAIL FB_ONLY.
    constexpr u32 kGpImages = 0x007D'2CF0;
    const u64 saved_prim = rd64(kGpImages - 0x4F30), saved_alpha = rd64(kGpImages - 0x4288), saved_test = rd64(kGpImages - 0x42B0);
    wr64(kGpImages - 0x4F30, saved_prim | 0x50), wr64(kGpImages - 0x4288, 0x44);
    wr64(kGpImages - 0x42B0, 1u | 5u << 1 | 0x40u << 4 | 1u << 12);
    g.camera.active = false;
    const size_t draws_before = g.list.draws;
    args(c, 4, verts, 4);
    natives::rw_im2d_render_primitive(c);
    g_trace.values[2] = static_cast<u32>(c.gpr[2].lo);
    g_trace.counters[1] = g.list.draws - draws_before;
    const graphics::Command& d = g.list.commands.back();
    const graphics::Vertex& last = g.list.vertices[d.a + 3];
    g_trace.values[3] = d.op == graphics::Cmd::Draw && d.count == 4 && d.prim == static_cast<u8>(graphics::Prim::TriangleStrip) &&
                        last.u == 0.3125f && last.v == 0.4375f && last.w == 0.5f;
    g_trace.values[4] = static_cast<u32>(last.r) | static_cast<u32>(last.a) << 8; // 255 -> 128, 128 -> 64
    {
        const graphics::GsState& cs = g.list.current_state();
        g_trace.values[5] = cs.textured && cs.texture != 0 && !cs.depth_test && cs.blend && cs.blend_a == 0 && cs.blend_b == 1 &&
                            cs.blend_c == 0 && cs.blend_d == 1 && cs.alpha_test && cs.alpha_method == 5 && cs.alpha_ref == 0x40 &&
                            cs.alpha_fail == 1 && !cs.dest_alpha_test;
    }
    // DATE and DATM as the game writes them through the driver's register setter 0x004d7f60 (the field shadow's mask
    // quads: TEST_1 0x3c803, alpha test ALWAYS, destination alpha test on pixels with alpha bit 7 set; G-RW-DATE).
    wr64(kGpImages - 0x42B0, 0x3C803);
    wr64(kGpImages - 0x4F30, saved_prim & ~u64{0x10});
    args(c, 1, 0);
    natives::rw_render_state_set(c);
    args(c, 4, verts, 4);
    natives::rw_im2d_render_primitive(c);
    {
        const auto& vertex = g.list.vertices[g.list.commands.back().a + 3];
        g_trace.values[13] = static_cast<u32>(vertex.r) | static_cast<u32>(vertex.a) << 8;
        const graphics::GsState& cs = g.list.current_state();
        if (!(cs.dest_alpha_test && cs.dest_alpha_method == 1 && cs.alpha_method == 1)) g_trace.values[5] = 0;
    }
    wr64(kGpImages - 0x4F30, saved_prim), wr64(kGpImages - 0x4288, saved_alpha), wr64(kGpImages - 0x42B0, saved_test);
    // Lines, triangles and indexed primitives.
    args(c, verts, 4, 1, 2);
    natives::rw_im2d_render_line(c);
    g_trace.values[6] = g.list.commands.back().prim == static_cast<u8>(graphics::Prim::Line) &&
                        g.list.vertices[g.list.commands.back().a].y == 448 && g.list.vertices[g.list.commands.back().a + 1].x == 640;
    args(c, verts, 4, 3, 2, 1);
    natives::rw_im2d_render_triangle(c);
    g_trace.values[7] = g.list.commands.back().prim == static_cast<u8>(graphics::Prim::Triangle) &&
                        g.list.vertices[g.list.commands.back().a].x == 640 && g.list.vertices[g.list.commands.back().a + 2].x == 0;
    wr32(kD, 3u | 1u << 16), wr32(kD + 4, 2);
    args(c, 3, verts, 4, kD, 3);
    natives::rw_im2d_render_indexed(c);
    g_trace.values[8] = g.list.commands.back().count == 3 && g.list.vertices[g.list.commands.back().a].x == 640 &&
                        g.list.vertices[g.list.commands.back().a + 1].y == 448 && g.list.vertices[g.list.commands.back().a + 2].x == 640;
    // A write unlock supplies the current image. A later driver upload must
    // still notice a direct change to the pixels, exactly once.
    const u32 tex = kA + 0x1000, pixels = kA + 0x2000, palette = kA + 0x3000;
    wr32(tex + 0x0C, 32), wr32(tex + 0x10, 32), wr32(tex + 0x14, 8), wr32(tex + 0x04, pixels), wr32(tex + 0x08, palette);
    for (u32 i = 0; i < 32 * 32; ++i) wr8(pixels + i, static_cast<u8>(i));
    for (u32 i = 0; i < 256; ++i) wr32(palette + 4 * i, i);
    args(c, 0, tex, 0x2504); // PAL8 (0x2000) texture, 8888
    natives::rw_raster_create(c);
    const u64 uploads0 = g.resident_uploads;
    args(c, tex, 0x1000);
    natives::rw_raster_resident(c);
    natives::rw_raster_resident(c);
    args(c, 0, tex, 1);
    natives::rw_raster_lock(c);
    wr8(pixels + 5, 50);
    args(c, 0, tex, 0);
    natives::rw_raster_unlock(c);
    args(c, tex, 0x1000);
    natives::rw_raster_resident(c);
    wr8(pixels + 5, 99);
    natives::rw_raster_resident(c);
    const auto& changed = g.list.commands.back();
    g_trace.values[14] = changed.op == graphics::Cmd::Upload && g.list.pool[changed.address + 5] == 99;
    natives::rw_raster_resident(c);
    g_trace.counters[2] = g.resident_uploads - uploads0;
    g_trace.counters[3] = g.rasters.at(tex).psm;
    // A 4-bit raster written raw (lock mode 9, as the font code at 0x003b3f90 does) holds the GS's order and reaches the
    // renderer linear (R-REINTERPRET-T4); a raster locked for a plain write is linear already and is uploaded as it is.
    {
        constexpr u32 kGpWord = 0x007D'2CF0 - 0x4248; // the driver's raster extension offset
        const u32 glyph = kA + 0x4000, glyph_pixels = kA + 0x4800, ext = 0x40;
        wr32(kGpWord, ext);
        wr32(glyph + 0x0C, 32), wr32(glyph + 0x10, 32), wr32(glyph + 0x14, 4), wr32(glyph + 0x04, glyph_pixels);
        wr8(glyph + ext + 0x36, 5), wr32(glyph + ext + 8, 0x14u << 20); // flags: PSMT4 upload as 16-bit; TEX0 PSMT4
        args(c, 0, glyph, 0x4504); // PAL4 (0x4000) texture, 8888
        natives::rw_raster_create(c);
        // The game's table (0x006a28f0), first row of the first column: x 0 to 15 of y 0 are nibbles 0, 4, ... 28, 2, ...
        for (u32 i = 0; i < 512; ++i) wr8(glyph_pixels + i, 0);
        wr8(glyph_pixels + 0, 0x21); // nibble 0 (texel 0, 0) = 1 and nibble 1 = 2
        wr8(glyph_pixels + 2, 0x03); // nibble 4 (texel 1, 0) = 3: the table's second entry
        const auto upload = [&](u32 mode) {
            args(c, 0, glyph, mode);
            natives::rw_raster_lock(c);
            args(c, 0, glyph, 0);
            natives::rw_raster_unlock(c);
            const graphics::Command& up = g.list.commands.back();
            return up.op == graphics::Cmd::Upload ? g.list.pool.data() + up.address : nullptr;
        };
        const u8* raw = upload(9);
        g_trace.values[10] = raw && (raw[0] & 15) == 1 && ((raw[0] >> 4) & 15) == 3 && g.reinterpreted_uploads == 1;
        const u8* plain = upload(1);
        g_trace.values[11] = plain && plain[0] == 0x21 && plain[2] == 0x03 && g.reinterpreted_uploads == 1;
    }
    // The helpers' caller decides whether their packets are the camera's.
    args(c);
    c.gpr[31].lo = 0x004D'8500; // inside the driver
    natives::rw_helper_enter(c);
    g_trace.values[9] = g.helper_caller >= 0x004D'4000 && g.helper_caller < 0x004E'3000;
    finish(c);
}

// What the driver decides for itself, whatever the game asked for: the texture addressing (its CLAMP_1 image), a
// camera's dithering, a page it gives to another format, and the order, format and storage of rasters and palettes.
void driver_state(Context& c) {
    GraphicsState& g = gfx();
    constexpr u32 kGpValue = 0x007D'2CF0, kClamp = kGpValue - 0x4298, kExt = 0x40;
    const u32 verts = kC, camera = kA, raster = kA + 0x100, texture = kA + 0x200, palette = kA + 0x1000;
    wr32(kGpValue - 0x4248, kExt);
    const auto set_state = [&](u32 state, u32 value) {
        args(c, state, value);
        natives::rw_render_state_set(c);
    };
    for (u32 i = 0; i < 4; ++i)
        write_vertex(verts + 0x40 * i, static_cast<float>(i & 1), static_cast<float>(i >> 1), 0, 0, 255, 255, 255, 255);
    const auto draw = [&]() -> const graphics::GsState& {
        args(c, 4, verts, 4);
        natives::rw_im2d_render_primitive(c);
        return g.list.current_state();
    };
    const auto clamp = [&] { // CLAMP_1 of a draw made now
        const graphics::GsState& s = draw();
        return u64{s.wrap_s} | u64{s.wrap_t} << 2 | u64{s.region[0]} << 4 | u64{s.region[1]} << 14 |
               u64{s.region[2]} << 24 | u64{s.region[3]} << 34;
    };
    // The image is what counts: a bridge changes it with no render state call, and the setter leaves it for border (4).
    set_state(2, 3), wr64(kClamp, 5);
    g_trace.counters[4] = clamp();
    wr64(kClamp, 0);
    g_trace.counters[5] = clamp();
    wr64(kClamp, 5), set_state(2, 4);
    g_trace.counters[6] = clamp();
    // A screen effect's own CLAMP_1 (0x00348ec4) holds until it is restored or an accepted state sends the image again.
    args(c, 0x6FC'009F'C00A);
    natives::game_set_texture_clamp(c);
    g_trace.counters[7] = clamp();
    natives::game_restore_texture_clamp(c);
    g_trace.counters[8] = clamp();
    args(c, 0);
    natives::game_set_texture_clamp(c);
    set_state(2, 4);
    g_trace.counters[9] = clamp();
    set_state(2, 3);
    g_trace.counters[10] = clamp();
    set_state(14, 1); // FOGENABLE
    draw();
    g_trace.values[7] = static_cast<u32>(g.list.vertices.back().fog);

    // A camera on a 16-bit raster dithers with the driver's matrix, one on a 32-bit raster does not; a page that comes
    // back with another format is a new target under the same handle, and one that does not stays.
    wr32(camera + 0x60, raster);
    wr32(raster, raster), wr8(raster + 0x20, 5), wr32(raster + 0x0C, 512), wr32(raster + 0x10, 256);
    const auto begin = [&](u32 psm, u32 depth) {
        wr32(raster + kExt + 8, 100u << 5 | 8u << 14 | psm << 20), wr32(raster + 0x14, depth);
        args(c, 0, camera);
        natives::rw_camera_begin_update(c);
        return g.camera.frame;
    };
    const auto made = [&] {
        u32 n = 0;
        for (const graphics::Command& cmd : g.list.commands)
            n += cmd.op == graphics::Cmd::CreateTarget && cmd.handle == g.camera.frame;
        return n;
    };
    const graphics::Handle first = begin(0, 32);
    g_trace.values[8] = draw().dither;
    begin(0, 32);
    g_trace.counters[0] = made();
    const graphics::Handle second = begin(0xA, 16);
    g_trace.counters[1] = made();
    for (const graphics::Command& cmd : g.list.commands)
        if (cmd.op == graphics::Cmd::CreateTarget && cmd.handle == second) g_trace.counters[2] = cmd.c;
    const graphics::GsState& dithered = draw();
    g_trace.values[9] = first == second && dithered.dither && dithered.dimx == 0x6071'2435'7160'3524;

    // A 256-entry palette is in CSM1 order at its unlock too.
    wr32(texture + 0x0C, 32), wr32(texture + 0x10, 32), wr32(texture + 0x14, 8), wr32(texture + 0x08, palette);
    args(c, 0, texture, 0x2504); // PAL8 | 8888 | texture
    natives::rw_raster_create(c);
    args(c, 0, texture);
    natives::rw_raster_unlock_palette(c);
    g_trace.values[10] = g.list.commands.back().c == 256 && g.list.commands.back().reserved == graphics::kCsm1;
    // Without a format the raster's depth decides.
    for (const u32 depth : {32u, 24u, 16u, 8u, 4u}) {
        wr32(texture + 0x14, depth);
        args(c, 0, texture, 4);
        natives::rw_raster_create(c);
        g_trace.counters[3] = g_trace.counters[3] << 8 | g.rasters.at(texture).psm;
    }
    // A PSMCT24 level is stored at least 8 texels wide.
    wr32(texture + 0x0C, 4), wr32(texture + 0x10, 4), wr32(texture + 0x14, 24), wr32(texture + 0x04, kB);
    wr8(texture + kExt + 0x36, 1);
    args(c, 0, texture, 0x604); // 888 | texture
    natives::rw_raster_create(c);
    args(c, kD, texture, 1);
    natives::rw_raster_lock(c);
    args(c, 0, texture);
    natives::rw_raster_unlock(c);
    g_trace.values[11] = g.list.commands.back().op == graphics::Cmd::Upload ? g.list.commands.back().c : 0;
    finish(c);
}

// Sofdec's player natives against a real movie of the disc: create, start, status, the frame clock and the frame object.
void sofdec(Context& c) {
    Services& s = *running_services();
    const u32 cprm = kA, work = 0x0050'0000;
    std::memset(guest_ptr(cprm), 0, 0x30);
    wr32(cprm + 0x00, 1), wr32(cprm + 0x04, 5'000'000), wr32(cprm + 0x08, 640), wr32(cprm + 0x0C, 448);
    wr32(cprm + 0x18, work), wr32(cprm + 0x1C, 0x00C0'0000);
    args(c, cprm);
    natives::mwply_create(c);
    const u32 ply = static_cast<u32>(c.gpr[2].lo);
    g_trace.values[0] = ply == work;
    std::memcpy(guest_ptr(kB), "VOL:P3CTOP2.SFD", 16);
    args(c, ply, kB);
    natives::mwply_start(c);
    args(c, ply);
    natives::mwply_get_stat(c);
    g_trace.values[1] = static_cast<u32>(c.gpr[2].lo); // preparing: 1
    args(c, ply, kC);
    natives::mwply_get_cur_frm(c);
    g_trace.values[2] = rd32(kC); // no frame yet
    spin_cycles(c, kEeHz / 4);   // 250 ms: past the preparation, about 4 frames in
    args(c, ply);
    natives::mwply_get_stat(c);
    g_trace.values[3] = static_cast<u32>(c.gpr[2].lo); // playing: 2
    args(c, ply, kC);
    natives::mwply_get_cur_frm(c);
    g_trace.values[4] = rd32(kC);
    g_trace.values[5] = rd32(kC + 0x0C) | rd32(kC + 0x10) << 16;
    g_trace.values[6] = rd32(kC + 0x14) | rd32(kC + 0x18) << 16;
    g_trace.values[7] = rd32(kC + 0x24);
    const u32 frame = rd32(kC);
    g_trace.values[8] = frame ? guest_read<u8>(frame + 3) : 0; // alpha 0x80
    g_trace.counters[0] = frame ? guest_read<u32>(frame + 4 * (448 * 320 + 320)) : 0;
    args(c, ply, kC);
    natives::mwply_get_cur_frm(c); // the first frame has not been released: nothing new
    g_trace.values[9] = rd32(kC);
    args(c, ply);
    natives::mwply_rel_cur_frm(c);
    args(c, ply, kC);
    natives::mwply_get_cur_frm(c); // released but the clock has not moved: no new frame
    g_trace.counters[1] = rd32(kC);
    spin_cycles(c, kEeHz / 10);
    args(c, ply, kC);
    natives::mwply_get_cur_frm(c);
    g_trace.counters[2] = rd32(kC + 0x24);
    g_trace.counters[6] = s.audio->mixer.stats().samples_pushed;
    const auto& info = s.movie.players[0].current.decoder->info();
    g_trace.counters[7] = info.audio_rate | info.audio_channels << 24;
    args(c, ply);
    natives::mwply_destroy(c);
    args(c, ply);
    natives::mwply_get_stat(c);
    g_trace.counters[3] = static_cast<u32>(c.gpr[2].lo); // a destroyed handle: 4
    g_trace.counters[4] = s.movie.creates == 1 && s.movie.destroys == 1 && s.movie.played.size() == 1 &&
                          s.movie.played[0].width == 640 && s.movie.played[0].height == 448;
    // A path nothing holds: the player reports an error.
    args(c, cprm);
    natives::mwply_create(c);
    const u32 ply2 = static_cast<u32>(c.gpr[2].lo);
    std::memcpy(guest_ptr(kB), "VOL:NOPE.SFD", 13);
    args(c, ply2, kB);
    natives::mwply_start(c);
    args(c, ply2);
    natives::mwply_get_stat(c);
    g_trace.counters[5] = static_cast<u32>(c.gpr[2].lo);
    finish(c);
}

Outcome run_scenario(const Paths& paths, GuestFn main, u64 frame_limit = 0, std::string script = {}) {
    KernelOptions options;
    options.time_limit_cycles = 60 * kEeHz;
    options.gp = 0x007D'2CF0;
    Kernel kernel(options);
    ServiceOptions so;
    so.iso = g_iso;
    so.card_directory = scratch_card_directory(paths.local); // one per process, so an interrupted run blocks nothing
    so.knowledge = paths.knowledge;
    so.frame_limit = frame_limit;
    so.input_script = std::move(script);
    Outcome out;
    {
        Services services(kernel, so);
        out.result = kernel.run(main);
    }
    return out;
}

} // namespace

int graphics_selftest(const Paths& paths, JsonWriter& out) {
    std::vector<Result> results;
    g_results = &results;
    out.begin_object().key("checks").begin_array();
    bool all = true;
    {
        // Repeat each pair across an AVX2 group and a scalar tail, with bottom-up luma.
        const u8 luma[] = {16, 235, 16, 235, 16, 235, 16, 235, 16, 235, 0, 81, 0, 81, 0, 81, 0, 81, 0, 81};
        const u8 cb[] = {90, 90, 90, 90, 90}, cr[] = {240, 240, 240, 240, 240};
        std::array<u8, 80> rgba;
        media::yuv420_to_rgba(luma + 10, -10, cb, 5, cr, 5, 10, 2, rgba.data());
        const u8 expected[] = {160, 0, 0, 128, 254, 0, 0, 128, 179, 0, 0, 128, 255, 178, 178, 128};
        bool match = true;
        for (size_t i = 0; i < rgba.size(); ++i) match &= rgba[i] == expected[(i / 40) * 8 + i % 8];
        expect(match, "movie conversion keeps signed luma and truncates each IPU product toward zero");
    }
    {
        // The wide hash (common/fast_hash.h) against a scalar statement of it, at every length around its steps (32 bytes,
        // 128 bytes, the zero padded tail) and at unaligned addresses; then what a cache key needs of it.
        std::vector<u8> data(1024 + 8);
        u64 state = 0x9E3779B97F4A7C15ull;
        for (u8& b : data) state ^= state << 13, state ^= state >> 7, state ^= state << 17, b = static_cast<u8>(state >> 24);
        const auto reference = [](const u8* p, size_t size, u64 seed) {
            u64 acc[4] = {};
            const auto add_block = [&](const u8* q, u64 index) {
                for (u32 j = 0; j < 4; ++j) {
                    u64 x;
                    std::memcpy(&x, q + 8 * j, 8);
                    const u64 t = x ^ (fast_hash::kLaneKey[j] + index * fast_hash::kLaneStep[j]);
                    acc[j] += (t & 0xFFFF'FFFFull) * (t >> 32) + std::rotl(x, 32);
                }
            };
            u64 index = 0;
            size_t left = size;
            for (; left >= 32; left -= 32, p += 32) add_block(p, index++);
            if (left) {
                u8 tail[32] = {};
                std::memcpy(tail, p, left);
                add_block(tail, index);
            }
            return fast_hash::finish(seed, size, acc);
        };
        u32 mismatches = 0;
        for (size_t size = 0; size <= 520; ++size)
            for (const size_t skew : {size_t{0}, size_t{3}})
                mismatches += hash_wide(data.data() + skew, size, size * 7) != reference(data.data() + skew, size, size * 7);
        mismatches += hash_wide(data.data(), 1024) != reference(data.data(), 1024, 0);
        expect(mismatches == 0, "the wide hash equals its scalar statement at every length to 520 bytes, aligned and not",
               std::format("{} differences", mismatches));
        u32 unchanged = 0;
        u64 flipped_bits = 0, flips = 0;
        const u64 base = hash_wide(data.data(), 300);
        for (u32 bit = 0; bit < 300 * 8; ++bit) {
            data[bit / 8] ^= static_cast<u8>(1u << (bit % 8));
            const u64 h = hash_wide(data.data(), 300);
            unchanged += h == base;
            flipped_bits += static_cast<u64>(std::popcount(h ^ base)), ++flips;
            data[bit / 8] ^= static_cast<u8>(1u << (bit % 8));
        }
        const double mean_flipped = double(flipped_bits) / double(flips);
        expect(unchanged == 0 && mean_flipped > 31.0 && mean_flipped < 33.0,
               "flipping any one bit of 300 bytes changes the hash, and a change flips half its bits (avalanche)",
               std::format("{} unchanged, {:.2f} bits flipped on average", unchanged, mean_flipped));
        std::vector<u8> swapped = data, swapped_same_lane = data; // blocks 3 and 9 (two accumulators), 3 and 7 (one)
        std::swap_ranges(swapped.begin() + 96, swapped.begin() + 128, swapped.begin() + 288);
        std::swap_ranges(swapped_same_lane.begin() + 96, swapped_same_lane.begin() + 128, swapped_same_lane.begin() + 224);
        std::vector<u8> zeros(80);
        std::set<u64> lengths;
        for (size_t n = 0; n <= zeros.size(); ++n) lengths.insert(hash_wide(zeros.data(), n));
        expect(hash_wide(swapped.data(), 400) != hash_wide(data.data(), 400) &&
                   hash_wide(swapped_same_lane.data(), 400) != hash_wide(data.data(), 400) && lengths.size() == zeros.size() + 1 &&
                   hash_wide(data.data(), 64, 1) != hash_wide(data.data(), 64, 2),
               "two blocks that change places, a longer run of zeros and another seed all give another hash");
    }
    const auto flush = [&] {
        for (const Result& r : results) {
            out.begin_object().field("check", r.name).field("ok", r.ok);
            if (!r.detail.empty()) out.field("detail", r.detail);
            out.end_object();
            std::println(stderr, "{} {}{}{}", r.ok ? "ok    " : "FAILED", r.name, r.ok || r.detail.empty() ? "" : ": ",
                         r.ok ? "" : r.detail);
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
        std::ranges::sort(table, [](const FunctionEntry& a, const FunctionEntry& b) { return a.address < b.address; });
        set_function_table(table.data(), table.size());

        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, display);
            const Trace t = g_trace;
            expect(o.exited(), "the display scenario ends cleanly", o.describe());
            expect(t.values[0] == 0 && t.values[1] == 1 && t.values[2] == 1,
                   "the first DISPFB write of a circuit is the display set-up; a changed buffer on circuit 1 is the "
                   "first present; "
                   "circuit 2 following and a repeat are not frames",
                   std::format("{} {} {}", t.values[0], t.values[1], t.values[2]));
            expect(t.frame1_ok && t.frame2_ok,
                   "each present records its frame number, buffer, circuit, target and the virtual time");
            expect(
                t.circuit2_ok && t.values[3] == 0,
                "with only circuit 2 enabled it is the circuit counted, and a disabled circuit's buffer is not shown");
            expect(t.mode_ok, "the display mode is recorded: PMODE, SMODE2 (interlaced field mode), DISPLAY (640 wide, "
                              "MAGH 4) and the buffers");
            expect((t.csr_first >> 24) == 0x55 && (t.csr_first & 2) && !(t.csr_first & 8),
                   "CSR reads the GS id, FINISH set and no vertical blank yet", std::format("0x{:x}", t.csr_first));
            expect((t.csr_vsint & 8) && !(t.csr_after_clear & 8),
                   "VSINT is set by a vertical blank and cleared by writing 1",
                   std::format("0x{:x} 0x{:x}", t.csr_vsint, t.csr_after_clear));
            expect(t.csr_field_parity == t.values[4], "CSR.FIELD follows the display's field parity");
            expect(t.values[5] == 0xFF00, "the GS's IMR written through its register is the one GsGetIMR reads",
                   std::format("0x{:x}", t.values[5]));
            expect(t.counters[0] == 0x11223344AABBCCDDull, "a word store to a GS register keeps its high half",
                   std::format("0x{:x}", t.counters[0]));
            expect(t.targets.size() == 2 && t.targets[0].base == 140 && t.targets[0].width == 640 &&
                       t.targets[0].height == 0 && t.targets[1].base == 0,
                   "showing a buffer makes its render target (CreateTarget) when no call did before");
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, dmac);
            const Trace t = g_trace;
            expect(o.exited(), "the DMAC scenario ends cleanly", o.describe());
            expect(t.values[0] == 0x0300'0000,
                   "D_STAT: a 1 in the high half toggles a mask, in the low half clears a status bit",
                   std::format("0x{:x}", t.values[0]));
            expect(t.values[1] == 0x123 && t.values[2] == 0x10000,
                   "D_PCR and D_ENABLEW/D_ENABLER keep what was written");
            expect(t.values[3] == 0x8 && t.values[4] == 0x204,
                   "INTC I_STAT acknowledges what is written as 1 and I_MASK toggles it, on the kernel's own state",
                   std::format("0x{:x} 0x{:x}", t.values[3], t.values[4]));
            expect(t.counters[1] == 1 && t.counters[2] == 1,
                   "a transfer on channel 9 then channel 8 copies 128 bytes to and from the scratchpad byte for byte");
            expect(t.values[5] == 0 && t.values[6] == 0 && t.values[7] == 0x80 && t.values[8] == 0x180 &&
                       t.values[9] == 0x200,
                   "after a copy STR is clear, QWC is 0, MADR and SADR advanced and CIS9 is set",
                   std::format("{} {} 0x{:x} 0x{:x} 0x{:x}", t.values[5], t.values[6], t.values[7], t.values[8],
                               t.values[9]));
            expect(t.counters[3] == 1, "the scratchpad address wraps at 16 KB");
            expect(t.counters[4] == 1 && t.counters[5] == 5,
                   "the library wrappers 0x00580fe8 and 0x00580f10 are native copies through the scratchpad");
            expect(t.counters[6] == 1, "CPCOND0 (bc0f and bc0t) reports every channel idle");
            flush();
            Outcome chain = run_scenario(paths, dmac_chain_mode);
            expect(chain.stopped_with(StopReason::HardwareReached) &&
                       std::string_view(chain.result.stop->text) == "D9_CHCR",
                   "a chain mode transfer on the scratchpad channel stops, naming D9_CHCR", chain.describe());
            Outcome gif = run_scenario(paths, dmac_gif_channel);
            expect(gif.stopped_with(StopReason::HardwareReached) || gif.stopped_with(StopReason::MemoryFault),
                   "a direct store that starts the GIF channel is not answered: it stops", gif.describe());
            Outcome vif = run_scenario(paths, vif1_register);
            expect(vif.stopped_with(StopReason::HardwareReached) &&
                       std::string_view(vif.result.stop->text) == "VIF1_FBRST" && vif.result.stop->arg0 == 0x1000'3C10,
                   "a VIF1 register is not answered: HardwareReached names VIF1_FBRST", vif.describe());
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, natives);
            const Trace t = g_trace;
            expect(o.exited(), "the bound libgraph and libdma functions scenario ends cleanly", o.describe());
            expect(t.values[0] == 0 && t.counters[0] == 1 && t.counters[1] == 2,
                   "sceGsPutDrawEnv records a SetState and creates the frame and depth targets (CreateTarget)");
            const graphics::GsState s = t.states.empty() ? graphics::GsState{} : t.states[0];
            expect(!t.states.empty() && s.frame == 1 && s.depth == 2 && s.frame_mask == 0xFF000000 && s.depth_mask &&
                       s.scissor[1] == 639 && s.scissor[3] == 447 && s.alpha_test && s.alpha_method == 7 &&
                       s.alpha_ref == 0x80 && s.alpha_fail == 1 && s.depth_test && s.depth_method == 3 &&
                       s.offset[0] == 0x6C00 && s.offset[1] == 0x7400,
                   "the draw environment's FRAME, ZBUF, XYOFFSET, SCISSOR and TEST fields are decoded into the state");
            expect(t.targets.size() >= 2 && t.targets[0].base == 140 && t.targets[0].width == 640 &&
                       t.targets[0].height == 448 && t.targets[1].base == 280 && t.targets[1].depth,
                   "the render targets keep their base, width and the height the scissor gives");
            expect(t.counters[2] == 1 && t.counters[3] == 6,
                   "the clear packet after the eight entries is recorded as an opaque transfer of its six quadwords",
                   std::format("{} {}", t.counters[2], t.counters[3]));
            expect(t.counters[4] == 2 && t.counters[5] == 1,
                   "a draw environment that is not the library's layout is an opaque transfer, not state");
            expect(t.values[1] == 0 && t.values[2] == 0 && t.counters[6] == 2,
                   "sceGsSyncPath and sceDmaSync find nothing busy and record the wait");
            expect(t.values[3] == 1 && t.values[4] == 1, "sceDmaReset(1) returns the old DMA enable bit and sets it");
            expect(t.counters[7] == 1 && t.counters[8] >= 13,
                   "sceDmaSendN to the GIF is an opaque transfer with its 13 quadwords");
            expect(t.counters[9] == 1, "sceDmaSendN on the scratchpad channel is a native copy");
            expect(t.counters[11] == 118 && t.counters[10] == 1,
                   "a send of a microprogram upload header records the program (knowledge/vu_code.tsv has 118)",
                   std::format("{} programs, {} recorded", t.counters[11], t.counters[10]));
            flush();
            Outcome dma = run_scenario(paths, dma_unknown_channel);
            expect(dma.stopped_with(StopReason::HardwareReached),
                   "a library DMA call on a channel nothing is bound for stops with HardwareReached", dma.describe());
            Outcome unbound = run_scenario(paths, unbound_function_stops);
            expect(unbound.stopped_with(StopReason::UnboundFunction) &&
                       std::string_view(unbound.result.stop->text) == "sceWrite" &&
                       unbound.result.stop->arg0 == 0x0050'8F28,
                   "a function identified but not bound stops naming it (UnboundFunction, sceWrite)",
                   unbound.describe());
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, queue);
            const Trace t = g_trace;
            expect(o.exited(), "the game's DMA queue scenario ends cleanly", o.describe());
            expect(t.values[0] == 0x10 && t.values[1] == 1 && t.counters[0] == 1,
                   "the runner takes the entries up to the first transfer, which is recorded and keeps the queue busy",
                   std::format("read +{:#x} busy {} vif1 {}", t.values[0], t.values[1], t.counters[0]));
            expect(t.values[2] == 0x20 && t.values[3] == 0 && t.counters[1] == 1 && t.values[4] == 7 &&
                       t.counters[2] == 2,
                   "the channel's completion interrupt lowers the busy count and the queue goes on to the end (a "
                   "counter entry decrements its word)",
                   std::format("read +{:#x} busy {} gif {} counter {}", t.values[2], t.values[3], t.counters[1],
                               t.values[4]));
            expect(t.values[5] == 1 && t.values[6] == 0x28,
                   "a display flip entry stops the queue with the flip pending");
            expect(t.values[7] == 3, "the vertical blank handler counts up while below its limit");
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, renderware);
            const Trace t = g_trace;
            expect(o.exited(), "the RenderWare scenario ends cleanly", o.describe());
            expect(t.counters[0] == 1 && t.counters[1] == 1,
                   "RasterCreate records a camera raster as a render target and a texture raster as a texture");
            bool has_create_target = false, has_create_texture = false;
            for (const graphics::Command& cmd : t.commands)
                has_create_target |=
                    cmd.op == graphics::Cmd::CreateTarget && cmd.a == 640 && cmd.b == 448 && cmd.c == 0;
            for (const graphics::Command& cmd : t.commands)
                has_create_texture |=
                    cmd.op == graphics::Cmd::CreateTexture && cmd.a == 128 && cmd.b == 64 && cmd.c == 0;
            expect(has_create_target && has_create_texture,
                   "the commands carry the raster's size and the GS pixel format (PSMCT32 for 8888)");
            expect(t.counters[2] == 1 && t.counters[3] == 1,
                   "unlock uploads pixels and libgraph returns the requested packed rows in guest RAM");
            expect(t.values[0] != 0 && t.values[1] == 10 && t.values[2] == 1 && t.values[3] == 1 &&
                       t.values[4] == 101 && t.values[5] == 1 && t.counters[4] == 1,
                   "render states: the texture raster, address modes, the depth write, source alpha over blending and "
                   "the filter are kept as GS state; an unmapped state is counted",
                   std::format("{} {} {} {} {} {} {}", t.values[0], t.values[1], t.values[2], t.values[3], t.values[4],
                               t.values[5], t.counters[4]));
            expect(t.counters[5] == 1, "destroying a raster ends its handle");
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, camera);
            const Trace t = g_trace;
            expect(o.exited(), "the camera scenario ends cleanly", o.describe());
            expect(t.counters[0] == 1 && t.counters[3] == 0,
                   "CameraBeginUpdate and CameraEndUpdate mark the camera active and inactive");
            expect(t.counters[1] == 1 && t.counters[2] == 1,
                   "a camera texture raster is the render target of its extension's page (frame 77, depth 95)");
            u32 clears = 0, colour_ok = 0, rect_ok = 0;
            for (const graphics::Command& cmd : t.commands)
                if (cmd.op == graphics::Cmd::Clear) {
                    ++clears;
                    colour_ok += (cmd.b & 1) && cmd.a == (10u | 20u << 8 | 30u << 16 | 0x80u << 24);
                    rect_ok += cmd.reserved == (256u | 128u << 16);
                }
            expect(clears == 3 && colour_ok >= 1 && rect_ok == 3,
                   "CameraClear records a Clear with the colour (alpha 255 scaled to 0x80) and the raster's rectangle",
                   std::format("{} clears, {} with the colour, {} with the rectangle", clears, colour_ok, rect_ok));
            u32 page0 = 0, page1 = 0;
            for (const graphics::Command& cmd : t.commands)
                if (cmd.op == graphics::Cmd::Clear && cmd.c == 0 && cmd.b == 1) {
                    if (cmd.handle && cmd.handle <= t.targets.size()) {
                        const u32 base = t.targets[cmd.handle - 1].base;
                        page0 += base == 140, page1 += base == 0;
                    }
                }
            expect(page0 == 1 && page1 == 1,
                   "the display camera clears the back buffer its flip parity selects (pages 140 and 0)",
                   std::format("{} {}", page0, page1));
            expect(t.counters[5] == 1 && t.values[0] == 0xFF && t.values[1] == 0x6F,
                   "a palette unlock creates the raster's palette and uploads its entries verbatim (alpha 0x6f and 0xff both survive)",
                   std::format("{} palettes, alphas {:#x} {:#x}", t.counters[5], t.values[0], t.values[1]));
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, draw2d);
            const Trace t = g_trace;
            expect(o.exited(), "the 2D drawing scenario ends cleanly", o.describe());
            expect(t.values[0] == 1, "a texture raster is created at the next powers of two (640 x 448 becomes 1024 x 512)");
            expect(t.values[1] == 1 && t.counters[0] == 1,
                   "the Atlus image upload (0x00191d70) records an Upload of width/16 x 16 by height/16 x 16 PSMCT32 pixels");
            expect(t.values[2] == 1 && t.counters[1] == 1 && t.values[3] == 1,
                   "RwIm2DRenderPrimitive records one four-vertex strip with Q-weighted texture coordinates and returns 1");
            expect(t.values[4] == (128u | 64u << 8) && t.values[13] == (255u | 64u << 8),
                   "Im2D white is 128 with a texture and 255 without one, with the same alpha",
                   std::format("0x{:x}, 0x{:x}", t.values[4], t.values[13]));
            expect(t.values[5] == 1, "the Draw's state is RenderWare's: the texture, no depth test, and the blend and alpha test the "
                                     "driver's PRIM, ALPHA_1 and TEST_1 images hold (G-RW-BLEND), with TEST_1's destination "
                                     "alpha test (G-RW-DATE)");
            expect(t.values[6] == 1 && t.values[7] == 1 && t.values[8] == 1,
                   "the Im2D line, triangle and indexed primitive take their vertices by index (stride 0x40, 16-bit indices)");
            expect(t.counters[2] == 2 && t.counters[3] == 0x13 && t.values[14],
                   "the driver's raster upload notices new pixels exactly once, including a change after a write unlock",
                   std::format("{} uploads, format {:#x}", t.counters[2], t.counters[3]));
            expect(t.values[12] == 0x54, "the raster filter uses bilinear texels for modes 2, 4 and 6");
            expect(t.values[9] == 1, "the packet helpers record their caller, which says whether the driver runs them");
            expect(t.values[10] == 1 && t.values[11] == 1,
                   "a raw-locked 4-bit raster is unswizzled to linear texels at its unlock, a plain-locked one is uploaded as it is");
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, driver_state);
            const Trace t = g_trace;
            expect(o.exited(), "the driver state scenario ends cleanly", o.describe());
            expect(t.counters[4] == 5 && t.counters[5] == 0 && t.counters[6] == 5,
                   "a draw's texture addressing is the driver's CLAMP_1 image; border changes nothing (G-RW-CLAMP)",
                   std::format("{:#x} {:#x} {:#x}", t.counters[4], t.counters[5], t.counters[6]));
            expect(t.counters[7] == 0x6FC'009F'C00A && t.counters[8] == 5 && t.counters[9] == 0 && t.counters[10] == 5,
                   "a screen effect's own CLAMP_1 holds until it is restored or a wrap or clamp address mode is set",
                   std::format("{:#x} {:#x} {:#x} {:#x}", t.counters[7], t.counters[8], t.counters[9], t.counters[10]));
            expect(t.values[7] == 255, "an Im2D vertex carries no fog (G-IM2D-FOG)", std::format("{}", t.values[7]));
            expect(t.values[8] == 0 && t.values[9] == 1,
                   "a camera on a 16-bit raster dithers with the driver's matrix, on 32 bits it does not (G-RW-DITHER)");
            expect(t.counters[0] == 1 && t.counters[1] == 2 && t.counters[2] == 0xA,
                   "a page that comes back as a camera texture of another format is made again under its handle",
                   std::format("{} {} {:#x}", t.counters[0], t.counters[1], t.counters[2]));
            expect(t.values[10] == 1, "a 256-entry palette is uploaded in CSM1 order at its unlock (G-RW-PAL-CSM1)");
            expect(t.counters[3] == 0x00'01'02'13'14, "a texture raster without a format gets it from its depth",
                   std::format("{:#x}", t.counters[3]));
            expect(t.values[11] == 8, "a PSMCT24 level is at least 8 texels wide", std::format("{}", t.values[11]));
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, sofdec);
            const Trace t = g_trace;
            expect(o.exited(), "the Sofdec player scenario ends cleanly", o.describe());
            expect(t.values[0] == 1 && t.values[1] == 1 && t.values[2] == 0,
                   "mwPlyCreate returns the work area as the handle; after the start the state is preparing and no frame is given",
                   std::format("{} {} {}", t.values[0], t.values[1], t.values[2]));
            expect(t.values[3] == 2 && t.values[4] >= 0x0050'0000 && t.values[5] == (640u | 448u << 16),
                   "after the preparation the state is playing and a frame is given: 640 x 448 in the work area",
                   std::format("{} {:#x} {:#x}", t.values[3], t.values[4], t.values[5]));
            expect(t.values[6] == (40u | 28u << 16), "the frame object's +0x14 and +0x18 are the picture size in 16-pixel macroblocks");
            expect(t.values[7] >= 1 && t.values[7] <= 8, "the frame number follows the 29.97 Hz clock on the virtual time (250 ms - 100 ms)",
                   std::format("{}", t.values[7]));
            expect(t.values[8] == 0x80 && t.counters[0] != 0, "the picture is RGBA with alpha 0x80 and was decoded by FFmpeg");
            expect(t.values[9] == 0 && t.counters[1] == 0, "no new frame is given while the clock has not reached one");
            expect(t.counters[2] > t.values[7], "a later call gives a later frame");
            expect(t.counters[3] == 4 && t.counters[4] == 1, "a destroyed handle reports an error and the player's record keeps the movie");
            expect(t.counters[6] > 0 && t.counters[7] == (48000u | 2u << 24),
                   "the movie's ADX audio is decoded and handed to the audio sink as 48 kHz stereo",
                   std::format("{} sample frames, {:#x}", t.counters[6], t.counters[7]));
            expect(t.counters[5] == 4, "a movie that is not on the disc puts the player in the error state");
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, ps2all);
            const Trace t = g_trace;
            expect(o.exited(), "the PS2All scenario ends cleanly", o.describe());
            expect(t.counters[0] == 1 && t.counters[1] == 2 && t.counters[2] == 6,
                   "the PS2All bridge records a tristrip of five indices (one degenerate triangle) as one SetState and one "
                   "DrawMesh of two triangles",
                   std::format("{} draws, {} commands, {} vertices", t.counters[0], t.counters[1], t.counters[2]));
            expect(std::bit_cast<float>(t.values[0]) == 10.0f && std::bit_cast<float>(t.values[1]) == 4.0f &&
                       std::bit_cast<float>(t.values[2]) == 1000.0f && t.values[4] == 16 &&
                       std::abs(std::bit_cast<float>(t.values[3]) - 200.0f / 255.0f) < 1e-6f,
                   "the mesh's transform is the frame's LTM times the camera's view matrix, with the camera's projection "
                   "constants and raster size and the material colour as a factor");
            expect(std::abs(std::bit_cast<float>(t.values[5]) - 128.0f * 128.0f / 255.0f) < 1e-3f &&
                       std::bit_cast<float>(t.values[6]) == 5.0f,
                   "the vertices are the model-space positions with the prelit colour in the GS's units (255 is 0x80)");
            expect(t.counters[5] == 1 && t.counters[6] == 1 && t.counters[7] == 1 && t.counters[8] == 2,
                   "a mesh drawn again is decoded once (cache hit), and one whose vertex moved is decoded again",
                   std::format("{} {} {} {}", t.counters[5], t.counters[6], t.counters[7], t.counters[8]));
            expect(t.values[7] == 1 && t.values[8] == 1,
                   "a mesh drawn again is referenced by the list (DrawCached, no vertices copied) and resolves to the first draw's vertices");
            expect(t.counters[3] == 1 && t.counters[4] == 3,
                   "a native geometry (no vertex arrays) is counted and not drawn (three meshes were drawn before it)");
            expect(t.values[9] == 1, "the selected program receives a shared sector lamp once in scaled object space");
            expect(t.values[10] == 1, "an unevenly scaled atomic takes its lights through the inverse of its LTM, scaled by the "
                                      "reciprocal length of the inverse's at row");
            expect(t.values[11] == 1, "a normal is the low byte of the integer part of n * 127, as the PS2 instancer stores it");
            expect(t.values[12] == 1, "a mesh that is neither lit nor prelit is black with alpha 1");
            expect(t.values[13] == 1, "MatFX's dual pass draws a geometry with one coordinate set again with the same coordinates and "
                                      "the second texture");
            expect(std::abs(std::bit_cast<float>(t.values[14]) - 128.1f) < 1e-4f, "a textured mesh's colour of 1.0 is 128.1",
                   std::format("{}", std::bit_cast<float>(t.values[14])));
            flush();
        }
        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, im3d);
            const Trace t = g_trace;
            expect(o.exited(), "the Im3D scenario ends cleanly", o.describe());
            expect(t.counters[0] == 1 && t.counters[1] == 2 && t.counters[2] == 6,
                   "the Im3D bridge records an indexed triangle fan of four vertices as one SetState and one DrawMesh of two "
                   "triangles",
                   std::format("{} draws, {} commands, {} vertices", t.counters[0], t.counters[1], t.counters[2]));
            expect(std::bit_cast<float>(t.values[0]) == 10.0f && std::bit_cast<float>(t.values[3]) == 5.0f &&
                       std::bit_cast<float>(t.values[4]) == 1.0f,
                   "the vertices are the stash's model-space positions and coordinates, through its LTM and the camera");
            expect(std::abs(std::bit_cast<float>(t.values[5]) - 128.0f * 128.0f / 255.0f) < 1e-3f &&
                       std::abs(std::bit_cast<float>(t.values[6]) - 64.0f * 128.0f / 255.0f) < 1e-3f &&
                       std::abs(std::bit_cast<float>(t.values[1]) - 254.0f / 255.0f) < 1e-6f && t.values[2] == 255,
                   "the colour is the vertex's bytes in the GS's units times the fixed material's colour, at 255 untextured");
            expect(t.values[7] == 1, "Im3D blends (the fixed material's alpha is 0xfe) and is untextured while PRIM's TME is clear",
                   std::format("{}", t.values[7]));
            expect(t.counters[3] == 1 && t.counters[4] == 1, "a line primitive is counted as skipped and not drawn");
            flush();
        }        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, pad_script, 0, "1 press cross start for 3 frames\n");
            const Trace t = g_trace;
            expect(o.exited(), "the scripted pad scenario ends cleanly", o.describe());
            expect(t.values[0] == 0xBFF7 && t.values[1] == 0x41,
                   "port 1's pad read follows the input script: cross and start down at frame 1, active low",
                   std::format("0x{:04x} id 0x{:02x}", t.values[0], t.values[1]));
            std::string why;
            const auto script = system::InputScript::parse(
                "# a comment\n1 press cross for 2 frames\n5 hold start left\n8 release start\n10 stick lx 255\n12 stick left 0 7\n", why);
            using namespace system::pad_button;
            expect(why.empty() && script.buttons(1) == Cross && script.buttons(2) == Cross && script.buttons(3) == 0 &&
                       script.buttons(5) == (Start | Left) && script.buttons(7) == (Start | Left) &&
                       script.buttons(8) == Left && script.sticks(9)[2] == 0x80 && script.sticks(10)[2] == 255 &&
                       script.sticks(12)[2] == 0 && script.sticks(12)[3] == 7 && script.sticks(12)[0] == 0x80,
                   "the input script's press, hold, release and stick commands give the buttons and axes of each frame");
            std::string bad1, bad2;
            system::InputScript::parse("1 press jump\n", bad1);
            system::InputScript::parse("x press cross\n", bad2);
            expect(!bad1.empty() && !bad2.empty(), "an unknown button and a missing frame number are reported with their line",
                   bad1 + " | " + bad2);
            flush();
        }        {
            g_trace = Trace{};
            Outcome o = run_scenario(paths, presents_to_limit, 2);
            expect(o.stopped_with(StopReason::Frames) && o.result.stop->arg0 == 2 && g_trace.counters[0] == 1 &&
                       std::string_view(stop_reason_name(StopReason::Frames)) == "frames",
                   "the run ends after the Nth present with the reason frames", o.describe());
            Outcome a = run_scenario(paths, display), b = run_scenario(paths, display);
            expect(a.result.cycles == b.result.cycles,
                   "two runs of a display scenario give the same virtual time (determinism)");
            flush();
        }
    } catch (const Failure& e) {
        expect(false, "the graphics scenarios run", e.what());
    } catch (const GuestStop& e) {
        expect(false, "the graphics scenarios run", std::string(stop_report_json(e)));
    }
    flush();
    set_function_table(nullptr, 0);
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
#endif
}

} // namespace p3fes
