// p3fes-tool movie: decodes one of the disc's Sofdec movies with FFmpeg (src/media/) and writes chosen frames as PNGs, so the
// decoder can be compared with what the game shows (run --screenshots). Headless, muted: the audio is decoded and counted.
//   movie --file SFD/GAME_START.SFD [--frames 0,100,500] [--dir <folder>] [--all]
// The frames go to data/local/screenshots/movies/ by default, named after the file and frame number.

#include "diagnostics/movie_command.h"

#include <algorithm>
#include <sstream>

#include "install/disc.h"
#include "media/movie.h"
#include "render/renderer.h"

namespace p3fes {

int movie_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    const auto file_option = options.find("file");
    if (file_option == options.end()) fail("movie wants --file <path in a CVM archive>, for example SFD/GAME_START.SFD");
    const Disc disc(paths.iso.empty() ? find_iso(paths.root) : paths.iso);
    const IsoVolume* volume = nullptr;
    const IsoEntry* entry = nullptr;
    for (const CvmArchive& cvm : disc.cvms())
        if ((entry = cvm.volume->find(file_option->second))) {
            volume = cvm.volume.get();
            break;
        }
    if (!entry) fail("{} is not in DATA.CVM, BTL.CVM or BGM.CVM", file_option->second);
    std::vector<u64> wanted;
    if (const auto it = options.find("frames"); it != options.end()) {
        std::string list = it->second;
        std::ranges::replace(list, ',', ' ');
        std::istringstream in(list);
        for (u64 n; in >> n;) wanted.push_back(n);
    } else {
        wanted = {0, 60, 300, 900};
    }
    const fs::path dir = options.contains("dir") ? utf8_path(options.at("dir")) : paths.local / "screenshots" / "movies";
    fs::create_directories(dir);
    std::string stem = entry->path.substr(entry->path.find_last_of('/') == std::string::npos ? 0 : entry->path.find_last_of('/') + 1);
    stem = stem.substr(0, stem.find('.'));

    const IsoEntry file = *entry;
    media::MovieDecoder decoder(
        [volume, file](u64 offset, u8* dest, size_t size) -> size_t {
            if (offset >= file.size) return 0;
            const size_t n = static_cast<size_t>(std::min<u64>(size, file.size - offset));
            volume->read(file, offset, std::span<u8>(dest, n));
            return n;
        },
        file.size);
    std::string why;
    if (!decoder.open(why)) fail("{}: {}", file_option->second, why);
    const media::MovieInfo info = decoder.info();

    out.begin_object();
    out.field("file", file_option->second).field("bytes", file.size);
    out.field("width", info.width).field("height", info.height);
    out.field("fps", static_cast<double>(info.fps_num) / info.fps_den).field("mpeg2", info.mpeg2);
    out.field("audio_streams", info.audio_streams).field("audio_rate", info.audio_rate);
    out.field("audio_channels", info.audio_channels);
    out.key("written").begin_array();
    bool ok = true;
    media::VideoFrame frame;
    u64 next = 0;
    std::ranges::sort(wanted);
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    for (const u64 index : wanted) {
        if (!decoder.frame(index, frame)) { // only a frame that was asked for has to exist
            ok = ok && !options.contains("frames");
            break;
        }
        const fs::path path = dir / std::format("{}_{:05}.png", stem, frame.index);
        std::string error;
        const bool wrote = render::write_png(path, frame.width, frame.height, frame.rgba.data(), error);
        ok = ok && wrote;
        out.begin_object().field("frame", frame.index).field("path", display(path)).field("ok", wrote).end_object();
        next = frame.index + 1;
    }
    out.end_array();
    // Run to the end to count the frames and the audio.
    media::VideoFrame skip;
    while (decoder.frame(next, skip)) ++next;
    out.field("frames_total", decoder.frames_total()).field("audio_sample_frames", decoder.audio_samples());
    if (const auto error = decoder.error(); !error.empty()) {
        out.field("error", error);
        ok = false;
    }
    out.field("ok", ok).end_object();
    return ok ? 0 : 1;
}

} // namespace p3fes
