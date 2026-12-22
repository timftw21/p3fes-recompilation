#include "install/assets.h"

#include <print>
#include <map>
#include <set>
#include <tuple>

#include "common/file.h"

namespace p3fes {

namespace {

u16 be16(std::span<const u8> b, u64 at) { return std::byteswap(load<u16>(b, at)); }
u32 be32(std::span<const u8> b, u64 at) { return std::byteswap(load<u32>(b, at)); }

std::string extension_of(std::string_view path) {
    const size_t slash = path.rfind('/');
    const size_t dot = path.rfind('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) return "(none)";
    return std::string(path.substr(dot));
}

std::string top_directory(std::string_view path) {
    const size_t slash = path.find('/');
    return slash == std::string_view::npos ? std::string(".") : std::string(path.substr(0, slash));
}

std::string magic_text(std::span<const u8> m) {
    std::string t;
    for (const u8 c : m) t += (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '.';
    return t;
}

std::string_view psm_name(u8 psm) {
    switch (psm) {
        case 0x00: return "PSMCT32";
        case 0x01: return "PSMCT24";
        case 0x02: return "PSMCT16";
        case 0x0a: return "PSMCT16S";
        case 0x13: return "PSMT8";
        case 0x14: return "PSMT4";
        case 0x1b: return "PSMT8H";
        case 0x24: return "PSMT4HL";
        case 0x2c: return "PSMT4HH";
        default: return "unknown";
    }
}

bool valid_psm(u8 psm) { return psm_name(psm) != "unknown"; }

// Atlus TMX: u16 flag (2), u16 user id, u32 size, "TMX0", u32, u8 palette count, u8 palette PSM, u16 width,
// u16 height, u8 pixel PSM, u8 mipmap count.
struct Tmx {
    u8 palettes = 0, palette_psm = 0, pixel_psm = 0, mipmaps = 0;
    u16 width = 0, height = 0;
};
std::optional<Tmx> parse_tmx(std::span<const u8> b, u64 at) {
    if (at + 0x18 > b.size() || std::memcmp(b.data() + at + 8, "TMX0", 4) != 0) return std::nullopt;
    Tmx t;
    t.palettes = b[at + 0x10];
    t.palette_psm = b[at + 0x11];
    t.width = load<u16>(b, at + 0x12);
    t.height = load<u16>(b, at + 0x14);
    t.pixel_psm = b[at + 0x16];
    t.mipmaps = b[at + 0x17];
    if (!valid_psm(t.pixel_psm) || t.width == 0 || t.height == 0 || t.width > 4096 || t.height > 4096)
        return std::nullopt;
    return t;
}

struct Adx {
    u8 encoding = 0, block = 0, bits = 0, channels = 0, version = 0, flags = 0;
    u32 rate = 0, samples = 0;
};
std::optional<Adx> parse_adx(std::span<const u8> b, u64 at) {
    if (at + 0x14 > b.size() || b[at] != 0x80 || b[at + 1] != 0x00) return std::nullopt;
    const u16 copyright = be16(b, at + 2);
    Adx a;
    a.encoding = b[at + 4];
    a.block = b[at + 5];
    a.bits = b[at + 6];
    a.channels = b[at + 7];
    a.rate = be32(b, at + 8);
    a.samples = be32(b, at + 12);
    a.version = b[at + 0x12];
    a.flags = b[at + 0x13];
    if (a.channels == 0 || a.channels > 8 || a.rate < 4000 || a.rate > 96000) return std::nullopt;
    // "(c)CRI" sits just before the data, at copyright offset - 2.
    if (copyright >= 6 && at + copyright + 4 <= b.size() &&
        std::memcmp(b.data() + at + copyright - 2, "(c)CRI", 6) != 0)
        return std::nullopt;
    return a;
}

std::string_view rw_chunk_name(u32 type) {
    switch (type) {
        case 0x01: return "struct";
        case 0x02: return "string";
        case 0x03: return "extension";
        case 0x05: return "camera";
        case 0x06: return "texture";
        case 0x07: return "material";
        case 0x08: return "material_list";
        case 0x0b: return "world";
        case 0x0e: return "frame_list";
        case 0x0f: return "geometry";
        case 0x10: return "clump";
        case 0x12: return "light";
        case 0x14: return "atomic";
        case 0x15: return "texture_native";
        case 0x16: return "texture_dictionary";
        case 0x1a: return "geometry_list";
        case 0x1b: return "animation";
        case 0x116: return "skin_plg";
        case 0x11e: return "hanim_plg";
        case 0x120: return "material_effects_plg";
        case 0x50e: return "bin_mesh_plg";
        case 0x510: return "native_data_plg";
        case 0x253f2fe: return "frame_name";
        default: return {};
    }
}

// RenderWare MatFX's material data (the material extension's chunk 0x120): the effect type, then two slots, each its
// type and data (librw's and the RenderWare stream's layout: bump map {coefficient, has texture [texture chunk], has
// texture [texture chunk]}, environment map {coefficient, frame buffer alpha, has texture [texture chunk]}, dual {source
// blend, destination blend, has texture [texture chunk]}, UV transform and none nothing). Gives the effect, the two
// slot types and the textures' names, or nothing when the bytes do not read as that.
struct MatFxMaterial {
    u32 effect = 0, slot[2] = {};
    std::vector<std::string> textures;
};

std::optional<MatFxMaterial> parse_matfx_material(std::span<const u8> b, u64 at, u64 end) {
    MatFxMaterial m;
    const auto word = [&](u32& out) {
        if (at + 4 > end) return false;
        out = load<u32>(b, at);
        at += 4;
        return true;
    };
    // A texture chunk: {struct, string name, string mask, extension}; the name is the first string's text.
    const auto texture = [&]() {
        if (at + 12 > end || load<u32>(b, at) != 0x06) return false;
        const u64 size = load<u32>(b, at + 4), body = at + 12;
        if (size > end - body) return false;
        u64 p = body;
        if (p + 12 <= body + size && load<u32>(b, p) == 0x01) p += 12 + load<u32>(b, p + 4);
        if (p + 12 <= body + size && load<u32>(b, p) == 0x02) {
            const u64 n = std::min<u64>(load<u32>(b, p + 4), body + size - p - 12);
            std::string name;
            for (u64 k = 0; k < n && b[p + 12 + k] >= 0x20 && b[p + 12 + k] < 0x7f; ++k) name += char(b[p + 12 + k]);
            m.textures.push_back(name);
        }
        at = body + size;
        return true;
    };
    const auto optional_texture = [&]() {
        u32 has = 0;
        if (!word(has) || has > 1) return false;
        return has == 0 || texture();
    };
    if (!word(m.effect) || m.effect > 6) return std::nullopt;
    for (u32& type : m.slot) {
        u32 a = 0, c = 0;
        if (!word(type) || type > 6) return std::nullopt;
        if (type == 1 && !(word(a) && optional_texture() && optional_texture())) return std::nullopt;
        if (type == 2 && !(word(a) && word(c) && c <= 1 && optional_texture())) return std::nullopt;
        if (type == 4 && !(word(a) && word(c) && a <= 15 && c <= 15 && optional_texture())) return std::nullopt;
    }
    if (at != end) return std::nullopt;
    return m;
}

std::string rw_version_text(u32 stamp) {
    const u32 version = (((stamp >> 14) & 0x3ff00) + 0x30000) | ((stamp >> 16) & 0x3f);
    return std::format("{}.{}.{}.{} build 0x{:x}", version >> 16, (version >> 12) & 15, (version >> 8) & 15,
                       version & 0xff, stamp & 0xffff);
}

struct Movie {
    std::string path;
    u64 size = 0;
    std::string video;
    u16 width = 0, height = 0;
    u8 frame_rate_code = 0, aspect_code = 0;
    std::string audio;
    std::string last_gop_time;
};

constexpr std::string_view kFrameRates[] = {"?", "23.976", "24", "25", "29.97", "30", "50", "59.94", "60"};

// Calls packet(stream id, payload) for the audio and video packets of a program stream that starts with a pack.
// Follow the packet lengths. Compressed audio can contain any start-code byte pattern.
template <class F>
void each_packet(std::span<const u8> h, F&& visit) {
    for (size_t p = 0; p + 14 <= h.size();) {
        if (h[p] || h[p + 1] || h[p + 2] != 1) break;
        const u8 code = h[p + 3];
        if (code == 0xBA) {
            p += (h[p + 4] & 0xC0) == 0x40 ? 14u + (h[p + 13] & 7) : 12u;
            continue;
        }
        if (code == 0xB9) break;
        const size_t length = (size_t{h[p + 4]} << 8) + h[p + 5];
        const auto packet = h.subspan(p + 6, std::min(length, h.size() - p - 6));
        p += 6 + length;
        if (code < 0xC0 || code > 0xEF || packet.empty()) continue;
        size_t data = 0;
        if ((packet[0] & 0xC0) == 0x80) {
            if (packet.size() < 3) continue;
            data = 3u + packet[2];
        } else {
            while (data < packet.size() && packet[data] == 0xFF) ++data;
            if (data < packet.size() && (packet[data] & 0xC0) == 0x40) data += 2;
            if (data >= packet.size()) continue;
            const u8 marker = packet[data] >> 4;
            data += marker == 3 ? 10u : marker == 2 ? 5u : 1u;
        }
        if (data < packet.size()) visit(code, packet.subspan(data));
    }
}

Movie probe_movie(const IsoVolume& v, const IsoEntry& e) {
    Movie m;
    m.path = e.path;
    m.size = e.size;
    std::set<u8> audio_streams;
    std::optional<Adx> adx;
    each_packet(v.read_head(e, 1u << 20), [&](u8 code, std::span<const u8> packet) {
        if (code < 0xE0) {
            audio_streams.insert(code);
            if (!adx) adx = parse_adx(packet, 0);
            return;
        }
        for (size_t i = 0; i + 8 <= packet.size() && m.width == 0; ++i) {
            if (packet[i] || packet[i + 1] || packet[i + 2] != 1 || packet[i + 3] != 0xB3) continue;
            m.width = static_cast<u16>(packet[i + 4] << 4 | packet[i + 5] >> 4);
            m.height = static_cast<u16>((packet[i + 5] & 15) << 8 | packet[i + 6]);
            m.aspect_code = packet[i + 7] >> 4;
            m.frame_rate_code = packet[i + 7] & 15;
            m.video = "MPEG-1";
            for (size_t k = i + 12; k + 5 <= packet.size() && k < i + 160; ++k)
                if (!packet[k] && !packet[k + 1] && packet[k + 2] == 1) {
                    if (packet[k + 3] == 0xB5 && (packet[k + 4] >> 4) == 1) m.video = "MPEG-2";
                    break;
                }
        }
    });
    if (adx)
        m.audio = std::format("{} stream(s), ADX v{} {} ch {} Hz", audio_streams.size(), adx->version, adx->channels,
                              adx->rate);
    else
        m.audio = std::format("{} stream(s)", audio_streams.size());
    // The last GOP's time code, near the end. Every sector of a Sofdec file starts a pack.
    const u32 at = e.size > (4u << 20) ? (e.size - (4u << 20)) / kSectorSize * kSectorSize : 0;
    std::vector<u8> tail(e.size - at), end;
    v.read(e, at, tail);
    each_packet(tail, [&](u8 code, std::span<const u8> packet) {
        if (code >= 0xE0) end.insert(end.end(), packet.begin(), packet.end());
    });
    for (size_t i = end.size() >= 8 ? end.size() - 7 : 0; i-- > 0;) {
        if (end[i] == 0 && end[i + 1] == 0 && end[i + 2] == 1 && end[i + 3] == 0xb8) {
            const u8 b0 = end[i + 4], b1 = end[i + 5], b2 = end[i + 6], b3 = end[i + 7];
            m.last_gop_time = std::format("{:02}:{:02}:{:02}+{:02}f", (b0 >> 2) & 0x1f, ((b0 & 3) << 4) | (b1 >> 4),
                                          ((b1 & 7) << 3) | (b2 >> 5), ((b2 & 0x1f) << 1) | (b3 >> 7));
            break;
        }
    }
    return m;
}

}  // namespace

size_t census_movies(const Disc& disc, const fs::path& knowledge) {
    std::vector<Movie> movies;
    for (const CvmArchive& cvm : disc.cvms())
        for (const IsoEntry& entry : cvm.volume->files())
            if (lower(fs::path(entry.path).extension().string()) == ".sfd")
                movies.push_back(probe_movie(*cvm.volume, entry));
    std::string t = "path\tsize\tvideo\twidth\theight\tframe_rate\taspect_code\taudio\tlast_gop_time\n";
    for (const Movie& m : movies)
        t += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", m.path, m.size, m.video, m.width, m.height,
                         m.frame_rate_code < std::size(kFrameRates) ? kFrameRates[m.frame_rate_code] : "?",
                         m.aspect_code, m.audio, m.last_gop_time);
    write_text(knowledge / "movies.tsv", t);
    return movies.size();
}

void census_assets(const Disc& disc, const fs::path& knowledge, JsonWriter& out) {
    struct Count {
        u64 files = 0, bytes = 0;
    };
    std::map<std::pair<std::string, std::string>, Count> by_ext, by_dir;
    std::map<std::tuple<std::string, std::string, std::string>, u64> magics;
    struct TexKey {
        std::string source, pixel, palette;
        auto operator<=>(const TexKey&) const = default;
    };
    struct TexStat {
        u64 count = 0;
        u16 min_w = 0xffff, min_h = 0xffff, max_w = 0, max_h = 0;
        u64 with_mipmaps = 0;
    };
    std::map<TexKey, TexStat> textures;
    struct AudioKey {
        std::string container, kind;
        u8 version, encoding, channels, flags;
        u32 rate;
        auto operator<=>(const AudioKey&) const = default;
    };
    struct AudioStat {
        u64 count = 0;
        double seconds = 0;
    };
    std::map<AudioKey, AudioStat> audio;
    std::map<std::pair<u32, std::string>, u64> rw_chunks;  // (type, version text) -> count
    u64 declared_lights = 0;
    struct StreamLight {
        std::string file;
        u64 offset;
        u8 type, flags;
    };
    std::vector<StreamLight> lights;
    struct MatFxStat {
        u64 materials = 0;
        std::set<std::string> files;
        std::vector<std::string> examples;
        std::map<std::string, u64> textures;
    };
    std::map<std::tuple<u32, u32, u32>, MatFxStat> matfx;  // (effect, slot 0 type, slot 1 type)
    u64 total_files = 0, total_bytes = 0, scanned_bytes = 0;

    const auto add_texture = [&](std::string_view source, const Tmx& t) {
        TexStat& s = textures[{std::string(source), std::string(psm_name(t.pixel_psm)),
                               t.palettes ? std::string(psm_name(t.palette_psm)) : std::string("-")}];
        ++s.count;
        s.min_w = std::min(s.min_w, t.width);
        s.min_h = std::min(s.min_h, t.height);
        s.max_w = std::max(s.max_w, t.width);
        s.max_h = std::max(s.max_h, t.height);
        s.with_mipmaps += t.mipmaps > 0;
    };
    const auto add_adx = [&](std::string_view container, std::string_view kind, const Adx& a) {
        AudioStat& s =
            audio[{std::string(container), std::string(kind), a.version, a.encoding, a.channels, a.flags, a.rate}];
        ++s.count;
        s.seconds += a.rate ? static_cast<double>(a.samples) / a.rate : 0;
    };

    std::vector<u8> buffer;
    for (const CvmArchive& cvm : disc.cvms()) {
        std::println(stderr, "  {}: {} files", cvm.name, cvm.volume->files().size());
        for (const IsoEntry& e : cvm.volume->files()) {
            ++total_files;
            total_bytes += e.size;
            const std::string ext = extension_of(e.path);
            const std::string uext = lower(ext);
            Count& ce = by_ext[{cvm.name, ext}];
            ++ce.files;
            ce.bytes += e.size;
            Count& cd = by_dir[{cvm.name, top_directory(e.path)}];
            ++cd.files;
            cd.bytes += e.size;

            const bool media = uext == ".sfd" || uext == ".adx" || uext == ".afs";
            // Media files are read in part; everything else whole, to find what it embeds.
            if (media) {
                buffer = cvm.volume->read_head(e, 64);
                if (uext == ".adx") {
                    if (const auto a = parse_adx(buffer, 0)) add_adx(cvm.name, "adx file", *a);
                } else if (uext == ".afs" && buffer.size() >= 8 && std::memcmp(buffer.data(), "AFS", 3) == 0) {
                    const u32 count = load<u32>(std::span<const u8>(buffer), 4);
                    std::vector<u8> table(8 + u64{count} * 8);
                    if (table.size() <= e.size) {
                        cvm.volume->read(e, 0, table);
                        for (u32 k = 0; k < count; ++k) {
                            const u32 off = load<u32>(std::span<const u8>(table), 8 + k * 8);
                            const u32 size = load<u32>(std::span<const u8>(table), 12 + k * 8);
                            if (size < 0x20 || u64{off} + size > e.size) continue;
                            std::vector<u8> h(0x20);
                            cvm.volume->read(e, off, h);
                            if (const auto a = parse_adx(h, 0)) add_adx(cvm.name, "afs entry", *a);
                        }
                    }
                }
            } else {
                buffer = cvm.volume->read_all(e);
                scanned_bytes += buffer.size();
                const std::span<const u8> b(buffer);
                if (const auto t = parse_tmx(b, 0); t && uext == ".tmx") add_texture("tmx file", *t);
                for (u64 at = 0; at + 12 <= b.size(); at += 4) {
                    const u32 w = load<u32>(b, at);
                    if (w == 0x30584d54 /* "TMX0" */ && at >= 8 && !(at == 8 && uext == ".tmx")) {
                        if (const auto t = parse_tmx(b, at - 8)) add_texture("embedded in " + uext, *t);
                    }
                    // RenderWare chunk headers: type, size, library stamp (3.x).
                    if (at + 12 <= b.size()) {
                        const u32 stamp = load<u32>(b, at + 8);
                        const u32 major_bits = (stamp >> 14) & 0x3ff00;  // 3.4 to 3.7 (library stamps)
                        if ((stamp >> 30) == 0 && major_bits >= 0x4000 && major_bits <= 0x7f00) {
                            const u32 type = w, size = load<u32>(b, at + 4);
                            // A container chunk opens with a struct chunk of the same library stamp; counting
                            // only those keeps chance matches in other data out.
                            const bool container = type != 0x01 && type != 0x02 && type != 0x03;
                            if (container && !rw_chunk_name(type).empty() && size >= 12 && size <= b.size() - at - 12 &&
                                load<u32>(b, at + 12) == 0x01 && load<u32>(b, at + 20) == stamp &&
                                load<u32>(b, at + 16) <= size - 12) {
                                ++rw_chunks[{type, rw_version_text(stamp)}];
                                // Clump reader 0x4920a0 takes the light count from the second word.
                                // 0x494618 passes bits 16..23 of the sixth light word to RpLightCreate.
                                const u32 length = load<u32>(b, at + 16);
                                if (type == 0x10 && length >= 12) declared_lights += load<u32>(b, at + 24 + 4);
                                if (type == 0x12 && length >= 24)
                                    lights.push_back({cvm.name + "/" + e.path, at, b[at + 24 + 22], b[at + 24 + 20]});
                            }
                            // MatFX's material data has no struct chunk: it must read whole as the layout says.
                            if (type == 0x120 && size >= 12 && size <= b.size() - at - 12)
                                if (const auto m = parse_matfx_material(b, at + 12, at + 12 + size)) {
                                    MatFxStat& s = matfx[{m->effect, m->slot[0], m->slot[1]}];
                                    ++s.materials;
                                    const std::string where = cvm.name + "/" + e.path;
                                    if (s.files.insert(where).second && s.examples.size() < 4) s.examples.push_back(where);
                                    for (const std::string& t : m->textures) ++s.textures[t];
                                }
                        }
                    }
                }
            }
            const std::vector<u8> head =
                media ? buffer : std::vector<u8>(buffer.begin(), buffer.begin() + std::min<size_t>(buffer.size(), 16));
            const std::span<const u8> hs(head);
            std::string magic_hex, text;
            if (hs.size() >= 4) {
                // Atlus formats keep their magic at offset 8 (TMX0, FLW0, MSG1); report the first word and, when
                // printable, the word at 8.
                magic_hex = hex(hs.subspan(0, 4));
                text = magic_text(hs.subspan(0, 4));
                if (hs.size() >= 12 && magic_text(hs.subspan(8, 4)).find('.') == std::string::npos)
                    text += " / @8 " + magic_text(hs.subspan(8, 4));
            }
            ++magics[{cvm.name, ext, magic_hex + "\t" + text}];
        }
    }

    // Write the tables.
    {
        std::string t = "container\textension\tfiles\tbytes\n";
        for (const auto& [k, c] : by_ext) t += std::format("{}\t{}\t{}\t{}\n", k.first, k.second, c.files, c.bytes);
        write_text(knowledge / "asset_extensions.tsv", t);
        t = "container\tdirectory\tfiles\tbytes\n";
        for (const auto& [k, c] : by_dir) t += std::format("{}\t{}\t{}\t{}\n", k.first, k.second, c.files, c.bytes);
        write_text(knowledge / "asset_directories.tsv", t);
        t = "container\textension\tmagic_hex\tmagic_text\tfiles\n";
        for (const auto& [k, n] : magics)
            t += std::format("{}\t{}\t{}\t{}\n", std::get<0>(k), std::get<1>(k), std::get<2>(k), n);
        write_text(knowledge / "asset_magics.tsv", t);
        t = "source\tpixel_format\tpalette_format\tcount\tmin_size\tmax_size\twith_mipmaps\n";
        for (const auto& [k, s] : textures)
            t += std::format("{}\t{}\t{}\t{}\t{}x{}\t{}x{}\t{}\n", k.source, k.pixel, k.palette, s.count, s.min_w,
                             s.min_h, s.max_w, s.max_h, s.with_mipmaps);
        write_text(knowledge / "texture_formats.tsv", t);
        t = "container\tkind\tadx_version\tencoding\tchannels\tsample_rate\tflags\tcount\tseconds\n";
        for (const auto& [k, s] : audio)
            t += std::format("{}\t{}\t{}\t{}\t{}\t{}\t0x{:02x}\t{}\t{:.0f}\n", k.container, k.kind, k.version,
                             k.encoding, k.channels, k.rate, k.flags, s.count, s.seconds);
        write_text(knowledge / "audio_streams.tsv", t);
        t = "type\tname\tlibrary_version\tcount\n";
        for (const auto& [k, n] : rw_chunks)
            t += std::format("0x{:x}\t{}\t{}\t{}\n", k.first, rw_chunk_name(k.first), k.second, n);
        write_text(knowledge / "renderware_chunks.tsv", t);
        // MatFX's materials by effect (RenderWare's numbers: 0 none, 1 bump map, 2 environment map, 3 bump and
        // environment map, 4 dual, 5 UV transform, 6 dual and UV transform), with their textures' names.
        t = "effect\tslot0\tslot1\tmaterials\tfiles\texample_files\ttextures\n";
        for (const auto& [k, s] : matfx) {
            std::string examples, names;
            for (const std::string& x : s.examples) examples += (examples.empty() ? "" : ",") + x;
            u32 shown = 0;
            for (const auto& [name, n] : s.textures)
                if (shown++ < 12) names += std::format("{}{} ({})", names.empty() ? "" : ",", name, n);
            if (s.textures.size() > 12) names += std::format(",... {} names", s.textures.size());
            t += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\n", std::get<0>(k), std::get<1>(k), std::get<2>(k), s.materials,
                             s.files.size(), examples, names.empty() ? "-" : names);
        }
        write_text(knowledge / "renderware_material_effects.tsv", t);
    }

    out.key("assets").begin_object();
    out.field("files", total_files).field("bytes", total_bytes).field("scanned_bytes", scanned_bytes);
    out.key("archives").begin_array();
    for (const CvmArchive& cvm : disc.cvms()) {
        u64 bytes = 0;
        for (const IsoEntry& e : cvm.volume->files()) bytes += e.size;
        out.begin_object()
            .field("name", cvm.name)
            .field("files", cvm.volume->files().size())
            .field("bytes", bytes)
            .end_object();
    }
    out.end_array();
    u64 tex = 0, tex_files = 0;
    for (const auto& [k, s] : textures) {
        tex += s.count;
        if (k.source == "tmx file") tex_files += s.count;
    }
    out.field("tmx_textures", tex).field("tmx_files", tex_files);
    u64 adx_count = 0;
    double adx_seconds = 0;
    for (const auto& [k, s] : audio) {
        adx_count += s.count;
        adx_seconds += s.seconds;
    }
    out.field("adx_streams", adx_count).field("adx_hours", adx_seconds / 3600.0);
    out.field("movies", census_movies(disc, knowledge));
    std::map<std::string, u64> rw_versions;
    for (const auto& [k, n] : rw_chunks) rw_versions[k.second] += n;
    out.key("renderware_chunk_versions").begin_object();
    for (const auto& [v, n] : rw_versions) out.field(v, n);
    out.end_object();
    out.field("renderware_clump_light_count", declared_lights);
    out.key("renderware_lights").begin_array();
    for (const auto& light : lights) {
        out.begin_object().field("file", light.file).field("offset", light.offset);
        out.field("type", light.type).field("flags", light.flags).end_object();
    }
    out.end_array();
    out.end_object();
}

}  // namespace p3fes
