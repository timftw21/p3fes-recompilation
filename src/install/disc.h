#pragma once
// The supported disc (DESIGN.txt section 1): finding the player's ISO, its identity, the root volume and
// the three CRI CVM archives inside it.

#include <memory>

#include "install/iso9660.h"

namespace p3fes {

// The verified build: Shin Megami Tensei: Persona 3 FES, NTSC-U, SLUS-21621, version 1.00.
namespace supported {
inline constexpr std::string_view kGameFolder = "Shin Megami Tensei - Persona 3 FES";
inline constexpr std::string_view kSerial = "SLUS-21621";
inline constexpr std::string_view kBootFile = "SLUS_216.21";
inline constexpr std::string_view kBootLine = "cdrom0:\\SLUS_216.21;1";
inline constexpr std::string_view kVersion = "1.00";
inline constexpr std::string_view kVideoMode = "NTSC";
inline constexpr u64 kIsoSize = 4'594'302'976;
inline constexpr std::string_view kIsoSha256 = "f8b76ae4e9b9078410571947f2acbe25e4790b0314e9e58c08c69e3ac46f090f";
inline constexpr std::string_view kElfSha256 = "d1b163eb20cb72d8764d2b94a8751abfc9e82fce7ae9e692dfaf97d64e3957bc";
inline constexpr std::string_view kCvmNames[] = {"BTL.CVM", "BGM.CVM", "DATA.CVM"};
}  // namespace supported

// A CRI CVM archive: a "CVMH" header chunk, a "ZONE" chunk and an ISO 9660 volume (CRI ROFS).
struct CvmArchive {
    std::string name;      // e.g. "DATA.CVM"
    IsoEntry entry;        // the archive in the disc's root volume
    u64 total_size = 0;    // CVMH: the archive's size
    std::string built;     // CVMH: build date and time
    std::string builder;   // CVMH: "ROFSBLD Ver.1.52 2003-06-09"
    u64 volume_offset = 0;  // the ISO volume's byte offset inside the archive
    u64 volume_size = 0;    // ZONE: bytes of the ISO volume
    std::unique_ptr<IsoVolume> volume;
};

class Disc {
public:
    explicit Disc(const fs::path& iso_path);

    const fs::path& path() const { return file_.path(); }
    const InputFile& file() const { return file_; }
    const IsoVolume& root() const { return *root_; }
    const std::vector<CvmArchive>& cvms() const { return cvms_; }
    const CvmArchive& cvm(std::string_view name) const;
    std::string system_cnf() const;  // SYSTEM.CNF's text

private:
    InputFile file_;
    std::unique_ptr<IsoVolume> root_;
    std::vector<CvmArchive> cvms_;
};

// The project's root folder: the nearest ancestor of the executable that holds DESIGN.txt (else the
// current directory).
fs::path project_root();
// The one .iso file in "<root>/Shin Megami Tensei - Persona 3 FES/"; a named failure otherwise.
fs::path find_iso(const fs::path& root);

// SYSTEM.CNF's BOOT2 executable name ("SLUS_216.21"), or empty.
std::string boot_executable(std::string_view system_cnf);
// A plain-words name for a PS2 executable serial the project knows (other releases of Persona 3).
std::string known_release(std::string_view boot_file);

}  // namespace p3fes
