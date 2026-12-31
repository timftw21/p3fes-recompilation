// libkernl's SIF layer, the IOP heap, the IOP boot and the module loads, and libkernl's fileio client, as natives
// (DESIGN.txt section 3, "SIF"; knowledge/iop_services.md has each rule with its source). The SIF command and RPC
// layers are replaced at the functions the game calls: sceSifInitRpc and sceSifInitCmd record the initialisation,
// sceSifRebootIop and sceSifSyncIop stand for the IOP boot, sceSifLoadModule accepts the modules whose services are
// bound and records each load, the heap calls hand out handles in the IOP address space. No RPC packet is built or
// decoded: the libraries above sceSifBindRpc and sceSifCallRpc are bound by their own natives.

#include <algorithm>
#include <cstring>

#include "recompiler/ps2_tables.h"
#include "system/audio_source.h"
#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

namespace {

Services* g_services = nullptr;

// The disc's file names as the console's cdrom0: driver returns them: upper case with the ISO 9660 version suffix.

std::string upper(std::string text) {
    for (char& ch : text)
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    return text;
}

// The IOP modules the game loads (knowledge/strings_of_interest.tsv, the boot function 0x00197030) and the services of
// each one the game uses: a module is accepted only when every one of them is bound.
enum ServiceBit : u32 { kSvcPad = 1, kSvcDbc = 2, kSvcMc2 = 4, kSvcSdr = 8, kSvcCri = 16, kSvcKit = 32 };
struct ModuleSpec {
    const char* name;
    u32 services;
};
constexpr ModuleSpec kModules[] = {
    {"SIO2MAN", 0},        {"SIO2D", 0},           {"PADMAN", kSvcPad},   {"DBCMAN", kSvcDbc},
    {"MC2_S1", kSvcMc2},   {"LIBSD", kSvcSdr},     {"CRI_ADXI", kSvcCri}, {"SDRDRV", kSvcSdr},
    {"MODHSYN", kSvcKit},  {"MODMSIN", kSvcKit},   {"MODSESQ", kSvcKit},  {"SKSOUND", kSvcKit},
    {"SKHSYNTH", kSvcKit}, {"SKSESQ", kSvcKit},
};
constexpr const char* kServiceNames[] = {"libpad", "libdbc", "libmc2", "libsdr", "CRI PS2RNA", "the sound kit"};

constexpr u32 kSifCommandFlag = 0x0077F4A8, kSifRpcFlag = 0x0077F4B0, kIopHeapState = 0x0077F558,
              kTtyOpenFlag = 0x0077F490;

} // namespace

Services* running_services() { return g_services; }

Services& services() {
    if (!g_services) throw cpu::GuestStop(cpu::StopReason::KernelError, 0, 0, 0, "a service ran without a Services");
    return *g_services;
}

void stop_iop(const cpu::Context& c, const char* name, u32 server, u32 function, std::string_view what) {
    const u32 caller = static_cast<u32>(c.gpr[31].lo);
    std::string text = name;
    if (!what.empty()) text += std::format(" {}", what);
    // The link register survives tail calls. It identifies a return address,
    // but cannot identify the instruction executing inside this binding.
    cpu::GuestStop s(cpu::StopReason::IopReached, 0, server, function, text);
    s.caller = caller;
    throw s;
}

// ---------------------------------------------------------------------------------------------------------
// The IOP address space
// ---------------------------------------------------------------------------------------------------------

IopMemory::IopMemory() : bytes_(kSize) {}

void IopMemory::reset() {
    std::ranges::fill(bytes_, u8{0});
    blocks_.clear();
    allocated_ = 0;
}

u32 IopMemory::allocate(u32 size) {
    if (size > kSize - kHeapBase) return 0;
    size = (std::max<u32>(size, 1) + 63) & ~63u;
    // First fit between the blocks, from kHeapBase: addresses are reproducible.
    u32 at = kHeapBase;
    for (const auto& [address, length] : blocks_) {
        if (address - at >= size) break;
        at = address + length;
    }
    if (at > kSize || kSize - at < size) return 0;
    blocks_[at] = size;
    allocated_ += size;
    peak_bytes = std::max(peak_bytes, allocated_);
    ++total_allocations;
    return at;
}

bool IopMemory::release(u32 address) {
    const auto it = blocks_.find(address);
    if (it == blocks_.end()) return false;
    allocated_ -= it->second;
    blocks_.erase(it);
    ++total_frees;
    return true;
}

u32 IopMemory::block_size(u32 address) const {
    const auto it = blocks_.find(address);
    return it == blocks_.end() ? 0 : it->second;
}

// ---------------------------------------------------------------------------------------------------------
// Services
// ---------------------------------------------------------------------------------------------------------

Services::Services(Kernel& k, const ServiceOptions& o) : kernel(k), options(o) {
    if (!options.iso.empty()) {
        disc = std::make_unique<DiscReader>(options.iso, options.packages ? options.packages->disc : nullptr);
        root = std::make_unique<IsoVolume>(disc->file(), 0, disc->file().size(), "disc");
        open_movie_volumes(*this);
    }
    if (!options.input_script.empty()) {
        std::string why;
        pad.script = InputScript::parse(options.input_script, why);
        if (!why.empty()) fail("{}", why);
    }
    pad.live = options.live_pad;
    audio = std::make_unique<audio::AudioSystem>();
    sound.spu2_ram.resize(2u << 20);
    audio->mixer.bind_sound_memory(sound.spu2_ram);
    if (!options.audio_capture.empty()) audio->mixer.enable_capture(true);
    try {
        mc2_open_cards(*this);
        install_graphics_hooks(*this);
    } catch (...) {
        mc2_close_cards(*this);
        throw;
    }
    g_services = this;
    if (options.live_audio) start_live_audio();
}

void Services::start_live_audio() {
    // Finish the virtual interval before handing the mixer to the audio thread.
    // Otherwise events posted during boot would play seconds behind the picture.
    if (!options.live_audio) advance_audio();
    options.live_audio = true;
    audio->mixer.go_live(audio::Mixer::samples_at(kernel.now()));
    set_audio_source(
        [](void* user, float* out, int frames) {
            static_cast<audio::Mixer*>(user)->pull(out, static_cast<u32>(frames));
        },
        &audio->mixer);
}

Services::~Services() {
    if (options.live_audio) set_audio_source(nullptr, nullptr); // returns once no pull of the mixer is running
    remove_graphics_hooks();
    mc2_close_cards(*this);
    if (g_services == this) g_services = nullptr;
}

u32 Services::bound_service_mask() { return kSvcPad | kSvcDbc | kSvcMc2 | kSvcSdr | kSvcCri | kSvcKit; }

void Services::signal_event(u32 id) {
    for (Thread& t : kernel.threads)
        if ((t.state == ThreadState::Waiting || t.state == ThreadState::WaitingSuspended) &&
            t.wait == WaitKind::Event && t.wait_id == id)
            kernel.release_waiter(t, 0);
    kernel.request_reschedule();
}

void Services::finish() {
    if (options.live_audio) set_audio_source(nullptr, nullptr); // finish mixing before taking its final statistics
    advance_audio();
    if (!options.audio_capture.empty()) audio->mixer.write_capture(options.audio_capture);
}

void Services::write_report(JsonWriter& out) const {
    out.begin_object();
    out.key("iop").begin_object();
    out.field("reboots", sif.reboots).field("dma_transfers", sif.dma_transfers).field("dma_bytes", sif.dma_bytes);
    out.field("heap_allocations", iop.total_allocations).field("heap_frees", iop.total_frees);
    out.field("heap_live_blocks", iop.allocations()).field("heap_peak_bytes", iop.peak_bytes);
    out.key("modules_loaded").begin_array();
    for (const ModuleRecord& m : modules) {
        out.begin_object().field("id", m.id).field("path", m.path).field("name", m.name).field("args", m.args);
        out.field("size", m.size).end_object();
    }
    out.end_array();
    out.end_object();
    out.key("fileio").begin_object();
    out.field("opens", fileio.opens).field("reads", fileio.reads).field("bytes_read", fileio.bytes_read);
    out.field("directory_reads", fileio.directory_reads).end_object();
    out.key("cdvd").begin_object();
    out.field("inits", cdvd.inits).field("media_mode", cdvd.media_mode).field("reads", cdvd.reads);
    out.field("sectors_read", cdvd.sectors_read).field("failed_reads", cdvd.failed_reads);
    out.field("searches", cdvd.searches).field("breaks", cdvd.breaks).field("syncs", cdvd.syncs);
    out.field("sync_waits", cdvd.sync_waits).field("busy_at_end", cdvd.busy).end_object();
    out.key("pad").begin_object();
    u64 reads = 0, rumble = 0;
    for (const auto& port : pad.slots)
        for (const PadSlot& slot : port) reads += slot.reads, rumble += slot.rumble_updates;
    out.field("initialised", pad.initialised).field("reads", reads).field("rumble_updates", rumble);
    out.field("scripted_reads", pad.scripted_reads).field("script_events", static_cast<u64>(pad.script.size()));
    out.field("mode_requests", pad.mode_requests).field("align_requests", pad.align_requests).end_object();
    out.key("memory_cards").begin_object();
    out.field("initialised", mc2.initialised).field("commands_issued", mc2.issued);
    out.field("commands_completed", mc2.completed).field("busy_refusals", mc2.busy_refusals);
    out.field("bytes_read", mc2.bytes_read).field("bytes_written", mc2.bytes_written);
    out.key("by_command").begin_object();
    static constexpr const char* kNames[16] = {"0", "1", "get_info", "format", "4", "read", "write", "create_file",
                                               "8", "9", "10", "make_dir", "12", "13", "stat", "15"};
    for (size_t i = 0; i < 16; ++i)
        if (mc2.by_command[i]) out.field(kNames[i], mc2.by_command[i]);
    out.end_object();
    out.end_object();
    out.key("sound").begin_object();
    out.field("remote_calls", sound.remote_calls).field("kit_calls", sound.kit_calls);
    out.field("voice_transfers", sound.voice_trans_calls).field("voice_transfer_bytes", sound.voice_trans_bytes);
    out.field("banks_created", sound.banks_created).field("entries_created", sound.entries_created);
    out.field("players_created", sound.players_created).field("sequences_started", sound.sequences_started);
    out.field("sequences_stopped", sound.sequences_stopped);
    out.field("master_volume_core1", sound.params.contains(0x981) ? sound.params.at(0x981) : 0u);
    out.field("mmix_core0", sound.params.contains(0x800) ? sound.params.at(0x800) : 0u);
    out.field("mmix_core1", sound.params.contains(0x801) ? sound.params.at(0x801) : 0u);
    out.end_object();
    out.key("ps2rna").begin_object();
    out.field("references", cri.references).field("exec_calls", cri.exec_calls).field("creates", cri.creates);
    out.field("destroys", cri.destroys).field("samples_transferred", cri.samples_transferred);
    out.field("samples_consumed", cri.samples_consumed).field("samples_underrun", cri.samples_underrun).end_object();
    out.key("movies");
    write_movie_report(out, movie);
    out.key("audio").begin_object();
    out.key("mixer");
    audio->mixer.write_report(out);
    const audio::SoundKit& kit = audio->kit;
    out.field("sequences_started", kit.sequences_started).field("sequences_ended", kit.sequences_ended);
    out.field("stopped_before_first_event", kit.stopped_before_first_event);
    out.field("voice_triggers", kit.triggers).field("voice_releases", kit.releases);
    out.field("tones_missing", kit.missing_tones).field("events_unknown", kit.unknown_events);
    out.field("midi_notes", kit.midi_notes);
    if (!sound.kit_error.empty()) out.field("kit_error", sound.kit_error);
    out.end_object();
    out.key("graphics");
    write_graphics_report(out, graphics);
    out.end_object();
}

void Services::read_disc(u32 lba, u64 offset, std::span<u8> out) const {
    disc->file().read(u64{lba} * kSectorSize + offset, out);
}

// ---------------------------------------------------------------------------------------------------------
// The natives
// ---------------------------------------------------------------------------------------------------------

namespace natives {

using cpu::Context;

// sceSifInitRpc (0x005068a8) and sceSifInitCmd (0x00506148): the SIF command and RPC layers come up. The native
// records it and fills the guest structures that translated code still reads (knowledge/iop_services.md S-SIF-INIT):
// the command table sceSifAddCmdHandler walks. No DMA handler is registered, no hardware register is read, nothing
// waits for an IOP.
void sif_init_cmd(Context&) {
    Services& s = services();
    if (rd32(kSifCommandFlag)) return;
    wr32(kSifCommandFlag, 1);
    s.sif.command_layer_up = true;
    // cmd_data (0x00966a58): receive buffers, the IOP's command buffer (any nonzero address), the system handler table
    // of 32 entries of 12 bytes and the software register bank; handlers 0 and 1 as sceSifInitCmd installs them.
    constexpr u32 cmd_data = 0x0096'6A58, handlers = 0x0096'6A80, sregs = 0x0096'6C00;
    wr32(cmd_data + 0x00, 0x2096'6980);
    wr32(cmd_data + 0x04, 0x2096'6A00);
    wr32(cmd_data + 0x08, 0x0000'2000); // the IOP's command buffer
    wr32(cmd_data + 0x0C, handlers);
    wr32(cmd_data + 0x10, 0x20);
    wr32(cmd_data + 0x14, 0);
    wr32(cmd_data + 0x18, 0);
    wr32(cmd_data + 0x1C, sregs);
    std::memset(guest_ptr(handlers), 0, 0x20 * 12);
    wr32(handlers + 0, 0x0050'5F68), wr32(handlers + 4, cmd_data);
    wr32(handlers + 12, 0x0050'5F48), wr32(handlers + 16, cmd_data);
    std::memset(guest_ptr(sregs), 0, 0x20 * 4);
}

void sif_init_rpc(Context& c) {
    Services& s = services();
    if (rd32(kSifRpcFlag) != 0) return;
    wr32(kSifRpcFlag, 1);
    s.sif.rpc_layer_up = true;
    sif_init_cmd(c);
}

// sceSifRebootIop(img) (0x0050ca18): the IOP restarts from an image. Only the SDK 3.1 replacement image the game
// names is accepted (LIB31/IOPRP310.IMG must exist on the disc); the IOP's memory, heap and loaded modules are gone
// and the SIF layers must be initialised again (the translated function's own side effect). Returns 1: sent.
void sif_reboot_iop(Context& c) {
    Services& s = services();
    const std::string image = guest_string(arg32(c, 0), 80);
    if (upper(image) != "CDROM0:\\LIB31\\IOPRP310.IMG;1")
        stop_iop(c, "sceSifRebootIop", 0xFFFF'FFFFu, 0xFFFF'FFFFu, std::format("image '{}'", image));
    if (!s.root || !s.root->find("LIB31/IOPRP310.IMG"))
        stop_iop(c, "sceSifRebootIop", 0xFFFF'FFFFu, 0xFFFF'FFFFu, "LIB31/IOPRP310.IMG is not on the disc");
    ++s.sif.reboots;
    wr32(kSifCommandFlag, 0);
    wr32(kSifRpcFlag, 0);
    s.sif.command_layer_up = s.sif.rpc_layer_up = false;
    s.sif.heap_initialised = false;
    cdvd_abort(s);
    s.fileio.files = {};
    s.iop.reset();
    s.modules.clear();
    s.cdvd.initialised = false;
    s.cdvd.media_mode = 0;
    s.cdvd.error = 0;
    set_result(c, 1);
}

// sceSifSyncIop() (0x0050c9c8): the IOP has finished booting (immediately, here); the translated function also
// forgets the DECI2 TTY connection (0x005035e0 stores 0 at 0x0077f490).
void sif_sync_iop(Context& c) {
    wr32(kTtyOpenFlag, 0);
    set_result(c, 1);
}

// sceSifLoadModule(path, arglen, args) (0x0050c4e8): returns the module id, never a negative value (the game retries
// a negative result for ever). Accepts a LIB31 module the game loads whose services are all bound; anything else stops
// the run (IopReached). Each load is recorded with its path and arguments.
void sif_load_module(Context& c) {
    Services& s = services();
    const std::string path = guest_string(arg32(c, 0), 0xFC);
    const s32 arglen = static_cast<s32>(arg32(c, 1));
    const u32 args = arg32(c, 2);
    std::string name;
    const ModuleSpec* spec = nullptr;
    const std::string wanted = upper(path);
    for (const ModuleSpec& m : kModules)
        if (wanted == std::format("CDROM0:\\LIB31\\{}.IRX;1", m.name)) {
            spec = &m;
            name = m.name;
        }
    if (!spec) stop_iop(c, "sceSifLoadModule", 0x8000'0006u, 0, std::format("'{}': not a module the game loads", path));
    const u32 missing = spec->services & ~Services::bound_service_mask();
    if (missing) {
        std::string list;
        for (u32 bit = 0; bit < 6; ++bit)
            if (missing & (1u << bit)) list += std::format("{}{}", list.empty() ? "" : ", ", kServiceNames[bit]);
        stop_iop(c, "sceSifLoadModule", 0x8000'0006u, 0, std::format("{}: {} not bound yet", name, list));
    }
    const IsoEntry* file = s.root ? s.root->find(std::format("LIB31/{}.IRX", name)) : nullptr;
    if (!file) stop_iop(c, "sceSifLoadModule", 0x8000'0006u, 0, std::format("{} is not on the disc", name));
    ModuleRecord m;
    m.id = s.sif.next_module_id++;
    m.path = path;
    m.name = name;
    m.size = file->size;
    if (arglen > 0 && args) {
        for (s32 i = 0; i < std::min<s32>(arglen, 0xFC); ++i) {
            const u8 ch = guest_read<u8>(args + static_cast<u32>(i));
            m.args += ch ? static_cast<char>(ch) : ' ';
        }
        while (!m.args.empty() && m.args.back() == ' ') m.args.pop_back();
    }
    if (name == "SKSOUND") s.audio->kit.start_timer(audio::Mixer::samples_at(s.kernel.now()));
    s.modules.push_back(m);
    set_result(c, static_cast<s32>(m.id));
}

// The IOP heap (libkernl 0x0050b598 init, 0x0050b620 allocate, 0x0050b690 allocate with mode and address, 0x0050b710
// and 0x0050b788 free). An allocation is a handle in the IOP address space that only native services resolve.
void sif_init_iop_heap(Context& c) {
    Services& s = services();
    wr32(kIopHeapState, 0);
    s.sif.heap_initialised = true;
    set_result(c, 0);
}

void sif_alloc_iop_heap(Context& c) { set_result(c, static_cast<s32>(services().iop.allocate(arg32(c, 0)))); }
// sceSifAllocSysMemory-like (a0 mode, a1 size, a2 address): every call passes mode 0 and address 0.
void sif_alloc_sys_memory(Context& c) {
    if (arg32(c, 0) != 0 || arg32(c, 2) != 0)
        stop_iop(c, "IOP heap function 4", 0x8000'0003u, 4, "with a mode or an address: only the plain allocation is bound");
    set_result(c, static_cast<s32>(services().iop.allocate(arg32(c, 1))));
}
void sif_free_iop_heap(Context& c) { set_result(c, services().iop.release(arg32(c, 0)) ? 0 : -1); }

// sceSifSetDma(dmat, count) (the user wrapper 0x00506088): each descriptor {src, dest, size, attr} moves `size`
// bytes from EE memory to the IOP address `dest`. The copy is done at once (the meaning of the transfer);
// sceSifDmaStat then reports it finished. Returns a fresh nonzero id.
void sif_set_dma(Context& c) {
    Services& s = services();
    const u32 list = arg32(c, 0);
    const s32 count = static_cast<s32>(arg32(c, 1));
    if (count <= 0 || count >= 0x20) return set_result(c, 0);
    if (!guest_ram_range(list, 16u * static_cast<u32>(count))) return set_result(c, 0);
    for (s32 i = 0; i < count; ++i) {
        const u32 entry = list + 16 * static_cast<u32>(i);
        const u32 source = rd32(entry), destination = rd32(entry + 4), size = rd32(entry + 8);
        if (size == 0) continue;
        if (!s.iop.contains(destination, size))
            stop_iop(c, "sceSifSetDma", 0xFFFF'FFFFu, 0xFFFF'FFFFu,
                     std::format("to IOP address 0x{:x} size 0x{:x}: outside the IOP address space", destination, size));
        if (!guest_ram_range(source, size))
            stop_iop(c, "sceSifSetDma", 0xFFFF'FFFFu, 0xFFFF'FFFFu,
                     std::format("from EE address 0x{:x} size 0x{:x}: outside main RAM", source, size));
    }
    for (s32 i = 0; i < count; ++i) {
        const u32 entry = list + 16 * static_cast<u32>(i);
        const u32 source = rd32(entry), destination = rd32(entry + 4), size = rd32(entry + 8);
        if (!size) continue;
        std::memcpy(s.iop.data(destination), guest_ptr(source), size);
        s.sif.dma_bytes += size;
    }
    ++s.sif.dma_transfers;
    if (!s.sif.next_dma_id) ++s.sif.next_dma_id;
    set_result(c, static_cast<s32>(s.sif.next_dma_id++));
}

// ---- fileio: sceOpen, sceClose, sceRead, sceLseek, sceIoctl, sceDopen, sceDclose, sceDread ----
//
// libkernl's fileio client (server 0x80000001) numbers descriptors 0 to 31 by table slot. The paths the game uses
// are "rom0:ROMVER" (display set-up) and the disc's root directory "cdrom0:\" (the DVD check task). Every other
// device is a development leftover (host:, pfs0:, hdd) and stops the run.

namespace {

constexpr s32 kBadDescriptor = -9, kNoSlot = -19, kNoEntry = -2;

[[noreturn]] void stop_device(Context& c, const char* name, const std::string& path) {
    stop_iop(c, name, 0x8000'0001u, 0xFFFF'FFFFu, std::format("'{}': a development device, not bound", path));
}

FileEntry* descriptor(s32 fd) {
    FileIoState& f = services().fileio;
    if (fd < 0 || fd >= static_cast<s32>(f.files.size()) || !f.files[static_cast<size_t>(fd)].used) return nullptr;
    return &f.files[static_cast<size_t>(fd)];
}

s32 allocate_descriptor(FileEntry*& out) {
    FileIoState& f = services().fileio;
    for (size_t i = 0; i < f.files.size(); ++i)
        if (!f.files[i].used) {
            f.files[i] = FileEntry{};
            f.files[i].used = true;
            out = &f.files[i];
            return static_cast<s32>(i);
        }
    return kNoSlot;
}

} // namespace

void fio_open(Context& c) {
    Services& s = services();
    const std::string path = guest_string(arg32(c, 0), 0x400);
    const u32 flags = arg32(c, 1);
    ++s.fileio.opens;
    const std::string wanted = upper(path);
    FileEntry* entry = nullptr;
    if (wanted == "ROM0:ROMVER") {
        // The console's ROM version string: "0200AC20050620", a newline and a terminating NUL (16 bytes). The game
        // reads one byte at a time and tests the date after 2001-06-08 (UNVERIFIED: the real file's bytes).
        if ((flags & 3) != 1) stop_device(c, "sceOpen", path);
        const s32 fd = allocate_descriptor(entry);
        if (fd < 0) return set_result(c, fd);
        entry->path = path;
        const char text[] = "0200AC20050620\n";
        entry->content.assign(text, text + sizeof text); // with the NUL
        return set_result(c, fd);
    }
    if (wanted.starts_with("CDROM0:") && s.root) {
        if ((flags & 3) != 1) stop_device(c, "sceOpen", path);
        std::string name = wanted.substr(7);
        for (char& ch : name)
            if (ch == '\\') ch = '/';
        while (name.starts_with("/")) name.erase(0, 1);
        if (name.size() >= 2 && name.ends_with(";1")) name.resize(name.size() - 2);
        const IsoEntry* file = s.root->find(name);
        if (!file) return set_result(c, kNoEntry);
        const s32 fd = allocate_descriptor(entry);
        if (fd < 0) return set_result(c, fd);
        entry->path = path;
        entry->on_disc = true;
        entry->lba = file->lba;
        entry->size = file->size;
        return set_result(c, fd);
    }
    stop_device(c, "sceOpen", path);
}

void fio_close(Context& c) {
    FileEntry* f = descriptor(static_cast<s32>(arg32(c, 0)));
    if (!f || f->directory) return set_result(c, kBadDescriptor);
    *f = FileEntry{};
    set_result(c, 0);
}

// sceRead(fd, buf, size) returns the bytes read; zero at the end of the file, where nothing is written.
void fio_read(Context& c) {
    Services& s = services();
    FileEntry* f = descriptor(static_cast<s32>(arg32(c, 0)));
    if (!f || f->directory) return set_result(c, kBadDescriptor);
    const u32 buffer = arg32(c, 1);
    const s32 size = static_cast<s32>(arg32(c, 2));
    if (size < 0) return set_result(c, -22);
    ++s.fileio.reads;
    u64 total = f->on_disc ? f->size : f->content.size();
    u64 n = f->position >= total ? 0 : std::min<u64>(static_cast<u64>(size), total - f->position);
    if (n) {
        if (f->on_disc)
            s.read_disc(f->lba, f->position, {guest_ptr(buffer), static_cast<size_t>(n)});
        else
            std::memcpy(guest_ptr(buffer), f->content.data() + f->position, static_cast<size_t>(n));
        f->position += n;
        s.fileio.bytes_read += n;
    }
    set_result(c, static_cast<s32>(n));
}

void fio_lseek(Context& c) {
    FileEntry* f = descriptor(static_cast<s32>(arg32(c, 0)));
    if (!f || f->directory) return set_result(c, kBadDescriptor);
    const s64 offset = static_cast<s32>(arg32(c, 1));
    const u64 total = f->on_disc ? f->size : f->content.size();
    s64 base = 0;
    switch (arg32(c, 2)) {
    case 0: base = 0; break;
    case 1: base = static_cast<s64>(f->position); break;
    case 2: base = static_cast<s64>(total); break;
    default: return set_result(c, -22);
    }
    // fioLseek returns a signed 32-bit offset. A failed seek must not move the cursor.
    if (base + offset < 0 || base + offset > INT32_MAX) return set_result(c, -22);
    f->position = static_cast<u64>(base + offset);
    set_result(c, static_cast<s32>(f->position));
}

// sceIoctl(fd, cmd, arg): command 1 asks whether an asynchronous request is outstanding (none ever is: every call
// here completes at once).
void fio_ioctl(Context& c) {
    const s32 command = static_cast<s32>(arg32(c, 1));
    if (command != 1) stop_iop(c, "sceIoctl", 0x8000'0001u, 5, std::format("command {}", command));
    if (!descriptor(static_cast<s32>(arg32(c, 0)))) return set_result(c, kBadDescriptor);
    if (const u32 out = arg32(c, 2)) wr32(out, 0);
    set_result(c, 0);
}

void fio_dopen(Context& c) {
    const std::string path = guest_string(arg32(c, 0), 0x400);
    const std::string wanted = upper(path);
    if (wanted != "CDROM0:\\" && wanted != "CDROM0:" && wanted != "CDROM0:/") stop_device(c, "sceDopen", path);
    FileEntry* entry = nullptr;
    const s32 fd = allocate_descriptor(entry);
    if (fd < 0) return set_result(c, fd);
    entry->path = path;
    entry->directory = true;
    set_result(c, fd);
}

void fio_dclose(Context& c) {
    FileEntry* f = descriptor(static_cast<s32>(arg32(c, 0)));
    if (!f || !f->directory) return set_result(c, kBadDescriptor);
    *f = FileEntry{};
    set_result(c, 0);
}

// sceDread(fd, dirent): writes an iox_dirent (0x144 bytes: stat +0 with the mode, attribute and size, the name at
// +0x40) and returns 1; 0 at the end of the directory.
void fio_dread(Context& c) {
    Services& s = services();
    FileEntry* f = descriptor(static_cast<s32>(arg32(c, 0)));
    if (!f || !f->directory) return set_result(c, kBadDescriptor);
    const u32 out = arg32(c, 1);
    ++s.fileio.directory_reads;
    if (!s.root || f->entry_index >= s.root->root_entries().size()) return set_result(c, 0);
    const auto& item = s.root->root_entries()[f->entry_index++];
    std::memset(guest_ptr(out), 0, 0x144);
    wr32(out, item.directory ? 0x1000u : 0x2000u);
    wr32(out + 8, item.size);
    std::memcpy(guest_ptr(out + 0x40), item.name.data(), std::min<size_t>(item.name.size(), 255));
    set_result(c, 1);
}

} // namespace natives

} // namespace p3fes::system
