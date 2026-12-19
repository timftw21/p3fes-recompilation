#include "mods/files.h"
#include "mods/textures.h"

#include <cstdlib>

#include "install/disc.h"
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
    return (GetFileAttributesW(entry.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    return entry.is_symlink();
#endif
}

bool volume_name(std::string_view name) {
    return name == "data" || name == "bgm" || name == "btl";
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

// Accept both a built HostFS tree and a collection of unpacked packages. Archives
// often contain a wrapper directory above Package.xml.
void find_packages(const fs::path& root, const fs::path& dir, std::vector<Package>& found, int depth) {
    if (depth > 8) return;
    fs::path xml;
    bool package = false;
    std::vector<fs::path> children;
    for (const auto& item : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied)) {
        const auto name = lower(display(item.path().filename()));
        if (name.starts_with('.') || linked(item)) continue;
        if (item.is_directory()) {
            if (volume_name(name) || name == "cheats" || name == "tblpatches" || name == "texture_override" ||
                name == "replacements") package = true;
            else children.push_back(item.path());
        } else if (name == "package.xml") xml = item.path();
        else if (name.ends_with(".pnach") || name.ends_with(".tbp") || name.ends_with(".tblpatch") ||
                 ((name.ends_with(".dds") || name.ends_with(".png")) && texture_key(display(item.path().stem()))))
            package = true;
    }
    if (package || !xml.empty()) {
        auto name = display(dir.filename());
        found.push_back({relative_name(dir, root), package_name(xml, name), dir});
        if (dir != root || !xml.empty()) return;
    }
    for (const auto& child : children) find_packages(root, child, found, depth + 1);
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

    std::pair<std::string, std::string> resolve(const std::string& path) const {
        if (entries.contains(path)) return {path, {}};
        for (size_t at = path.rfind('/'); at != path.npos; at = at ? path.rfind('/', at - 1) : path.npos) {
            const auto parent = path.substr(0, at);
            if (entries.contains(parent) && is_archive(parent)) return {parent, path.substr(at + 1)};
            for (const auto ext : {".pak", ".pac", ".bin", ".arc", ".spr"})
                if (entries.contains(parent + ext)) return {parent + ext, path.substr(at + 1)};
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
            if (member.empty() && flow) {
                const auto original = current(file);
                if (original->size() > 16 * 1024 * 1024) fail("Script too large");
                write_file(output, read_bytes(original, 0, original->size()));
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

    void add(const Package& package) {
        result.packages.push_back(package.folder);
        auto warn = [&](const std::string& message) { result.warnings.push_back(package.name + " | " + message); };
        std::map<std::string, fs::path> inputs, sources;
        size_t unknown_textures = 0;
        for (auto it = fs::recursive_directory_iterator(package.path, fs::directory_options::skip_permission_denied);
             it != fs::recursive_directory_iterator{}; ++it) {
            if (linked(*it) || it.depth() > 24 || it->path().filename().native().starts_with('.')) {
                it.disable_recursion_pending();
                continue;
            }
            const auto path = lower(relative_name(it->path(), package.path));
            const auto first = path.substr(0, path.find('/'));
            if (it->is_directory()) {
                if (package.folder == "." && it.depth() == 0 && !volume_name(first) &&
                    first != "cheats" && first != "tblpatches" && first != "texture_override" && first != "replacements")
                    it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file()) continue;
            if (path.ends_with(".pnach")) {
                const auto stem = lower(display(it->path().stem()));
                if (!stem.starts_with("094a82aaa")) inputs[path] = it->path();
            } else if (path.ends_with(".dds") || path.ends_with(".png")) {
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
                const auto stem = lower(display(host.stem()));
                if (stem.size() >= 8 && parse_hex(stem.substr(0, 8)) && !stem.starts_with("94a82aaa")) {
                    warn(path + " | Different game version");
                    continue;
                }
                try {
                    auto& writes = result.patches.writes;
                    const auto start = writes.size();
                    result.patches.add(host);
                    bool conflict = false;
                    for (size_t i = start; i < writes.size(); ++i) {
                        if (writes[i].test.width) continue;
                        auto [it, fresh] = patch_owners.emplace(writes[i].address, i);
                        if (!fresh && it->second < start && writes[it->second].bytes != writes[i].bytes)
                            conflict = true;
                        it->second = i;
                    }
                    if (conflict) {
                        ++result.conflicts;
                        warn(path + " | Overrides another patch. Keep only one version of each cheat.");
                    }
                    record(path, package);
                } catch (const Failure& e) {
                    warn(path + " | " + e.what());
                }
                continue;
            }
            if (path.ends_with(".dds") || path.ends_with(".png")) {
                const auto key = *texture_key(display(host.stem()));
                try {
                    if (!result.textures) result.textures = std::make_shared<Textures>();
                    result.textures->add(host, key);
                    record(std::format("textures/{:016x}-{:016x}-{:08x}", key.hash, key.palette, key.format), package);
                } catch (const Failure& e) {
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
            auto file = std::make_shared<InputFile>(host);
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
            } catch (const Failure& e) {
                warn(e.what());
            }
        }
        for (const auto& [name, members] : archives) {
            try {
                changes[name] = merge_archive(current(name), name, members);
                for (const auto& [part, _] : members) record(name + "/" + part, package);
            } catch (const Failure& e) {
                warn(name + " | " + e.what());
            }
        }
        for (const auto& path : patches) {
            try {
                apply_table_patch(path, [this](const std::string& target) { return current(target); }, changes);
                record(relative_name(path, package.path), package);
            } catch (const Failure& e) {
                warn(display(path.filename()) + " | " + e.what());
            }
        }
        if (unknown_textures) warn(std::format("{} unrecognized texture filenames", unknown_textures));
        if (inputs.empty() && sources.empty() && !unknown_textures) warn("No game files found");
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
    }
};

} // namespace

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
                const u32 lba = load<u32>(index, record + 8);
                const auto it = std::ranges::lower_bound(entries, lba, {}, &Extent::original_lba);
                if (it == entries.end() || it->original_lba != lba) continue;
                if (load<u32>(index, record) != it->original_size) fail("ROFS file size mismatch in {}", volume);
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
    if (fs::is_directory(directory)) find_packages(directory, directory, packages, 0);
    std::ranges::sort(packages, {}, &Package::folder);
    return packages;
}

Result load_packages(const fs::path& iso, const fs::path& directory, const std::vector<std::string>* selected) {
    if (selected && selected->empty()) return {};
    const auto packages = discover(directory);
    Builder builder(iso);
    if (selected) {
        for (const auto& id : *selected) {
            const auto it = std::ranges::find(packages, id, &Package::folder);
            if (it == packages.end()) builder.result.warnings.push_back("Missing package " + id);
            else builder.add(*it);
        }
    } else {
        for (const auto& package : packages) builder.add(package);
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
