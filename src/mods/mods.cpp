#include "mods/files.h"
#include "mods/textures.h"

#include <cstdlib>

#include "install/disc.h"
#include "recompiler/elf.h"
#include "setup/compiler.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace p3fes::mods {
namespace {

std::string relative_name(const fs::path& path, const fs::path& root) {
    auto s = display(path.lexically_relative(root));
    std::ranges::replace(s, '\\', '/');
    return s;
}

bool linked(const fs::directory_entry& entry) {
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(entry.path().c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return entry.is_symlink();
#endif
}

// Downloads can nest deeper than the 259 characters Windows allows in an ordinary path.
fs::path long_path(const fs::path& path) {
#ifdef _WIN32
    const auto full = fs::absolute(path).native();
    if (full.starts_with(L"\\\\?\\")) return full;
    return full.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + full.substr(2) : L"\\\\?\\" + full;
#else
    return path;
#endif
}

// The lower-case name, or nothing when it is not valid Unicode. Such a name cannot match a game file.
std::string file_name(const fs::path& path) {
    try {
        return lower(display(path.filename()));
    } catch (const std::system_error&) {
        return {};
    }
}

// The game version in a PNACH name, "94A82AAA" or PCSX2's "SLUS-21621_94A82AAA". Empty when it has none.
std::string patch_version(std::string_view stem) {
    if (stem.size() >= 19 && stem[4] == '-' && stem[10] == '_') stem.remove_prefix(11);
    const auto crc = stem.substr(0, 8);
    return crc.size() == 8 && parse_hex(crc) ? std::string(crc) : std::string{};
}

bool volume_name(std::string_view name) {
    return name == "data" || name == "bgm" || name == "btl";
}

bool content_folder(std::string_view name) {
    return volume_name(name) || name == "cheats" || name == "tblpatches" ||
           name == "texture_override" || name == "replacements";
}

bool patch_file(std::string_view name) {
    return name.ends_with(".pnach") || name.ends_with(".tbp") || name.ends_with(".tblpatch");
}

bool texture_file(std::string_view name) {
    return name.ends_with(".dds") || name.ends_with(".png");
}

std::string package_name(const fs::path& xml, std::string fallback) {
    if (xml.empty() || fs::file_size(xml) > 1024 * 1024) return fallback;
    const auto bytes = read_file(xml);
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const auto first = text.find("<name>");
    if (first == text.npos) return fallback;
    const auto last = text.find("</name>", first + 6);
    if (last == text.npos || last <= first + 6 || last - first > 256) return fallback;
    std::string name(text.substr(first + 6, last - first - 6));
    for (size_t pos = 0; (pos = name.find("&amp;", pos)) != name.npos; ++pos) name.replace(pos, 5, "&");
    return name;
}

// A download can have several independent roots (for instance, UI and button
// textures). Keep their relative paths for resolving files, with one owner.
using Packages = std::map<std::string, Package>;

void find_packages(const fs::path& root, const fs::path& dir, Packages& found, int depth, bool allow_zip) {
    if (depth > 8) return;
    const auto include = [&](const fs::path& path, const fs::path& xml, bool zip) {
        const auto id = relative_name(path, root);
        const auto folder = id.substr(0, id.find('/'));
        auto& group = found[folder];
        if (group.parts.empty()) {
            group.folder = folder;
            group.name = package_name(xml, folder == "." ? "Loose files" : display(path.filename()));
        } else if (group.parts.front().id != folder) {
            group.name = folder;
        }
        group.parts.push_back({id, path, zip});
    };
    fs::path xml;
    bool package = false;
    std::vector<fs::path> children, zips;
    std::error_code unreadable;
    for (const auto& item : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, unreadable)) {
        const auto name = file_name(item.path());
        if (name.empty() || name.starts_with('.') || linked(item)) continue;
        if (item.is_directory()) {
            if (content_folder(name)) package = true;
            else children.push_back(item.path());
        } else if (name == "package.xml") xml = item.path();
        else if (allow_zip && name.ends_with(".zip") && item.is_regular_file()) zips.push_back(item.path());
        else if (patch_file(name) || (texture_file(name) && texture_key(display(item.path().stem()))))
            package = true;
    }
    if (unreadable && depth == 0) fail("Cannot read {}", display(dir));
    if (package || !xml.empty()) include(dir, xml, false);
    for (const auto& zip : zips) include(zip, {}, true);
    for (const auto& child : children) find_packages(root, child, found, depth + 1, allow_zip);
}

Packages scan(const fs::path& directory, bool allow_zip) {
    Packages found;
    if (fs::is_directory(directory)) {
        const auto root = long_path(directory);
        find_packages(root, root, found, 0, allow_zip);
        for (auto& [_, package] : found) std::ranges::sort(package.parts, {}, &Package::Part::id);
    }
    return found;
}

// Rebuild the volume's directory records against a positional view. All directories
// in these volumes precede the file data. Keep original gaps and untouched sectors,
// including the end padding of the outer disc. Both byte orders are required by ISO 9660.
void both(std::span<u8> data, u64 at, u32 value) {
    put32(data, at, value);
    put32(data, at + 4, std::byteswap(value));
}

Source repack(const Source& original, const IsoVolume& volume, u64 base, u64 length,
              const std::string& prefix, const Files& changes, std::vector<Result::Extent>* extents = nullptr) {
    const u64 lead = volume.base() - base;
    const u64 header_size = lead + u64(volume.files().front().lba) * kSectorSize;
    auto header = std::make_shared<Bytes>(read_bytes(original, base, header_size));
    auto result = std::make_shared<Layout>();
    result->append(header);
    u64 pos = header_size;
    for (const auto& entry : volume.files()) {
        const u64 start = lead + u64(entry.lba) * kSectorSize;
        if (start < pos) fail("Overlapping files in {}", volume.name());
        result->append(original, base + pos, start - pos);
        const u64 record = lead + entry.record_offset;
        const auto lba = narrow_size((result->size() - lead) / kSectorSize);
        u32 size = entry.size;
        both(header->data, record + 2, lba);
        if (const auto it = changes.find(prefix + lower(entry.path)); it != changes.end()) {
            size = narrow_size(it->second->size());
            both(header->data, record + 10, size);
            result->append(it->second);
            result->pad(kSectorSize);
        } else {
            const u64 bytes = (u64(entry.size) + kSectorSize - 1) / kSectorSize * kSectorSize;
            result->append(original, base + start, bytes);
        }
        if (extents && (lba != entry.lba || size != entry.size))
            extents->push_back({entry.lba, entry.size, lba, size});
        pos = start + (u64(entry.size) + kSectorSize - 1) / kSectorSize * kSectorSize;
    }
    result->append(original, base + pos, length - pos);
    const auto sectors = volume.info().volume_space_sectors + result->size() / kSectorSize - length / kSectorSize;
    both(header->data, lead + 16 * kSectorSize + 80, narrow_size(sectors));
    if (lead) {
        store_be64(header->data.data() + 0x1c, result->size());
        put32(header->data, 0x834, std::byteswap(narrow_size(result->size() - lead)));
    }
    return result;
}

struct Builder {
    const std::shared_ptr<Disc> disc;
    const Source original;
    std::map<std::string, const IsoEntry*> entries;
    std::map<std::string, const IsoVolume*> volumes;
    Files changes;
    Result result;
    std::map<u32, size_t> patch_owners;

    explicit Builder(const fs::path& iso) : disc(std::make_shared<Disc>(iso)), original(disc, &disc->file()) {
        for (const auto& cvm : disc->cvms()) {
            const auto name = lower(cvm.name.substr(0, cvm.name.find('.')));
            volumes[name] = cvm.volume.get();
            for (const auto& entry : cvm.volume->files()) entries[name + "/" + lower(entry.path)] = &entry;
        }
    }

    Source current(const std::string& path) const {
        if (const auto it = changes.find(path); it != changes.end()) return it->second;
        const auto& entry = *entries.at(path);
        const auto* volume = volumes.at(path.substr(0, path.find('/')));
        return region(original, volume->file_offset(entry), entry.size);
    }

    bool holds(const std::string& archive, const std::string& member) const {
        try {
            return read_member(current(archive), archive, member) != nullptr;
        } catch (const Failure&) { // not an archive after all, or an ambiguous name
            return false;
        }
    }

    std::pair<std::string, std::string> resolve(const std::string& path) const {
        if (entries.contains(path)) return {path, {}};
        for (size_t at = path.rfind('/'); at != path.npos; at = at ? path.rfind('/', at - 1) : path.npos) {
            const auto parent = path.substr(0, at), member = path.substr(at + 1);
            if (entries.contains(parent) && is_archive(parent)) return {parent, member};
            std::vector<std::string> archives;
            for (const auto ext : {".pak", ".pac", ".bin", ".arc", ".fpc", ".spr"})
                if (entries.contains(parent + ext)) archives.push_back(parent + ext);
            // A field's PAC and FPC share a name. Take the one that has the member.
            if (archives.size() > 1)
                for (const auto& archive : archives)
                    if (holds(archive, member)) return {archive, member};
            if (!archives.empty()) return {archives.front(), member};
        }
        return {};
    }

    void record(const std::string& path, const Package& package) {
        if (!result.files.emplace(path, package.folder).second) {
            ++result.conflicts;
            result.files[path] = package.folder;
        }
    }

    // Aemulus FLOW files import the original BF, other FLOW sources and MSG
    // includes. Work on a private copy, so imports see the previous mod's BF
    // and the compiler cannot overwrite a player's sources or original data.
    void scripts(const Package& package, const std::map<std::string, fs::path>& sources,
                 std::map<std::string, Files>& archives) {
        const auto* custom = std::getenv("P3FES_SCRIPT_COMPILER");
        const auto compiler = custom ? fs::absolute(utf8_path(custom)) :
            project_root() / "tools/AtlusScriptCompiler/AtlusScriptCompiler.exe";
        if (!fs::is_regular_file(compiler)) fail("FLOW and MSG sources need AtlusScriptCompiler in tools/AtlusScriptCompiler.");
        setup::Staging stage(fs::temp_directory_path());
        for (const auto& [name, source] : sources) {
            const auto dest = stage.path / utf8_path(name);
            fs::create_directories(dest.parent_path());
            fs::copy_file(source, dest);
        }
        bool built = false;
        for (const auto& [name, source] : sources) {
            const bool flow = name.ends_with(".flow");
            const auto path = name.substr(0, name.rfind('.')) + (flow ? ".bf" : ".bmd");
            const auto [file, member] = resolve(path);
            if (file.empty()) continue; // imported helper
            const auto output = stage.path / utf8_path(path);
            const auto input = stage.path / utf8_path(name);
            if (flow) {
                Source base;
                if (member.empty()) base = current(file);
                else {
                    // This package's own copy of the member comes before the one in the archive.
                    if (const auto it = archives.find(file); it != archives.end())
                        if (const auto own = it->second.find(member); own != it->second.end()) base = own->second;
                    if (!base) base = read_member(current(file), file, member);
                }
                if (base) {
                    if (base->size() > 16 * 1024 * 1024) fail("Script too large");
                    write_file(output, read_bytes(base, 0, base->size()));
                }
            }
            const auto compiled = output.parent_path() / utf8_path("built_" + display(output.filename()));
            try {
                setup::compile_script(compiler, input, compiled);
            } catch (const Failure& e) {
                fail("{} | {}", name, e.what());
            }
            if (!fs::file_size(compiled) || fs::file_size(compiled) > 16 * 1024 * 1024) fail("Invalid compiled script size");
            auto asset = std::make_shared<Bytes>(read_file(compiled));
            if (member.empty()) {
                changes[file] = std::move(asset);
                record(file, package);
            } else {
                archives[file][member] = std::move(asset);
            }
            built = true;
        }
        if (!built) fail("No matching BF or BMD found for the script sources");
    }

    bool add_files(const Package& package, const fs::path& directory, const std::string& id,
                   const std::shared_ptr<setup::Staging>& staging = {}) {
        auto warn = [&](const std::string& message) { result.warnings.push_back(package.name + " | " + message); };
        // Patches add up and often have the same basename in different subfolders.
        const auto record_patch = [&](const std::string& path) {
            record(id == "." ? path : id + "/" + path, package);
        };
        std::map<std::string, fs::path> inputs, sources;
        size_t unknown_textures = 0;
        for (auto it = fs::recursive_directory_iterator(directory, fs::directory_options::skip_permission_denied);
             it != fs::recursive_directory_iterator{}; ++it) {
            const bool unnamed = file_name(it->path()).empty();
            if (unnamed) warn("Skipped a file or folder whose name is not valid Unicode");
            if (unnamed || linked(*it) || it.depth() > 24 || it->path().filename().native().starts_with('.')) {
                it.disable_recursion_pending();
                continue;
            }
            const auto path = lower(relative_name(it->path(), directory));
            const auto first = path.substr(0, path.find('/'));
            if (it->is_directory()) {
                // Other subdirectories were discovered as separate parts of this package.
                if (it.depth() == 0 && !content_folder(first)) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file()) continue;
            if (path.ends_with(".pnach")) {
                const auto stem = lower(display(it->path().stem()));
                if (!stem.starts_with("094a82aaa")) inputs[path] = it->path();
            } else if (texture_file(path)) {
                if (texture_key(display(it->path().stem()))) inputs[path] = it->path();
                else if (first == "texture_override" || first == "replacements") ++unknown_textures;
            } else if (volume_name(first) && !path.ends_with(".flow") && !path.ends_with(".msg")) inputs[path] = it->path();
            else if (path.ends_with(".tbp") || path.ends_with(".tblpatch")) inputs[path] = it->path();
            else if (volume_name(first) && (path.ends_with(".flow") || path.ends_with(".msg")))
                sources[path] = it->path();
        }
        std::map<std::string, Files> archives;
        std::vector<fs::path> patches;
        for (const auto& [path, host] : inputs) {
            if (path.ends_with(".pnach")) {
                const auto version = patch_version(lower(display(host.stem())));
                if (!version.empty() && version != "94a82aaa") {
                    warn(path + " | Different game version");
                    continue;
                }
                try {
                    auto& writes = result.patches.writes;
                    const auto start = writes.size();
                    const u32 groups = result.patches.add(host);
                    bool conflict = false, repeated = false;
                    for (size_t i = start; i < writes.size(); ++i) {
                        if (writes[i].test.width) continue;
                        auto [it, fresh] = patch_owners.emplace(writes[i].address, i);
                        if (!fresh && writes[it->second].bytes != writes[i].bytes)
                            (it->second < start ? conflict : repeated) = true;
                        it->second = i;
                    }
                    if (groups)
                        warn(path + std::format(" | Has {} labelled group{}. All of them are applied.", groups,
                                                groups == 1 ? "" : "s"));
                    if (conflict) {
                        ++result.conflicts;
                        warn(path + " | Overrides another patch. Keep only one version of each cheat.");
                    }
                    if (repeated) {
                        ++result.conflicts;
                        warn(path + " | Writes different values to one address. The last one applies.");
                    }
                    record_patch(path);
                } catch (const std::exception& e) {
                    warn(path + " | " + e.what());
                }
                continue;
            }
            if (texture_file(path)) {
                const auto key = *texture_key(display(host.stem()));
                try {
                    if (!result.textures) result.textures = std::make_shared<Textures>();
                    result.textures->add(host, key);
                    record(std::format("textures/{:016x}-{:016x}-{:08x}", key.hash, key.palette, key.format), package);
                } catch (const std::exception& e) {
                    warn(path + " | " + e.what());
                }
                continue;
            }
            if (path.ends_with(".tbp") || path.ends_with(".tblpatch")) {
                patches.push_back(host);
                continue;
            }
            auto [destination, member] = resolve(path);
            if (destination.empty()) {
                warn("Unknown game path " + path);
                continue;
            }
            std::shared_ptr<InputFile> file;
            try {
                // The virtual disc can keep reading a replacement throughout play.
                // Close its last handle before the staging directory is released.
                if (staging) file.reset(new InputFile(host), [staging](InputFile* f) { delete f; });
                else file = std::make_shared<InputFile>(host);
            } catch (const std::exception& e) {
                warn(path + " | " + e.what());
                continue;
            }
            if (file->size() == 0 || file->size() > UINT32_MAX) {
                warn("Invalid file size for " + path);
                continue;
            }
            if (member.empty()) {
                changes[destination] = file;
                record(destination, package);
            } else {
                archives[destination][member] = file;
            }
        }
        if (!sources.empty()) {
            try {
                scripts(package, sources, archives);
            } catch (const std::exception& e) {
                warn(e.what());
            }
        }
        for (const auto& [name, members] : archives) {
            try {
                changes[name] = merge_archive(current(name), name, members);
                for (const auto& [part, _] : members) record(name + "/" + part, package);
            } catch (const std::exception& e) {
                warn(name + " | " + e.what());
            }
        }
        for (const auto& path : patches) {
            try {
                apply_table_patch(path, [this](const std::string& target) { return current(target); }, changes);
                record_patch(relative_name(path, directory));
            } catch (const std::exception& e) {
                warn(display(path.filename()) + " | " + e.what());
            }
        }
        if (unknown_textures) warn(std::format("{} unrecognized texture filenames", unknown_textures));
        return !inputs.empty() || !sources.empty() || unknown_textures;
    }

    void add(const Package& package) {
        result.packages.push_back(package.folder);
        const auto warnings = result.warnings.size();
        bool any = false;
        for (const auto& part : package.parts) {
            try {
                if (!part.zip) {
                    any |= add_files(package, part.path, part.id);
                    continue;
                }
                auto staging = std::make_shared<setup::Staging>(long_path(fs::temp_directory_path()));
                unpack_zip(part.path, staging->path);
                for (const auto& [_, group] : scan(staging->path, false)) {
                    for (const auto& inner : group.parts) {
                        const auto id = inner.id == "." ? part.id : part.id + "/" + inner.id;
                        any |= add_files(package, inner.path, id, staging);
                    }
                }
            } catch (const std::exception& e) {
                result.warnings.push_back(part.id + " | " + e.what());
            }
        }
        if (!any && result.warnings.size() == warnings) result.warnings.push_back(package.name + " | No game files found");
    }

    void build() {
        if (changes.empty()) return;
        Files root;
        for (const auto& cvm : disc->cvms()) {
            const auto prefix = lower(cvm.name.substr(0, cvm.name.find('.'))) + "/";
            const auto it = changes.lower_bound(prefix);
            if (it == changes.end() || !it->first.starts_with(prefix)) continue;
            root[lower(cvm.name)] = repack(original, *cvm.volume, disc->root().file_offset(cvm.entry),
                                          cvm.entry.size, prefix, changes, &result.rofs[cvm.name]);
        }
        result.disc = repack(original, disc->root(), 0, original->size(), "", root);
        // Try the relocation on a copy now, while a failure can still turn the mods off instead of the game.
        const auto* boot = disc->root().find(supported::kBootFile);
        if (!boot) fail("The boot executable is missing");
        const EeImage image(disc->root().read_all(*boot));
        std::vector<u8> ram(image.end());
        std::ranges::copy(image.image(), ram.begin() + image.base());
        result.mount(ram.data());
    }
};

} // namespace

bool mod_input(const fs::path& relative) {
    const auto name = file_name(relative);
    if (name == "package.xml" || patch_file(name) || texture_file(name)) return true;
    for (const auto& part : relative.parent_path())
        if (volume_name(file_name(part))) return true;
    return false;
}

// The three calls to 0x00566b08 in 0x00198010 register prebuilt ROFS
// directories. A mount reads the volume descriptor but never fetches its
// directory sectors. Relocate the corresponding data records in the fresh
// guest image before boot. No instructions or on-disk data are changed.
void Result::mount(u8* ram) const {
    for (const auto& [volume, entries] : rofs) {
        if (entries.empty()) continue;
        const u32 base = volume == "DATA.CVM" ? 0x005e5150 : volume == "BGM.CVM" ? 0x006418e0 : 0x00644330;
        const u32 length = volume == "DATA.CVM" ? 378768 : volume == "BGM.CVM" ? 10832 : 213392;
        std::span<u8> index(ram + base, length);
        size_t changed = 0;
        for (u64 at = 0; at < index.size();) {
            const u32 count = load<u32>(index, at);
            const u64 next = at + 32 + u64(count) * 48;
            if (count < 2 || next > index.size()) fail("Invalid ROFS directory in {}", volume);
            for (u64 record = at + 24 + 2 * 48; record < next - 8; record += 48) {
                if (index[record + 12] & 2) continue;
                const u32 size = load<u32>(index, record), lba = load<u32>(index, record + 8);
                // An empty file shares its LBA with the next one, so the size has to match too.
                auto it = std::ranges::lower_bound(entries, lba, {}, &Extent::original_lba);
                while (it != entries.end() && it->original_lba == lba && it->original_size != size) ++it;
                if (it == entries.end() || it->original_lba != lba) continue;
                put32(index, record, it->size);
                put32(index, record + 8, it->lba);
                ++changed;
            }
            at = next;
        }
        if (changed != entries.size()) fail("ROFS directory mismatch in {} ({} of {} files)", volume, changed, entries.size());
    }
}

std::vector<Package> discover(const fs::path& directory) {
    std::vector<Package> packages;
    for (auto& [_, package] : scan(directory, true)) packages.push_back(std::move(package));
    return packages;
}

Result load_packages(const fs::path& iso, const fs::path& directory, const std::vector<std::string>* selected) {
    if (selected && selected->empty()) return {};
    const auto packages = scan(directory, true);
    Builder builder(iso);
    if (selected) {
        for (const auto& id : *selected) {
            const auto it = packages.find(id);
            if (it == packages.end()) builder.result.warnings.push_back("Missing package " + id);
            else builder.add(it->second);
        }
    } else {
        for (const auto& [_, package] : packages) builder.add(package);
        if (packages.empty()) fail("No packages in {}", display(directory));
    }
    builder.build();
    return std::move(builder.result);
}

void report(const Result& result, JsonWriter& out) {
    out.begin_object().field("conflicts", result.conflicts);
    if (result.textures) out.field("texture_draws", result.textures->draws.load());
    out.field("patch_writes", result.patches.count).field("requires_compilation", result.patches.code);
    out.key("packages").begin_array();
    for (const auto& name : result.packages) out.value(name);
    out.end_array().key("files").begin_object();
    for (const auto& [name, owner] : result.files) out.field(name, owner);
    out.end_object().key("warnings").begin_array();
    for (const auto& message : result.warnings) out.value(message);
    out.end_array().end_object();
}

} // namespace p3fes::mods
