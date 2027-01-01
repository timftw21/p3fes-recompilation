// The graphics bindings (DESIGN.txt sections 3 and 4). Nothing here emulates the GS, the DMAC, the VIF, the GIF or a
// VU: there is no GS local memory, no packet is read, no register list is walked, no microprogram runs. What the game
// asks of the hardware is answered where the meaning is:
//
//  - the GS's privileged registers (CSR, IMR, the display registers) are answered by a virtual display, from the clock
//    and the vertical blank (a word-sized view of state, like the EE timers: the generator turns each proven access
//    into a call here);
//  - the DMAC's status and control registers are stored and the two scratchpad channels (8 and 9) copy at once, the
//    way the functions that start them are bound as native copies (DESIGN.txt section 3); a transfer on any other
//    channel, and every VIF, GIF and IPU register, stops the run naming the register;
//  - libgraph's and libdma's functions that send or wait for GS packets, the game's own DMA queue (the functions
//    0x004d4350 and 0x004d47f0) and its set-up functions are bound natively and record what they mean in the native
//    draw list (system/draw_list.h): presents, render targets, state, waits, transfers.
//
// knowledge/graphics_bindings.md gives each rule with its source and what is UNVERIFIED.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>

#include "common/fast_hash.h"
#include "cpu/fpfast.h"
#include "cpu/runtime.h"
#include "cpu/vu0.h"
#include "diagnostics/perf_recorder.h"
#include "diagnostics/perf_zones.h"
#include "render/gs_layout.h"
#include "recompiler/ps2_tables.h"
#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

namespace {

using cpu::Context;
using graphics::Cmd;
using graphics::Command;
using graphics::Handle;

// ---- the guest's variables the game's queue uses (gp-relative: gp is 0x007D2CF0) ----
constexpr u32 kGp = 0x007D'2CF0;
constexpr u32 kReadPtr = kGp - 0x4350, kWritePtr = kGp - 0x4354, kBusy = kGp - 0x4340, kFlip = kGp - 0x4344,
              kFlipSwap = kGp - 0x4348, kFlipEnv = kGp - 0x434C, kCountdown = kGp - 0x4360, kLimit = kGp - 0x4390,
              kCounter = kGp - 0x4368, kCompensate = kGp - 0x4358, kFieldFlag = kGp - 0x435C;
// The RenderWare driver's images of the GS registers its render state setter keeps (G-RW-BLEND).
constexpr u32 kRwPrim = kGp - 0x4F30, kRwAlpha = kGp - 0x4288, kRwTest = kGp - 0x42B0;
constexpr u32 kRwFrame = kGp - 0x42B8, kRwClamp = kGp - 0x4298;
constexpr u64 kRwDimx = 0x6071'2435'7160'3524; // the driver's dither matrix (0x004dfdd0, G-RW-DITHER)
// The RenderWare driver's display variables (0x004e1060 writes them from the video mode it selects).
constexpr u32 kDriverFlags = 0x0096'5754, kDriverWidth = 0x0096'5748, kDriverHeight = 0x0096'574C,
              kDriverDepth = 0x0096'5750;

constexpr u32 kGsBase = 0x1200'0000;
// The base of a render target RenderWare made with a raster: the driver places it in the GS's memory later, so no page.
constexpr u32 kNoBase = 0xFFFF'FFFFu;
constexpr u32 kGsRevision = 0x1B; // CSR.REV (UNVERIFIED, G-CSR-ID)
// A transfer the queue started completes after this long (UNVERIFIED, G-TRANSFER-TIME): the DMAC interrupt that follows
// is what the game's queue waits for.
constexpr u64 kTransferCycles = 512;

enum Path : u32 { kPathVif1 = 1, kPathGif = 2, kPathVif0 = 3, kPathOther = 4 };

GraphicsState& gfx() { return services().graphics; }
Kernel& krn() { return services().kernel; }

u8 rd8(u32 a) { return guest_read<u8>(a); }
void wr8(u32 a, u8 v) { guest_write<u8>(a, v); }

// Calls a translated guest function from a native on the context that is running (the callee keeps what the ABI makes
// it keep). The callers of a bound function reload every register, so the native may leave them changed.
u64 call_guest(Context& c, u32 address, u64 a0, u64 a1 = 0) {
    cpu::GuestFn fn = cpu::lookup_function(address);
    if (!fn) throw cpu::GuestStop(cpu::StopReason::UnknownIndirectTarget, 0, address, 0, "a graphics native");
    const u64 ra = c.gpr[31].lo;
    c.gpr[4].lo = a0;
    c.gpr[5].lo = a1;
    fn(c);
    c.gpr[31].lo = ra;
    return c.gpr[2].lo;
}

// The guest function that called the bound function `c` is in (the instruction before the return address' delay slot).
u32 sender_of(const Context& c) {
    const u32 ra = static_cast<u32>(c.gpr[31].lo);
    return cpu::function_containing(ra >= 8 ? ra - 8 : ra);
}

// Whether the packets a function builds are bound by their meaning (see rw_packet_open): the sky driver and two camera
// set-up builders.
bool in_driver(u32 function) { return function >= 0x004D'4000 && function < 0x004E'3000; }
// Whether the packets a function builds are bound by their meaning. The two helpers 0x004ec100 and 0x004f1020 are run by the
// driver's camera functions (their packets are the camera's set-up) and by the engine's own drawing functions (their packets
// are its sprites): which one is told by the helper's caller (rw_helper_enter records it).
bool accounted_builder(u32 function) {
    if (function == 0x004E'C100 || function == 0x004F'1020) return in_driver(gfx().helper_caller);
    return in_driver(function);
}

// ---- the frame's counters and the draw list ----

void add_command(GraphicsState& g, const Command& cmd) { g.list.add(cmd); }

void create_target(GraphicsState& g, const TargetRecord& t) {
    Command cmd;
    cmd.op = Cmd::CreateTarget;
    cmd.handle = t.handle;
    cmd.prim = t.depth ? 1 : 0;
    cmd.a = t.width;
    cmd.c = t.format;
    cmd.d = t.base;
    add_command(g, cmd);
    ++g.current.targets;
}

// Returns the handle of the render target for a frame or depth buffer at `base` (in 2,048-word pages), creating it (and
// its CreateTarget command) the first time a call names it. `blocks` is the buffer's width in 64-pixel units. A page
// the driver has given to a camera texture (`raster`) of another format holds a new picture: the target is made again.
Handle target_at(GraphicsState& g, u32 base, u32 blocks, u32 format, bool depth, bool raster = false) {
    for (TargetRecord& t : g.targets)
        if (t.base == base && t.depth == depth) {
            const bool again = raster && t.format != format;
            if (blocks) t.width_blocks = blocks;
            if (blocks) t.width = blocks * 64;
            t.format = format;
            if (again) create_target(g, t);
            return t.handle;
        }
    TargetRecord t;
    t.handle = static_cast<Handle>(g.targets.size() + 1);
    t.base = base;
    t.width_blocks = blocks;
    t.width = blocks * 64;
    t.format = format;
    t.depth = depth;
    g.targets.push_back(t);
    create_target(g, t);
    return t.handle;
}

// A transfer of GS packets the game's builders made: recorded with its path, its address and the quadwords the call
// gave (0 when it did not), never read. When the address is the header of a microprogram upload of
// knowledge/vu_code.tsv the draw path's program is recorded too (G-PROGRAM).
void record_transfer(GraphicsState& g, u32 path, u32 address, u32 qwords, u32 sender) {
    if (g.options.transfer_observer) g.options.transfer_observer(path, address, qwords, sender);
    // For the person who binds the sender: the first quadwords as raw hex (nothing interprets them; DESIGN.txt section
    // 4), with --stop-on-opaque, or for every transfer with P3FES_DUMP_OPAQUE set in the environment.
    if (g.options.stop_on_opaque || std::getenv("P3FES_DUMP_OPAQUE")) {
        if (address >= 0x0010'0000 && address < 0x0200'0000 && (address & 15) == 0) {
            std::string dump;
            for (u32 i = 0; i < 16 && address + 16 * i + 16 <= 0x0200'0000; ++i)
                dump += std::format("  {:08x}: {:016x} {:016x}\n", address + 16 * i, rd64(address + 16 * i + 8),
                                    rd64(address + 16 * i));
            std::fputs(std::format("opaque transfer from 0x{:08x} on the {} path, packets at 0x{:08x}, {} quadwords "
                                   "given; first quadwords (high, low):\n{}",
                                   sender, path == kPathGif ? "GIF" : "VIF1", address, qwords, dump)
                           .c_str(),
                       stderr);
        }
    }
    // The queue runner (0x004d4350) hands over what the driver's functions enqueued: its transfers are stopped at where they
    // were built (rw_packet_open), not here.
    if (g.options.stop_on_opaque && sender != 0x004D'4350) {
        cpu::GuestStop stop(cpu::StopReason::OpaqueTransfer, 0, address,
                            u64{qwords} | (path == kPathGif ? u64{1} << 32 : 0), path == kPathGif ? "GIF" : "VIF1");
        stop.function = sender;
        throw stop;
    }
    Command cmd;
    cmd.op = Cmd::Opaque;
    cmd.a = path;
    cmd.b = qwords;
    cmd.address = address;
    add_command(g, cmd);
    ++g.current.opaque_transfers;
    g.current.opaque_qwords += qwords;
    (path == kPathGif ? g.transfers_gif : path == kPathVif1 ? g.transfers_vif1 : g.transfers_other) += 1;
    if (sender) ++g.opaque_by_sender[sender], ++g.current.opaque_senders[sender];
    const auto it = std::ranges::find(g.vu_headers, address & 0x0FFF'FFFFu);
    if (path == kPathVif1 && it != g.vu_headers.end()) {
        Command p;
        p.op = Cmd::Program;
        p.a = static_cast<u32>(it - g.vu_headers.begin());
        p.address = address;
        add_command(g, p);
        ++g.current.programs;
        ++g.programs_seen[static_cast<u32>(address & 0x0FFF'FFFFu)];
    }
}

void transfer_complete(u64 channel, u64) { running_kernel()->raise_dmac(static_cast<u32>(channel)); }

// A started transfer completes after kTransferCycles with the channel's DMAC interrupt, as the game's queue expects.
void complete_later(u32 channel) {
    Kernel& k = krn();
    k.schedule_native(k.now() + kTransferCycles, &transfer_complete, channel, 0);
}

void note_wait(GraphicsState& g, u32 what) {
    Command cmd;
    cmd.op = Cmd::Wait;
    cmd.a = what;
    add_command(g, cmd);
    ++g.current.waits;
}

// ---- presents ----

namespace {
std::atomic<bool> g_widescreen_request{false}; // G-WIDE: what the player or the tool asked for
} // namespace

void read_driver_variables(GraphicsState& g) {
    g.driver_flags = rd32(kDriverFlags);
    g.driver_width = rd32(kDriverWidth);
    g.driver_height = rd32(kDriverHeight);
    g.driver_depth = rd32(kDriverDepth);
}

[[noreturn]] void frame_limit_reached(const GraphicsState& g) {
    const auto& s = services();
    const bool ticks = s.options.tick_limit && g.presents >= s.options.tick_limit;
    throw cpu::GuestStop(cpu::StopReason::Frames, 0, ticks ? g.presents : s.frame_rate.outputs,
                         ticks ? s.options.tick_limit : g.options.frame_limit, ticks ? "run --ticks" : "run --frames");
}

void present(GraphicsState& g, u32 circuit, const DisplayBuffer& buffer, bool partial = false) {
    Kernel& k = krn();
    FrameRate& rate = services().frame_rate;
    const bool visible = partial || rate.show_tick;
    if (!partial) ++g.presents;
    FrameSummary f = g.current;
    f.frame = visible ? ++rate.outputs : 0;
    // A diagnostic: P3FES_HEAP_TRACE=<n> prints the game's allocation counter (gp - 0x4e44) every n presents.
    if (static const char* heap_trace = std::getenv("P3FES_HEAP_TRACE"); visible && heap_trace && f.frame % static_cast<u64>(std::max(1, std::atoi(heap_trace))) == 0)
        std::fprintf(stderr, "HEAP frame=%llu live=%u allocations=%u brk=%08x\n", static_cast<unsigned long long>(f.frame), rd32(kGp - 0x4E44), rd32(kGp - 0x4E38), rd32(0x0077F494));
    f.cycles = k.now();
    f.vblank = k.display().fields;
    f.draws += g.list.draws;
    f.vertices += static_cast<u32>(g.list.vertices.size() + g.list.cached_vertices);
    f.state_changes += g.list.state_changes;
    f.buffer = buffer;
    f.circuit = circuit;
    // RenderWare flips the previous picture while drawing the next. Once a partial step has
    // shown the current draw page, showing the older flip on a fallback would go back nearly
    // one whole tick. Keep the guest flip intact and finish on the same draw page.
    if (partial) rate.sample_page = buffer.fbp;
    if (rate.sample_page != UINT32_MAX) f.buffer.fbp = rate.sample_page;
    for (const TargetRecord& t : g.targets) {
        if (t.depth) continue;
        if (!partial && t.base == buffer.fbp) g.shown_target = t.handle;
        if (t.base == f.buffer.fbp) f.target = t.handle;
    }
    if (!partial) rate.sample_page = UINT32_MAX;
    Command cmd;
    cmd.op = Cmd::Present;
    cmd.handle = f.target;
    cmd.a = static_cast<u32>(f.frame);
    {
        // The display area the circuit shows (DISPLAY: DW and DH, magnified horizontally by MAGH + 1; ps2tek).
        const u64 d = g.gs.display[circuit];
        cmd.b = static_cast<u32>((((d >> 32) & 0xFFF) + 1) / (((d >> 23) & 0xF) + 1));
        cmd.c = static_cast<u32>((((d >> 44) & 0x7FF) + 1) / (((d >> 27) & 3) + 1));
        cmd.d = buffer.dbx | buffer.dby << 16;
        // The driver overlays two equally wide reads of the same page (GS §5.2.3). A partial
        // tick substitutes a different page for both reads without changing their geometry.
        const DisplayBuffer& second = g.shown[1];
        const u64 d2 = g.gs.display[1];
        if (circuit == 0 && (g.gs.pmode & 0xA3) == 0x23 && second.valid &&
            second.fbp == g.shown[0].fbp && second.fbw == buffer.fbw && second.psm == buffer.psm &&
            ((d ^ d2) & 0xFFF'1FFF'FFFFull) == 0) { // DX, DY, MAGH, MAGV, DW
            cmd.count = static_cast<u16>((((d2 >> 44) & 0x7FF) + 1) / (((d2 >> 27) & 3) + 1));
            cmd.address = second.dbx | second.dby << 16;
            cmd.reserved = static_cast<u32>((g.gs.bgcolor & 0xFFFFFF) | ((g.gs.pmode >> 8) & 255) << 24);
        }
    }
    if (visible) add_command(g, cmd);
    f.commands += g.list.commands.size();
    // A diagnostic: P3FES_DUMP_DRAWS_AT=<present> prints that frame's clears, meshes (vertex count, texture, depth state) and
    // draws (texture handle, palette, blend, bounding box, the first vertex's texture coordinates and colour, the target).
    if (static const char* at = std::getenv("P3FES_DUMP_DRAWS_AT"); at && g.presents == std::strtoull(at, nullptr, 10)) {
        const graphics::GsState* st = nullptr;
        for (const Command& c : g.list.commands) {
            if (c.op == Cmd::SetState) st = &g.list.states[c.handle];
            if (c.op == Cmd::Clear) std::fputs(std::format("clear frame {} depth {} colour {:08x} flags {} z {} rect {:08x} {:08x}\n", c.handle, c.d, c.a, c.b, c.c, c.address, c.reserved).c_str(), stderr);
            if ((c.op == Cmd::DrawMesh || c.op == Cmd::DrawCached) && st) std::fputs(std::format("mesh n {} tex {} ztest {} zmethod {} zmask {} frame {} depth {}\n", c.d, st->texture, st->depth_test, st->depth_method, st->depth_mask, st->frame, st->depth).c_str(), stderr);
            if (c.op != Cmd::Draw || !st) continue;
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
            for (u32 i = 0; i < c.count; ++i) {
                const graphics::Vertex& v = g.list.vertices[c.a + i];
                x0 = std::min(x0, v.x), y0 = std::min(y0, v.y), x1 = std::max(x1, v.x), y1 = std::max(y1, v.y);
            }
            std::fputs(std::format("    atest {} method {} ref {} fail {} date {} datm {} fbmsk {:08x} zmask {}\n", st->alpha_test,
                                   st->alpha_method, st->alpha_ref, st->alpha_fail, st->dest_alpha_test, st->dest_alpha_method,
                                   st->frame_mask, st->depth_mask).c_str(), stderr);
            std::fputs(std::format("draw prim {} n {} tex {} pal {} blend {} ztest {} box {:.0f},{:.0f} {:.0f},{:.0f} uv0 {:.3f},{:.3f} col {:.0f},{:.0f},{:.0f},{:.0f} target {} textured {} abcd {}{}{}{} fix {} uvlast {:.3f},{:.3f} frame {} bil {}\n",
                                   c.prim, c.count, st->texture, st->palette, st->blend, st->depth_test, x0, y0, x1, y1,
                                   g.list.vertices[c.a].u, g.list.vertices[c.a].v, g.list.vertices[c.a].r,
                                   g.list.vertices[c.a].g, g.list.vertices[c.a].b, g.list.vertices[c.a].a, st->texture_is_target, st->textured,
                                   st->blend_a, st->blend_b, st->blend_c, st->blend_d, st->blend_fix, g.list.vertices[c.a + c.count - 1].u,
                                   g.list.vertices[c.a + c.count - 1].v, st->frame, st->bilinear).c_str(), stderr);
        }
    }

    read_driver_variables(g);
    if (visible) {
        if (g.frames.size() < 5) g.frames.push_back(std::move(f));
        else g.frames.back() = std::move(f);
    }
    g.current = FrameSummary{};
    // The frame's widescreen (G-WIDE) goes with its list; the next frame takes what is asked for now. A diagnostic:
    // P3FES_WIDESCREEN_AT=<present>[,<present>...] turns the request over at those presents (a switch in mid-run).
    if (static const char* flips = std::getenv("P3FES_WIDESCREEN_AT"); flips && !partial) {
        for (const char* p = flips; *p;) {
            char* end = nullptr;
            const u64 at = std::strtoull(p, &end, 10);
            if (end == p) break;
            if (at == g.presents) request_widescreen(!widescreen_requested());
            p = *end == ',' ? end + 1 : end;
        }
    }
    g.list.widescreen = g.widescreen;
    g.list.fps_millihz = rate.millihz;
    g.list.offscreen_tick = !visible;
    if (g.options.present_observer) g.options.present_observer(g.list);
    if (!partial) g.widescreen = widescreen_requested();
    // The next tick's effects can sample this buffer. Complete it even between display
    // deadlines, without a Present command or a frame in the performance capture.
    rate.show_tick = true;
    bool recycled = false;
    if (g.renderer) {
        perf::ZoneScope wait(perf::Zone::RenderWait); // blocks while the render thread has six lists queued
        g.renderer->submit(std::move(g.list));
        recycled = g.renderer->recycle(g.list); // a list the renderer drew, empty with its vectors' capacity
    }
    if (!recycled) g.list.clear();
    const u64 output = rate.outputs;
    if (perf::Recorder* recorder = perf::recorder(); visible && recorder) recorder->on_present(output, k.now());
    if (g.options.frame_limit && output >= g.options.frame_limit) frame_limit_reached(g);
    if (!partial && services().options.tick_limit && g.presents >= services().options.tick_limit) frame_limit_reached(g);
}

// DISPFBn was written: the display buffer the game shows (G-PRESENT). The first selection of a circuit is the display
// set-up; a later change of the frame buffer an enabled circuit shows is a present.
void on_display_buffer(GraphicsState& g, u32 circuit, u64 value) {
    DisplayBuffer b;
    b.valid = true;
    b.fbp = static_cast<u32>(value & 0x1FF);
    b.fbw = static_cast<u32>((value >> 9) & 0x3F);
    b.psm = static_cast<u32>((value >> 15) & 0x1F);
    b.dbx = static_cast<u32>((value >> 32) & 0x7FF);
    b.dby = static_cast<u32>((value >> 43) & 0x7FF);
    ++g.display_sets;
    // The call that shows a buffer is the call that makes its render target when no draw environment named it yet.
    {
        const Handle h = target_at(g, b.fbp, b.fbw, b.psm, false);
        TargetRecord& t = g.targets[h - 1];
        if (t.height == 0) t.height = rd32(kDriverHeight);
    }
    const DisplayBuffer old = g.shown[circuit];
    g.shown[circuit] = b;
    // The circuit the frame is counted by: circuit 1 when it is enabled, else circuit 2. The game flips both together
    // (it shows one frame buffer twice, a line apart, blended at half alpha), and the flip must count once (G-PRESENT).
    const u32 reference = (g.gs.pmode & 1) ? 0 : 1;
    const bool enabled = ((g.gs.pmode >> circuit) & 1) != 0;
    if (!old.valid || !enabled || circuit != reference || old == b) return;
    present(g, circuit, b);
}

// ---- the virtual display: the GS's privileged registers ----

u64 gs_read(u32 offset) {
    GraphicsState& g = gfx();
    ++g.gs.reads;
    switch (offset) {
    case 0x1000: { // CSR
        const DisplayState& d = krn().display();
        u64 v = (u64{0x55} << 24) | (u64{kGsRevision} << 16);
        v |= u64{1} << 14; // FIFO empty
        v |= u64{1} << 1;  // FINISH: the game's drawing is complete as soon as it is sent (G-CSR-FINISH)
        if (d.fields > g.vsint_cleared_fields) v |= u64{1} << 3; // VSINT
        v |= u64{d.field_parity} << 13;
        return v;
    }
    case 0x1010: return krn().gs_imr;
    case 0x0000: return g.gs.pmode;
    case 0x0010: return g.gs.smode1;
    case 0x0020: return g.gs.smode2;
    case 0x0030: return g.gs.srfsh;
    case 0x0040: return g.gs.synch1;
    case 0x0050: return g.gs.synch2;
    case 0x0060: return g.gs.syncv;
    case 0x0070: return g.gs.dispfb[0];
    case 0x0080: return g.gs.display[0];
    case 0x0090: return g.gs.dispfb[1];
    case 0x00A0: return g.gs.display[1];
    case 0x00B0: return g.gs.extbuf;
    case 0x00C0: return g.gs.extdata;
    case 0x00D0: return g.gs.extwrite;
    case 0x00E0: return g.gs.bgcolor;
    case 0x1040: return g.gs.busdir;
    case 0x1080: return g.gs.siglblid;
    default: return 0;
    }
}

u64 gs_read_quiet(u32 offset) {
    GraphicsState& g = gfx();
    const u64 reads = g.gs.reads;
    const u64 v = gs_read(offset);
    g.gs.reads = reads;
    return v;
}

void gs_write(u32 offset, u64 v) {
    GraphicsState& g = gfx();
    ++g.gs.writes;
    switch (offset) {
    case 0x1000: // CSR: writing 1 to SIGNAL, FINISH, HSINT, VSINT or EDWINT clears it; FLUSH resets the FIFO; RESET
                 // resets the GS
        if (v & 8) g.vsint_cleared_fields = krn().display().fields;
        if (v & 0x200) {
            ++g.gs.resets;
            g.vsint_cleared_fields = krn().display().fields;
        }
        break;
    case 0x1010: krn().gs_imr = v; break;
    case 0x0000: g.gs.pmode = v; break;
    case 0x0010: g.gs.smode1 = v; break;
    case 0x0020: g.gs.smode2 = v; break;
    case 0x0030: g.gs.srfsh = v; break;
    case 0x0040: g.gs.synch1 = v; break;
    case 0x0050: g.gs.synch2 = v; break;
    case 0x0060: g.gs.syncv = v; break;
    case 0x0070:
        g.gs.dispfb[0] = v;
        on_display_buffer(g, 0, v);
        break;
    case 0x0080: g.gs.display[0] = v; break;
    case 0x0090:
        g.gs.dispfb[1] = v;
        on_display_buffer(g, 1, v);
        break;
    case 0x00A0: g.gs.display[1] = v; break;
    case 0x00B0: g.gs.extbuf = v; break;
    case 0x00C0: g.gs.extdata = v; break;
    case 0x00D0: g.gs.extwrite = v; break;
    case 0x00E0: g.gs.bgcolor = v; break;
    case 0x1040: g.gs.busdir = v; break;
    case 0x1080: g.gs.siglblid = v; break;
    default: break;
    }
}

// ---- the scratchpad channels ----

constexpr u32 kSprBase = 0x7000'0000, kSprSize = 0x4000;

// A transfer on channel 8 (from the scratchpad) or 9 (to it), normal mode: a copy between the scratchpad at SADR and
// main memory at MADR, `qwc` quadwords, finished at once. Chain and interleave modes are not modelled and stop.
void spr_start(u32 index, DmacChannel& ch, u32 pc, u32 chcr_address) {
    const u32 mode = (ch.chcr >> 2) & 3;
    if (mode != 0) cpu::hardware_access(pc, chcr_address, 4, true);
    const u32 bytes = (ch.qwc & 0xFFFF) * 16;
    const u32 sadr = ch.sadr & 0x3FF0;
    const u32 address = ch.madr & 0x7FFF'FFF0u;
    if (bytes && !guest_ram_range(address, bytes)) cpu::hardware_access(pc, address, 16, index == 0);
    u8* memory = guest_ptr(address);
    u8* spr = guest_ptr(kSprBase);
    for (u32 done = 0; done < bytes;) {
        const u32 offset = (sadr + done) % kSprSize;
        const u32 chunk = std::min(bytes - done, kSprSize - offset);
        if (cpu::g_frame_fraction)
            cpu::g_store_hook(index == 0 ? address + done : kSprBase + offset, chunk, pc, 0);
        if (index == 0) std::memcpy(memory + done, spr + offset, chunk);
        else std::memcpy(spr + offset, memory + done, chunk);
        done += chunk;
    }
    ch.madr = (ch.madr & ~15u) + bytes;
    ch.sadr = (sadr + bytes) & 0x3FF0;
    ch.qwc = 0;
    ch.chcr &= ~0x100u; // STR clears when the transfer is done
    ++ch.transfers;
    ch.bytes += bytes;
    krn().raise_dmac(8 + index); // CIS8 or CIS9
}

u64 dmac_read(u32 address, u32 pc, u32 size) {
    GraphicsState& g = gfx();
    ++g.stat_reads;
    switch (address) {
    case 0x1000'3820: return g.vif_err[0];
    case 0x1000'3C20: return g.vif_err[1];
    case 0x1000'F000: return krn().intc_stat; // INTC I_STAT: the kernel's interrupt state
    case 0x1000'F010: return krn().intc_mask;
    case 0x1000'E000: return g.dmac_ctrl;
    case 0x1000'E010: return krn().dmac_pending | (krn().dmac_mask << 16);
    case 0x1000'E020: return g.dmac_pcr;
    case 0x1000'E030: return g.dmac_sqwc;
    case 0x1000'E040: return g.dmac_rbsr;
    case 0x1000'E050: return g.dmac_rbor;
    case 0x1000'E060: return g.dmac_stadr;
    case 0x1000'F520: return g.dmac_enabler;
    default: break;
    }
    for (u32 i = 0; i < 2; ++i) {
        const u32 base = 0x1000'D000 + 0x400 * i;
        if (address < base || address >= base + 0x100) continue;
        DmacChannel& ch = g.spr[i];
        switch (address - base) {
        case 0x00: return ch.chcr;
        case 0x10: return ch.madr;
        case 0x20: return ch.qwc;
        case 0x30: return ch.tadr;
        case 0x80: return ch.sadr;
        default: break;
        }
    }
    cpu::hardware_access(pc, address, size, false);
}

void dmac_write(u32 address, u64 value, u32 pc, u32 size) {
    GraphicsState& g = gfx();
    ++g.stat_writes;
    const u32 v = static_cast<u32>(value);
    switch (address) {
    case 0x1000'3820: g.vif_err[0] = v & 7; return;
    case 0x1000'3C20: g.vif_err[1] = v & 7; return;
    case 0x1000'F000: krn().intc_stat &= ~v; return;         // INTC I_STAT: a 1 acknowledges the cause
    case 0x1000'F010: krn().intc_mask ^= v & 0x7FFF; return; // I_MASK: a 1 toggles the cause's mask bit
    case 0x1000'E000: g.dmac_ctrl = v; return;
    case 0x1000'E010: // D_STAT: the low half clears the status bits written as 1, the high half toggles the masks
        krn().dmac_pending &= ~(v & 0xFFFF);
        krn().dmac_mask ^= v >> 16;
        return;
    case 0x1000'E020: g.dmac_pcr = v; return;
    case 0x1000'E030: g.dmac_sqwc = v; return;
    case 0x1000'E040: g.dmac_rbsr = v; return;
    case 0x1000'E050: g.dmac_rbor = v; return;
    case 0x1000'E060: g.dmac_stadr = v; return;
    case 0x1000'F590: g.dmac_enablew = v, g.dmac_enabler = v; return;
    default: break;
    }
    for (u32 i = 0; i < 2; ++i) {
        const u32 base = 0x1000'D000 + 0x400 * i;
        if (address < base || address >= base + 0x100) continue;
        DmacChannel& ch = g.spr[i];
        switch (address - base) {
        case 0x00:
            ch.chcr = (v & ~0x100u) | (ch.chcr & 0x100u);
            if (v & 0x100) {
                ch.chcr |= 0x100u;
                spr_start(i, ch, pc, address);
            }
            return;
        case 0x10: ch.madr = v & ~15u; return;
        case 0x20: ch.qwc = v & 0xFFFF; return;
        case 0x30: ch.tadr = v & ~15u; return;
        case 0x80: ch.sadr = v & 0x3FF0; return;
        default: break;
        }
    }
    cpu::hardware_access(pc, address, size, true);
}

u32 gs_offset(u32 address, u32 pc, u32 size, bool store) {
    const u32 offset = address - kGsBase;
    const u32 reg = offset & ~15u;
    if ((reg > 0xE0 && reg != 0x1000 && reg != 0x1010 && reg != 0x1040 && reg != 0x1080) ||
        ((offset & 15) != 0 && !(size == 4 && (offset & 15) == 4)))
        cpu::hardware_access(pc, address, size, store);
    return reg;
}

// (No zone scope on a load: they are the game polling the GS status register hundreds of times a frame, and the scope
// would cost more than the load.)
u64 hardware_load(Context&, u32 pc, u32 address, u32 size) {
    const u32 a = address & 0x1FFF'FFFFu;
    if (a >= kGsBase && a < kGsBase + 0x2000) {
        const u64 value = gs_read(gs_offset(a, pc, size, false));
        return size == 4 ? static_cast<u32>(value >> ((a & 4) * 8)) : value;
    }
    return dmac_read(a, pc, size);
}
void hardware_store(Context&, u32 pc, u32 address, u32 size, u64 value) {
    perf::ZoneScope zone(perf::Zone::Graphics);
    const u32 a = address & 0x1FFF'FFFFu;
    // RenderWare uses scratchpad copies while building a draw. The partial step saves both
    // endpoints and the channel state. All other device side effects belong to the full tick.
    if (a != 0x1000e010 && a - 0x1000d000 >= 0x500) cpu::require_full_tick(pc);
    if (a >= kGsBase && a < kGsBase + 0x2000) {
        const u32 reg = gs_offset(a, pc, size, true);
        if (size == 4) {
            const u32 shift = (a & 4) * 8;
            const u64 mask = u64{UINT32_MAX} << shift;
            const u64 old = reg == 0x1000 ? 0 : gs_read_quiet(reg);
            value = (old & ~mask) | ((value << shift) & mask);
        }
        return gs_write(reg, value);
    }
    dmac_write(a, value, pc, size);
}

bool cop0_condition_idle(Context&, u32) {
    ++gfx().bc0_tests;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------
// State and the services that hold it
// ---------------------------------------------------------------------------------------------------------

GraphicsState& graphics_state() { return services().graphics; }

void present_step(GraphicsState& g) {
    // The display raster is the back buffer selected by the driver (raster_render_target).
    const u32 circuit = (g.gs.pmode & 1) ? 0 : 1;
    DisplayBuffer buffer = g.shown[circuit];
    buffer.fbp = rd32((rd32(kGp - 0x4278) & 1) ? 0x009649f0 : 0x00964b60) & 0x1ff;
    present(g, circuit, buffer, true);
}

void request_widescreen(bool on) { g_widescreen_request.store(on, std::memory_order_relaxed); }
bool widescreen_requested() { return g_widescreen_request.load(std::memory_order_relaxed); }

void stop_hardware(u32 pc, u32 address, u32 size, bool store) { cpu::hardware_access(pc, address, size, store); }

void GraphicsState::load_programs() {
    vu_headers.clear();
    if (options.knowledge.empty()) return;
    std::ifstream in(options.knowledge / "vu_code.tsv");
    std::string line;
    bool header = true;
    while (std::getline(in, line)) {
        if (header) {
            header = false;
            continue;
        }
        if (line.empty()) continue;
        const size_t tab = line.find('\t');
        try {
            vu_headers.push_back(static_cast<u32>(std::stoul(line.substr(0, tab), nullptr, 16)));
        } catch (const std::exception&) {
        }
    }
}

namespace {
void trace_call(u32 target, u32 pc) {
    auto& s = services();
    if (s.options.trace_calls) ++s.graphics.indirect_calls[target];
    if (s.options.call_observer) s.options.call_observer(target, pc);
}
} // namespace

void install_graphics_hooks(Services& s) {
    s.graphics.options.knowledge = s.options.knowledge;
    s.graphics.options.frame_limit = s.options.frame_limit;
    s.graphics.options.trace_calls = s.options.trace_calls;
    s.graphics.options.stop_on_opaque = s.options.stop_on_opaque;
    s.graphics.options.transfer_observer = s.options.transfer_observer;
    s.graphics.options.present_observer = s.options.present_observer;
    s.graphics.screenshot_last = s.options.screenshot_last;
    s.graphics.screenshot_dir = s.options.screenshot_dir;
    request_widescreen(s.options.render_widescreen);
    s.graphics.widescreen = s.options.render_widescreen;
    if (s.options.render) {
        render::RendererOptions ro;
        ro.force_warp = s.options.render_warp;
        ro.debug_layer = s.options.render_debug;
        ro.scale = s.options.render_scale;
        ro.filters = s.options.render_filters;
        if (s.options.packages) ro.replacements = s.options.packages->textures;
        ro.sink = s.options.render_sink;
        ro.device = s.options.render_device;
        ro.screenshot_dir = s.options.screenshot_dir;
        ro.screenshot_frames = s.options.screenshot_frames;
        ro.screenshot_every = s.options.screenshot_every;
        ro.hash_frames = s.options.hash_frames;
        std::string why;
        s.graphics.renderer = render::Renderer::create(ro, why);
        if (!s.graphics.renderer) fail("the renderer could not start: {}", why);
    }
    s.graphics.load_programs();
    s.frame_rate.install(s);
    if (s.options.trace_calls || s.options.call_observer) cpu::set_call_trace(&trace_call);
    cpu::set_hardware_handlers(&hardware_load, &hardware_store);
    cpu::set_cop0_condition_handler(&cop0_condition_idle);
}

void remove_graphics_hooks() {
    if (Services* s = running_services()) s->frame_rate.remove();
    cpu::set_call_trace(nullptr);
    cpu::set_hardware_handlers(nullptr, nullptr);
    cpu::set_cop0_condition_handler(nullptr);
}

// ---------------------------------------------------------------------------------------------------------
// The natives
// ---------------------------------------------------------------------------------------------------------

namespace natives {

// The C library's last-resort serial write (0x00504bc0, called with a character): it waits for the console port's
// transmit FIFO and stores the byte at SIO's TXFIFO. No serial port is attached to the console this run stands in
// for, so the byte goes nowhere; the result is the character, as the library returns it.
void tty_serial_write(Context& c) {
    // A diagnostic: P3FES_TTY=1 echoes the bytes the game writes to its console to stderr.
    static const bool echo = std::getenv("P3FES_TTY") != nullptr;
    if (echo) std::fputc(static_cast<int>(arg64(c, 0) & 0xFF), stderr);
    set_result64(c, arg64(c, 0));
}

// sceGsResetPath (0x004f9050). Only VU1's EE-visible control state survives the native graphics boundary.
void gs_reset_path(Context& c) { cpu::vu0::reset_units(c, false); }

// sceDmaReset(mode) (0x004fa918): clears every channel's registers and the DMAC's, sets D_CTRL's DMA enable for mode 1,
// and returns the old DMA enable bit. The channels the game starts through pointers are natives; the shadow registers
// of the scratchpad channels and D_CTRL, D_STAT, D_PCR, D_SQWC, D_RBSR and D_RBOR return to zero.
u32 dma_reset_state(u32 mode) {
    GraphicsState& g = gfx();
    const u32 old = g.dmac_ctrl & 1;
    for (DmacChannel& ch : g.spr) ch.chcr = ch.madr = ch.qwc = ch.tadr = ch.sadr = 0;
    krn().dmac_pending = krn().dmac_mask = 0;
    g.dmac_pcr = g.dmac_sqwc = g.dmac_rbsr = g.dmac_rbor = 0;
    g.dmac_ctrl = mode == 1 ? 1 : 0;
    return old;
}
void dma_reset(Context& c) { set_result(c, static_cast<s32>(dma_reset_state(arg32(c, 0)))); }

// The function that resets VU0's and VU1's FBRST, VIF0, VIF1 and the GIF, then calls sceGsResetPath and sceDmaReset(1)
// (0x004d6b10, called by the RenderWare driver's display set-up).
void gs_reset_all(Context& c) {
    cpu::vu0::reset_units(c, true);
    set_result(c, static_cast<s32>(dma_reset_state(1)));
}

// ---- sceDma: the channel is the register block's address (sceDmaGetChan returns it from the table at 0x0077f2d0) ----

namespace {

// The second context's draw environment (libgraph's sceGsSetDefDrawEnv for context 2: FRAME_2, ZBUF_2, XYOFFSET_2,
// SCISSOR_2, PRMODECONT, COLCLAMP, DTHE and TEST_2, the A+D addresses in this order). Recorded as the state draws with
// PRIM's context bit set would use (`state2`); the draw list has no use for it yet.
bool draw_env_context2(GraphicsState& g, u32 address) {
    constexpr u8 kAddresses[8] = {0x4D, 0x4F, 0x19, 0x41, 0x1A, 0x46, 0x45, 0x48};
    for (u32 i = 0; i < 8; ++i)
        if (rd64(address + 0x10 * i + 8) != kAddresses[i]) return false;
    const auto reg = [&](u32 i) { return rd64(address + 0x10 * i); };
    const u64 frame = reg(0), zbuf = reg(1), xyoffset = reg(2), scissor = reg(3), test = reg(7);
    graphics::GsState s = g.state2;
    s.frame = target_at(g, static_cast<u32>(frame & 0x1FF), static_cast<u32>((frame >> 16) & 0x3F),
                        static_cast<u32>((frame >> 24) & 0x3F), false);
    s.frame_mask = static_cast<u32>(frame >> 32);
    s.colour_clamp = reg(5) & 1;
    s.dither = reg(6) & 1;
    s.depth_mask = (zbuf >> 32) & 1;
    s.depth = target_at(g, static_cast<u32>(zbuf & 0x1FF), g.targets[s.frame - 1].width_blocks,
                        static_cast<u32>((zbuf >> 24) & 0xF), true);
    s.offset[0] = static_cast<s32>(xyoffset & 0xFFFF), s.offset[1] = static_cast<s32>((xyoffset >> 32) & 0xFFFF);
    for (u32 i = 0; i < 4; ++i) s.scissor[i] = static_cast<s32>((scissor >> (16 * i)) & 0x7FF);
    s.set_tests(test);
    g.state2 = s;
    ++g.draw_env2_calls;
    return true;
}
struct Channel {
    u32 number;
    u32 path;
};
Channel channel_of(const Context& c, u32 pc_hint) {
    const u32 base = arg32(c, 0);
    u32 number = 99;
    for (u32 n = 0; n < 10; ++n) {
        const u32 b = n < 3    ? 0x1000'8000 + 0x1000 * n
                      : n == 3 ? 0x1000'B000
                      : n == 4 ? 0x1000'B400
                      : n < 8  ? 0x1000'C000 + 0x400 * (n - 5)
                               : 0x1000'D000 + 0x400 * (n - 8);
        if (base == b) number = n;
    }
    if (number == 99) cpu::hardware_access(pc_hint, base, 4, true);
    Channel ch;
    ch.number = number;
    ch.path = number == 1 ? kPathVif1 : number == 2 ? kPathGif : number == 0 ? kPathVif0 : kPathOther;
    return ch;
}

// A send or receive started on the channel `ch` of a call: the scratchpad channels copy at once, the paths of the GS
// record the transfer (the caller's meaning is not known here), the others stop naming the channel.
void start_transfer(Context& c, const Channel& ch, u32 address, u32 qwc, bool to_memory, bool chain) {
    GraphicsState& g = gfx();
    const u32 sender = sender_of(c);
    const u32 chcr_address = arg32(c, 0);
    if (ch.number == 8 || ch.number == 9) {
        DmacChannel& spr = g.spr[ch.number - 8];
        if (chain) cpu::hardware_access(sender, chcr_address, 4, true);
        spr.madr = address & 0x7FFF'FFF0u;
        spr.qwc = qwc;
        spr.chcr = to_memory ? 0x100 : 0x101;
        spr_start(ch.number - 8, spr, sender, chcr_address);
        return;
    }
    if (ch.path != kPathGif && ch.path != kPathVif1) cpu::hardware_access(sender, chcr_address, 4, true);
    if (to_memory) cpu::hardware_access(sender, chcr_address, 4, false); // a transfer from the GS: not bound here
    // The display set-up's packets (G-GS-DEFAULTS): a 13-quadword register packet and a VIF1 chain, sent once by the driver's
    // open (0x004e1060) before any frame. Their meaning is the GS's start-up state (GsState's defaults hold the values the
    // chain sets, TEXA among them), a clear of the first 1024 x 1024 pixels to transparent black (the render targets start
    // black) and the VU1 start-up (no VU1 code runs): nothing is left to record.
    if (sender == 0x004E'1060 && g.presents == 0 && ((!chain && ch.path == kPathGif && qwc == 13) || (chain && ch.path == kPathVif1))) {
        ++g.display_setup_packets;
        return;
    }
    record_transfer(g, ch.path, address, chain ? 0 : qwc, sender);
    ++g.queue_sends;
}

} // namespace

// sceDmaSend(chan, addr) (0x004fac20): starts a source-chain transfer at the tag `addr`. Returns the CHCR value
// written.
void dma_send_chain(Context& c) {
    const Channel ch = channel_of(c, sender_of(c));
    start_transfer(c, ch, arg32(c, 1), 0, false, true);
    set_result(c, 0x105);
}

// sceDmaSendN(chan, addr, qwc) (0x004fac88): a normal-mode transfer of `qwc` quadwords from memory.
void dma_send_normal(Context& c) {
    const Channel ch = channel_of(c, sender_of(c));
    start_transfer(c, ch, arg32(c, 1), arg32(c, 2), false, false);
    set_result(c, 0x101);
}

// sceDmaRecvN(chan, addr, qwc) (0x004fadc0): a normal-mode transfer to memory (the scratchpad channels only: the
// GS's image readback is sceGsExecStoreImage's).
void dma_recv_normal(Context& c) {
    const Channel ch = channel_of(c, sender_of(c));
    start_transfer(c, ch, arg32(c, 1), arg32(c, 2), true, false);
    set_result(c, 0x100);
}

// sceDmaSync(chan, mode, timeout) (0x004faec0): mode 1 answers whether the channel is busy, any other mode waits for
// it. No transfer is ever pending (the scratchpad copies finish at once and the GS paths are records): 0.
void dma_sync(Context& c) {
    (void)channel_of(c, sender_of(c));
    note_wait(gfx(), 3);
    set_result(c, 0);
}

// ---- libgraph ----

// The scratchpad transfer functions of the Sony library wrapped by the game (0x00580f10, 0x00580fe8, 0x00581070): a
// copy between main memory and the scratchpad through channel 8 or 9, started with a store to the channel's SADR
// through the pointer sceDmaGetChan returns (a register the guest window does not map) and sceDmaRecvN or sceDmaSendN.
// Bound as native copies, completed at once (DESIGN.txt section 3).
namespace {
void spr_copy_now(u32 index, u32 madr, u32 sadr, s32 bytes) {
    DmacChannel& ch = gfx().spr[index];
    ch.madr = madr;
    ch.sadr = sadr & 0x3FF0;
    ch.qwc = static_cast<u32>((bytes < 0 ? bytes + 15 : bytes) >> 4) & 0xFFFF;
    ch.chcr = 0x100 | (index == 1 ? 1u : 0u);
    spr_start(index, ch, 0, index == 0 ? 0x1000D000u : 0x1000D400u);
}
} // namespace

// spr_read(sadr, bytes, address) (0x00580f10): bytes of the scratchpad from `sadr` to main memory at `address`.
void spr_to_memory(Context& c) {
    spr_copy_now(0, arg32(c, 2), arg32(c, 0), static_cast<s32>(arg32(c, 1)));
    set_result(c, 0);
}

// spr_write(address, bytes, sadr) (0x00580fe8): bytes from main memory at `address` to the scratchpad at `sadr`.
void spr_from_memory(Context& c) {
    spr_copy_now(1, arg32(c, 0), arg32(c, 2), static_cast<s32>(arg32(c, 1)));
    set_result(c, 0);
}

// spr_wait(channel) (0x00581070): waits until the channel is idle (sceDmaSync mode 1 with a time limit). It always is.
void spr_wait(Context&) {}

// ---- RenderWare 3.7.0.2's PS2 driver: the device's standard functions, observed ----
//
// The function stays translated (its bookkeeping of the raster and of the GS's memory is what the game's code reads
// back); the native runs first, with the arguments the function was called with, and records what the call means in the
// draw list. The standard function table is at 0x0077f010 (knowledge/renderware.tsv), RwStandardFunc being
// (void* pOut, void* pInOut, RwInt32 n). RwRaster's layout is RenderWare 3's (librw is the format reference): parent
// +0, pixels +4, palette +8, width +0xc, height +0x10, depth +0x14, stride +0x18, type +0x20, flags +0x21, format
// +0x23.

namespace {

constexpr u32 kRasterWidth = 0x0C, kRasterHeight = 0x10, kRasterDepth = 0x14, kRasterPixels = 0x04;
constexpr u32 kRasterExtOffset = kGp - 0x4248;

// The GS pixel format of a RenderWare raster: its palette bits and format nibble (rwRASTERFORMAT1555 0x100, 565 0x200,
// 4444 0x300, LUM8 0x400, 8888 0x500, 888 0x600, 16 0x700, 24 0x800, 32 0x900, 555 0xA00; PAL8 0x2000, PAL4 0x4000)
// as the game's rasters name them in the creation flags (G-RW-FORMAT, UNVERIFIED). Without one the raster's depth says
// (0x004d95f4 to 0x004d966c).
u32 psm_of(u32 flags, u32 depth) {
    if (!(flags & 0x0F00))
        flags |= depth == 32 ? 0x500 : depth == 24 ? 0x600 : depth == 8 ? 0x2100 : depth == 4 ? 0x4100 : 0x100;
    if (flags & 0x4000) return 0x14; // PSMT4 (rwRASTERFORMATPAL4)
    if (flags & 0x2000) return 0x13; // PSMT8 (rwRASTERFORMATPAL8)
    switch ((flags >> 8) & 0xF) {
    case 5:
    case 9: return 0; // 8888, 32: PSMCT32
    case 6:
    case 8: return 1;  // 888, 24: PSMCT24
    default: return 2; // 1555, 565, 4444, 555, 16: PSMCT16
    }
}

GraphicsState::RasterRecord* device_raster(GraphicsState& g, const Context& c) {
    const auto it = g.rasters.find(arg32(c, 1));
    return it == g.rasters.end() ? nullptr : &it->second;
}

} // namespace

// A texture raster the game built without RasterCreate (G-RW-ADOPT). The Atlus sprite code keeps arrays of 0x90-byte
// RwRasters: the first comes from RwRasterCreate, the others it fills in itself (parent = the raster, pixels, palette,
// width, height, depth, stride, type 4 and the format byte), and the driver draws and uploads them like any other. The
// binding therefore takes what RasterCreate would have been told from the raster's own header. Only a texture raster
// that is its own parent, with a size the GS can hold and a depth its format agrees with, is adopted.
GraphicsState::RasterRecord* adopt_raster(GraphicsState& g, u32 raster) {
    if (raster < 0x0010'0000 || !guest_ram_range(raster, 0x24) || (raster & 3) || rd32(raster) != raster) return nullptr;
    const u32 w = rd32(raster + kRasterWidth), h = rd32(raster + kRasterHeight), d = rd32(raster + kRasterDepth);
    const u32 type = rd8(raster + 0x20) & 7, flags = u32{rd8(raster + 0x23)} << 8 | type;
    const u32 psm = psm_of(flags, d);
    const bool depth_ok = psm == 0x14 ? d == 4 : psm == 0x13 ? d == 8 : psm == 2 ? d == 16 : d == 24 || d == 32;
    if (type != 4 || w < 1 || w > 1024 || h < 1 || h > 1024 || !depth_ok) return nullptr;
    GraphicsState::RasterRecord r;
    r.address = raster;
    r.width = w, r.height = h, r.depth = d, r.type = type, r.format = flags, r.psm = psm;
    r.handle = static_cast<Handle>(++g.texture_count);
    Command cmd;
    cmd.op = Cmd::CreateTexture;
    cmd.handle = r.handle;
    cmd.a = std::bit_ceil(w), cmd.b = std::bit_ceil(h), cmd.c = psm, cmd.d = flags;
    cmd.address = raster;
    add_command(g, cmd);
    ++g.current.textures;
    ++g.adopted_rasters;
    return &(g.rasters[raster] = r);
}

// RasterCreate(unused, raster, flags) (0x004db350, standard 4): the core has filled the raster's width, height, depth and
// type before the call. A camera or depth raster is a render target, a texture a texture (camera textures are both).
void rw_raster_create(Context& c) {
    cpu::require_full_tick(0x004db350);
    GraphicsState& g = gfx();
    const u32 flags = arg32(c, 2);
    const u32 raster = arg32(c, 1); // 0x004db370 copies a1 into s4
    if (!raster || !guest_ram_range(raster, 0x24)) return;
    GraphicsState::RasterRecord r;
    r.address = raster;
    r.width = rd32(raster + kRasterWidth);
    r.height = rd32(raster + kRasterHeight);
    r.depth = rd32(raster + kRasterDepth);
    if (r.width > 4096 || r.height > 4096) return;
    r.type = flags & 7; // rwRASTERTYPENORMAL 0, ZBUFFER 1, CAMERA 2, TEXTURE 4, CAMERATEXTURE 5
    r.is_target = r.type == 2 || r.type == 1 || r.type == 5;
    r.format = flags;
    r.psm = psm_of(flags, r.depth);
    ++g.rw_creates;
    Command cmd;
    cmd.a = r.width, cmd.b = r.height, cmd.c = r.psm, cmd.d = flags;
    if (r.type == 4) { // a texture raster lives in the GS at the next powers of two (the game's texture coordinates assume them)
        cmd.a = std::bit_ceil(std::max(r.width, 1u)), cmd.b = std::bit_ceil(std::max(r.height, 1u));
    }
    if (r.type == 2 || r.type == 1 || r.type == 5) { // camera, depth buffer, camera texture
        cmd.op = Cmd::CreateTarget;
        cmd.prim = r.type == 1 ? 1 : 0;
        cmd.d = kNoBase;
        r.handle = static_cast<Handle>(g.targets.size() + 1);
        TargetRecord t;
        t.handle = r.handle, t.base = kNoBase, t.width = r.width, t.height = r.height, t.format = r.psm,
        t.depth = r.type == 1;
        g.targets.push_back(t);
        ++g.current.targets;
    } else {
        cmd.op = Cmd::CreateTexture;
        r.handle = static_cast<Handle>(++g.texture_count);
        ++g.current.textures;
    }
    cmd.handle = r.handle;
    cmd.address = raster;
    add_command(g, cmd);
    g.rasters[raster] = r;
    if (g.rw_create_samples.size() < 8) g.rw_create_samples.push_back(r);
}

// RasterDestroy(unused, raster) (0x004dd2e0, standard 5).
void rw_raster_destroy(Context& c) {
    GraphicsState& g = gfx();
    if (!cpu::g_frame_fraction) ++g.rw_destroys;
    const auto it = g.rasters.find(arg32(c, 1)); // 0x004dd2f4 copies a1 into s1
    if (it == g.rasters.end()) return;
    if (g.rw_texture_raster == it->first) {
        g.rw_texture_raster = 0;
        g.rw_state.clear_texture();
    }
    // A display step rolls back the guest free and the current binding. Keep the
    // matching native handles until the real free. Reuse still requires RasterCreate.
    if (cpu::g_frame_fraction) return;
    Command cmd;
    cmd.op = Cmd::Destroy;
    cmd.handle = it->second.handle;
    cmd.prim = static_cast<u8>(it->second.is_target ? graphics::Kind::Target : graphics::Kind::Texture);
    add_command(g, cmd);
    if (it->second.palette) {
        cmd.handle = it->second.palette;
        cmd.prim = static_cast<u8>(graphics::Kind::Palette);
        add_command(g, cmd);
    }
    g.rasters.erase(it);
}

// RasterLock(&pixels, raster, mode | level << 8) (0x004de0a0, standard 0xf).
void rw_raster_lock(Context& c) {
    GraphicsState& g = gfx();
    GraphicsState::RasterRecord* r = device_raster(g, c);
    if (cpu::g_frame_fraction) {
        if (!r || r->is_target || r->lock_mode) cpu::require_full_tick(0x004de0a0);
        FrameRate::write_lock(r->address, arg32(c, 2));
        return;
    }
    ++g.rw_locks;
    if (!r) return;
    r->lock_mode = arg32(c, 2);
    // A CPU-backed texture lock needs no transfer. The translated driver requests
    // each actual camera read at sceGsSetStoreImage / sceGsExecStoreImage below.
}

// A diagnostic for whoever binds a texture path: with P3FES_DUMP_UPLOADS=<dir> the first 80 raster uploads are written as
// PNGs (indexed formats as grey levels, 16-bit as 1555), named by their order, size and pixel format.
void dump_upload(const char* label, u32 handle, u32 w, u32 h, u32 psm, const u8* data, size_t bytes) {
    static const char* dir = std::getenv("P3FES_DUMP_UPLOADS");
    static const char* from = std::getenv("P3FES_DUMP_FROM_PRESENT"); // start after this present
    static int count = 0;
    if (!dir || count >= 80 || !w || !h) return;
    if (from && gfx().presents < std::strtoull(from, nullptr, 10)) return;
    std::vector<u8> rgba(size_t{w} * h * 4, 255);
    for (size_t i = 0; i < size_t{w} * h; ++i) {
        u8 r = 0, g = 0, b = 0, a = 255;
        if (psm == 0 && i * 4 + 4 <= bytes) r = data[i * 4], g = data[i * 4 + 1], b = data[i * 4 + 2], a = 255;
        else if (psm == 1 && i * 3 + 3 <= bytes) r = data[i * 3], g = data[i * 3 + 1], b = data[i * 3 + 2];
        else if (psm == 0x13 && i < bytes) r = g = b = data[i];
        else if (psm == 0x14 && i / 2 < bytes) r = g = b = static_cast<u8>((((i & 1) ? data[i / 2] >> 4 : data[i / 2]) & 15) * 17);
        else if (psm == 2 && i * 2 + 2 <= bytes) {
            const u16 v = static_cast<u16>(data[i * 2] | data[i * 2 + 1] << 8);
            r = static_cast<u8>((v & 31) << 3), g = static_cast<u8>(((v >> 5) & 31) << 3), b = static_cast<u8>(((v >> 10) & 31) << 3);
        }
        rgba[i * 4] = r, rgba[i * 4 + 1] = g, rgba[i * 4 + 2] = b, rgba[i * 4 + 3] = a;
    }
    std::string why;
    fs::create_directories(dir);
    write_file(fs::path(dir) / std::format("up_{:03}.bin", count), std::span<const u8>(data, bytes));
    render::write_png(fs::path(dir) / std::format("up_{:03}_{}_h{}_{}x{}_psm{:x}.png", count++, label, handle, w, h, psm), w,
                      h, rgba.data(), why);
}

// ---- R-REINTERPRET-T4 and -T8 (step 5, text): the PS2 driver's 4-bit and 8-bit rasters ----
//
// The driver uploads such a raster's pixels as a 16-bit (PSMT4) or 32-bit (PSMT8) image of half the width and height
// (0x004efa00 with the raster extension's flags at +0x36: bit 2 and a PSMT4 format, bit 1 and a PSMT8 format; a raster
// whose pixels were read from a file has the same upload as a packet chain at +0x24) and samples it as PSMT4 or PSMT8, so
// the pixel buffer holds the GS's own order (the font code at 0x003b3f90 writes glyphs through a table of that order).
// There is no GS memory: the pixels are converted once, here, to the linear texels the renderer samples
// (render/gs_layout.h). Only raw pixels are in that order: a raster locked with rwRASTERLOCKRAW (mode & 8, the font code) or
// uploaded without a write unlock; a plain write lock gives linear pixels that the driver itself converts afterwards.
namespace {
// True when the driver's extension says the raster's pixels are in the GS's own order (see above).
bool gs_ordered(const GraphicsState::RasterRecord& r) {
    if (r.psm != 0x13 && r.psm != 0x14) return false;
    const u32 ext = r.address + rd32(kRasterExtOffset);
    if (!guest_ram_range(ext, 0x37)) return false;
    const u32 flags = rd8(ext + 0x36), format = (rd32(ext + 8) >> 20) & 0x3F;
    return format == r.psm && (flags & (r.psm == 0x14 ? 4u : 2u));
}
u8 raster_levels(const GraphicsState::RasterRecord& r, u32 ext) {
    if (!(rd8(r.address + 0x23) & 0x80)) return 1;
    return static_cast<u8>(1 + std::min<u32>(6, rd8(ext + 0x16) >> 2)); // RASTERGETMIPLEVELS, 0x004df0e0
}

struct RasterLevel {
    u32 width, height;
    size_t bytes;
};

RasterLevel raster_level(const GraphicsState::RasterRecord& r, u32 level, bool padded, bool swizzled) {
    u32 w = std::max(1u, r.width >> level), h = std::max(1u, r.height >> level);
    // Native raster storage has the minimum rectangle returned by 0x004db200, including for small mips.
    if (padded) {
        const bool indexed = r.psm == 0x13 || r.psm == 0x14;
        u32 min_width = indexed || r.psm == 1 ? 8 : r.psm == 2 ? 4 : 2;
        if (swizzled) min_width = r.psm == 0x14 ? 32 : 16;
        w = std::max(w, min_width);
        h = std::max(h, swizzled ? 4u : 1u);
    }
    const u32 bits = r.psm == 0x14 ? 4 : r.psm == 0x13 ? 8 : r.psm == 1 ? 24 : r.psm == 2 ? 16 : 32;
    return {w, h, (size_t{w} * h * bits + 7) / 8};
}

void upload_raster_level(GraphicsState& g, GraphicsState::RasterRecord& r, u32 level,
                         RasterLevel layout, u32 pixels, bool swizzled) {
    Command cmd;
    cmd.op = Cmd::Upload;
    cmd.prim = static_cast<u8>(r.is_target ? graphics::Kind::Target : graphics::Kind::Texture);
    cmd.handle = r.handle;
    cmd.count = static_cast<u16>(level);
    cmd.c = layout.width, cmd.d = layout.height;
    cmd.reserved = r.psm;
    if (swizzled) {
        thread_local std::vector<u8> linear;
        render::gs_layout::unswizzle(r.psm, layout.width, layout.height, guest_ptr(pixels), layout.bytes, linear);
        ++g.reinterpreted_uploads;
        cmd.address = g.list.add_pixels(linear.data(), linear.size());
    } else {
        cmd.address = g.list.add_pixels(guest_ptr(pixels), layout.bytes);
    }
    add_command(g, cmd);
    r.available_levels |= static_cast<u8>(1u << level);
    ++g.current.uploads;
}
} // namespace

// RasterUnlock(0, raster, 0) (0x004dece0, standard 0x10): a raster locked for writing is uploaded to the GS. The pixels
// are copied into the draw list's pool now (the guest may reuse its buffer before the renderer draws). A raster's pixel
// data is the RwRaster's pixels pointer at +4: width x height texels of the raster's depth, rows packed (G-RW-LOCK).
void rw_raster_unlock(Context& c) {
    GraphicsState& g = gfx();
    if (!cpu::g_frame_fraction) ++g.rw_unlocks;
    GraphicsState::RasterRecord* r = device_raster(g, c);
    if (!r) return;
    const u32 mode = cpu::g_frame_fraction ? FrameRate::write_unlock(r->address) : r->lock_mode;
    if (mode & 1) { // rwRASTERLOCKWRITE
        const u32 pixels = rd32(r->address + kRasterPixels);
        const u32 level = (mode >> 8) & 255;
        if (level < r->pixel_hash.size() && r->width && r->height) {
            const bool ordered = gs_ordered(*r);
            const u32 ext = r->address + rd32(kRasterExtOffset);
            const auto layout = raster_level(*r, level, !r->is_target && (rd8(ext + 0x36) & 1), ordered);
            if (pixels && guest_ram_range(pixels, layout.bytes)) {
                const bool raw = (mode & 8) && ordered;
                upload_raster_level(g, *r, level, layout, pixels, raw);
                if (!r->is_target) r->pixel_hash[level] = hash_wide(guest_ptr(pixels), layout.bytes, raw);
                dump_upload(std::format("unlock_d{}_f{:x}", r->depth, r->format).c_str(), r->handle,
                            layout.width, layout.height, r->psm, guest_ptr(pixels), layout.bytes);
            }
        }
    }
    if (!cpu::g_frame_fraction) r->lock_mode = 0;
}

// RasterLockPalette(&palette, raster, mode) (0x004def10, standard 23) and RasterUnlockPalette(0, raster, 0)
// (0x004defd0, standard 24): a PAL8 or PAL4 raster's palette is RwRGBA entries (the pointer at +8), 256 or 16 of them;
// the unlock uploads them as the raster's CLUT. The driver copies the entries verbatim (0x004f0c70 moves the bytes from the
// pointer at +8 into its packet), including alpha values above the GS factor 1.0 (0x80).
void rw_raster_lock_palette(Context&) {}

namespace {
// A 256-entry palette is in the GS's order wherever it is read, CSM1 (entries 8 to 15 and 16 to 23 swapped in each 32):
// the driver only copies it, and TEX0 never asks for another order (G-RW-PAL-CSM1). The renderer un-swizzles it.
void record_palette(GraphicsState& g, GraphicsState::RasterRecord* r) {
    if (!r || (r->psm != 0x14 && r->psm != 0x13)) return;
    const u32 entries = r->psm == 0x14 ? 16 : 256;
    const u32 palette = rd32(r->address + 8);
    if (!palette || !guest_ram_range(palette, entries * 4)) return;
    if (!r->palette) {
        r->palette = static_cast<Handle>(++g.palette_count);
        Command make;
        make.op = Cmd::CreatePalette;
        make.handle = r->palette;
        make.a = entries, make.c = 0;
        add_command(g, make);
        ++g.current.palettes;
        // The raster may already be the current texture (its palette is made at its first upload, which can follow the
        // render state set): the draws from now on use the palette.
        if (g.rw_texture_raster == r->address) g.rw_state.palette = r->palette;
    }
    const u32 layout = entries == 256 ? graphics::kCsm1 : 0;
    {
        // The entries are hashed where they are and copied into the list only when they changed.
        const u64 h = hash_wide(guest_ptr(palette), entries * size_t{4}, layout);
        if (h == r->palette_hash && r->palette) return;
        r->palette_hash = h;
    }
    Command up;
    up.op = Cmd::Upload;
    up.handle = r->palette;
    up.prim = static_cast<u8>(graphics::Kind::Palette);
    up.c = entries, up.d = 1;
    up.reserved = layout;
    up.address = g.list.add_pixels(guest_ptr(palette), entries * size_t{4});
    add_command(g, up);
    ++g.current.uploads;
}
} // namespace

void rw_raster_unlock_palette(Context& c) {
    GraphicsState& g = gfx();
    record_palette(g, device_raster(g, c));
}

// The RenderWare driver's raster upload to GS memory (0x004efa00, (raster, GS address)): called by the residency functions
// (0x004f1780 and 0x004f02e0, translated: their cache of GS pages is guest state) the first time a raster is used. There is no
// GS memory here: the native records an Upload of the raster's pixels (and its palette) when they changed since the last one
// (a wide hash of the bytes, common/fast_hash.h; G-RW-RESIDENT, UNVERIFIED that no guest write bypasses the residency call).

void record_raster_residency(GraphicsState& g, GraphicsState::RasterRecord& r) {
    if (r.is_target) return;
    u32 pixels = rd32(r.address + kRasterPixels);
    if (pixels && r.width && r.height) {
        const u32 ext = r.address + rd32(kRasterExtOffset);
        const u8 levels = raster_levels(r, ext);
        const bool padded = (rd8(ext + 0x36) & 1) != 0, swizzled = gs_ordered(r);
        for (u32 level = 0; level < levels; ++level) {
            const auto layout = raster_level(r, level, padded, swizzled);
            // Since the last unlock the guest may have changed the bytes or
            // converted the level to GS order in place (0x004dedd4, 0x004deed8).
            if (!guest_ram_range(pixels, layout.bytes)) return;
            const u64 hash = hash_wide(guest_ptr(pixels), layout.bytes, swizzled);
            if (!(r.available_levels & (1u << level)) || hash != r.pixel_hash[level]) {
                upload_raster_level(g, r, level, layout, pixels, swizzled);
                r.pixel_hash[level] = hash;
                ++g.resident_uploads;
                dump_upload("resident", r.handle, layout.width, layout.height, r.psm, guest_ptr(pixels), layout.bytes);
            }
            // RASTERLOCK advances past the aligned texels and the next native level's 0x50-byte header.
            pixels = (pixels + static_cast<u32>(layout.bytes) + 15) & ~15u;
            if (padded) pixels += 0x50;
        }
    }
    if (r.psm == 0x13 || r.psm == 0x14) record_palette(g, &r);
}


void rw_raster_resident(Context& c) {
    GraphicsState& g = gfx();
    set_result(c, 1);
    const u32 raster = arg32(c, 0);
    const auto it = g.rasters.find(raster);
    auto* r = it != g.rasters.end() ? &it->second : adopt_raster(g, raster);
    if (r) record_raster_residency(g, *r);
}

namespace {
void set_texture_clamp(graphics::GsState& s, u64 clamp) {
    s.wrap_s = clamp & 3;
    s.wrap_t = (clamp >> 2) & 3;
    for (u32 i = 0; i < 4; ++i) s.region[i] = (clamp >> (4 + 10 * i)) & 0x3FF;
}
} // namespace

// The state a RenderWare draw uses: the draw environment's (frame, scissor, tests) with RenderWare's render states
// (texture, addressing, filter, blend, fog, depth test and write) on top, drawn into the camera's targets.
graphics::GsState rw_draw_state(GraphicsState& g) {
    graphics::GsState s = g.state;
    const graphics::GsState& r = g.rw_state;
    if (g.camera.active && g.camera.frame) {
        s.frame = g.camera.frame;
        s.depth = g.camera.depth;
    }
    s.textured = r.textured, s.texture = r.texture, s.palette = r.palette, s.texture_is_target = r.texture_is_target;
    s.target_texture_psm = r.target_texture_psm;
    s.target_texture_pitch = r.target_texture_pitch;
    s.target_texture_size[0] = r.target_texture_size[0], s.target_texture_size[1] = r.target_texture_size[1];
    s.bilinear = r.bilinear;
    s.mip_levels = r.mip_levels, s.mip_filter = r.mip_filter;
    s.lod_bias = r.lod_bias, s.lod_scale = r.lod_scale;
    // CLAMP_1 is the driver's image: the setter ignores mirror and border (the sprite helper asks for border), and
    // the PS2All bridges put their material's addressing there. A screen effect sends its own past it (G-RW-CLAMP).
    if (r.clamp_override) {
        s.wrap_s = r.wrap_s, s.wrap_t = r.wrap_t;
        std::copy_n(r.region, 4, s.region);
    } else {
        set_texture_clamp(s, rd64(kRwClamp));
    }
    s.blend = r.blend, s.blend_a = r.blend_a, s.blend_b = r.blend_b, s.blend_c = r.blend_c, s.blend_d = r.blend_d;
    s.blend_fix = r.blend_fix;
    s.fog = r.fog;
    std::memcpy(s.fog_colour, r.fog_colour, sizeof s.fog_colour);
    s.function = r.function, s.tcc = r.tcc, s.gouraud = r.gouraud;
    // The blend and the alpha test are what the driver's own register images hold when the draw is made (G-RW-BLEND):
    // fpRenderStateSet keeps PRIM at gp - 0x4f30 (ABE, bit 6: VERTEXALPHAENABLE or a texture raster whose format is
    // not 888), ALPHA_1 at gp - 0x4288 (from its 6 x 6 table at 0x0077ef80 by SRCBLEND and DESTBLEND; -1 for a pair the
    // GS has no form for, which leaves the register as it was) and TEST_1 at gp - 0x42b0 (ATE follows the texture's
    // alpha, ALPHATESTFUNCTION and ALPHATESTFUNCTIONREF set ATST, AREF and AFAIL KEEP). Reading them is exact by
    // construction: the translated setter has run for every state the game set.
    const u64 prim = rd64(kRwPrim), alpha = rd64(kRwAlpha), test = rd64(kRwTest);
    s.blend = ((prim >> 6) & 1) != 0;
    if (alpha != ~0ull) {
        g.rw_alpha_last = alpha;
        g.rw_alpha_seen = true;
    }
    if (g.rw_alpha_seen) {
        const u64 a = g.rw_alpha_last;
        s.blend_a = a & 3, s.blend_b = (a >> 2) & 3, s.blend_c = (a >> 4) & 3, s.blend_d = (a >> 6) & 3;
        s.blend_fix = static_cast<u8>(a >> 32);
    }
    // The setter selects GEQUAL or ALWAYS in TEST_1 and independently masks
    // writes in ZBUF_1. The field shadow also sets DATE and DATM directly.
    s.set_tests(test);
    s.depth_mask = (rd64(kGp - 0x42C0) >> 32) & 1;
    return s;
}

graphics::GsState rw_mesh_state(GraphicsState& g) {
    graphics::GsState s = rw_draw_state(g);
    // The PS2All and Im3D bridges read the driver's current rwCULLMODE (0x004a1140 and 0x004a29d4).
    switch (rd32(kGp - 0x4244)) {
    case 2: s.mesh_cull = graphics::MeshCull::Back; break;
    case 3: s.mesh_cull = graphics::MeshCull::Front; break;
    default: break; // rwCULLMODECULLNONE (1), or the driver has not been opened
    }
    return s;
}

namespace {
// Title and battle controls keep their Im2D vertices between draws. Sample
// the same control's attributes before the driver quantizes its colour.
// A different atlas location or projection means the record was repurposed.
void sample_control_vertex(u32 p, graphics::Vertex& v, bool title_logo) {
    const u32 task = rd32(kGp - 0x4c68);
    if (!task) return;
    const u32 function = rd32(task + 0x34);
    if (function != 0x001fdac0 && function != 0x00265e30) return;
    for (u32 offset : {8u, 0x10u, 0x14u, 0x18u})
        if (FrameRate::previous_word(p + offset) != rd32(p + offset)) return;

    const auto sample = [p](float& value, u32 offset, float fraction = cpu::g_frame_fraction) {
        const float start = std::bit_cast<float>(FrameRate::previous_word(p + offset));
        value = start + (value - start) * fraction;
    };
    // The title logo has its own whole-tick slide. Its vertices reset to the
    // small logo while hidden. Finish the fade on the last visible geometry.
    if (function == 0x001fdac0 || title_logo) {
        const float position_fraction = title_logo && v.a == 0 ? 0.f : cpu::g_frame_fraction;
        sample(v.x, 0, position_fraction);
        sample(v.y, 4, position_fraction);
    }
    sample(v.r, 0x20);
    sample(v.g, 0x24);
    sample(v.b, 0x28);
    sample(v.a, 0x2c);
}

// One RwIm2DVertex of the PS2 driver (0x40 bytes) as a draw-list vertex.
graphics::Vertex im2d_vertex(u32 p, bool title_logo = false) {
    // The driver's two colour vectors (0x004ec1d8) and the VU's MUL and FTOI0.
    constexpr float kAlphaScale = std::bit_cast<float>(0x3F008312u);
    const float rgb_scale = (rd64(kRwPrim) & 0x10) ? kAlphaScale : std::bit_cast<float>(0x3F800149u);
    graphics::Vertex o;
    o.x = guest_read<float>(p), o.y = guest_read<float>(p + 4), o.z = guest_read<float>(p + 8);
    // Both Im2D programs send (u*q, v*q, q) to the GS (MULz.xy at 0x005cda08 and 0x005cd660).
    const u32 q = rd32(p + 0x18);
    o.w = std::bit_cast<float>(q);
    o.u = std::bit_cast<float>(cpu::fpu::mul_v(rd32(p + 0x10), q));
    o.v = std::bit_cast<float>(cpu::fpu::mul_v(rd32(p + 0x14), q));
    o.r = guest_read<float>(p + 0x20);
    o.g = guest_read<float>(p + 0x24);
    o.b = guest_read<float>(p + 0x28);
    o.a = guest_read<float>(p + 0x2c);
    o.fog = 255.0f; // no fog, as the programs without FOGENABLE send it (G-IM2D-FOG)
    if (cpu::g_frame_fraction && cpu::g_frame_fraction < 1.f) sample_control_vertex(p, o, title_logo);
    o.r = std::trunc(o.r * rgb_scale);
    o.g = std::trunc(o.g * rgb_scale);
    o.b = std::trunc(o.b * rgb_scale);
    o.a = std::trunc(o.a * kAlphaScale);
    return o;
}
void im2d_draw(GraphicsState& g, graphics::Prim prim, const std::vector<graphics::Vertex>& v, bool scene_sample = false) {
    if (v.empty() || v.size() > 0xFFFF) return;
    auto state = rw_draw_state(g);
    if (scene_sample && state.texture_is_target && state.frame) {
        state.texture = state.frame;
        state.scene_sample = true;
    }
    g.list.set_state(state);
    g.list.draw(prim, v.data(), static_cast<u16>(v.size()));
    ++g.im2d_draws;
}
constexpr graphics::Prim kIm2dPrims[6] = {graphics::Prim::Point,     graphics::Prim::Line,          graphics::Prim::LineStrip,
                                          graphics::Prim::Triangle,  graphics::Prim::TriangleStrip, graphics::Prim::TriangleFan};

// Command menus (G-WIDE). Several panels share the same sprite and text helpers.
// Follow their saved return addresses to the panel, before applying its animation.
u32 command_draw_site(const Context& c, u32 sender) {
    const u32 sp = static_cast<u32>(c.gpr[29].lo);
    if (sender == 0x0011'27D0) {
        const u32 ret = rd32(sp + 0x50);
        // The two sprite wrappers save their caller above the 0x220-byte frame.
        if (ret == 0x0011'5A4C) return rd32(sp + 0x250);
        if (ret == 0x0011'5B38) return rd32(sp + 0x260);
        return ret;
    }
    if (sender == 0x0011'3A30) return rd32(sp + 0x80); // solid rectangle, including HP and SP masks
    if (sender == 0x0011'40D0) return rd32(sp + 0x90); // card or portrait
    if (sender == 0x003B'38F0 && rd32(sp + 0x70) == 0x003B'1514) {
        const u32 text = rd32(sp + 0x240);
        if (text == 0x003B'3558) return rd32(sp + 0x2D0); // label
        if (text == 0x003B'1344 && rd32(sp + 0x250) == 0x003A'56A8 && rd32(sp + 0x2F0) == 0x003C'81EC)
            return rd32(sp + 0x3B0); // paragraph
    }
    return sender;
}

graphics::DrawSpace command_space(const Context& c, u32 task, u32 function, u32 sender, float& origin) {
    using enum graphics::DrawSpace;
    // The character and Persona cards slide between Command and Status as units,
    // including their gauges, masks and glyphs.
    if (function == 0x0012'1FF0 || function == 0x0012'2940) return Left;
    if (function == 0x0012'30C0) return Projected; // scrolling STATUS lettering

    // 0x001127d0 keeps the sprite in s1. The two button sheets are shared by
    // the whole menu, including prompts that start off the opposite edge.
    const u32 sprite = sender == 0x0011'27D0 ? static_cast<u32>(c.gpr[17].lo) : 0;
    const u32 sheet = sprite ? rd32(sprite + 8) : 0;
    const auto uses = [sheet](u32 slot) { return sheet && sheet == rd32(slot); };
    const bool button = uses(0x0083'3BA0) || uses(0x0083'3BA4);
    const u32 site = command_draw_site(c, sender);
    const auto in = [site](u32 first, u32 last) { return first <= site && site <= last; };
    switch (function) {
    case 0x0011'B420: // Command
        if (sender == 0x0011'4450) return Centered; // both halves of the Persona
        return button || in(0x0011'C880, 0x0011'E370) ? Right : Left;
    case 0x0016'0800: // Skill
        if (sender == 0x0011'4450) return Centered;
        if (in(0x0015'D8E0, 0x0015'DA68)) return Projected;
        // Keep the party and target selector separate from the skill list and costs.
        if (button || site == 0x0015'FD18) return Right;
        return in(0x0015'FA90, 0x0016'07F4) ? Left : Right;
    case 0x0014'C5C0: { // Item
        if (sender == 0x0011'4450) return Centered; // Persona during entry
        if (in(0x0013'BCE0, 0x0013'BE44)) return Projected;
        if (in(0x0014'5784, 0x0014'655C) || site == 0x0014'8A88) return Left; // party
        // Switch sits beside the split. The other buttons sit at the right edge.
        if ((button && site != 0x0014'6664) || site == 0x0014'C498 || uses(0x0083'3B78)) return Right;
        // Both pages draw during a tab change. Follow the extra wrapper for
        // unselected icons and descriptions back to the list that owns them.
        const u32 sp = static_cast<u32>(c.gpr[29].lo);
        u32 list = site;
        if (site == 0x0011'5C40) list = rd32(sp + 0x280);
        if (site == 0x003C'7E40) list = rd32(sp + 0x410);
        // The two Maestro panels meet between the heading and the tabs, and
        // between item names and stats. Project that split for the whole page.
        if (in(0x0014'5520, 0x0014'6708) || (0x0014'06D0 <= list && list < 0x0014'0E28)) {
            // Use moves the heading and split together when choosing a target.
            const u32 title = rd32(rd32(task + 0x3C) + 0xBC);
            origin = guest_read<float>(title + 0x38) + 180.0f;
        } else {
            origin = 386.0f; // Equip and Key share the same split
        }
        return Projected;
    }
    case 0x0012'C430: // Equip
        if (in(0x0012'DDC0, 0x0012'DF4C)) return Projected;
        if (in(0x0012'F5CC, 0x0012'F610) || in(0x0013'0D18, 0x0013'0D5C)) return Left;
        if (button || site == 0x0012'F594 || site == 0x0013'0C2C) return Right;
        return Centered;
    case 0x0013'11D0: // Persona list and details
        if (in(0x0013'3EC8, 0x0013'3F40)) return Projected;
        if (site == 0x0013'47DC) return Centered; // title between the shoulder buttons
        return button || sender == 0x0011'4450 || site == 0x0013'3FC4 || site == 0x0013'47B0 ? Right : Left;
    case 0x0012'69A0: // social attributes and their background
        return sender == 0x0012'6710 ? Right : Left;
    case 0x0012'5D70: // character status
        if (sender == 0x0011'4450) return Centered;
        return button || uses(0x0083'3B78) ? Right : Left;
    case 0x0012'7C00: // Persona status
        return button || sender == 0x0011'4450 ? Right : Left;
    case 0x003C'A660: { // Persona status behind the level-up results
        const u32 status = rd32(task + 0x3C);
        if (rd32(status + 0xE4) != 0x003C'D0B0) return Layout;
        if (sender == 0x0011'4450) return Right;
        const u32 id = sprite ? rd32(sprite + 0x0C) : 0;
        if (uses(status + 0xD4)) {
            if (id <= 1) return Centered; // title halves
            return id == 2 ? Left : Right; // shoulder buttons and prompts
        }
        if (uses(status + 0xD0)) {
            if (id == 2) return Layout; // full-screen dim
            if (id == 22) return Right; // alternate right shoulder button
        }
        return Left; // sheet, including the labels for the bars drawn by 0x00278550
    }
    case 0x0013'55C0: // Social Link
        if (uses(0x0083'3B48)) {
            const u32 id = rd32(sprite + 0x0C);
            return id >= 8 && id <= 12 ? Right : Left; // scrollbar within the list sheet
        }
        if (button || uses(0x0083'3B40) || in(0x0013'A2E0, 0x0013'A388) || in(0x0013'AB3C, 0x0013'AF88))
            return Right; // scrolling artwork, portrait and biography
        return Left;
    case 0x0014'F7D0: // System
        if (button) return Right;
        if (sender == 0x0011'40D0) return Left; // vertical background
        if (in(0x0015'4970, 0x0015'4F6C)) return site == 0x0015'4DEC ? Left : Right;
        // Dictionary and Fusion Spells each draw the left list, then the right
        // description and its scrollbar, then the help text below the list.
        if (in(0x0015'5070, 0x0015'570C)) return in(0x0015'5358, 0x0015'55FC) ? Right : Left;
        if (in(0x0015'6240, 0x0015'6E80)) return in(0x0015'6810, 0x0015'6D5C) ? Right : Left;
        if (in(0x0015'5FB0, 0x0015'5FF4)) return Right; // Config prompt
        if (site == 0x0015'6038 || in(0x0015'9804, 0x0015'9848) || in(0x0015'B1F0, 0x0015'B234)) return Left;
        return Centered; // calendar, quest table and configuration
    default: return Layout;
    }
}

// The command row fades out over the incoming list. Neither the overlap nor the extent
// of the visible text tells us which part of the menu owns a sprite (G-WIDE).
graphics::DrawSpace shop_space(const Context& c, u32 panel) {
    using enum graphics::DrawSpace;
    const u32 menu = rd32(kGp - 0x4668);
    const u32 shop = rd32(rd32(menu + 0x24) + 0x0C);
    const u32 layout = rd32(shop);
    if (layout > 4) return Controls; // other facilities, including the full-screen menu at 0x0040cad0
    if (rd32(shop + 8) & 0x20) {
        // The foreground pass draws the button prompts and, in the exchange, floating
        // decorations. Only the latter use the rotated sprite helper (0x003e60e8).
        // 0x001127d0 saves its return address at sp + 0x50.
        const u32 sp = static_cast<u32>(c.gpr[29].lo);
        return layout == 4 && rd32(sp + 0x50) == 0x0040'E8E0 ? Left : Right;
    }
    switch (panel) {
    case 0x003E'96F0: // command row
        if (layout == 3) return Left;
        return layout == 2 || layout == 4 ? Right : Centered;
    case 0x003E'A4D0: // Buy
    case 0x003E'AC40: // Sell
    case 0x003E'BFE0: // exchange
        return Centered;
    case 0x003E'E920: return Right; // cash
    case 0x003E'F2B0: {
        // s6 points to the banner and label sprite IDs. Use the label's authored
        // position for the whole banner, before the five-tick slide is added.
        const u32 label = guest_read<u16>(static_cast<u32>(c.gpr[22].lo) + 2);
        const u32 sprites = rd32(rd32(kGp - 0x4650) + 0x0C);
        const s16 x = guest_read<s16>(sprites + label * 8 + 4);
        constexpr int width = 640;
        if (x <= width / 8) return Left;
        return x >= width / 2 ? Right : Centered;
    }
    case 0x003E'FCA0: // logo and animated artwork, including the exchange list's frame
        if (layout == 4) return Centered;
        return layout == 3 ? Right : Left;
    default: return Controls;
    }
}
} // namespace

// 0x003c5760 visits each panel in draw order. Its callback owns all the sprites it draws,
// including text and numbers drawn through shared helpers (G-WIDE).
void game_menu_draw(Context& c) {
    GraphicsState& g = gfx();
    if (!g.widescreen) return;
    g.menu_draw = rd32(rd32(arg32(c, 1) + 0x14) + 0x24);
    // The fan and the folding card share a panel. The fusion list draws its own
    // headings and rows inside a second panel.
    using enum graphics::DrawSpace;
    g.velvet_space = g.menu_draw == 0x003D'3B00 || g.menu_draw == 0x003D'4C80 ? Centered : Layout;
}

// The room draws two passes of the same animation list around the menu panels.
// The switch at 0x003d1e48 picks the artwork before applying the slide and fade.
void game_velvet_draw(Context& c) {
    GraphicsState& g = gfx();
    if (!g.widescreen) return;
    using enum graphics::DrawSpace;
    switch (rd32(arg32(c, 1) + 0x10)) {
    case 0: g.velvet_space = Backdrop; break; // blurred room and dim
    case 2: g.velvet_space = Left; break;     // Velvet Room label
    default: g.velvet_space = Right; break;   // portrait, question and button prompts
    }
}

// 0x003db650 draws one animated part of the fusion menu. The selected cards
// belong to the instruction above them, even when their names touch the player panel.
void game_fusion_draw(Context& c) {
    GraphicsState& g = gfx();
    if (!g.widescreen) return;
    using enum graphics::DrawSpace;
    const u32 part = rd32(arg32(c, 1) + 0x10);
    if (part == 12) g.velvet_space = Right; // validity key and player
    else if (part >= 15 && part <= 21) g.velvet_space = Left;
    else g.velvet_space = Centered; // column headings and markers
}

// The row walk at 0x003c4e70 runs between the two passes of fusion decorations.
void game_menu_rows(Context&) {
    GraphicsState& g = gfx();
    if (g.widescreen && g.menu_draw == 0x003D'4C80) g.velvet_space = graphics::DrawSpace::Centered;
}

// RwIm2DRenderPrimitive (0x004edba0, the device's Im2D slot 8): (primitive type, vertices, count). The primitive types are
// RenderWare's (1 line list, 2 polyline, 3 triangle list, 4 strip, 5 fan) and the vertices RwIm2DVertex of the PS2 driver:
// 0x40 bytes, x, y and z at +0, +4 and +8, u and v at +0x10 and +0x14, the colour as four floats of 0 to 255 at +0x20. The
// original dispatches through the table at 0x0077f1b0. The native records a Draw with the same vertex colours.
void rw_im2d_render_primitive(Context& c) {
    GraphicsState& g = gfx();
    const u32 type = arg32(c, 0), vertices = arg32(c, 1), count = std::min<u32>(arg32(c, 2), 0xFFFF);
    set_result(c, 1);
    if (type < 1 || type > 5 || count == 0 || !vertices) return;
    std::vector<graphics::Vertex> v(count);
    for (u32 i = 0; i < count; ++i) v[i] = im2d_vertex(vertices + 0x40 * i);
    // A diagnostic: P3FES_IM2D_AT=<present> prints that present's Im2D draws with their caller and the driver's register
    // images (PRIM, ALPHA_1, TEST_1).
    if (static const char* at = std::getenv("P3FES_IM2D_AT"); at && g.presents == std::strtoull(at, nullptr, 10))
        std::fputs(std::format("im2d type {} count {} ra {:08x} frame {} prim {:x} alpha {:x} test {:x} rgba0 {:.0f} {:.0f} {:.0f} {:.0f} rgba_last {:.0f} {:.0f} {:.0f} {:.0f}\n",
                               type, count, static_cast<u32>(c.gpr[31].lo), g.camera.frame, rd64(kRwPrim), rd64(kRwAlpha),
                               rd64(kRwTest), v[0].r, v[0].g, v[0].b, v[0].a, v[count - 1].r, v[count - 1].g, v[count - 1].b,
                               v[count - 1].a).c_str(), stderr);
    im2d_draw(g, kIm2dPrims[type], v);
    if (!g.widescreen || type != 4 || count != 4) return;
    Command& draw = g.list.commands.back();
    // The movie manager draws the same strip even on ticks without a new upload (M-DRAW).
    const u32 sender = sender_of(c);
    if (sender == 0x0010'A860) {
        draw.b = u32(graphics::DrawSpace::Movie);
        return;
    }
    // The sprite helpers serve many widgets. The active task set by 0x00193ec0 identifies
    // which part of the game is drawing them (G-WIDE).
    const u32 task = rd32(kGp - 0x4C68);
    if (!task) return;
    const u32 function = rd32(task + 0x34);
    // A field icon or scrolling word follows its own centre. A group of
    // sprites attached to one point on the background shares that origin.
    float origin = (v[0].x + v[3].x) * 0.5f;
    if (function == 0x0011'6F80 || function == 0x0011'93D0) {
        // Both All-Out Attack marks slide over the centred prompt and reveal.
        draw.b = u32(graphics::DrawSpace::Centered);
    } else if ((function >= 0x0011'B420 && function <= 0x0016'0800) || function == 0x003C'A660) {
        draw.b = u32(command_space(c, task, function, sender, origin));
    } else if (function == 0x001F'0940) {
        // Skill names on the level-up sheet. Their slots are triangles.
        draw.b = u32(graphics::DrawSpace::Left);
    } else if (function == 0x003D'0400 || function == 0x003D'0470) {
        draw.b = u32(g.velvet_space);
    } else if (function == 0x0041'EB50 && g.rw_state.textured) {
        // Keep the file selector's heading and numbers with the rows even when their
        // boxes stop touching during animation. Leave the screen fill and bands alone.
        draw.b = u32(graphics::DrawSpace::Centered);
    } else if (function == 0x003E'0870) {
        draw.b = u32(shop_space(c, g.menu_draw));
    } else if (function == 0x0018'3410 || function == 0x0018'7BE0) {
        // Date and loading indicator, even when a transition passes over them.
        draw.b = u32(graphics::DrawSpace::Right);
    } else if (function == 0x0019'8F90 && sender == 0x0011'40D0) {
        // The Dark Hour transition expands a square from the display width (0x001081c0).
        // Scale the whole fade about the centre, including its first frame.
        draw.b = u32(graphics::DrawSpace::Backdrop);
    } else if (function == 0x001D'CB60 || function == 0x0040'12C0 || sender == 0x0034'EAE0 || sender == 0x0032'82E0) {
        // Particle billboards also project a world point before adding their corners.
        draw.b = u32(graphics::DrawSpace::Projected);
    }
    if (draw.b == u32(graphics::DrawSpace::Projected)) draw.c = std::bit_cast<u32>(origin);
}

// RwIm2DRenderLine (0x004eca60): (vertices, count, index 1, index 2): a line between two of the vertices.
void rw_im2d_render_line(Context& c) {
    set_result(c, 1);
    const u32 vertices = arg32(c, 0), count = arg32(c, 1);
    if (!vertices || arg32(c, 2) >= count || arg32(c, 3) >= count) return;
    im2d_draw(gfx(), graphics::Prim::Line, {im2d_vertex(vertices + 0x40 * arg32(c, 2)), im2d_vertex(vertices + 0x40 * arg32(c, 3))});
}

namespace {
float quad_center_x(u32 quad) {
    const auto x = [](u32 p) { return cpu::g_frame_fraction ? im2d_vertex(p).x : guest_read<float>(p); };
    return (x(quad) + x(quad + 0x80)) * 0.5f;
}

void project_draw(Command& draw, float x) {
    draw.b = u32(graphics::DrawSpace::Projected);
    draw.c = std::bit_cast<u32>(x);
}
} // namespace

// RwIm2DRenderTriangle (0x004ecce0): (vertices, count, index 1, 2 and 3).
void rw_im2d_render_triangle(Context& c) {
    set_result(c, 1);
    const u32 vertices = arg32(c, 0), count = arg32(c, 1);
    if (!vertices || arg32(c, 2) >= count || arg32(c, 3) >= count || arg32(c, 4) >= count) return;
    GraphicsState& g = gfx();
    const u32 ra = static_cast<u32>(c.gpr[31].lo);
    // 0x00268e20 draws the four logo quads before the full-width light effects.
    const bool title_logo = ra >= 0x0026'8F48 && ra <= 0x0026'9124;
    const auto vertex = [&](u32 arg) { return im2d_vertex(vertices + 0x40 * arg32(c, arg), title_logo); };
    im2d_draw(g, graphics::Prim::Triangle, {vertex(2), vertex(3), vertex(4)});
    if (!g.widescreen) return;
    Command& draw = g.list.commands.back();
    draw.address = sender_of(c);
    if (title_logo) {
        // 0x00267430 slides the first quad at s0 + 0x10. Use its progress
        // from centre to right for all layers, even as they fade or resize.
        constexpr float start_x = 188.f, end_x = 405.f;
        const u32 first = static_cast<u32>(c.gpr[16].lo) + 0x10;
        const float x = cpu::g_frame_fraction ? im2d_vertex(first, true).x : guest_read<float>(first);
        const float slide = (x - start_x) / (end_x - start_x);
        project_draw(draw, std::lerp(320.f, 640.f, slide));
        return;
    }
    using enum graphics::DrawSpace;
    switch (draw.address) {
    case 0x0022'DF10: draw.b = u32(Right); break; // party portraits and gauges
    case 0x0025'D470: draw.b = u32(Left); break; // Rush
    case 0x0027'8550: draw.b = u32(Left); break; // Persona level-up skills, stat bars and digits
    case 0x0024'CCA0: // encounter lettering above a full-screen dim and a diagonal fill
        if (g.rw_state.textured) draw.b = u32(Centered);
        break;
    case 0x0025'20F0: draw.b = u32(Centered); break; // impact lettering and its expanding copies
    case 0x0024'1910: {
        // Both loops draw from the same array of hit records in s7. The update
        // at 0x0023f540 centres a vertical guide on the actor before laying out
        // the numbers and effects. Follow that point through the animation.
        const u32 hits = static_cast<u32>(c.gpr[23].lo);
        const u32 hit = hits + (vertices - hits) / 0xF50 * 0xF50;
        project_draw(draw, quad_center_x(hit + 0xD40));
        break;
    }
    case 0x0023'B990: draw.b = u32(Backdrop); break; // Shuffle Time background and drifting cards
    case 0x0023'C8C0: // Shuffle Time lettering
    case 0x0023'E970: // banner and emblem
    case 0x0025'BBF0: // card reveal
        draw.b = u32(Centered);
        break;
    case 0x0025'A440:
        // The two corner prompts are independent of the moving selection.
        // The ring and pointer use the same card position projected by 0x00250f80.
        if (ra <= 0x0025'A5B8) draw.b = u32(Left);
        else if (ra <= 0x0025'A618) draw.b = u32(Right);
        else project_draw(draw, quad_center_x(static_cast<u32>(c.gpr[16].lo) + 0x10));
        break;
    case 0x0024'3150:
        // Each actor's marker and gauge follow the sampled reticle at s0 + 0x10.
        // The name banner following the loop is ordinary UI (G-WIDE).
        if (ra >= 0x0024'3278 && ra < 0x0024'3A18)
            project_draw(draw, quad_center_x(static_cast<u32>(c.gpr[16].lo) + 0x10));
        break;
    }
}

// RwIm2DRenderIndexedPrimitive (0x004eeb50): (primitive type, vertices, vertex count, 16-bit indices, index count).
void rw_im2d_render_indexed(Context& c) {
    set_result(c, 1);
    const u32 type = arg32(c, 0), vertices = arg32(c, 1), indices = arg32(c, 3), count = std::min<u32>(arg32(c, 4), 0xFFFF);
    if (type < 1 || type > 5 || !vertices || !indices || !count) return;
    std::vector<graphics::Vertex> v(count);
    const u32 vertex_count = arg32(c, 2);
    for (u32 i = 0; i < count; ++i) {
        const u32 index = guest_read<u16>(indices + 2 * i);
        if (index >= vertex_count) return;
        v[i] = im2d_vertex(vertices + 0x40 * index);
    }
    // The Dark Hour distortion normally samples the other display page. That picture
    // only changes on a flip, so all the moving masks need the current scene on extra draws.
    const u32 ra = static_cast<u32>(c.gpr[31].lo);
    const bool distortion = cpu::g_frame_fraction && ra == 0x00348ef0;
    GraphicsState& g = gfx();
    im2d_draw(g, kIm2dPrims[type], v, distortion);
    if (!g.widescreen) return;
    Command& draw = g.list.commands.back();
    if (ra == 0x0034'B0F8 || ra == 0x0034'B170) {
        // Both passes of a hit flash draw the same expanding rectangle.
        project_draw(draw, quad_center_x(vertices));
    } else if (ra == 0x002B'CC9C) {
        // The HP gauge uses a shared quad helper. Both the frame and the
        // shrinking fill use the projection saved by 0x002bce10 at sp + 0x48.
        const u32 sp = static_cast<u32>(c.gpr[29].lo);
        const u32 caller = rd32(sp + 0x40);
        if (caller == 0x002B'CF94 || caller == 0x002B'D028)
            project_draw(draw, guest_read<float>(sp + 0x150 + 0x48));
    }
}

// The first pass of an Atlus screen effect writes its texture's alpha into the frame buffer.
// The second pass restores the driver's write mask and uses that alpha to blend a sample of the screen.
void game_mask_frame_rgb(Context& c) {
    gfx().state.frame_mask = static_cast<u32>(rd64(kRwFrame) >> 32) | 0x00FF'FFFFu;
    set_result(c, 1);
}

void game_restore_frame_mask(Context& c) {
    gfx().state.frame_mask = static_cast<u32>(rd64(kRwFrame) >> 32);
    set_result(c, 1);
}

void game_set_texture_clamp(Context& c) {
    graphics::GsState& s = gfx().rw_state;
    set_texture_clamp(s, arg64(c, 0));
    s.clamp_override = true;
    set_result(c, 1);
}

void game_restore_texture_clamp(Context& c) {
    gfx().rw_state.clamp_override = false;
    set_result(c, 1);
}

// game_upload_image(raster, data, w16, h16) (0x00191d70): the Atlus engine's upload of a picture to the GS memory of a RenderWare
// raster: it builds a GS image load (BITBLTBUF, TRXPOS, TRXREG, TRXDIR and IMAGE tags, 0x00191ec0) of w16 x 16 by h16 x 16
// PSMCT32 pixels from `data` and sends it through the driver (0x004d5000). Bound at its meaning: an Upload of those pixels
// to the raster's texture (the movie frames: knowledge/movies.md M-DRAW).
void game_upload_image(Context& c) {
    GraphicsState& g = gfx();
    const auto it = g.rasters.find(arg32(c, 0));
    if (it == g.rasters.end()) return;
    GraphicsState::RasterRecord& r = it->second;
    const u32 data = arg32(c, 1), columns = arg32(c, 2), rows = arg32(c, 3);
    if (!data || !columns || !rows || columns > 128 || rows > 128) return;
    const u32 w = columns * 16, h = rows * 16;
    if (!guest_ram_range(data, size_t{w} * h * 4)) return;
    Command cmd;
    cmd.op = Cmd::Upload;
    cmd.handle = r.handle;
    cmd.prim = static_cast<u8>(r.is_target ? graphics::Kind::Target : graphics::Kind::Texture);
    cmd.c = w, cmd.d = h;
    cmd.reserved = 0; // PSMCT32
    cmd.address = g.list.add_pixels(guest_ptr(data), size_t{w} * h * 4);
    add_command(g, cmd);
    ++g.current.uploads;
    ++g.game_image_uploads;
}

// The driver's packet open (0x004d59d0, 0x004d54e0 and 0x004d5fe0: they reserve room for a packet in the scratchpad buffer
// and write its header): every function that builds GS packets calls one of them first, so the callers are the builders of
// what the queue later hands over as opaque transfers (G-PACKET-OPEN). A builder is accounted when its packets are bound by
// their meaning: the sky driver's functions (0x004d4000 to 0x004e3000: the queue, the camera functions, the render states,
// the raster create, lock and unlock, the raster show), and the two camera set-up builders 0x004ec100 and 0x004f1020, which
// run once or twice per camera begin update (3,696 and 3,101 packets in 3,170 updates) in frames that draw nothing but
// clears (an inference: their packets are never read). `run --stop-on-opaque` stops at any other builder, before its packet
// is sent, naming it.
void rw_helper_enter(Context& c) { gfx().helper_caller = sender_of(c); }
void rw_packet_open(Context& c) {
    GraphicsState& g = gfx();
    const u32 builder = sender_of(c);
    ++g.packet_opens_by_builder[builder];
    ++g.current.packet_builders[builder];
    if (g.options.stop_on_opaque && !accounted_builder(builder)) {
        cpu::GuestStop stop(cpu::StopReason::OpaqueTransfer, 0, 0, u64{1} << 33, "packet builder");
        stop.function = (builder == 0x004E'C100 || builder == 0x004F'1020) ? g.helper_caller : builder;
        throw stop;
    }
}
// The driver's packet close and enqueue (0x004d4df0, called by the camera functions, RasterShowRaster and the lock
// functions): counts which functions queue transfers, so that every opaque transfer names the builders behind it.
void rw_queue_enqueue(Context& c) { ++gfx().enqueue_by_caller[sender_of(c)]; }
// The render state setter of the device (0x004d6b90, RwDevice.fpRenderStateSet(state, value)): RenderWare 3's states
// are kept as the GS state the next draw would use. A state or a blend pair the table below does not map is counted.
void bind_raster_texture(GraphicsState& g, const GraphicsState::RasterRecord& raster, graphics::GsState& state); // below (G-RW-CAMTEX)

void rw_render_state_set(Context& c) {
    GraphicsState& g = gfx();
    ++g.rw_state_sets;
    const u32 state = arg32(c, 0), value = arg32(c, 1);
    graphics::GsState& s = g.rw_state;
    const auto blend = [&] {
        const u32 src = g.rw_source_blend, dst = g.rw_dest_blend;
        s.blend = !(src == 2 && dst == 1);
        if (!s.blend) return;
        if (src == 5 && dst == 6)
            s.blend_a = 0, s.blend_b = 1, s.blend_c = 0, s.blend_d = 1; // source alpha over
        else if (src == 5 && dst == 2)
            s.blend_a = 0, s.blend_b = 2, s.blend_c = 0, s.blend_d = 1; // additive by alpha
        else if (src == 2 && dst == 2)
            s.blend_a = 0, s.blend_b = 2, s.blend_c = 2, s.blend_d = 1; // additive
        else if (src == 5)
            s.blend_a = 0, s.blend_b = 1, s.blend_c = 0, s.blend_d = 1; // source alpha with a destination factor the GS has no form for: source alpha over (UNVERIFIED)
        else
            ++g.rw_blends_unmapped;
    };
    switch (state) {
    case 1: // rwRENDERSTATETEXTURERASTER
        g.rw_texture_raster = value;
        s.clear_texture();
        s.textured = value != 0;
        s.tcc = true, s.function = 0;
        s.mip_levels = 1;
        if (auto it = g.rasters.find(value); it != g.rasters.end() || adopt_raster(g, value)) {
            if (it == g.rasters.end()) it = g.rasters.find(value);
            bind_raster_texture(g, it->second, s);
        } else if (value) {
            auto& u = g.unknown_texture_rasters[value];
            if (u.sets++ == 0) {
                u.caller = sender_of(c);
                if (guest_ram_range(value, sizeof(u.header)))
                    for (u32 k = 0; k < 10; ++k) u.header[k] = rd32(value + 4 * k);
            }
        }
        break;
    case 2: // TEXTUREADDRESS, U and V: rw_draw_state reads the image, which only wrap (1) and clamp (3) change and send
    case 3:
    case 4:
        if (value == 1 || value == 3) s.clamp_override = false;
        break;
    case 7: s.gouraud = value != 1; break;            // SHADEMODE: flat 1, Gouraud 2
    case 12: g.rw_vertex_alpha = value != 0; break;   // VERTEXALPHAENABLE: blending uses the alpha
    case 6: s.depth_test = value != 0; break;         // ZTESTENABLE
    case 8: s.depth_mask = value == 0; break;         // ZWRITEENABLE
    case 9:
        if (value >= 1 && value <= 6) {
            s.bilinear = rw_bilinear(value);
            s.mip_filter = rw_mip_filter(value);
        }
        break;
    case 10: g.rw_source_blend = value, blend(); break; // SRCBLEND
    case 11: g.rw_dest_blend = value, blend(); break;   // DESTBLEND
    case 14: s.fog = value != 0; break;                 // FOGENABLE
    case 15:                                            // FOGCOLOR: RGBA, the red in the low byte
        s.fog_colour[0] = static_cast<u8>(value >> 16), s.fog_colour[1] = static_cast<u8>(value >> 8),
        s.fog_colour[2] = static_cast<u8>(value);
        break;
    case 20: break; // CULLMODE: rw_mesh_state reads the value stored by the translated setter
    default:
        ++g.rw_states_unmapped;
        ++g.rw_unmapped_states[u64{state} << 32 | value];
        break;
    }
}

// ---- the device's camera functions (step 4) ----
//
// Where the RenderWare driver put a raster in the GS's memory is kept in the extension plugin it registered: the
// extension's offset in a raster is the word at gp - 0x4248, and the packed address (the frame buffer or depth buffer
// page in bits 5-13, its width in 64-pixel units in bits 14-19 and the pixel format in bits 20-25, the layout the
// camera functions at 0x004d84c0 and 0x004d8f40 turn into FRAME_1) is the word at +8 (G-RW-CAMERA, UNVERIFIED beyond
// what those two functions read). A camera raster is therefore the render target of its page: the same handle the draw
// environment and the display buffer name.

namespace {

// The render target a camera's frame or depth raster is. A camera texture raster (type 5) has its own page, in the
// extension word above. The raster of the display camera (type 2) has none: the driver draws it into the back buffer of
// its double buffer, FRAME_1 being the word at 0x009649f0 or 0x00964b60 by the parity of the flip counter at gp -
// 0x4278 (0x004d8dd8 and 0x004d940c read exactly this) and ZBUF_1 the word at gp - 0x42c0. A raster with no page at all
// is its own target (the handle RasterCreate made).
Handle raster_render_target(GraphicsState& g, u32 raster, bool depth) {
    if (!raster) return 0;
    const auto own = [&]() -> Handle {
        const auto it = g.rasters.find(raster);
        return it == g.rasters.end() ? 0 : it->second.handle;
    };
    const u32 height = rd32(raster + kRasterHeight);
    if ((rd8(raster + 0x20) & 7) == 5) {
        const u32 parent = rd32(raster);
        const u32 ext = (parent ? parent : raster) + rd32(kRasterExtOffset);
        const u32 word = rd32(ext + 8);
        if (word == 0) return own();
        const Handle h = target_at(g, (word >> 5) & 0x1FF, (word >> 14) & 0x3F, (word >> 20) & 0x3F, depth, !depth);
        TargetRecord& t = g.targets[h - 1];
        if (!depth && t.height < height) t.height = height;
        return h;
    }
    constexpr u32 kFrameWords[2] = {0x0096'4B60, 0x0096'49F0};
    const u64 frame = rd64(kFrameWords[rd32(kGp - 0x4278) & 1]);
    if (depth) {
        const u64 zbuf = rd64(kGp - 0x42C0);
        return target_at(g, static_cast<u32>(zbuf & 0x1FF), 0, static_cast<u32>((zbuf >> 24) & 0xF), true);
    }
    const Handle h = target_at(g, static_cast<u32>(frame & 0x1FF), static_cast<u32>((frame >> 16) & 0x3F),
                               static_cast<u32>((frame >> 24) & 0x3F), false);
    TargetRecord& t = g.targets[h - 1];
    if (t.height < height) t.height = height;
    return h;
}
} // namespace

// The handle a raster is read through as a texture (G-RW-CAMTEX): a camera texture raster (type 5) is the render target
// of its page, the one a camera drawing into it writes (raster_render_target), not the handle RasterCreate gave it, and
// its texture is the raster's own size (at the next powers of two, as TEX0's TW and TH) at the target's top left corner,
// not the whole target; any other raster is its own handle and size (0).
void bind_raster_texture(GraphicsState& g, const GraphicsState::RasterRecord& raster, graphics::GsState& state) {
    state.clear_texture();
    state.textured = true;
    state.texture = raster.handle;
    state.palette = raster.palette;
    state.texture_is_target = raster.is_target;

    // The driver takes TEX0 from the selected raster's extension at 0x004f1250..0x004f1270.
    const u32 ext = raster.address + rd32(kRasterExtOffset);
    const u64 tex0 = rd64(ext + 8);
    state.tcc = (tex0 >> 34) & 1;
    state.function = static_cast<u8>((tex0 >> 35) & 3);
    state.mip_levels = raster_levels(raster, ext);
    // 0x004f1e40 assembles TEX1 from the raster's signed 8.4 bias, L, LCM and maximum level.
    const u32 lod = rd32(ext + 0x14);
    state.lod_bias = (static_cast<int>(lod & 0x7ff) - static_cast<int>(lod & 0x800)) / 16.0f;
    state.lod_scale = (lod & 0x10000) ? 0.0f : static_cast<float>(1u << ((lod >> 12) & 3));
    if ((rd8(raster.address + 0x20) & 7) == 5) {
        const u32 parent = rd32(raster.address);
        const u32 page = rd32((parent ? parent : raster.address) + rd32(kRasterExtOffset) + 8);
        // Sampling a page in a new format is a view of the last writer. Only
        // camera setup can replace that writer's target and its storage format.
        Handle source = 0;
        if (page) {
            state.target_texture_psm = (page >> 20) & 0x3f;
            state.target_texture_pitch = u16(((page >> 14) & 63) * 64);
            const bool depth = (*state.target_texture_psm & 0x30) == 0x30;
            for (const TargetRecord& t : g.targets) {
                if (t.base != ((page >> 5) & 511)) continue;
                source = t.handle;
                if (t.depth == depth) break;
            }
        }
        state.texture = source ? source : raster_render_target(g, raster.address, false);
        state.target_texture_size[0] = static_cast<u16>(std::bit_ceil(std::clamp<u32>(rd32(raster.address + kRasterWidth), 1, 1024)));
        state.target_texture_size[1] = static_cast<u16>(std::bit_ceil(std::clamp<u32>(rd32(raster.address + kRasterHeight), 1, 1024)));
    }
}

namespace {

// G-WIDE: a camera that draws the picture the display shows (its frame buffer raster is of type 2, rwRASTERTYPECAMERA:
// the driver draws it into the double buffer's back buffer) with a perspective projection (+0x14 is 1). Camera texture
// rasters (type 5: the field shadow, reflections) and parallel cameras keep their windows.
bool display_perspective_camera(u32 camera) {
    const u32 raster = rd32(camera + 0x60);
    return raster && (rd8(raster + 0x20) & 7) == 2 && rd32(camera + 0x14) == 1;
}

std::array<u32, 4> view_window_words(u32 camera) {
    std::array<u32, 4> w{};
    for (u32 k = 0; k < 4; ++k) w[k] = rd32(camera + 0x68 + 4 * k);
    return w;
}

// Whether the camera's view window is what the frame's mode wants: widened (and not since rewritten by the game) when it
// is a display camera in widescreen, else the game's own.
bool camera_needs_sync(const GraphicsState& g, u32 camera) {
    const bool want = g.widescreen && display_perspective_camera(camera);
    const auto it = std::ranges::find(g.wide_cameras, camera, &GraphicsState::WideCamera::address);
    const bool have = it != g.wide_cameras.end() && view_window_words(camera) == it->ours;
    return want != have;
}

// Makes the camera's view window (+0x68 x and y, +0x70 their reciprocals) what the frame's mode wants: a display camera's
// window 4 / 3 as wide in widescreen, the game's own otherwise. The game's words are kept while the window is widened,
// and put back as they were when widescreen ends; a window the game rewrote since is taken as the game's. A camera never
// widened is never written, so 4:3 runs exactly the game's code. Returns whether the window is widened.
bool widen_camera(GraphicsState& g, u32 camera) {
    if (!camera) return false;
    const bool want = g.widescreen && display_perspective_camera(camera);
    auto it = std::ranges::find(g.wide_cameras, camera, &GraphicsState::WideCamera::address);
    if (!want && it == g.wide_cameras.end()) return false;
    const std::array<u32, 4> cur = view_window_words(camera);
    const bool ours_now = it != g.wide_cameras.end() && cur == it->ours;
    const std::array<u32, 4> base = ours_now ? it->game : cur;
    if (want) {
        const float x = std::bit_cast<float>(base[0]) * (4.0f / 3.0f);
        const std::array<u32, 4> wide{std::bit_cast<u32>(x), base[1], std::bit_cast<u32>(1.0f / x), base[3]};
        for (u32 k = 0; k < 4; ++k) wr32(camera + 0x68 + 4 * k, wide[k]);
        if (it == g.wide_cameras.end()) g.wide_cameras.push_back({camera, base, wide});
        else *it = {camera, base, wide};
        return true;
    }
    if (ours_now)
        for (u32 k = 0; k < 4; ++k) wr32(camera + 0x68 + 4 * k, base[k]);
    g.wide_cameras.erase(it);
    return false;
}

} // namespace

// CameraBeginUpdate(0, camera, 0) (0x004d84c0, standard 1): the camera's frame buffer and depth buffer are the targets
// the draws until CameraEndUpdate go to. In widescreen (G-WIDE) a display camera whose view window is not yet widened
// (the mode changed, and the game neither moved the camera nor set its window since) is synced again first, so that the
// view matrix and the frustum this update uses are the mode's.
void rw_camera_begin_update(Context& c) {
    GraphicsState& g = gfx();
    ++g.rw_camera_begins;
    const u32 camera = arg32(c, 1);
    if (camera && camera_needs_sync(g, camera) && rd32(camera + 4)) {
        // The camera sync (0x004c9ad0, observed: rw_camera_sync widens it first) from inside this observer: the registers
        // the update was called with are put back, as an observer leaves them.
        Context saved = c;
        call_guest(c, 0x004C'9AD0, camera);
        const s32 budget = c.budget;
        c = saved;
        c.budget = budget;
        ++g.wide_camera_resyncs;
    }
    const u32 raster = rd32(camera + 0x60);
    // DTHE for a raster of fewer than 24 bits (0x004d8794 to 0x004d87c4), with 0x004dfdd0's matrix (G-RW-DITHER).
    g.state.dither = raster && rd32(raster + kRasterDepth) < 24;
    g.state.dimx = kRwDimx;
    g.camera.address = camera;
    g.camera.frame = raster_render_target(g, raster, false);
    g.camera.depth = raster_render_target(g, rd32(camera + 0x64), true);
    g.camera.active = true;
}

// RenderWare's camera sync (0x004c9ad0, the object sync callback RwCameraCreate installs at 0x004ca0f8): a perspective
// camera's view matrix (0x004c9270) and frustum planes (0x004c8a60) are made from its view window at +0x68 and its
// reciprocal at +0x70. In widescreen (G-WIDE) the window of a display camera is widened first, so that the projection and
// RenderWare's culling both see 16:9.
void rw_camera_sync(Context& c) {
    GraphicsState& g = gfx();
    if (widen_camera(g, arg32(c, 0))) ++g.wide_camera_syncs;
}

// The menu converts pixel widths to camera distance and pixel positions to
// model coordinates. Using the widened window here moves the models closer
// and cancels the horizontal correction when the camera projects them.
u32 layout_view_width(u32 address, u32 width) {
    const GraphicsState& g = gfx();
    if (!g.widescreen) return width;
    const u32 camera = address - 0x68;
    const auto it = std::ranges::find(g.wide_cameras, camera, &GraphicsState::WideCamera::address);
    return it != g.wide_cameras.end() && view_window_words(camera) == it->ours ? it->game[0] : width;
}

// CameraEndUpdate(0, camera, 0) (0x004d8e80, standard 10).
void rw_camera_end_update(Context& c) {
    GraphicsState& g = gfx();
    ++g.rw_camera_ends;
    (void)c;
    g.camera.active = false;
}

// CameraClear(camera, colour, flags) (0x004d8f40, standard 21): fills the camera's frame buffer raster with the RwRGBA
// colour (rwCAMERACLEARIMAGE, 1) and its depth buffer raster with 0 (rwCAMERACLEARZ, 2) over the raster's rectangle:
// the driver's packets are 32-pixel-wide sprites, here one Clear. The alpha is scaled to the GS's 0x80 = 1.0 the way
// the driver scales it (a float multiply by 0x3f008312 and a truncation).
void rw_camera_clear(Context& c) {
    GraphicsState& g = gfx();
    ++g.rw_camera_clears;
    const u32 camera = arg32(c, 0), colour = arg32(c, 1), flags = arg32(c, 2);
    const u32 frame_raster = rd32(camera + 0x60), depth_raster = rd32(camera + 0x64);
    Command cmd;
    cmd.op = Cmd::Clear;
    cmd.handle = (flags & 1) || (flags & 2) ? raster_render_target(g, frame_raster, false) : 0;
    cmd.d = (flags & 2) ? raster_render_target(g, depth_raster, true) : 0;
    const u8 r = rd8(colour), gg = rd8(colour + 1), b = rd8(colour + 2), a = rd8(colour + 3);
    const float scaled = static_cast<float>(a) * std::bit_cast<float>(0x3f008312u);
    cmd.a = u32(r) | u32(gg) << 8 | u32(b) << 16 | static_cast<u32>(static_cast<s32>(scaled)) << 24;
    cmd.b = flags & 3;
    cmd.c = 0;
    const u32 x = static_cast<u16>(guest_read<s16>(frame_raster + 0x1C)),
              y = static_cast<u16>(guest_read<s16>(frame_raster + 0x1E));
    cmd.address = x | y << 16;
    cmd.reserved = (rd32(frame_raster + kRasterWidth) & 0xFFFF) | rd32(frame_raster + kRasterHeight) << 16;
    if (cmd.handle) {
        if (flags & 1) ++g.clear_colours[cmd.a];
        add_command(g, cmd);
        ++g.current.clears;
    }
}
// The clear packet that follows a double buffer's draw environment (libgraph's sceGsClear: the A+D entries TEST_1,
// PRIM, RGBAQ, XYZ2 twice and TEST_1 again, in this order: the library's structure, G-DRAWENV-CLEAR). When the six
// entries are where the library puts them and the primitive is a sprite, the clear is a sprite draw under the
// environment's state (so the frame mask, the depth mask and the scissor apply as they would) and the packet is not
// opaque.
bool draw_env_clear(GraphicsState& g, u32 entries, u32 count) {
    constexpr u8 kAddresses[6] = {0x47, 0x00, 0x01, 0x05, 0x05, 0x47};
    if (count != 6) return false;
    for (u32 i = 0; i < 6; ++i)
        if (rd64(entries + 0x10 * i + 8) != kAddresses[i]) return false;
    const auto data = [&](u32 i) { return rd64(entries + 0x10 * i); };
    if ((data(1) & 7) != 6) return false; // a sprite
    const u64 test = data(0), rgbaq = data(2), a = data(3), b = data(4);
    graphics::GsState s = g.state;
    s.set_tests(test);
    s.blend = false, s.textured = false, s.fog = false;
    graphics::Vertex v[2];
    const auto xy = [&](u64 xyz, float& x, float& y) {
        x = static_cast<float>(static_cast<s32>(xyz & 0xFFFF) - s.offset[0]) / 16.0f;
        y = static_cast<float>(static_cast<s32>((xyz >> 16) & 0xFFFF) - s.offset[1]) / 16.0f;
    };
    xy(a, v[0].x, v[0].y);
    xy(b, v[1].x, v[1].y);
    s.exact_depth = static_cast<u32>(b >> 32);
    v[1].z = static_cast<float>(*s.exact_depth);
    v[1].r = static_cast<float>(rgbaq & 255), v[1].g = static_cast<float>((rgbaq >> 8) & 255);
    v[1].b = static_cast<float>((rgbaq >> 16) & 255), v[1].a = static_cast<float>((rgbaq >> 24) & 255);
    g.list.set_state(s);
    g.list.draw(graphics::Prim::Sprite, v, 2);
    g.state.set_tests(data(5));
    g.list.set_state(g.state);
    ++g.draw_env_clears;
    return true;
}
// sceGsPutDrawEnv(giftag) (0x004f9850): sends the draw environment (a GIF tag and the A+D entries of a
// sceGsDrawEnv1: FRAME_1, ZBUF_1, XYOFFSET_1, SCISSOR_1, PRMODECONT, COLCLAMP, DTHE, TEST_1, then, in the double
// buffer's case, a clear packet) to the GIF. The library's structure is fixed: when the eight entries are where
// sceGsSetDefDrawEnv puts them, the state they set is recorded; any other layout, and the entries after the eighth, are
// recorded as a transfer. The result is 0 (the library returns -1 when DMA channel 2 does not terminate).
void gs_put_draw_env(Context& c) {
    GraphicsState& g = gfx();
    const u32 env = arg32(c, 0);
    ++g.draw_env_calls;
    const u64 tag = rd64(env);
    const u32 qwords = static_cast<u32>(tag & 0x7FFF) + 1;
    constexpr u8 kAddresses[8] = {0x4C, 0x4E, 0x18, 0x40, 0x1A, 0x46, 0x45, 0x47};
    bool standard = qwords >= 9;
    for (u32 i = 0; standard && i < 8; ++i) standard = rd64(env + 0x18 + 0x10 * i) == kAddresses[i];
    if (!standard) {
        ++g.draw_env_nonstandard;
        record_transfer(g, kPathGif, env, qwords, sender_of(c));
        set_result(c, 0);
        return;
    }
    auto reg = [&](u32 i) { return rd64(env + 0x10 + 0x10 * i); };
    const u64 frame = reg(0), zbuf = reg(1), xyoffset = reg(2), scissor = reg(3), colclamp = reg(5), dthe = reg(6),
              test = reg(7);
    graphics::GsState state = g.state;
    const Handle fb_handle = target_at(g, static_cast<u32>(frame & 0x1FF), static_cast<u32>((frame >> 16) & 0x3F),
                                       static_cast<u32>((frame >> 24) & 0x3F), false);
    state.frame = fb_handle;
    state.frame_mask = static_cast<u32>(frame >> 32);
    const u32 zbp = static_cast<u32>(zbuf & 0x1FF);
    state.depth_mask = (zbuf >> 32) & 1;
    state.depth = target_at(g, zbp, g.targets[fb_handle - 1].width_blocks, static_cast<u32>((zbuf >> 24) & 0xF), true);
    state.offset[0] = static_cast<s32>(xyoffset & 0xFFFF);
    state.offset[1] = static_cast<s32>((xyoffset >> 32) & 0xFFFF);
    state.scissor[0] = static_cast<s32>(scissor & 0x7FF);
    state.scissor[1] = static_cast<s32>((scissor >> 16) & 0x7FF);
    state.scissor[2] = static_cast<s32>((scissor >> 32) & 0x7FF);
    state.scissor[3] = static_cast<s32>((scissor >> 48) & 0x7FF);
    state.colour_clamp = colclamp & 1;
    state.dither = dthe & 1;
    state.set_tests(test);
    TargetRecord& fb = g.targets[fb_handle - 1];
    fb.height = std::max<u32>(fb.height, static_cast<u32>(state.scissor[3] + 1));
    g.state = state;
    g.list.set_state(state);
    // What follows the eight entries is the second context's environment (sceGsSwapDBuff: eight more entries, G-DRAWENV-2) or
    // a clear packet (G-DRAWENV-CLEAR); any other content is an opaque transfer.
    if (qwords > 9 && !(qwords == 17 && draw_env_context2(g, env + 0x90)) && !draw_env_clear(g, env + 0x90, qwords - 9))
        record_transfer(g, kPathGif, env + 0x90, qwords - 9, sender_of(c));
    set_result(c, 0);
}

// sceGsSyncPath(mode, timeout) (0x004f99d0): waits until DMA channels 1 and 2, VIF1, VU1 and the GIF are idle (mode 0)
// or reports which are busy (any other mode). The paths are never busy here: 0.
void gs_sync_path(Context& c) {
    GraphicsState& g = gfx();
    ++g.sync_calls;
    note_wait(g, 3);
    set_result(c, 0);
}

// RasterLock prepares one request at a time, in row groups (0x004de86c, 0x004dea44).
// The target and rectangle are arguments here. Let the translated setup keep its
// ordinary memory writes, but never recover the request from the resulting packet.
void gs_set_store_image(Context& c) {
    cpu::require_full_tick(0x004f9ce8);
    gfx().store_image = {arg32(c, 0), arg32(c, 1), arg32(c, 2), arg32(c, 3),
                         arg32(c, 4), arg32(c, 5), arg32(c, 6), arg32(c, 7)};
}

void gs_exec_store_image(Context& c) {
    cpu::require_full_tick(0x004f9e28);
    GraphicsState& g = gfx();
    const auto& r = g.store_image;
    const u32 dst = arg32(c, 1);
    const bool depth = (r.format & 0x30) == 0x30;
    const u32 format = depth ? r.format & 15 : r.format;
    const u32 bytes = format == 0 ? 4 : format == 1 ? 3 : (format == 2 || format == 10) ? 2 : 0;
    if (!r.request || r.request != arg32(c, 0) || !g.renderer || r.format > 0x3f || !bytes ||
        (r.block & 31) || !r.pitch || r.pitch > 63 || r.x >= 2048 || r.y >= 2048 || !r.w || !r.h ||
        r.w > 4096 || r.h > 4096 || !guest_ram_range(dst, u64(r.w) * r.h * bytes))
        cpu::unbound_function(c, 0x004f9e28, "sceGsExecStoreImage: unsupported request or destination");
    const auto target = std::ranges::find_if(g.targets, [&](const TargetRecord& t) {
        return t.base == r.block / 32 && t.depth == depth && (depth ? t.format & 15 : t.format) == format &&
               (!t.width_blocks || t.width_blocks == r.pitch);
    });
    if (target == g.targets.end())
        cpu::unbound_function(c, 0x004f9e28, "sceGsExecStoreImage: unknown target, pitch or pixel format");

    Command cmd;
    cmd.op = Cmd::Readback;
    cmd.handle = target->handle;
    cmd.a = r.x, cmd.b = r.y, cmd.c = r.w, cmd.d = r.h;
    add_command(g, cmd);
    g.current.draws += g.list.draws;
    g.current.vertices += static_cast<u32>(g.list.vertices.size() + g.list.cached_vertices);
    g.current.state_changes += g.list.state_changes;
    g.current.commands += g.list.commands.size();
    g.list.widescreen = g.widescreen;
    g.list.offscreen_tick = true;
    g.list.fps_millihz = services().frame_rate.millihz;
    const bool ok = g.renderer->submit_readback(std::move(g.list), g.readback_pixels);
    if (!g.renderer->recycle(g.list)) g.list.clear();
    if (!ok) return set_result(c, -1); // the driver retries once

    // GS §4.2.2 returns packed rows. CT16 colour is expanded in the renderer,
    // while depth already holds the original integer.
    u8* out = guest_ptr(dst);
    for (u32 pixel : g.readback_pixels) {
        if (!depth && bytes == 2)
            pixel = ((pixel >> 3) & 31) | ((pixel >> 6) & 0x3e0) | ((pixel >> 9) & 0x7c00) | ((pixel >> 16) & 0x8000);
        std::memcpy(out, &pixel, bytes);
        out += bytes;
    }
    ++g.current.readbacks;
    set_result(c, 0);
}

// ---- the game's DMA queue (0x004d4350, 0x004d47f0) ----

// The queue runner (0x004d4350): called from the DMAC's channel 1 and 2 interrupts (a0 the channel) and from software
// (a0 -1). It takes the entries of the queue at *0x007ce9a0 up to the write pointer, 8 bytes each (a command byte and
// an argument): 'C' nothing, 'O' a callback (the queue waits for the next completion while it returns 0), 'A' and '@' a
// pending display flip, 'B' a counter decrement, 0x7f a jump, 1 a VIF1 transfer, 2 a GIF transfer and 0x21 both. The
// two transfers start the hardware in the original; here each is recorded and completes after kTransferCycles with its
// channel's interrupt, which is what lowers the queue's busy count again.
void sky_queue_run(Context& c) {
    // The extra frame's draw calls have already been recorded natively. Retire its driver
    // bookkeeping locally, without posting a second set of interrupts to the game's timeline.
    if (cpu::g_frame_fraction) {
        wr32(kReadPtr, rd32(kWritePtr));
        wr8(kBusy, 0);
        return set_result(c, -1);
    }
    GraphicsState& g = gfx();
    ++g.queue_runs;
    const s32 which = static_cast<s32>(arg32(c, 0));
    const bool from_interrupt = which != -1;
    if ((which == 1 || which == 2) && rd8(kBusy) != 0) wr8(kBusy, static_cast<u8>(rd8(kBusy) - 1));
    const auto advance = [] { wr32(kReadPtr, rd32(kReadPtr) + 8); };
    const u32 sender = 0x004D'4350;
    while (rd8(kBusy) == 0 && rd32(kReadPtr) != rd32(kWritePtr) && rd8(kFlip) == 0) {
        const u32 entry = rd32(kReadPtr);
        const u32 word = rd32(entry), arg = rd32(entry + 4);
        switch (word & 0xFF) {
        case 0x4F: { // callback
            const u64 result = call_guest(c, arg, from_interrupt ? 1 : 0);
            wr8(kBusy, result == 0 ? 1 : 0);
            advance();
            break;
        }
        case 0x41:
            wr8(kFlipSwap, 1), wr8(kFlip, 1), wr32(kFlipEnv, arg),
                wr8(kCountdown, static_cast<u8>(rd8(kCountdown) - 1));
            advance();
            break;
        case 0x40:
            wr8(kFlip, 1), wr32(kFlipEnv, arg), wr8(kFlipSwap, 0),
                wr8(kCountdown, static_cast<u8>(rd8(kCountdown) - 1));
            advance();
            break;
        case 0x42: {
            const u32 amount = (word & 0x0FFF'F000u) >> 12;
            wr32(arg, rd32(arg) - (amount ? amount : 1));
            advance();
            break;
        }
        case 0x7F: wr32(kReadPtr, arg); break;
        case 0x01:
        case 0x02: {
            const bool chain = (word & 0x300) != 0;
            const u32 path = (word & 0xFF) == 1 ? kPathVif1 : kPathGif;
            record_transfer(g, path, arg, chain ? 0 : (word & 0x0FFF'F000u) >> 12, sender);
            ++g.queue_sends;
            wr8(kBusy, static_cast<u8>(rd8(kBusy) + 1));
            complete_later(path == kPathVif1 ? 1 : 2);
            advance();
            break;
        }
        case 0x21: { // a VIF1 chain and, in the next entry, a GIF chain: both start
            record_transfer(g, kPathGif, rd32(entry + 12), 0, sender);
            record_transfer(g, kPathVif1, arg, 0, sender);
            g.queue_sends += 2;
            wr8(kBusy, static_cast<u8>(rd8(kBusy) + 2));
            complete_later(2);
            complete_later(1);
            advance();
            advance();
            break;
        }
        default: advance(); break; // 'C' and anything else
        }
    }
    set_result(c, -1);
}

// The vertical blank start handler (0x004d47f0, INTC cause 2): when the queue left a display flip pending, it puts
// the display environment of the field (sceGsPutDispEnv, then DISPFB1 and DISPLAY1 from the frame's block), patches the
// field bit into the draw environment's packets, and starts the GIF chain of the next frame's draw environment, or runs
// the queue again when there is none. The display writes are the virtual display's: they are what presents a frame.
void sky_vsync(Context& c) {
    GraphicsState& g = gfx();
    const u32 cause = arg32(c, 0);
    const u8 limit = rd8(kLimit), counter = rd8(kCounter);
    if (counter < limit) {
        if (limit < 0xFF) wr8(kCounter, static_cast<u8>(counter + 1));
        set_result(c, 0);
        return;
    }
    if (cause != 2 || rd8(kFlip) == 0) return set_result(c, 0);
    wr8(kFlip, 0);
    wr8(kCounter, 1);
    ++g.vsync_flips;
    const u32 field_bit = static_cast<u32>((gs_read(0x1000) >> 12) & 2); // CSR.FIELD as 0 or 2
    const u32 block = rd32(kFlipEnv);
    const u8 swap = rd8(kFlipSwap);
    const u32 disp_env = block + (swap & 1) * 0x28 + (field_bit ? 0x350 : 0);
    call_guest(c, 0x004F'94E0, disp_env); // sceGsPutDispEnv
    const u32 dispfb_at = block + (swap ? (field_bit ? 0x3B0 : 0x340) : (field_bit ? 0x3A0 : 0x330));
    // Apply the pair atomically from the present observer's point of view. DISPFB1
    // submits the list, so its rectangle must already describe this flip.
    gs_write(0x80, rd64(dispfb_at + 8));
    gs_write(0x70, rd64(dispfb_at));
    if (rd8(kCompensate)) {
        wr8(kFieldFlag, field_bit ? 0 : 1);
        const u32 patch = (static_cast<u32>(field_bit & 0xFF) ^ 2) << 2;
        const u32 first = swap ? 0x1F4 : 0x84, second = swap ? 0x274 : 0x104;
        wr32(block + first, (rd32(block + first) & ~8u) | patch);
        wr32(block + second, (rd32(block + second) & ~8u) | patch);
    }
    const u32 chain = rd32(block + 0x3C0 + 4 * ((swap & 1) | field_bit));
    if (chain) {
        record_transfer(g, kPathGif, chain, 0, 0x004D'47F0);
        wr8(kBusy, static_cast<u8>(rd8(kBusy) + 1));
        complete_later(2);
    } else {
        c.gpr[4].lo = ~0ull;
        sky_queue_run(c);
    }
    set_result(c, 0);
}

} // namespace natives

// ---------------------------------------------------------------------------------------------------------
// The report
// ---------------------------------------------------------------------------------------------------------

namespace {

std::string hex(u64 v) { return std::format("0x{:x}", v); }

void write_buffer(JsonWriter& out, std::string_view key, const DisplayBuffer& b) {
    out.key(key).begin_object();
    out.field("frame_buffer_page", b.fbp).field("width_pixels", b.fbw * 64).field("pixel_format", b.psm);
    out.field("x", b.dbx).field("y", b.dby).end_object();
}

void write_summary(JsonWriter& out, const FrameSummary& f) {
    out.begin_object();
    out.field("frame", f.frame).field("virtual_ee_cycles", f.cycles);
    out.field("virtual_seconds", static_cast<double>(f.cycles) / static_cast<double>(kEeHz));
    out.field("vertical_blanks", f.vblank);
    out.field("commands", f.commands).field("draws", f.draws).field("vertices", f.vertices);
    out.field("state_changes", f.state_changes).field("render_targets", f.targets).field("textures", f.textures);
    out.field("palettes", f.palettes).field("uploads", f.uploads).field("readbacks", f.readbacks);
    out.field("clears", f.clears).field("waits", f.waits).field("vu1_programs", f.programs);
    out.field("opaque_transfers", f.opaque_transfers).field("opaque_quadwords", f.opaque_qwords);
    out.key("packet_builders").begin_array();
    for (const auto& [builder, count] : f.packet_builders)
        out.begin_object().field("function", hex(builder)).field("packets", count).end_object();
    out.end_array();
    out.key("opaque_senders").begin_array();
    for (const auto& [sender, count] : f.opaque_senders)
        out.begin_object().field("function", hex(sender)).field("transfers", count).end_object();
    out.end_array();
    out.field("circuit", f.circuit + 1).field("render_target", f.target);
    write_buffer(out, "display_buffer", f.buffer);
    out.end_object();
}

// The renderer's device, totals, the first frames' statistics and the screenshots (nothing here depends on host timing
// except the GPU times).
void write_renderer_report(JsonWriter& out, const GraphicsState& g) {
    out.key("renderer").begin_object();
    if (!g.renderer) {
        out.field("enabled", false).end_object();
        return;
    }
    render::Renderer& r = *g.renderer;
    const render::DeviceInfo& d = r.device();
    out.field("enabled", true)
        .field("adapter", d.adapter)
        .field("warp", d.warp)
        .field("rasterizer_ordered_views", d.rov);
    out.field("feature_level", std::format("0x{:x}", d.feature_level)).field("video_memory_bytes", d.video_memory);
    const auto filters = r.filters();
    out.field("anisotropy", filters.anisotropy).field("msaa", filters.msaa).field("fxaa", filters.fxaa);
    if (const std::string e = r.first_error(); !e.empty()) out.field("error", e);
    const auto stats = r.frame_stats();
    const auto write = [&](const render::FrameStats& f) {
        out.begin_object().field("frame", f.frame).field("commands", f.commands).field("draws", f.draws);
        out.field("vertices", f.vertices).field("state_changes", f.state_changes);
        out.field("texture_uploads", f.texture_uploads).field("texture_cache_hits", f.texture_cache_hits);
        out.field("palette_uploads", f.palette_uploads).field("render_target_switches", f.target_switches);
        out.field("clears", f.clears).field("uploads", f.uploads).field("skipped_draws", f.skipped_draws);
        out.field("mesh_draws", f.mesh_draws).field("skinned_draws", f.skinned_draws).field("bone_uploads", f.bone_uploads);
        if (f.gpu_ms >= 0) out.field("gpu_ms", f.gpu_ms);
        out.end_object();
    };
    const render::FrameStats t = r.totals();
    out.key("totals");
    write(t);
    out.key("frames").begin_array();
    for (size_t i = 0; i < stats.size() && i < 4; ++i) write(stats[i]);
    out.end_array();
    if (stats.size() > 4) {
        out.key("last_frame");
        write(stats.back());
    }
    out.key("screenshots").begin_array();
    for (const render::ScreenshotRecord& s : r.screenshots()) {
        out.begin_object()
            .field("frame", s.frame)
            .field("path", display(s.path))
            .field("width", s.width)
            .field("height", s.height);
        out.field("ok", s.ok);
        if (!s.error.empty()) out.field("error", s.error);
        out.end_object();
    }
    if (g.screenshot_last && r.has_presented()) {
        const fs::path path = g.screenshot_dir / "frame_last.png";
        std::string why;
        const bool ok = r.screenshot_last(path, why);
        out.begin_object().field("frame", "last").field("path", display(path)).field("ok", ok);
        if (!ok) out.field("error", why);
        out.end_object();
    }
    out.end_array();
    out.end_object();
}

} // namespace

void write_graphics_report(JsonWriter& out, const GraphicsState& g) {
    if (g.renderer) g.renderer->wait_idle();
    out.begin_object();
    const FrameRate& rate = services().frame_rate;
    out.field("presents", rate.outputs).field("display_buffer_selections", g.display_sets);
    rate.report(out);
    out.key("frames").begin_array();
    for (size_t i = 0; i < g.frames.size() && i < 4; ++i) write_summary(out, g.frames[i]);
    out.end_array();
    if (g.frames.size() > 4) {
        out.key("last_frame");
        write_summary(out, g.frames.back());
    }
    out.key("since_the_last_present").begin_object();
    out.field("commands", g.list.commands.size()).field("draws", g.list.draws);
    out.field("state_changes", g.list.state_changes).field("opaque_transfers", g.current.opaque_transfers);
    out.field("render_targets", g.current.targets).field("waits", g.current.waits).end_object();

    // The display mode and buffers the game selected (DESIGN.txt section 4: step 3 records them).
    const GsRegisters& r = g.gs;
    out.key("display_mode").begin_object();
    out.field("pmode", hex(r.pmode)).field("smode1", hex(r.smode1)).field("smode2", hex(r.smode2));
    out.field("interlaced", (r.smode2 & 1) != 0).field("frame_mode", (r.smode2 & 2) != 0);
    out.field("circuit1_enabled", (r.pmode & 1) != 0).field("circuit2_enabled", (r.pmode & 2) != 0);
    for (u32 i = 0; i < 2; ++i) {
        const u64 d = r.display[i];
        out.key(i ? "display2" : "display1").begin_object();
        out.field("raw", hex(d)).field("dx", d & 0xFFF).field("dy", (d >> 12) & 0x7FF);
        out.field("magnify_h", ((d >> 23) & 0xF) + 1).field("magnify_v", ((d >> 27) & 3) + 1);
        out.field("width", ((d >> 32) & 0xFFF) + 1).field("height", ((d >> 44) & 0x7FF) + 1).end_object();
        write_buffer(out, i ? "buffer2" : "buffer1", g.shown[i]);
    }
    out.field("bgcolor", hex(r.bgcolor));
    out.key("driver_variables").begin_object();
    out.field("flags", hex(g.driver_flags)).field("width", g.driver_width).field("height", g.driver_height);
    out.field("pixel_depth_bits", g.driver_depth).end_object();
    out.end_object();

    out.key("registers").begin_object();
    out.field("gs_writes", r.writes).field("gs_reads", r.reads).field("gs_resets", r.resets);
    out.field("dmac_reads", g.stat_reads).field("dmac_writes", g.stat_writes).field("bc0_tests", g.bc0_tests);
    out.key("scratchpad_channels").begin_array();
    for (u32 i = 0; i < 2; ++i)
        out.begin_object()
            .field("channel", 8 + i)
            .field("transfers", g.spr[i].transfers)
            .field("bytes", g.spr[i].bytes)
            .end_object();
    out.end_array();
    out.end_object();

    out.key("bound_calls").begin_object();
    out.field("draw_env_calls", g.draw_env_calls).field("draw_env_nonstandard", g.draw_env_nonstandard);
    out.field("draw_env_clears", g.draw_env_clears).field("display_setup_packets", g.display_setup_packets);
    out.field("draw_env_context2", g.draw_env2_calls);
    out.field("sync_calls", g.sync_calls).field("queue_runs", g.queue_runs).field("queue_sends", g.queue_sends);
    out.field("display_flips", g.vsync_flips);
    out.field("gif_transfers", g.transfers_gif).field("vif1_transfers", g.transfers_vif1);
    out.field("other_transfers", g.transfers_other).end_object();
    out.key("vu1_programs_uploaded").begin_array();
    for (const auto& [header, count] : g.programs_seen)
        out.begin_object().field("header", hex(header)).field("uploads", count).end_object();
    out.end_array();
    if (!g.indirect_calls.empty()) {
        std::vector<std::pair<u32, u64>> ranked(g.indirect_calls.begin(), g.indirect_calls.end());
        std::ranges::stable_sort(ranked, [](const auto& a, const auto& b) { return a.second > b.second; });
        out.key("indirect_call_targets").begin_array();
        for (const auto& [target, count] : ranked)
            out.begin_object().field("target", hex(target)).field("calls", count).end_object();
        out.end_array();
    }
    out.key("renderware").begin_object();
    out.field("raster_creates", g.rw_creates).field("raster_destroys", g.rw_destroys).field("locks", g.rw_locks);
    out.field("unlocks", g.rw_unlocks).field("render_state_sets", g.rw_state_sets);
    out.field("camera_begin_updates", g.rw_camera_begins).field("camera_end_updates", g.rw_camera_ends);
    out.field("widescreen", g.widescreen).field("widescreen_camera_syncs", g.wide_camera_syncs);
    out.field("widescreen_camera_resyncs", g.wide_camera_resyncs);
    out.field("camera_clears", g.rw_camera_clears).field("im2d_draws", g.im2d_draws);
    out.field("game_image_uploads", g.game_image_uploads).field("resident_uploads", g.resident_uploads);
    out.field("reinterpreted_uploads", g.reinterpreted_uploads);
    out.field("ps2all_draws", g.ps2all_draws).field("ps2all_native_skipped", g.ps2all_native);
    out.field("ps2all_skipped", g.ps2all_skipped).field("ps2all_triangles", g.ps2all_triangles);
    out.field("ps2all_cache_hits", g.ps2all_cache_hits).field("ps2all_cache_misses", g.ps2all_cache_misses);
    out.field("ps2all_lit", g.ps2all_lit).field("ps2all_point_lights", g.ps2all_local_lights[0]);
    out.field("ps2all_spot_lights", g.ps2all_local_lights[1]).field("ps2all_soft_spot_lights", g.ps2all_local_lights[2]);
    out.field("ps2all_fogged", g.ps2all_fogged).field("ps2all_skinned", g.ps2all_skinned);
    out.field("ps2all_skin_vertices", g.ps2all_skin_vertices).field("ps2all_bone_sets", g.ps2all_bone_sets);
    out.field("ps2all_dual_passes", g.ps2all_dual_passes).field("ps2all_env_passes", g.ps2all_env_passes);
    out.field("ps2all_bump_passes", g.ps2all_bump_passes);
    out.field("ps2all_uv_transformed", g.ps2all_uv_transformed);
    out.field("im3d_draws", g.im3d_draws).field("im3d_triangles", g.im3d_triangles).field("im3d_skipped", g.im3d_skipped);
    out.field("ps2all_opaque", g.ps2all_blended[0]).field("ps2all_blended", g.ps2all_blended[1]);
    out.key("ps2all_bridge_index").begin_array();
    for (const auto& [key, count] : g.ps2all_bridge_index)
        out.begin_object().field("index", key & 0xFFFF).field("two_coordinate_sets", (key >> 16) != 0).field("meshes", count).end_object();
    out.end_array();
    out.key("ps2all_geometry_flags").begin_array();
    for (const auto& [flags, count] : g.ps2all_flags)
        out.begin_object().field("flags", hex(flags)).field("meshes", count).end_object();
    out.end_array();
    out.key("ps2all_skip_reasons").begin_array();
    for (const u64 n : g.ps2all_skip_reason) out.value(n);
    out.end_array();
    out.key("camera_clear_colours").begin_array();
    for (const auto& [colour, count] : g.clear_colours)
        out.begin_object().field("colour", hex(colour)).field("clears", count).end_object();
    out.end_array();
    out.key("unmapped_render_states").begin_array();
    for (const auto& [key, count] : g.rw_unmapped_states)
        out.begin_object().field("state", key >> 32).field("value", key & 0xFFFFFFFF).field("sets", count).end_object();
    out.end_array();
    out.field("render_states_unmapped", g.rw_states_unmapped).field("blend_pairs_unmapped", g.rw_blends_unmapped);
    out.field("live_rasters", g.rasters.size()).field("adopted_rasters", g.adopted_rasters);
    // Rasters drawn as textures that no RasterCreate made (their draws have no texture): the setter's caller and the
    // raster's first ten words at the first set (parent, pixels, palette, width, height, depth, stride, -, type/flags/format).
    out.key("unknown_texture_rasters").begin_array();
    for (const auto& [raster, u] : g.unknown_texture_rasters) {
        out.begin_object().field("raster", hex(raster)).field("sets", u.sets).field("caller", hex(u.caller));
        out.key("header").begin_array();
        for (const u32 w : u.header) out.value(hex(w));
        out.end_array().end_object();
    }
    out.end_array();
    // The RwDevice at 0x0077f0f0 as the run left it: the Im2D and Im3D function slots the driver's open filled in
    // (renderware.tsv).
    out.key("device_words").begin_array();
    for (u32 i = 0; i < 16; ++i) out.value(hex(rd32(0x0077'F0F0 + 4 * i)));
    out.end_array();
    out.key("engine_device_words").begin_array(); // the engine instance's copy of the device (Im2D and Im3D slots)
    for (u32 i = 0; i < 24; ++i) out.value(hex(rd32(0x0096'0080 + 4 * i)));
    out.end_array();
    out.key("first_creates").begin_array();
    for (const auto& r : g.rw_create_samples)
        out.begin_object()
            .field("handle", r.handle)
            .field("width", r.width)
            .field("height", r.height)
            .field("depth", r.depth)
            .field("type", r.type)
            .field("flags", hex(r.format))
            .field("gs_format", r.psm)
            .end_object();
    out.end_array();
    out.end_object();
    write_renderer_report(out, g);
    out.key("packet_builders").begin_array();
    for (const auto& [builder, count] : g.packet_opens_by_builder)
        out.begin_object()
            .field("function", hex(builder))
            .field("packets", count)
            .field("accounted", accounted_builder(builder))
            .end_object();
    out.end_array();
    out.key("packet_queue_closed_by").begin_array();
    for (const auto& [caller, count] : g.enqueue_by_caller)
        out.begin_object().field("function", hex(caller)).field("packets", count).end_object();
    out.end_array();
    out.key("opaque_transfer_senders").begin_array();
    for (const auto& [sender, count] : g.opaque_by_sender)
        out.begin_object().field("function", hex(sender)).field("transfers", count).end_object();
    out.end_array();
    out.key("render_targets").begin_array();
    for (const TargetRecord& t : g.targets)
        out.begin_object()
            .field("handle", t.handle)
            .field("base_page", t.base)
            .field("width", t.width)
            .field("height", t.height)
            .field("format", t.format)
            .field("depth", t.depth)
            .end_object();
    out.end_array();
    out.end_object();
}

} // namespace p3fes::system
