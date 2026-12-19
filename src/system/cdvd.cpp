// libcdvd as natives (DESIGN.txt section 3, "cdvd"; knowledge/iop_services.md S-CDVD rules). The game reads the
// disc with one call, sceCdRead(lsn, sectors, buffer, mode), asynchronous and polled with sceCdSync(1) and
// sceCdGetError, under CRI's CVFS and SRD code, which stay translated. Here the read goes to an I/O thread that reads
// 2,048-byte sectors from the verified disc image (positional, read-only); the EE thread collects the sectors when
// the read's completion falls due on the virtual clock, and only then do they appear in guest memory and the busy
// flag clear. The completion time is a fixed latency after the request, so two runs agree whatever the host does; when
// the I/O thread is not done by then the EE thread waits for it (DiscReader::host_waits counts that).

#include <algorithm>
#include <cstring>
#include <charconv>

#include "diagnostics/perf_zones.h"

#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

// ---------------------------------------------------------------------------------------------------------
// The I/O thread
// ---------------------------------------------------------------------------------------------------------

DiscReader::DiscReader(const fs::path& iso, std::shared_ptr<const FileSource> modded)
    : file_(modded ? std::move(modded) : std::make_shared<InputFile>(iso)), thread_([this] { run(); }) {}

DiscReader::~DiscReader() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

std::shared_ptr<DiscRequest> DiscReader::submit(u32 lsn, u32 sectors) {
    auto request = std::make_shared<DiscRequest>();
    request->lsn = lsn;
    request->sectors = sectors;
    {
        std::lock_guard lock(mutex_);
        queue_.push_back(request);
    }
    wake_.notify_one();
    return request;
}

void DiscReader::wait(DiscRequest& request) {
    perf::ZoneScope zone(perf::Zone::DiscWait);
    std::unique_lock lock(mutex_);
    if (!request.done) ++host_waits;
    finished_.wait(lock, [&] { return request.done; });
}

void DiscReader::abandon(const std::shared_ptr<DiscRequest>& request) {
    std::lock_guard lock(mutex_);
    if (std::erase(queue_, request)) {
        request->failed = request->done = true;
        request->error = 1; // SCECdErABRT
        finished_.notify_all();
    }
}

void DiscReader::run() {
    for (;;) {
        std::shared_ptr<DiscRequest> request;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) return;
            request = queue_.front();
            queue_.pop_front();
        }
        // Positional reads of the sectors the disc has; the rest of a request past the end of the image is an error.
        const u64 total = file_->size() / kSectorSize;
        std::vector<u8> data;
        const u64 available = request->lsn >= total ? 0 : std::min<u64>(request->sectors, total - request->lsn);
        u32 error = 0;
        if (available < request->sectors) error = available ? 0x32 : 0x20; // SCECdErEOM or SCECdErIPI
        try {
            data.resize(available * kSectorSize);
            if (available) file_->read(u64{request->lsn} * kSectorSize, data);
        } catch (const std::exception&) {
            data.clear(); // a failed host read has no confirmed sector count
            error = 0x30; // SCECdErREAD
        }
        {
            std::lock_guard lock(mutex_);
            request->data = std::move(data);
            request->failed = error != 0;
            request->error = error;
            request->done = true;
        }
        finished_.notify_all();
    }
}

// The completion event: the virtual clock reached the time the read was due.
void cdvd_complete(u64 generation, u64) {
    Services& s = services();
    CdvdState& cd = s.cdvd;
    if (generation != cd.generation || !cd.busy || !cd.pending) return; // aborted by sceCdBreak or a new sceCdInit
    perf::ZoneScope zone(perf::Zone::Disc);
    s.disc->wait(*cd.pending);
    const DiscRequest& request = *cd.pending;
    if (!request.data.empty()) std::memcpy(guest_ptr(cd.pending_buffer), request.data.data(), request.data.size());
    cd.error = request.error;
    if (request.failed) ++cd.failed_reads;
    cd.sectors_read += request.data.size() / kSectorSize;
    cd.pending.reset();
    cd.pending_buffer = 0;
    cd.completion_time = 0;
    cd.busy = false;
    --s.kernel.io_in_flight;
    s.signal_event(Services::kCdvdEvent);
}

// ---------------------------------------------------------------------------------------------------------
// The natives: libcdvd's public functions (platform-bindings.tsv gives each address)
// ---------------------------------------------------------------------------------------------------------

void cdvd_abort(Services& s) {
    CdvdState& cd = s.cdvd;
    if (!cd.busy) return;
    s.kernel.cancel_native(&cdvd_complete, cd.generation);
    s.disc->abandon(cd.pending);
    ++cd.generation;
    cd.pending.reset();
    cd.pending_buffer = 0;
    cd.completion_time = 0;
    cd.error = 1; // SCECdErABRT, including when the host finished before the virtual deadline
    cd.busy = false;
    --s.kernel.io_in_flight;
    s.signal_event(Services::kCdvdEvent);
}

namespace natives {

using cpu::Context;

// sceCdInit(mode) (0x00510460): mode 5 shuts the library down, anything else starts it; the IOP's cdvd state is new
// after a reboot. Returns 1 (the retail IOP's answer).
void cd_init(Context& c) {
    Services& s = services();
    cdvd_abort(s);
    ++s.cdvd.inits;
    s.cdvd.initialised = arg32(c, 0) != 5;
    if (!s.cdvd.initialised) s.cdvd.media_mode = 0;
    s.cdvd.error = 0;
    set_result(c, 1);
}

// sceCdMmode(media) (0x00511040): 1 CD, 2 DVD; returns 1.
void cd_mmode(Context& c) {
    services().cdvd.media_mode = arg32(c, 0);
    set_result(c, 1);
}

// sceCdDiskReady(mode) (0x00510960): the disc is in and spinning: SCECdComplete (2), without waiting.
void cd_disk_ready(Context& c) { set_result(c, 2); }

// sceCdSync(mode) (0x00510148): mode 0 waits until no read is in flight and returns 0; any other mode returns 1
// while one is, else 0.
void cd_sync(Context& c) {
    Services& s = services();
    CdvdState& cd = s.cdvd;
    ++cd.syncs;
    if (arg32(c, 0) == 0) {
        while (cd.busy) {
            ++cd.sync_waits;
            s.kernel.block_current(WaitKind::Event, Services::kCdvdEvent);
        }
        return set_result(c, 0);
    }
    set_result(c, cd.busy ? 1 : 0);
}

// sceCdRead(lsn, sectors, buffer, mode) (0x00510b80): asynchronous. Returns 1 when the read was accepted, 0 when
// another is in flight (the library never queues a second one) or the arguments cannot be read.
void cd_read(Context& c) {
    Services& s = services();
    CdvdState& cd = s.cdvd;
    const u32 lsn = arg32(c, 0), sectors = arg32(c, 1), buffer = arg32(c, 2), mode = arg32(c, 3);
    // A diagnostic: P3FES_TRACE_CD=1 prints every read request (and whether it was refused) to stderr.
    if (static const bool trace = std::getenv("P3FES_TRACE_CD") != nullptr; trace)
        std::fprintf(stderr, "CDREAD t=%llu lsn=%u sectors=%u buffer=%08x%s\n",
                     static_cast<unsigned long long>(s.kernel.now()), lsn, sectors, buffer,
                     (!cd.initialised || cd.busy || buffer == 0) ? " REFUSED" : "");
    if (!s.disc || !cd.initialised || cd.busy || !buffer || !guest_ram_range(buffer, u64{sectors} * kSectorSize))
        return set_result(c, 0);
    // The read mode {trycount, spindle control, data pattern}: the game's is {0, 0, 0}; 2,328 and 2,340-byte
    // sectors are CD-only.
    if (mode && guest_read<u8>(mode + 2) != 0)
        stop_iop(c, "sceCdRead", 0x8000'0595u, 1, "with a data pattern other than 2,048-byte sectors");
    ++cd.reads;
    cd.error = 0;
    if (sectors == 0) return set_result(c, 1);
    cd.pending = s.disc->submit(lsn, sectors);
    cd.pending_buffer = buffer;
    cd.busy = true;
    ++s.kernel.io_in_flight;
    u64 latency = s.options.disc_latency_cycles;
    // A diagnostic: P3FES_DISC_LATENCY_US=<microseconds> replaces the fixed 1 ms (S-CDVD-TIME), per request.
    static const char* const latency_env = std::getenv("P3FES_DISC_LATENCY_US");
    if (latency_env) {
        u64 usec = 0;
        const char* end = latency_env + std::strlen(latency_env);
        const auto parsed = std::from_chars(latency_env, end, usec);
        if (parsed.ec == std::errc{} && parsed.ptr == end) {
            const auto cycles = static_cast<unsigned __int128>(usec) * kEeHz / 1'000'000;
            latency = static_cast<u64>(std::min<unsigned __int128>(cycles, UINT64_MAX));
        }
    }
    const u64 now = s.kernel.now();
    cd.completion_time = now + std::min(latency, UINT64_MAX - now);
    s.kernel.schedule_native(cd.completion_time, &cdvd_complete, cd.generation, 0);
    set_result(c, 1);
}

// sceCdGetError() (0x00510ef0): the last read's error (0 none).
void cd_get_error(Context& c) { set_result(c, static_cast<s32>(services().cdvd.error)); }

// sceCdBreak() (0x00510f88): aborts the read in flight (its buffer is left as it was) and returns 1.
void cd_break(Context& c) {
    Services& s = services();
    ++s.cdvd.breaks;
    cdvd_abort(s);
    set_result(c, 1);
}

// sceCdGetDiskType() (0x00510e30): SCECdPS2DVD.
void cd_get_disk_type(Context& c) { set_result(c, 0x14); }

// sceCdLayerSearchFile(fp, path, layer) (0x0050fc38): looks the path up in the disc's ISO 9660 directory (the
// path is upper case with backslashes and the ";1" suffix, as the CRI layer builds it) and writes the 0x24-byte
// result {lsn, size, name[16], date[8], extra}. Returns 1 when found. A read in flight makes the library refuse.
void cd_search_file(Context& c) {
    Services& s = services();
    const u32 out = arg32(c, 0);
    std::string path = guest_string(arg32(c, 1), 0x100);
    ++s.cdvd.searches;
    if (s.cdvd.busy || arg32(c, 2) != 0 || !s.root) return set_result(c, 0);
    for (char& ch : path)
        if (ch == '\\') ch = '/';
    while (path.starts_with("/")) path.erase(0, 1);
    if (path.size() >= 2 && path.ends_with(";1")) path.resize(path.size() - 2);
    const IsoEntry* file = s.root->find(path);
    std::memset(guest_ptr(out), 0, 0x24);
    if (!file) return set_result(c, 0);
    const std::string name = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1) + ";1";
    wr32(out + 0, file->lba);
    wr32(out + 4, file->size);
    std::memcpy(guest_ptr(out + 8), name.c_str(), std::min<size_t>(name.size(), 15));
    // The recording date as raw bytes {unused, second, minute, hour, day, month, year}: nothing reads it
    // (UNVERIFIED layout).
    unsigned year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (std::sscanf(file->recorded.c_str(), "%u-%u-%u %u:%u:%u", &year, &month, &day, &hour, &minute, &second) == 6) {
        const u8 date[8] = {0, static_cast<u8>(second), static_cast<u8>(minute), static_cast<u8>(hour), static_cast<u8>(day),
                            static_cast<u8>(month), static_cast<u8>(year & 0xFF), static_cast<u8>(year >> 8)};
        std::memcpy(guest_ptr(out + 0x18), date, 8);
    }
    set_result(c, 1);
}

} // namespace natives

} // namespace p3fes::system
