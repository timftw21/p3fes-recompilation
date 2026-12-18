#include "install/disc.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace p3fes {

namespace {

u64 load_be64(std::span<const u8> bytes, u64 offset) { return std::byteswap(load<u64>(bytes, offset)); }
u32 load_be32(std::span<const u8> bytes, u64 offset) { return std::byteswap(load<u32>(bytes, offset)); }

CvmArchive open_cvm(const InputFile& file, const IsoVolume& root, std::string_view name) {
    const IsoEntry* entry = root.find(name);
    if (!entry) fail("the disc has no {} in its root directory", name);
    CvmArchive cvm;
    cvm.name = std::string(name);
    cvm.entry = *entry;
    std::array<u8, 0x1800> head{};
    if (entry->size < head.size()) fail("{} is too small for a CVM archive", name);
    root.read(*entry, 0, head);
    const std::span<const u8> h(head);
    if (std::memcmp(head.data(), "CVMH", 4) != 0) fail("{} has no CVMH header", name);
    if (std::memcmp(head.data() + 0x800, "ZONE", 4) != 0) fail("{} has no ZONE chunk at 0x800", name);
    cvm.total_size = load_be64(h, 0x1c);
    cvm.built =
        std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", 1900 + h[0x24], h[0x25], h[0x26], h[0x27], h[0x28], h[0x29]);
    cvm.builder = std::string(c_string(h.subspan(0x38, 0x40)));
    cvm.volume_offset = 0x1800;
    cvm.volume_size = load_be32(h, 0x834);
    if (cvm.total_size != entry->size)
        fail("{}: CVMH gives {} bytes, the disc's directory {}", name, cvm.total_size, entry->size);
    if (cvm.volume_offset + cvm.volume_size != entry->size)
        fail("{}: ZONE gives a {}-byte volume at 0x1800, which does not end the {}-byte archive", name,
             cvm.volume_size, entry->size);
    cvm.volume = std::make_unique<IsoVolume>(file, root.file_offset(*entry) + cvm.volume_offset, cvm.volume_size,
                                             cvm.name);
    return cvm;
}

}  // namespace

Disc::Disc(const fs::path& iso_path) : file_(iso_path) {
    root_ = std::make_unique<IsoVolume>(file_, 0, file_.size(), "disc");
    for (const std::string_view name : supported::kCvmNames)
        if (root_->find(name)) cvms_.push_back(open_cvm(file_, *root_, name));
}

const CvmArchive& Disc::cvm(std::string_view name) const {
    for (const CvmArchive& c : cvms_)
        if (c.name == name) return c;
    fail("the disc has no {}", name);
}

std::string Disc::system_cnf() const {
    const IsoEntry* e = root_->find("SYSTEM.CNF");
    if (!e) fail("the disc has no SYSTEM.CNF: it is not a PlayStation 2 game disc");
    const std::vector<u8> bytes = root_->read_all(*e);
    return std::string(bytes.begin(), bytes.end());
}

fs::path project_root() {
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(n);
    fs::path dir = fs::path(buffer).parent_path();
#else
    fs::path dir = fs::read_symlink("/proc/self/exe").parent_path();
#endif
#ifdef P3FES_PLAYER
    return dir;
#else
    for (fs::path p = dir; !p.empty(); p = p.parent_path()) {
        if (fs::exists(p / "DESIGN.txt")) return p;
        if (p == p.parent_path()) break;
    }
    return fs::current_path();
#endif
}

fs::path find_iso(const fs::path& root) {
    const fs::path folder = root / utf8_path(supported::kGameFolder);
    if (!fs::is_directory(folder))
        fail("put your disc image (.iso) in the folder \"{}\" (it does not exist)", display(folder));
    std::vector<fs::path> isos;
    for (const auto& item : fs::directory_iterator(folder))
        if (item.is_regular_file() && lower(display(item.path().extension())) == ".iso") isos.push_back(item.path());
    if (isos.empty()) fail("no .iso file in \"{}\": put your disc image there", display(folder));
    if (isos.size() > 1)
        fail("more than one .iso file in \"{}\": keep only Persona 3 FES (SLUS-21621)", display(folder));
    return isos.front();
}

std::string boot_executable(std::string_view cnf) {
    const size_t at = cnf.find("BOOT2");
    if (at == std::string_view::npos) return {};
    size_t start = cnf.find(':', at);
    if (start == std::string_view::npos) return {};
    ++start;
    while (start < cnf.size() && (cnf[start] == '\\' || cnf[start] == '/')) ++start;
    size_t end = start;
    while (end < cnf.size() && cnf[end] != ';' && cnf[end] != '\r' && cnf[end] != '\n') ++end;
    return std::string(cnf.substr(start, end - start));
}

std::string known_release(std::string_view boot_file) {
    if (boot_file == "SLUS_216.21") return "Shin Megami Tensei: Persona 3 FES (USA)";
    // FES reads this release's saves as BASLUS-21569 (its carry-over feature).
    if (boot_file == "SLUS_215.69") return "Shin Megami Tensei: Persona 3 (USA), the original release, not FES";
    return {};
}

}  // namespace p3fes
