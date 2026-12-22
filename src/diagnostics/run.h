#pragma once
// p3fes-tool run (DESIGN.txt section 8): runs the generated guest code headless and reports how the run ended.

#include <map>

#include "common/json.h"
#include "install/install.h"
#include "render/filters.h"

namespace p3fes {

// A mistake in the command line: the tool exits with 2 (a Failure is 1, any other exception 3).
struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template <class... Args>
[[noreturn]] void usage_error(std::format_string<Args...> format, Args&&... args) {
    throw UsageError(std::format(format, std::forward<Args>(args)...));
}

// The whole of `text` as a number of 0 or more; `what` names it in the usage error ("--frames").
u64 whole_number(std::string_view text, std::string_view what);
double decimal_number(std::string_view text, std::string_view what);
double parse_profile_hz(std::string_view text);

render::Filters parse_filters(const std::map<std::string, std::string>& options);

// Options: --headless, --seconds N (host time), --virtual-seconds N, --selftest fault|threads|all. Returns the exit
// code: 0 for a clean exit or a passed self-test, 1 for a named stop or a failed check (the report's `failures` say
// which), 3 for an exception of the host.
int run_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);

// run --selftest threads: the kernel, scheduler, context switch, interrupts and virtual clock against hand-written
// stand-ins for generated code (run_selftest.cpp).
int thread_selftest(JsonWriter& out);

// run --selftest services: the native services against the disc image, through the thunks of the bound library
// functions (run_selftest_services.cpp).
int services_selftest(const Paths& paths, JsonWriter& out);

// run --selftest audio: the mixer, PS-ADPCM, the ADSR envelope, the resampler, the sound kit's banks and
// sequencer against the game's own files, PS2RNA's output and the kit's wrappers through the thunks
// (run_selftest_audio.cpp).
int audio_selftest(const Paths& paths, JsonWriter& out);

// run --selftest graphics: the graphics bindings (the virtual display, the DMAC's registers and the scratchpad
// channels, libgraph, libdma, the game's DMA queue, RenderWare's device functions, the draw list and the presents)
// through the thunks and the runtime's hooks (run_selftest_graphics.cpp).
int graphics_selftest(const Paths& paths, JsonWriter& out);

// run --selftest render: the Direct3D 11 renderer draws known draw lists offscreen and the pixels are compared with exact
// expected values (run_selftest_render.cpp). Needs no guest code and no disc. `warp`: on the software device.
int render_selftest(const Paths& paths, bool warp, JsonWriter& out);

// run --selftest cards: the memory card folder model, the icon.sys title and .psu export and import
// (run_selftest_play.cpp); input: the mapping tables and remapping; play: the settings file, the frame pacer against a
// clock of its own. None needs SDL, the disc or a window.
int cards_selftest(const Paths& paths, JsonWriter& out);
int input_selftest(JsonWriter& out);
int play_selftest(const Paths& paths, JsonWriter& out);

}  // namespace p3fes
