#pragma once
// p3fes-tool verify and extract (DESIGN.txt sections 1 and 8).

#include "common/file.h"
#include "common/json.h"

namespace p3fes {

struct Paths {
    fs::path root;       // the project folder
    fs::path iso;        // the player's disc image
    fs::path local;      // data/local
    fs::path knowledge;  // knowledge/
    fs::path disc_dir() const { return local / "disc"; }       // the unpacked executable, SYSTEM.CNF, LIB31
    fs::path executable() const { return disc_dir() / "SLUS_216.21"; }
};
Paths default_paths();

// Checks the ISO's size, layout and SHA-256 against the supported build. Writes nothing.
void verify_command(const Paths& paths, JsonWriter& out);
// Verifies, unpacks the executable, SYSTEM.CNF and the IOP modules into data/local/disc, and records the
// disc's identity, every file's SHA-256 and the IOP modules in knowledge/.
void extract_command(const Paths& paths, JsonWriter& out);

// Unpacks one file of the disc or of a CVM (container "disc", "BTL.CVM", "BGM.CVM" or "DATA.CVM") to dest.
void extract_one(const Paths& paths, std::string_view container, std::string_view path, const fs::path& dest);

}  // namespace p3fes
