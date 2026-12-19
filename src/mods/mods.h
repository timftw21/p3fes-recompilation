#pragma once

#include <map>
#include <string>
#include <vector>

#include "common/file.h"
#include "common/json.h"
#include "mods/patches.h"

namespace p3fes::mods {

struct Textures;

// A package is identified by its directory relative to the player's mods folder.
// Only names found by discover() are ever opened, including for hand-edited settings.
struct Package {
    std::string folder, name;
    fs::path path;
};

struct Result {
    struct Extent {
        u32 original_lba, original_size, lba, size;
    };
    std::map<std::string, std::vector<Extent>> rofs;
    void mount(u8* ram) const;
    std::shared_ptr<const FileSource> disc;
    std::shared_ptr<Textures> textures;
    Patches patches;
    std::vector<std::string> packages, warnings;
    std::map<std::string, std::string> files; // destination -> winning package
    u32 conflicts = 0;
};

std::vector<Package> discover(const fs::path& directory);
Result load_packages(const fs::path& iso, const fs::path& directory,
                     const std::vector<std::string>* selected = nullptr);
void report(const Result& result, JsonWriter& out);

} // namespace p3fes::mods
