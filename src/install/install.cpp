#include "install/install.h"

#include <print>

#include "common/sha256.h"
#include "install/disc.h"
#include "install/iop.h"
#include "recompiler/elf.h"

namespace p3fes {

namespace {

struct FileHash {
    std::string container;  // "disc" or the CVM's name
    IsoEntry entry;
    u64 offset = 0;  // absolute byte offset in the ISO
    std::string sha256;
};

struct DiscHashes {
    std::string iso_sha256;
    std::vector<FileHash> files;  // root files first, then each CVM's, each in path order
};

// One sequential pass over the ISO: the whole image's SHA-256 and every file's, root and CVM files alike.
DiscHashes hash_disc(const Disc& disc) {
    struct Job {
        size_t index;
        u64 start, end;
        Sha256 hasher;
    };
    DiscHashes result;
    for (const IsoEntry& e : disc.root().files())
        result.files.push_back({"disc", e, disc.root().file_offset(e), {}});
    for (const CvmArchive& cvm : disc.cvms())
        for (const IsoEntry& e : cvm.volume->files())
            result.files.push_back({cvm.name, e, cvm.volume->file_offset(e), {}});

    std::vector<Job> jobs;
    jobs.reserve(result.files.size());
    for (size_t i = 0; i < result.files.size(); ++i)
        jobs.push_back({i, result.files[i].offset, result.files[i].offset + result.files[i].entry.size, {}});
    std::ranges::sort(jobs, [](const Job& a, const Job& b) { return a.start < b.start; });

    const u64 size = disc.file().size();
    constexpr u64 kChunk = 16ull << 20;
    std::vector<u8> buffer(kChunk);
    Sha256 whole;
    size_t next_job = 0;
    std::vector<Job*> active;
    u64 reported = 0;
    for (u64 at = 0; at < size; at += kChunk) {
        const u64 n = std::min(kChunk, size - at);
        const std::span<u8> chunk(buffer.data(), n);
        disc.file().read(at, chunk);
        whole.update(chunk);
        const u64 end = at + n;
        while (next_job < jobs.size() && jobs[next_job].start < end) active.push_back(&jobs[next_job++]);
        for (Job* j : active) {
            const u64 from = std::max(j->start, at), to = std::min(j->end, end);
            if (from < to) j->hasher.update(chunk.subspan(from - at, to - from));
        }
        std::erase_if(active, [&](Job* j) {
            if (j->end > end) return false;
            result.files[j->index].sha256 = hex(j->hasher.finish());
            return true;
        });
        if (end - reported >= (512ull << 20) || end == size) {
            std::println(stderr, "  hashing {:3}% ({} of {})", end * 100 / size, format_size(end), format_size(size));
            reported = end;
        }
    }
    // Files of zero length, or past the image's end (a bad image), finish here.
    for (; next_job < jobs.size(); ++next_job) active.push_back(&jobs[next_job]);
    for (Job* j : active) result.files[j->index].sha256 = hex(j->hasher.finish());
    result.iso_sha256 = hex(whole.finish());
    return result;
}

// The checks before hashing, with the reason when the disc is not the supported one.
void check_identity(const Disc& disc) {
    const std::string cnf = disc.system_cnf();
    const std::string boot = boot_executable(cnf);
    if (boot != supported::kBootFile) {
        const std::string known = known_release(boot);
        fail("this disc boots {}{}; the supported game is Persona 3 FES (USA), {}", boot.empty() ? "nothing" : boot,
             known.empty() ? "" : " (" + known + ")", supported::kSerial);
    }
    if (disc.file().size() != supported::kIsoSize)
        fail("the image is {} bytes; the supported disc is {} bytes. It is a bad or modified dump", disc.file().size(),
             supported::kIsoSize);
    for (const std::string_view name : supported::kCvmNames) (void)disc.cvm(name);
}

void write_volume_info(JsonWriter& j, const IsoVolumeInfo& v) {
    j.begin_object();
    j.field("system_id", v.system_id).field("volume_id", v.volume_id).field("application_id", v.application_id);
    j.field("publisher_id", v.publisher_id).field("preparer_id", v.preparer_id);
    j.field("copyright_file_id", v.copyright_file_id).field("created", v.created).field("modified", v.modified);
    j.field("sectors", v.volume_space_sectors).field("directories", v.directories);
    j.end_object();
}

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

void write_executable(JsonWriter& j, const EeImage& elf, std::string_view sha256) {
    j.begin_object();
    j.field("file", supported::kBootFile).field("size", elf.bytes().size()).field("sha256", sha256);
    j.field("entry", hex32(elf.entry())).field("gp", hex32(elf.gp()));
    j.field("flags", hex32(elf.flags()));
    j.key("flags_decoded").begin_array();
    if ((elf.flags() & 0xf0000000) == 0x20000000) j.value("EF_MIPS_ARCH_3");
    if ((elf.flags() & 0x00ff0000) == 0x00920000) j.value("EF_MIPS_MACH_5900");
    if ((elf.flags() & 0x0000f000) == 0x00004000) j.value("EF_MIPS_ABI_EABI64");
    j.end_array();
    j.field("comment", elf.comment());
    j.field("image_start", hex32(elf.base())).field("image_end", hex32(elf.end()));
    j.key("segments").begin_array();
    for (const ElfSegment& s : elf.segments()) {
        j.begin_object();
        j.field("type", s.type).field("offset", hex32(s.offset)).field("vaddr", hex32(s.vaddr));
        j.field("filesz", s.filesz).field("memsz", s.memsz);
        j.field("flags",
                std::format("{}{}{}", s.flags & 4 ? "r" : "-", s.flags & 2 ? "w" : "-", s.flags & 1 ? "x" : "-"));
        j.field("align", s.align);
        j.end_object();
    }
    j.end_array();
    j.key("sections").begin_array();
    for (const ElfSection& s : elf.sections()) {
        if (s.name.empty() && s.type == 0) continue;
        j.begin_object();
        j.field("name", s.name).field("type", hex32(s.type)).field("flags", hex32(s.flags));
        j.field("addr", hex32(s.addr)).field("size", s.size);
        j.end_object();
    }
    j.end_array();
    j.end_object();
}

std::string version_text(u16 v) { return std::format("{}.{}", v >> 8, v & 0xff); }

std::string libraries_text(const std::vector<IopLibrary>& libs, bool exports) {
    std::string text;
    for (const IopLibrary& l : libs) {
        if (!text.empty()) text += "; ";
        text += std::format("{} v{}", l.name, version_text(l.version));
        if (exports) {
            text += std::format(" [{}]", l.slots);
        } else {
            text += " (";
            for (size_t i = 0; i < l.functions.size(); ++i) text += std::format("{}{}", i ? "," : "", l.functions[i]);
            text += ")";
        }
    }
    return text;
}

struct IopRecord {
    std::string container, path;
    u64 size = 0;
    std::string sha256;
    std::optional<IrxModule> irx;
    std::string note;
};

std::vector<IopRecord> iop_records(const Disc& disc, const DiscHashes& hashes) {
    std::vector<IopRecord> records;
    const auto add = [&](const FileHash& f, const IsoVolume& volume) {
        const std::string ext = lower(fs::path(f.entry.path).extension().string());
        if (ext != ".irx" && ext != ".img") return;
        const std::vector<u8> bytes = volume.read_all(f.entry);
        IopRecord r{f.container, f.entry.path, f.entry.size, f.sha256, std::nullopt, {}};
        if (ext == ".irx") {
            r.irx = parse_irx(bytes, f.entry.path);
            records.push_back(std::move(r));
            return;
        }
        const auto entries = parse_romdir(bytes, f.entry.path);
        r.note = std::format("IOP image, {} ROMDIR entries", entries.size());
        records.push_back(r);
        for (const RomdirEntry& e : entries) {
            if (e.name == "RESET" || e.name == "ROMDIR" || e.name == "EXTINFO" || e.size == 0) continue;
            const auto data = slice(bytes, e.offset, e.size);
            IopRecord m{f.container, f.entry.path + ":" + e.name, e.size, hex(Sha256::of(data)), std::nullopt, {}};
            if (is_irx(data)) m.irx = parse_irx(data, m.path);
            else m.note = "not an IRX (raw or COFF module)";
            records.push_back(std::move(m));
        }
    };
    for (const FileHash& f : hashes.files) {
        if (f.container == "disc") add(f, disc.root());
        else add(f, *disc.cvm(f.container).volume);
    }
    return records;
}

}  // namespace

Paths default_paths() {
    Paths p;
    p.root = project_root();
    p.local = p.root / "data" / "local";
    p.knowledge = p.root / "knowledge";
    return p;
}

void verify_command(const Paths& paths_in, JsonWriter& out) {
    Paths paths = paths_in;
    if (paths.iso.empty()) paths.iso = find_iso(paths.root);
    std::println(stderr, "Checking {}", display(paths.iso));
    const Disc disc(paths.iso);
    check_identity(disc);
    const DiscHashes hashes = hash_disc(disc);
    if (hashes.iso_sha256 != supported::kIsoSha256)
        fail("the image's SHA-256 is {}; the supported disc's is {}. It is a bad or modified dump", hashes.iso_sha256,
             supported::kIsoSha256);
    out.begin_object();
    out.field("ok", true).field("iso", display(paths.iso)).field("size", disc.file().size());
    out.field("sha256", hashes.iso_sha256).field("serial", supported::kSerial);
    out.field("files", hashes.files.size());
    out.end_object();
}

void extract_command(const Paths& paths_in, JsonWriter& out) {
    Paths paths = paths_in;
    if (paths.iso.empty()) paths.iso = find_iso(paths.root);
    std::println(stderr, "Checking {}", display(paths.iso));
    const Disc disc(paths.iso);
    check_identity(disc);
    const DiscHashes hashes = hash_disc(disc);
    if (hashes.iso_sha256 != supported::kIsoSha256)
        fail("the image's SHA-256 is {}; the supported disc's is {}. It is a bad or modified dump", hashes.iso_sha256,
             supported::kIsoSha256);

    // Unpack the root's small files: the executable, SYSTEM.CNF and LIB31.
    std::println(stderr, "Unpacking the executable and IOP modules into {}", display(paths.disc_dir()));
    u64 unpacked = 0;
    for (const IsoEntry& e : disc.root().files()) {
        if (e.path.ends_with(".CVM")) continue;
        write_file(paths.disc_dir() / utf8_path(e.path), disc.root().read_all(e));
        ++unpacked;
    }
    const std::vector<u8> elf_bytes = disc.root().read_all(*disc.root().find(supported::kBootFile));
    const std::string elf_sha = hex(Sha256::of(elf_bytes));
    if (elf_sha != supported::kElfSha256)
        fail("{}'s SHA-256 is {}, not the supported build's", supported::kBootFile, elf_sha);
    const EeImage elf(elf_bytes);

    // knowledge/disc_index.tsv: every file of the disc and of the three CVM archives.
    std::string index = "container\tpath\tlba\tiso_offset\tsize\tsha256\n";
    for (const FileHash& f : hashes.files)
        index += std::format("{}\t{}\t{}\t0x{:x}\t{}\t{}\n", f.container, f.entry.path, f.entry.lba, f.offset,
                             f.entry.size, f.sha256);
    write_text(paths.knowledge / "disc_index.tsv", index);

    // knowledge/iop_modules.tsv
    const std::vector<IopRecord> iop = iop_records(disc, hashes);
    std::string iop_tsv = "container\tpath\tsize\tsha256\tmodule\tversion\ttext\tdata\tbss\texports\timports\tnote\n";
    for (const IopRecord& r : iop) {
        if (r.irx)
            iop_tsv += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", r.container, r.path, r.size,
                                   r.sha256, r.irx->name, version_text(r.irx->version), r.irx->text_size,
                                   r.irx->data_size, r.irx->bss_size, libraries_text(r.irx->exports, true),
                                   libraries_text(r.irx->imports, false), r.note);
        else
            iop_tsv += std::format("{}\t{}\t{}\t{}\t\t\t\t\t\t\t\t{}\n", r.container, r.path, r.size, r.sha256, r.note);
    }
    write_text(paths.knowledge / "iop_modules.tsv", iop_tsv);

    // knowledge/supported_target.json
    JsonWriter j;
    j.begin_object();
    j.key("game").begin_object();
    j.field("title", "Shin Megami Tensei: Persona 3 FES").field("region", "USA (NTSC-U)");
    j.field("serial", supported::kSerial).field("version", supported::kVersion);
    j.end_object();
    j.key("iso").begin_object();
    j.field("file_name", display(paths.iso.filename())).field("size", disc.file().size());
    j.field("sectors", disc.file().size() / kSectorSize).field("sha256", hashes.iso_sha256);
    j.key("volume");
    write_volume_info(j, disc.root().info());
    j.end_object();
    {
        const std::string cnf = disc.system_cnf();
        j.key("system_cnf").begin_array();
        size_t start = 0;
        while (start < cnf.size()) {
            size_t end = cnf.find('\n', start);
            if (end == std::string::npos) end = cnf.size();
            std::string line = cnf.substr(start, end - start);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) j.value(line);
            start = end + 1;
        }
        j.end_array();
    }
    j.key("root_files").begin_array();
    for (const FileHash& f : hashes.files) {
        if (f.container != "disc") continue;
        j.begin_object();
        j.field("path", f.entry.path).field("lba", f.entry.lba).field("size", f.entry.size);
        j.field("recorded", f.entry.recorded).field("sha256", f.sha256);
        j.end_object();
    }
    j.end_array();
    j.key("cvm_archives").begin_array();
    for (const CvmArchive& c : disc.cvms()) {
        u64 bytes = 0;
        for (const IsoEntry& e : c.volume->files()) bytes += e.size;
        j.begin_object();
        j.field("name", c.name).field("lba", c.entry.lba).field("size", c.entry.size);
        j.field("built", c.built).field("builder", c.builder);
        j.field("volume_offset", c.volume_offset).field("volume_size", c.volume_size);
        j.field("encrypted", false).field("files", c.volume->files().size()).field("file_bytes", bytes);
        j.key("volume");
        write_volume_info(j, c.volume->info());
        j.end_object();
    }
    j.end_array();
    j.key("executable");
    write_executable(j, elf, elf_sha);
    j.key("iop").begin_object();
    j.field("load_path", "cdrom0:\\LIB31\\");
    j.key("modules").begin_array();
    for (const IopRecord& r : iop) {
        if (r.container != "disc") continue;
        j.begin_object();
        j.field("path", r.path).field("size", r.size).field("sha256", r.sha256);
        if (r.irx) j.field("module", r.irx->name).field("version", version_text(r.irx->version));
        if (!r.note.empty()) j.field("note", r.note);
        j.end_object();
    }
    j.end_array();
    j.end_object();
    j.end_object();
    write_text(paths.knowledge / "supported_target.json", j.text());

    out.begin_object();
    out.field("ok", true).field("iso", display(paths.iso)).field("sha256", hashes.iso_sha256);
    out.field("unpacked_files", unpacked).field("indexed_files", hashes.files.size());
    out.field("iop_records", iop.size());
    out.key("written").begin_array();
    out.value("knowledge/supported_target.json").value("knowledge/disc_index.tsv").value("knowledge/iop_modules.tsv");
    out.end_array();
    out.end_object();
}

void extract_one(const Paths& paths_in, std::string_view container, std::string_view path, const fs::path& dest) {
    Paths paths = paths_in;
    if (paths.iso.empty()) paths.iso = find_iso(paths.root);
    const Disc disc(paths.iso);
    const IsoVolume& volume = container == "disc" ? disc.root() : *disc.cvm(container).volume;
    const IsoEntry* e = volume.find(path);
    if (!e) fail("{} has no file {}", container, path);
    write_file(dest, volume.read_all(*e));
}

}  // namespace p3fes
