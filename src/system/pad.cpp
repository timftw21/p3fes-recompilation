// libpad and libdbc as natives (DESIGN.txt section 3, "pad"; knowledge/iop_services.md S-PAD rules). The game uses
// nine libpad functions (scePadInit, scePadPortOpen, scePadGetState, scePadGetReqState, scePadRead,
// scePadSetMainMode, scePadInfoAct, scePadSetActAlign, scePadSetActDirect) and one libdbc function (sceDbcInit, whose
// device broker only the memory card module uses). Port 1 is a connected DualShock 2 with no input in headless runs
// and port 2 is empty. What PADMAN does over time (the states a controller walks through after it is opened, how
// long a mode request takes) is modelled on the virtual vertical blank counter; the timings are UNVERIFIED choices
// that make the game's own state machine (0x00103110) take its intended path (knowledge/iop_services.md S-PAD-TIME).

#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

namespace natives {

using cpu::Context;

namespace {

constexpr u32 kPadStateInitFlag = 0x0078'2748, kPadCallbackSlot = 0x0078'2750, kDbcInitFlag = 0x0078'2B00;

// Padstate values (PS2SDK libpad: PAD_STATE_*).
constexpr s32 kStateDisconnected = 0, kStateFindPad = 1, kStateStable = 6, kStateExecCmd = 5, kStateNotOpen = 99;
// Request states (PAD_RSTAT_*).
constexpr s32 kRequestComplete = 0, kRequestBusy = 2;
// A DualShock 2 is found and configured about this many vertical blanks after the port is opened (UNVERIFIED).
constexpr u64 kStableAfter = 10, kModeSwitchBlanks = 4, kAlignBlanks = 2;

PadSlot* slot_of(u32 port, u32 slot) {
    PadState& p = services().pad;
    if (port >= 2 || slot >= 4) return nullptr;
    return &p.slots[port][slot];
}

u64 vblanks() { return services().kernel.display().fields; }

// A request that was started finishes at its vertical blank: the mode changes when it does.
void settle(PadSlot& s) {
    if (s.request_pending && vblanks() >= s.request_done_at) {
        s.request_pending = false;
        if (s.request_is_mode) {
            s.id = s.request_mode;
            if (LivePad* live = services().pad.live; live && s.connected)
                live->mode.store(s.id, std::memory_order_relaxed);
        }
    }
}

bool stable(const PadSlot& s) { return s.open && s.connected && vblanks() - s.opened_at_vblank >= kStableAfter; }

s32 state_of(PadSlot& s) {
    settle(s);
    if (!s.open) return kStateNotOpen;
    const u64 t = vblanks() - s.opened_at_vblank;
    if (!s.connected) return t == 0 ? kStateExecCmd : kStateDisconnected;
    if (t == 0) return kStateExecCmd;
    if (t < kStableAfter) return kStateFindPad;
    // The library itself reports EXECCMD (5) while STABLE with a request pending (scePadGetState: state 6 with
    // request state 2 reads as 5). It never reports 2 (FINDCTP1): the game would skip the mode change.
    return s.request_pending ? kStateExecCmd : kStateStable;
}

s32 request_of(PadSlot& s) {
    settle(s);
    if (!s.open) return 0;
    const u64 t = vblanks() - s.opened_at_vblank;
    if (!s.connected) return t == 0 ? kRequestBusy : kRequestComplete;
    if (t < kStableAfter) return kRequestBusy;
    return s.request_pending ? kRequestBusy : kRequestComplete;
}

} // namespace

// scePadInit(mode) (0x00511138): binds the PADMAN servers, checks the module's version and clears the port table. The
// native also resets the open slots, sets *0x00782748 and clears the user callback.
void pad_init(Context& c) {
    Services& s = services();
    // The common initialization at 0x005112d0 clears both port tables even on a repeated call.
    s.pad.slots = {};
    if (s.pad.live) {
        s.pad.live->store_rumble({});
        s.pad.live->mode.store(s.pad.slots[0][0].id, std::memory_order_relaxed);
    }
    s.pad.initialised = true;
    wr32(kPadStateInitFlag, 1);
    wr32(kPadCallbackSlot, 0);
    set_result(c, 1);
}

// scePadPortOpen(port, slot, padArea) (0x00511590): the area must be 64-byte aligned and the port closed. Port 0 slot
// 0 holds a DualShock 2; every other slot is empty.
void pad_port_open(Context& c) {
    const u32 port = arg32(c, 0), slot_number = arg32(c, 1), area = arg32(c, 2);
    PadSlot* s = slot_of(port, slot_number);
    if (!s || (area & 0x3F) != 0 || s->open) return set_result(c, 0);
    *s = PadSlot{};
    s->open = true;
    s->area = area;
    s->opened_at_vblank = vblanks();
    s->connected = port == 0 && slot_number == 0;
    s->id = 0x41; // a DualShock 2 starts in digital mode
    set_result(c, 1);
}

void pad_get_state(Context& c) {
    PadSlot* s = slot_of(arg32(c, 0), arg32(c, 1));
    set_result(c, s ? state_of(*s) : kStateNotOpen);
}

void pad_get_req_state(Context& c) {
    PadSlot* s = slot_of(arg32(c, 0), arg32(c, 1));
    set_result(c, s ? request_of(*s) : 0);
}

// scePadRead(port, slot, rdata) (0x005119e0): copies the newest frame: {0, id, buttons low, buttons high} and, in
// analog mode, the four stick bytes. Buttons are active low: with no input every bit is 1. Returns the length.
void pad_read(Context& c) {
    PadSlot* s = slot_of(arg32(c, 0), arg32(c, 1));
    const u32 out = arg32(c, 2);
    if (!s || !s->open || !stable(*s)) return set_result(c, 0);
    settle(*s);
    ++s->reads;
    const bool analog = s->id == 0x73;
    // Port 1 follows the input script (run --input): frame N is the one the Nth present shows. Buttons are active low.
    PadState& pad = services().pad;
    u16 down = 0;
    std::array<u8, 4> axes = {0x80, 0x80, 0x80, 0x80};
    if (arg32(c, 0) == 0 && arg32(c, 1) == 0 && pad.live) {
        // Play: the keyboard and gamepad. Pressure is not read: the game never enters pressure mode (it calls none of
        // libpad's pressure functions), so a frame is the 4 or 8 bytes scePadRead gives.
        const input::PadFrame f = input::unpack_frame(pad.live->frame.load(std::memory_order_relaxed));
        down = f.buttons;
        axes = f.axes;
        pad.live->reads.fetch_add(1, std::memory_order_relaxed);
    } else if (arg32(c, 0) == 0 && arg32(c, 1) == 0 && !pad.script.empty()) {
        const u64 at = services().graphics.presents + 1;
        down = pad.script.buttons(at);
        axes = pad.script.sticks(at);
        ++pad.scripted_reads;
    }
    const u8 low = static_cast<u8>(~down & 0xFF), high = static_cast<u8>(~(down >> 8) & 0xFF);
    const u8 frame[8] = {0x00, static_cast<u8>(s->id), low, high, axes[0], axes[1], axes[2], axes[3]};
    const u32 length = analog ? 8 : 4;
    for (u32 i = 0; i < length; ++i) guest_write<u8>(out + i, frame[i]);
    set_result(c, static_cast<s32>(length));
}

// scePadSetMainMode(port, slot, mode, lock) (0x00511fb8): 1 selects the analog (DualShock) mode, 0 digital. Accepted
// when the pad is stable with no request pending; the request is busy for a few vertical blanks.
void pad_set_main_mode(Context& c) {
    PadSlot* s = slot_of(arg32(c, 0), arg32(c, 1));
    if (!s) return set_result(c, 0);
    settle(*s);
    if (!stable(*s) || s->request_pending) return set_result(c, 0);
    PadState& p = services().pad;
    ++p.mode_requests;
    s->request_pending = true;
    s->request_is_mode = true;
    s->request_mode = arg32(c, 2) == 1 ? 0x73 : 0x41;
    s->lock = arg32(c, 3) == 3;
    s->request_done_at = vblanks() + kModeSwitchBlanks;
    set_result(c, 1);
}

// scePadInfoAct(port, slot, act, term) (0x00511c50): act -1 asks how many actuators the pad has (the DualShock 2: 2).
void pad_info_act(Context& c) {
    PadSlot* s = slot_of(arg32(c, 0), arg32(c, 1));
    if (!s || !stable(*s)) return set_result(c, 0);
    settle(*s);
    const s32 act = static_cast<s32>(arg32(c, 2));
    set_result(c, act == -1 ? 2 : 0);
}

// scePadSetActAlign(port, slot, align[6]) (0x00512138): which byte of the direct-actuation buffer drives which motor.
void pad_set_act_align(Context& c) {
    PadSlot* s = slot_of(arg32(c, 0), arg32(c, 1));
    if (!s) return set_result(c, 0);
    settle(*s);
    if (!stable(*s) || s->request_pending) return set_result(c, 0);
    for (u32 i = 0; i < 6; ++i) s->align[i] = guest_read<u8>(arg32(c, 2) + i);
    ++services().pad.align_requests;
    s->request_pending = true;
    s->request_is_mode = false;
    s->request_done_at = vblanks() + kAlignBlanks;
    set_result(c, 1);
}

// scePadSetActDirect(port, slot, act[6]) (0x00512070): the rumble request (Sony 3.1 sends it by SIF DMA, not an
// RPC). Recorded; the six bytes are the game's stack, of which only those the alignment maps are meaningful.
void pad_set_act_direct(Context& c) {
    PadSlot* s = slot_of(arg32(c, 0), arg32(c, 1));
    if (!s) return set_result(c, 0);
    settle(*s);
    if (!stable(*s) || s->request_pending) return set_result(c, 0);
    u8 next[6];
    for (u32 i = 0; i < 6; ++i) next[i] = guest_read<u8>(arg32(c, 2) + i);
    for (u32 i = 0; i < 6; ++i)
        if (s->align[i] == 0xFF) next[i] = 0; // an unmapped byte is not interpreted
    if (std::memcmp(next, s->actuator, 6) != 0) ++s->rumble_updates;
    std::memcpy(s->actuator, next, 6);
    if (PadState& pad = services().pad; pad.live && arg32(c, 0) == 0 && arg32(c, 1) == 0)
        pad.live->store_rumble(input::rumble_from_actuators(s->align, s->actuator, 1.0f));
    set_result(c, 1);
}

// sceDbcInit() (0x0051c3b8): the device broker only libmc2's IOP module uses; the library's work area is static.
void dbc_init(Context& c) {
    wr32(kDbcInitFlag, 1);
    set_result(c, 1);
}

} // namespace natives

} // namespace p3fes::system
